/*
 *      Copyright (C) 2025 Matt Khan
 *      https://github.com/3ll3d00d/ezcapture
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef HBR_LINE_DECODER_HEADER
#define HBR_LINE_DECODER_HEADER

#include <array>
#include <bit>
#include <cstdint>

/**
 * Recovers an IEC 61937 stream from HDMI HBR audio that an HDMI matrix has relabelled as 8 channel, 24 bit, 192 kHz
 * LPCM. See docs/hbr-over-lpcm-plan.md.
 *
 * Each 24 bit sample the card delivers is not the audio word but a window of 24 line levels onto the 32 slot
 * IEC 60958 subframe, still in biphase mark code. The window starts at slot S, which differs each time the audio
 * starts, and left and right can be swapped by one subframe. This class finds S and the swap from the IEC 61937 burst
 * headers, then decodes each frame to big endian IEC 61937 words.
 *
 * Has no dependency on the pin, DirectShow or the logger so that it can be tested.
 */
class hbr_line_decoder
{
public:
	static constexpr int samples_per_frame = 192;
	static constexpr int channels = 8;
	static constexpr int pairs = channels / 2;
	static constexpr int output_bytes = samples_per_frame * channels * 2;
	// a MAT burst repeats every 61440 bytes = 30720 words = 3840 samples of 8 words
	static constexpr uint64_t burst_spacing = 3840;
	static constexpr int slots = 32;
	static constexpr int min_usable_slot = 4;
	static constexpr int max_usable_slot = 12;
	// headers that must be seen, exactly burst_spacing apart, before locking
	static constexpr int matches_to_lock = 3;
	// expected headers missed in a row before searching again
	static constexpr int misses_to_unlock = 3;
	// frames held back after a reset while waiting for a lock
	static constexpr int hold_frames = 200;
	// frames of samples OR'd together for the line code test
	static constexpr int line_code_test_frames = 10;
	// bits of the 23 that are never 1 in line code
	static constexpr int line_code_min_zero_bits = 4;
	// more than this between two frames is a lost frame, in 100ns units
	static constexpr int64_t max_frame_gap = 15000;

	static constexpr uint16_t pa = 0xF872;
	static constexpr uint16_t pb = 0x4E1F;
	static constexpr uint8_t mat_data_type = 0x16;

	enum class action : uint8_t
	{
		hold, // deliver nothing, still deciding
		pcm, // not line code, deliver the samples as PCM
		bitstream, // locked in a usable position, Output() holds the decoded words
		silent, // line code that cannot be decoded, deliver nothing
	};

	struct state
	{
		bool locked{false};
		int slot{-1};
		bool swapped{false};
		bool usable{false};
		bool lineCode{false};

		bool operator==(const state&) const = default;
	};

	struct frame_result
	{
		action act{action::hold};
		// lock, slot, swap, usable or line code changed in this frame
		bool stateChanged{false};
		// this frame does not follow the last one
		bool lostFrame{false};
		// the words that come out no longer continue the earlier ones, any parser fed from Output() must be reset
		bool resetParser{false};
		// headers not seen where expected while locked
		bool missedHeader{false};
		uint32_t parityErrors{0};
	};

	static bool IsUsable(int slot) { return slot >= min_usable_slot && slot <= max_usable_slot; }

	/**
	 * Converts a sample to the data bits of the slots in its window, reversed so that bit 22 - b of the result holds
	 * the data bit of slot S + 23 - b, i.e. bit k holds slot S + 1 + k. 1 = the level did not change.
	 */
	static uint32_t DataBits(uint32_t dword)
	{
		const uint32_t v = dword >> 8;
		const uint32_t d = ~(v ^ (v >> 1)) & 0x7FFFFF;
		return Reverse32(d) >> 9;
	}

	/**
	 * The bits of the 16 bit word visible in a window starting at slot S, from the reversed data bits.
	 * Up to S 23 the word is the one in this subframe, slots 12 to 27, above that the one in the next subframe, slots
	 * 44 to 59.
	 */
	static uint16_t ExtractWord(uint32_t r, int slot, uint16_t* mask)
	{
		const int shift = slot <= 23 ? slot - 11 : slot - 43;
		uint32_t w;
		uint32_t m;
		if (shift >= 0)
		{
			w = r << shift;
			m = 0x7FFFFFu << shift;
		}
		else
		{
			w = r >> -shift;
			m = 0x7FFFFFu >> -shift;
		}
		*mask = static_cast<uint16_t>(m & 0xFFFF);
		return static_cast<uint16_t>(w & *mask);
	}

	// decodes a whole word, only valid for a usable slot
	static uint16_t DecodeWord(uint32_t r, int slot)
	{
		uint16_t mask;
		auto w = ExtractWord(r, slot, &mask);
		if (slot == max_usable_slot)
		{
			// slot 12, the LSB, is outside the window but slots 4 to 31 have even parity and slots 4 to 11 are 0
			w |= static_cast<uint16_t>(std::popcount(r & 0x7FFFF) & 1);
		}
		return w;
	}

	// true if slots 12 to 31 have odd parity, only when all of them are visible
	static bool ParityError(uint32_t r, int slot)
	{
		if (slot < 8 || slot > 11) return false;
		// slots 12 to 31 are bits 11 - S to 30 - S
		const uint32_t mask = 0xFFFFFu << (11 - slot);
		return (std::popcount(r & mask) & 1) != 0;
	}

	hbr_line_decoder()
	{
		Reset();
	}

	// true if enough of the data bits are never 1, given the OR of the data bits of every sample tested
	static bool LooksLikeLineCode(uint32_t dataOr)
	{
		return std::popcount(~dataOr & 0x7FFFFFu) >= line_code_min_zero_bits;
	}

	// on a signal change, an input change or a stream restart
	void Reset()
	{
		mHasLast = false;
		mFramesSinceReset = 0;
		mLineCodeOr = 0;
		mLineCodeFrames = 0;
		mLineCodeKnown = false;
		mLineCode = false;
		mParityErrors = 0;
		mState = {};
		LoseSync();
	}

	frame_result Process(const uint32_t* samples, uint32_t iFrame, int64_t timestamp)
	{
		frame_result result;
		if (mHasLast && (iFrame != (mLastIFrame + 1) % 32 || timestamp - mLastTimestamp > max_frame_gap
			|| timestamp <= mLastTimestamp))
		{
			result.lostFrame = true;
			if (mLocked || mSearchFrames > 0) result.resetParser = true;
			LoseSync();
		}
		mHasLast = true;
		mLastIFrame = iFrame;
		mLastTimestamp = timestamp;
		if (mFramesSinceReset < hold_frames) mFramesSinceReset++;

		uint32_t frameOr = 0;
		for (int i = 0; i < samples_per_frame * channels; ++i)
		{
			const auto v = samples[i] >> 8;
			frameOr |= ~(v ^ (v >> 1)) & 0x7FFFFF;
			mR[i] = DataBits(samples[i]);
		}
		mLineCodeOr |= frameOr;
		if (++mLineCodeFrames >= line_code_test_frames)
		{
			mLineCode = LooksLikeLineCode(mLineCodeOr);
			mLineCodeKnown = true;
			mLineCodeOr = 0;
			mLineCodeFrames = 0;
		}

		if (mLocked)
		{
			CheckHeaders(result);
		}
		if (!mLocked)
		{
			Search(result);
		}
		if (mLocked && mUsable)
		{
			DecodeFrame(result);
		}

		for (int c = 0; c < channels; ++c)
		{
			mPrevR[c] = mR[(samples_per_frame - 1) * channels + c];
		}
		mHasPrev = true;
		mSampleCount += samples_per_frame;
		mParityErrors += result.parityErrors;

		if (mLocked)
		{
			result.act = mUsable ? action::bitstream : action::silent;
			// decided, a lost frame or lock from here on keeps to it rather than holding again
			mFramesSinceReset = hold_frames;
		}
		else if (mFramesSinceReset < hold_frames)
		{
			result.act = action::hold;
		}
		else
		{
			// Zeros pass the line code test as PCM, so line code that follows them is only known once the next test ends.
			// Check each frame on its own too, so that none of it is delivered as PCM until then.
			result.act = !mLineCodeKnown || mLineCode
				             ? action::silent
				             : LooksLikeLineCode(frameOr)
				             ? action::hold
				             : action::pcm;
		}

		const state now{
			.locked = mLocked, .slot = mLocked ? mSlot : -1, .swapped = mLocked && mSwapped,
			.usable = mLocked && mUsable, .lineCode = mLineCode
		};
		result.stateChanged = now != mState;
		mState = now;
		return result;
	}

	const uint8_t* Output() const { return mOutput.data(); }
	const state& State() const { return mState; }
	uint64_t ParityErrors() const { return mParityErrors; }

private:
	struct match
	{
		uint64_t pos;
		uint32_t chain;
		uint32_t bits;
	};

	static constexpr int max_matches = 64;
	static constexpr int candidates = slots * 2;

	struct candidate_matches
	{
		std::array<match, max_matches> entries;
		int count{0};
	};

	static uint32_t Reverse32(uint32_t x)
	{
		x = (x >> 1 & 0x55555555u) | (x & 0x55555555u) << 1;
		x = (x >> 2 & 0x33333333u) | (x & 0x33333333u) << 2;
		x = (x >> 4 & 0x0F0F0F0Fu) | (x & 0x0F0F0F0Fu) << 4;
		x = (x >> 8 & 0x00FF00FFu) | (x & 0x00FF00FFu) << 8;
		return x >> 16 | x << 16;
	}

	void LoseSync()
	{
		mLocked = false;
		mUsable = false;
		mSlot = -1;
		mSwapped = false;
		mMisses = 0;
		mSampleCount = 0;
		mSearchFrames = 0;
		mHasPrev = false;
		mCarryR.fill(0);
		for (auto& c : mMatches) c.count = 0;
	}

	// the r value of the words at stream positions 0, 1 and 2 of sample i, Pa Pb and Pc of a header that starts at
	// pair 0, or false if the previous sample is needed and unknown
	bool HeaderWords(int i, bool swapped, uint32_t* r0, uint32_t* r1, uint32_t* r2) const
	{
		const uint32_t* cur = &mR[i * channels];
		if (!swapped)
		{
			*r0 = cur[0]; // L0
			*r1 = cur[pairs]; // R0
			*r2 = cur[1]; // L1
			return true;
		}
		const uint32_t* prev;
		if (i > 0)
		{
			prev = &mR[(i - 1) * channels];
		}
		else if (mHasPrev)
		{
			prev = mPrevR.data();
		}
		else
		{
			return false;
		}
		*r0 = prev[pairs]; // R0 of the previous sample
		*r1 = cur[0]; // L0
		*r2 = prev[pairs + 1]; // R1 of the previous sample
		return true;
	}

	// compares the visible bits of a header, returns the number of bits compared or 0 on a mismatch
	static uint32_t MatchHeader(uint32_t r0, uint32_t r1, uint32_t r2, int slot)
	{
		uint16_t m0, m1, m2;
		const auto w0 = ExtractWord(r0, slot, &m0);
		if ((w0 ^ (pa & m0)) != 0) return 0;
		const auto w1 = ExtractWord(r1, slot, &m1);
		if ((w1 ^ (pb & m1)) != 0) return 0;
		const auto w2 = ExtractWord(r2, slot, &m2);
		m2 &= 0x7F;
		if (((w2 ^ mat_data_type) & m2) != 0) return 0;
		return std::popcount(m0) + std::popcount(m1) + std::popcount(m2);
	}

	void Search(frame_result& result)
	{
		mSearchFrames++;
		int bestSlot = -1;
		bool bestSwapped = false;
		uint32_t bestBits = 0;
		uint64_t bestPos = 0;
		for (int i = 0; i < samples_per_frame; ++i)
		{
			const uint64_t pos = mSampleCount + i;
			for (int o = 0; o < 2; ++o)
			{
				uint32_t r0, r1, r2;
				if (!HeaderWords(i, o == 1, &r0, &r1, &r2)) continue;
				for (int s = 0; s < slots; ++s)
				{
					const auto bits = MatchHeader(r0, r1, r2, s);
					if (bits == 0) continue;
					auto& cm = mMatches[s * 2 + o];
					uint32_t chain = 1;
					uint32_t chainBits = bits;
					int keep = 0;
					for (int k = 0; k < cm.count; ++k)
					{
						const auto& e = cm.entries[k];
						if (e.pos + burst_spacing == pos)
						{
							chain = e.chain + 1;
							chainBits = e.bits + bits;
						}
						// an entry older than one burst cannot be part of a chain any more
						if (e.pos + burst_spacing >= pos) cm.entries[keep++] = e;
					}
					cm.count = keep;
					if (cm.count == max_matches)
					{
						// too many chance matches, drop the oldest
						for (int k = 1; k < cm.count; ++k) cm.entries[k - 1] = cm.entries[k];
						cm.count--;
					}
					cm.entries[cm.count++] = {.pos = pos, .chain = chain, .bits = chainBits};
					if (chain >= matches_to_lock && chainBits > bestBits)
					{
						bestBits = chainBits;
						bestSlot = s;
						bestSwapped = o == 1;
						bestPos = pos;
					}
				}
			}
		}
		// chance matches are common in PCM, only line code can lock
		if (bestSlot >= 0 && mLineCodeKnown && mLineCode)
		{
			mLocked = true;
			mSlot = bestSlot;
			mSwapped = bestSwapped;
			mUsable = IsUsable(bestSlot);
			mNextHeader = bestPos + burst_spacing;
			mMisses = 0;
			result.resetParser = true;
			// the R words of the last sample of the previous frame, if known, as the first words of this one
			for (int p = 0; p < pairs; ++p)
			{
				mCarryR[p] = mUsable && mHasPrev ? DecodeWord(mPrevR[pairs + p], mSlot) : 0;
			}
			for (auto& c : mMatches) c.count = 0;
		}
	}

	void CheckHeaders(frame_result& result)
	{
		const uint64_t end = mSampleCount + samples_per_frame;
		while (mLocked && mNextHeader < end)
		{
			bool seen = false;
			if (mNextHeader >= mSampleCount)
			{
				uint32_t r0, r1, r2;
				const int i = static_cast<int>(mNextHeader - mSampleCount);
				seen = HeaderWords(i, mSwapped, &r0, &r1, &r2) && MatchHeader(r0, r1, r2, mSlot) > 0;
			}
			if (seen)
			{
				mMisses = 0;
			}
			else
			{
				result.missedHeader = true;
				if (++mMisses >= misses_to_unlock)
				{
					result.resetParser = true;
					mLocked = false;
					mUsable = false;
					mSlot = -1;
					mSwapped = false;
					mMisses = 0;
					mSearchFrames = 0;
					break;
				}
			}
			mNextHeader += burst_spacing;
		}
	}

	void DecodeFrame(frame_result& result)
	{
		uint8_t* out = mOutput.data();
		for (int i = 0; i < samples_per_frame; ++i)
		{
			const uint32_t* cur = &mR[i * channels];
			for (int p = 0; p < pairs; ++p)
			{
				const auto rl = cur[p];
				const auto rr = cur[pairs + p];
				if (ParityError(rl, mSlot)) result.parityErrors++;
				if (ParityError(rr, mSlot)) result.parityErrors++;
				const auto l = DecodeWord(rl, mSlot);
				const auto r = DecodeWord(rr, mSlot);
				uint16_t first;
				uint16_t second;
				if (mSwapped)
				{
					first = mCarryR[p];
					second = l;
					mCarryR[p] = r;
				}
				else
				{
					first = l;
					second = r;
				}
				*out++ = static_cast<uint8_t>(first >> 8);
				*out++ = static_cast<uint8_t>(first & 0xFF);
				*out++ = static_cast<uint8_t>(second >> 8);
				*out++ = static_cast<uint8_t>(second & 0xFF);
			}
		}
	}

	// reversed data bits of the current frame, see DataBits
	std::array<uint32_t, samples_per_frame * channels> mR{};
	// of the last sample of the previous frame
	std::array<uint32_t, channels> mPrevR{};
	bool mHasPrev{false};
	// decoded R words of the last sample, the first words of the next sample when swapped
	std::array<uint16_t, pairs> mCarryR{};
	std::array<uint8_t, output_bytes> mOutput{};
	std::array<candidate_matches, candidates> mMatches{};

	bool mHasLast{false};
	uint32_t mLastIFrame{0};
	int64_t mLastTimestamp{0};
	int mFramesSinceReset{0};

	uint32_t mLineCodeOr{0};
	int mLineCodeFrames{0};
	bool mLineCodeKnown{false};
	bool mLineCode{false};

	uint64_t mSampleCount{0};
	int mSearchFrames{0};
	bool mLocked{false};
	bool mUsable{false};
	int mSlot{-1};
	bool mSwapped{false};
	uint64_t mNextHeader{0};
	int mMisses{0};
	uint64_t mParityErrors{0};

	state mState{};
};

#endif
