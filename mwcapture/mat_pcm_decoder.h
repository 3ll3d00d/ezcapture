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
#ifndef MAT_PCM_DECODER_HEADER
#define MAT_PCM_DECODER_HEADER

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // domain.h needs the Windows types
#include "domain.h"

/*
 * Turns the Dolby MAT an Apple TV sends for Atmos, which holds PCM and object metadata rather than TrueHD, into
 * 7.1, 5.1.4 or 7.1.4 PCM.
 * See "MAT with PCM" in docs/hbr-over-lpcm-plan.md for the layout, which was worked out from recordings.
 *
 * The metadata readers follow the oamd and truehd crates (https://github.com/harletty, Apache License 2.0, see
 * third_party/harletty-LICENSE.txt), rewritten in C++ with only the fields that are needed here.
 */
namespace mat_pcm
{
	constexpr int half_samples = 480; // 10 ms at 48 kHz, a burst has two of these
	constexpr int lfe_ratio = 4; // the LFE is sent at a quarter of the rate
	constexpr int max_objects = 64;
	// bit positions in a bed assignment
	enum speaker : uint8_t { L, R, C, LFE, LSS, RSS, LRS, RRS, LFH, RFH, LTS, RTS, LRH, RRH, LW, RW, LFE2, speaker_count };

	// big endian bits, reads past the end return 0 and set a flag
	class bit_reader
	{
	public:
		bit_reader(const uint8_t* data, size_t bytes) : mData(data), mBits(bytes * 8) {}

		uint32_t get(int n)
		{
			uint32_t v = 0;
			for (; n > 0; --n)
			{
				v <<= 1;
				if (mPos >= mBits) mOverrun = true;
				else v |= mData[mPos / 8] >> (7 - mPos % 8) & 1;
				++mPos;
			}
			return v;
		}

		bool flag() { return get(1) != 0; }

		// groups of n bits, each followed by a bit that says whether there is another
		uint32_t variable(int n, int maxGroups)
		{
			uint32_t v = 0;
			for (auto i = 0; i < maxGroups; ++i)
			{
				v += get(n);
				if (!flag()) break;
				v = (v + 1) << n;
			}
			return v;
		}

		void skip(size_t n) { seek(mPos + n); }

		void seek(size_t pos)
		{
			mPos = pos;
			if (mPos > mBits) mOverrun = true;
		}

		size_t position() const { return mPos; }
		size_t remaining() const { return mPos < mBits ? mBits - mPos : 0; }
		bool overrun() const { return mOverrun; }

	private:
		const uint8_t* mData;
		size_t mBits;
		size_t mPos{0};
		bool mOverrun{false};
	};

	// x: 0 left to 1 right, y: 0 front to 1 back, z: 0 ear level to 1 ceiling
	struct object_state
	{
		float gain{0.0f};
		float x{0.5f};
		float y{0.5f};
		float z{0.0f};
	};

	struct object_update
	{
		int offset{0}; // samples
		int ramp{0}; // samples
		std::vector<object_state> objects;
	};

	// parts of the metadata that the decoder reads past, only reported if they are used
	enum unused_field : uint32_t
	{
		UNUSED_SIZE = 1,
		UNUSED_ZONES = 2,
		UNUSED_SNAP = 4,
		UNUSED_DISTANCE = 8,
		UNUSED_SCREEN = 16,
		UNUSED_ADDITIONAL = 32,
		UNUSED_ELEMENTS = 64, // other kinds than objects, such as trim and more exact positions
		UNUSED_OFFSET = 128, // of the whole payload
		UNUSED_BELOW = 256, // a place below ear level
		UNKNOWN_POSITION = 512 // not found where in the half it applies
	};

	constexpr const char* unused_field_names[]{
		"size", "zones", "snap", "distance", "screen", "additional", "elements", "offset", "below", "time"
	};

	struct object_metadata
	{
		uint32_t unused{0}; // unused_field bits
		int objectCount{0};
		// the first objects are fixed to these speakers, the rest have positions
		std::vector<uint8_t> bed;
		std::vector<object_update> updates;
	};

	namespace detail
	{
		struct object_info
		{
			int gainDb{-128};
			bool active{false};
			float x{0.5f}, y{0.5f}, z{0.0f};
		};

		inline bool read_objects(bit_reader& r, object_metadata& md)
		{
			auto offset = 0;
			switch (r.get(2))
			{
			case 0: break;
			case 1:
				{
					constexpr int offsets[]{8, 16, 18, 24};
					offset = offsets[r.get(2)];
					break;
				}
			case 2: offset = static_cast<int>(r.get(5));
				break;
			default: return false;
			}
			const auto blocks = static_cast<int>(r.get(3)) + 1;
			md.updates.assign(blocks, {});
			for (auto& u : md.updates)
			{
				u.offset = offset + static_cast<int>(r.get(6)) * 32;
				switch (r.get(2))
				{
				case 0: u.ramp = 0;
					break;
				case 1: u.ramp = 512;
					break;
				case 2: u.ramp = 1536;
					break;
				default:
					{
						constexpr int ramps[]{
							32, 64, 128, 256, 320, 480, 1000, 1001, 1024, 1600, 1601, 1602, 1920, 2000, 2002, 2048
						};
						u.ramp = r.flag() ? ramps[r.get(4)] : static_cast<int>(r.get(11));
					}
				}
				u.objects.resize(md.objectCount);
			}
			if (!r.flag()) r.skip(5);

			std::array<int, 8> previousGain{};
			for (auto o = 0; o < md.objectCount; ++o)
			{
				const auto inBed = o < static_cast<int>(md.bed.size());
				object_info info;
				uint32_t unused = 0;
				for (auto b = 0; b < blocks; ++b)
				{
					info.active = !r.flag();
					// 0: defaults, 1: all of it, 2: as the last block, 3: the parts that are flagged
					const auto basic = !info.active ? 0 : b == 0 ? 1 : r.get(2);
					if (basic == 0) info.gainDb = -128;
					if (basic == 1 || basic == 3)
					{
						const auto parts = basic == 1 ? 3u : r.get(2);
						if (parts & 1)
						{
							switch (r.get(2))
							{
							case 0: info.gainDb = 0;
								break;
							case 1: info.gainDb = -128;
								break;
							case 2:
								{
									const auto idx = static_cast<int>(r.get(6));
									info.gainDb = idx <= 14 ? 15 - idx : 14 - idx;
									break;
								}
							default: info.gainDb = o == 0 ? 0 : previousGain[b];
							}
							previousGain[b] = info.gainDb;
						}
						if (parts & 2 && !r.flag()) r.skip(5); // priority
					}

					const auto render = !info.active || inBed ? 0 : b == 0 ? 1 : r.get(2);
					if (render == 0)
					{
						info.x = info.y = 0.5f;
						info.z = 0.0f;
						unused = 0;
					}
					if (render == 1 || render == 3)
					{
						const auto parts = render == 1 ? 15u : r.get(4);
						if (parts & 1)
						{
							if (b > 0 && r.flag())
							{
								const auto delta = [&r]
								{
									const auto v = static_cast<int>(r.get(3));
									return static_cast<float>(v > 3 ? v - 8 : v);
								};
								info.x += delta() / 62.0f;
								info.y += delta() / 62.0f;
								info.z += delta() / 15.0f;
							}
							else
							{
								info.x = static_cast<float>(r.get(6)) / 62.0f;
								info.y = static_cast<float>(r.get(6)) / 62.0f;
								const auto sign = r.flag() ? 1.0f : -1.0f;
								info.z = sign * static_cast<float>(r.get(4)) / 15.0f;
							}
							info.x = std::clamp(info.x, 0.0f, 1.0f);
							info.y = std::clamp(info.y, 0.0f, 1.0f);
							info.z = std::clamp(info.z, -1.0f, 1.0f);
							unused &= ~UNUSED_DISTANCE;
							if (r.flag())
							{
								unused |= UNUSED_DISTANCE;
								if (!r.flag()) r.skip(4);
							}
						}
						if (parts & 2)
						{
							const auto zones = r.get(3);
							const auto elevation = r.flag();
							unused = zones != 0 || !elevation ? unused | UNUSED_ZONES : unused & ~UNUSED_ZONES;
						}
						if (parts & 4)
						{
							const auto size = r.get(2);
							r.skip(size == 1 ? 5 : size == 2 ? 15 : 0);
							unused = size != 0 ? unused | UNUSED_SIZE : unused & ~UNUSED_SIZE;
						}
						if (parts & 8)
						{
							unused &= ~UNUSED_SCREEN;
							if (r.flag())
							{
								unused |= UNUSED_SCREEN;
								r.skip(5);
							}
						}
						unused = r.flag() ? unused | UNUSED_SNAP : unused & ~UNUSED_SNAP;
					}
					if (r.flag())
					{
						md.unused |= UNUSED_ADDITIONAL;
						r.skip((r.get(4) + 1) * 8);
					}

					auto& s = md.updates[b].objects[o];
					s.gain = info.active && info.gainDb > -128 ? std::pow(10.0f, static_cast<float>(info.gainDb) / 20.0f) : 0.0f;
					// what a silent object has does not matter
					if (s.gain > 0.0f) md.unused |= unused | (info.z < 0.0f ? UNUSED_BELOW : 0);
					s.x = info.x;
					s.y = info.y;
					s.z = info.z;
				}
			}
			return !r.overrun();
		}
	}

	// Object Audio Metadata, version 0
	inline std::optional<object_metadata> read_oamd(const uint8_t* data, size_t bytes)
	{
		bit_reader r(data, bytes);
		if (r.get(2) != 0) return std::nullopt;
		object_metadata md;
		auto count = r.get(5);
		if (count == 31) count += r.get(7);
		md.objectCount = static_cast<int>(count) + 1;
		if (md.objectCount > max_objects) return std::nullopt;

		auto positioned = 0;
		if (r.flag())
		{
			positioned = md.objectCount;
			if (r.flag())
			{
				md.bed.push_back(LFE);
				positioned--;
			}
		}
		else
		{
			const auto content = r.get(4);
			if (content & 1)
			{
				r.skip(1);
				const auto beds = r.flag() ? r.get(3) + 2 : 1;
				for (auto b = 0u; b < beds; ++b)
				{
					uint32_t mask = 0;
					if (r.flag()) mask = 1 << LFE;
					else if (r.flag())
					{
						constexpr uint32_t pairs[]{
							0x3, 0x4, 0x8, 0x30, 0xC0, 0x300, 0xC00, 0x3000, 0xC000, 0x10000
						};
						const auto bits = r.get(10);
						for (auto i = 0; i < 10; ++i) if (bits >> i & 1) mask |= pairs[i];
					}
					else mask = r.get(17);
					for (uint8_t i = 0; i < speaker_count; ++i) if (mask >> i & 1) md.bed.push_back(i);
				}
			}
			// intermediate spatial format, or reserved
			if (content & 10) return std::nullopt;
			if (content & 4)
			{
				positioned = static_cast<int>(r.get(5));
				if (positioned == 31) positioned += static_cast<int>(r.get(7));
				positioned++;
			}
		}
		if (static_cast<int>(md.bed.size()) + positioned != md.objectCount) return std::nullopt;

		const auto alternate = r.flag();
		auto elements = r.get(4);
		if (elements == 15) elements += r.get(5);
		for (auto e = 0u; e < elements; ++e)
		{
			const auto id = r.get(4);
			const auto size = (static_cast<size_t>(r.variable(4, 4)) + 1) * 8;
			if (r.overrun() || size > r.remaining()) return std::nullopt;
			const auto end = r.position() + size;
			if (alternate) r.skip(4);
			r.skip(1);
			if (id != 1) md.unused |= UNUSED_ELEMENTS;
			if (id == 1 && (!detail::read_objects(r, md) || r.position() > end)) return std::nullopt;
			r.seek(end);
		}
		if (r.overrun() || md.updates.empty()) return std::nullopt;
		return md;
	}

	// finds the object metadata in a frame that can hold several kinds
	inline std::optional<object_metadata> read_evolution_frame(const uint8_t* data, size_t bytes)
	{
		constexpr uint32_t oamd_id = 11;
		bit_reader r(data, bytes);
		if (r.get(2) == 3) r.variable(2, 16); // version
		if (r.get(3) == 7) r.variable(3, 10); // key
		while (!r.overrun())
		{
			const auto id = r.get(5);
			if (id == 0) break;
			const auto hasOffset = r.flag();
			const auto offset = hasOffset ? r.variable(11, 2) : 0;
			if (r.flag()) r.variable(11, 2); // duration
			if (r.flag()) r.variable(2, 16); // group
			if (r.flag()) r.skip(8); // codec data
			if (!r.flag())
			{
				const auto aligned = !hasOffset && r.flag();
				if (aligned) r.skip(2);
				if (hasOffset || aligned) r.skip(7);
			}
			const size_t size = r.variable(8, 4);
			if (r.overrun() || size * 8 > r.remaining()) break;
			if (id == oamd_id)
			{
				// it need not start on a byte
				std::vector<uint8_t> payload(size);
				for (auto& b : payload) b = static_cast<uint8_t>(r.get(8));
				auto md = read_oamd(payload.data(), payload.size());
				if (md && offset != 0) md->unused |= UNUSED_OFFSET;
				return md;
			}
			r.skip(size * 8);
		}
		return std::nullopt;
	}
}

// Keeps the peaks within 16 bits with a gain that starts to fall before a peak and is nearly back up 0.3 s after it. The
// audio it is for has to be delayed by look_ahead - 1 samples.
class peak_limiter
{
public:
	static constexpr int look_ahead = 240; // 5 ms at 48 kHz

	peak_limiter() { Reset(); }

	void Reset()
	{
		mNeeded.fill(1.0f);
		mHeld.fill(1.0f);
		mPos = 0;
		mSinceNeeded = look_ahead;
		mSinceHeld = look_ahead;
		mEnvelope = 1.0f;
	}

	// takes the peak of the newest sample, returns the gain for the one look_ahead - 1 before it
	float Next(float peak)
	{
		constexpr auto ceiling = 32767.0f;
		constexpr auto release = 1.0f / 4800.0f;
		mNeeded[mPos] = peak > ceiling ? ceiling / peak : 1.0f;
		mSinceNeeded = mNeeded[mPos] < 1.0f ? 0 : std::min(mSinceNeeded + 1, look_ahead);

		// the lowest of the window, then held there and released, then averaged over the window: each value averaged is no
		// more than what the sample going out needs, so the average is not either
		mEnvelope += (1.0f - mEnvelope) * release;
		// a float stops getting closer just short of 1, and 0.01 dB is not heard
		if (mEnvelope > 0.999f) mEnvelope = 1.0f;
		if (mSinceNeeded < look_ahead) mEnvelope = std::min(mEnvelope, *std::ranges::min_element(mNeeded));
		mHeld[mPos] = mEnvelope;
		mSinceHeld = mEnvelope < 1.0f ? 0 : std::min(mSinceHeld + 1, look_ahead);
		mPos = (mPos + 1) % look_ahead;
		if (mSinceHeld >= look_ahead) return 1.0f;

		auto sum = 0.0f;
		for (const auto v : mHeld) sum += v;
		const auto gain = sum / look_ahead;
		mLowest = std::min(mLowest, gain);
		++mLimited;
		return gain;
	}

	// the lowest gain and how many samples were turned down since the last call
	std::pair<float, int> TakeStats() { return {std::exchange(mLowest, 1.0f), std::exchange(mLimited, 0)}; }

private:
	std::array<float, look_ahead> mNeeded{};
	std::array<float, look_ahead> mHeld{};
	int mPos{0};
	int mSinceNeeded{look_ahead};
	int mSinceHeld{look_ahead};
	float mEnvelope{1.0f};
	float mLowest{1.0f};
	int mLimited{0};
};

class mat_pcm_decoder
{
public:
	static constexpr int sample_rate = 48000;
	static constexpr int max_output_channels = 12; // FL FR FC LFE BL BR SL SR TFL TFR TBL TBR, 5.1.4 leaves out SL SR
	static constexpr int output_samples = 2 * mat_pcm::half_samples;
	static constexpr int bytes_per_sample = 3;
	// how far the output is behind the burst it comes from
	static constexpr int delay_samples = peak_limiter::look_ahead - 1;

	/**
	 * Decodes one burst.
	 * @return false if it is not laid out as expected or nothing has said where the sound goes, there is no output then.
	 */
	bool Decode(const uint8_t* payload, size_t size)
	{
		size_t pos = 0;
		for (auto half = 0; half < 2; ++half)
		{
			if (!FindAudio(payload, size, pos))
			{
				return false;
			}
			const auto metadata = FindMetadata(payload + pos, mBlocks.front().data - block_header - (payload + pos));
			if (metadata && metadata->objectCount != static_cast<int>(mBlocks.size()))
			{
				return false;
			}
			if (metadata)
			{
				const auto position = UpdatePosition(payload + pos, mBlocks.front().data - (payload + pos));
				// wrong by less than 10 ms without it
				if (!position) mUnused |= mat_pcm::UNKNOWN_POSITION;
				QueueUpdates(*metadata, position.value_or(0));
			}
			if (mChannels.size() != mBlocks.size())
			{
				return false;
			}
			Render();
			if (mTones)
			{
				RenderTones();
			}
			WriteOutput(half * mat_pcm::half_samples);
			pos = mBlocks.back().data + mBlocks.back().bytes - payload;
		}
		return true;
	}

	// forgets the positions if it is different, they come again within a burst
	void SetLayout(speaker_layout layout)
	{
		if (layout == mLayout) return;
		mLayout = layout;
		Reset();
	}

	// play a tone from each output channel in turn instead of the audio
	/**
	 * @param level the peak in dBFS, a change is faded in.
	 * @param seconds how long each channel plays for, half a second of silence follows.
	 */
	void SetTestTones(bool enabled, int level = defaultToneLevel, int seconds = defaultToneSeconds)
	{
		mToneTarget = 32768.0f * std::pow(10.0f, static_cast<float>(level) / 20.0f);
		mToneLength = seconds * sample_rate;
		if (enabled && !mTones) RestartTones();
		mTones = enabled;
	}


	// forget the positions and everything that carries over from one burst to the next
	void Reset()
	{
		mBed.clear();
		mChannels.clear();
		mPending.clear();
		mRampLeft = 0;
		mStarted = false;
		RestartTones();
		mLimiter.Reset();
		for (auto& d : mDelay) d.fill(0.0f);
		mDelayPos = 0;
	}

	// interleaved 24 bit big endian samples, which is what MEDIASUBTYPE_PCM_IN24 means
	const uint8_t* Output() const { return mOutput.data(); }
	// the lowest gain used to keep loud moments from clipping and how many samples it applied to, since the last call
	std::pair<float, int> TakeLimiterStats() { return mLimiter.TakeStats(); }
	// unused_field bits for everything seen so far
	uint32_t UnusedFields() const { return mUnused; }
	speaker_layout Layout() const { return mLayout; }
	int OutputChannels() const { return findSpeakerLayout(mLayout)->channelCount; }
	int OutputBytes() const { return output_samples * OutputChannels() * bytes_per_sample; }
	int Objects() const { return static_cast<int>(mBlocks.size()); }
	int BedChannels() const { return static_cast<int>(mBed.size()); }

private:
	enum output : uint8_t { FL, FR, FC, SUB, BL, BR, SL, SR, TFL, TFR, TBL, TBR };

	using gains = std::array<float, max_output_channels>;

	// 83 41, 4 bits of type, 12 bits of size, 2 bytes the size includes, then the samples and 1 more byte
	static constexpr int block_header = 6;

	struct audio_block
	{
		const uint8_t* data;
		int bytes;
	};

	struct pending_update
	{
		int position; // samples from the start of the half being rendered
		int ramp;
		std::vector<gains> target;
	};

	struct channel
	{
		gains current{};
		gains step{};
		gains target{};
		float lastLfe{0.0f};
	};

	static int BlockBytes(const uint8_t* p, const uint8_t* end)
	{
		if (end - p < block_header || p[0] != 0x83 || p[1] != 0x41 || p[2] >> 4 != 4) return 0;
		const auto bytes = ((p[2] & 0x0F) << 8 | p[3]) - 2;
		constexpr auto full = mat_pcm::half_samples * 2;
		if (bytes != full && bytes != full / mat_pcm::lfe_ratio) return 0;
		return end - p - block_header >= bytes ? bytes : 0;
	}

	// finds the run of blocks that starts after pos, one for each bed channel and object
	bool FindAudio(const uint8_t* payload, size_t size, size_t pos)
	{
		const auto* end = payload + size;
		for (const auto* p = payload + pos; p < end && p < payload + pos + max_metadata; ++p)
		{
			mBlocks.clear();
			const auto* q = p;
			while (const auto bytes = BlockBytes(q, end))
			{
				mBlocks.push_back({q + block_header, bytes});
				if (mBlocks.size() > mat_pcm::max_objects) return false;
				q += block_header + bytes + 1;
				if (q >= end) break;
			}
			// the bytes of a block header can turn up in the metadata, but not followed by another block
			if (mBlocks.size() > 1) return true;
		}
		mBlocks.clear();
		return false;
	}

	static std::optional<mat_pcm::object_metadata> FindMetadata(const uint8_t* data, ptrdiff_t bytes)
	{
		// 06, 4 bits of type, 12 bits of size, then the frame
		for (ptrdiff_t i = 0; i + 3 < bytes; ++i)
		{
			if (data[i] != 0x06 || data[i + 1] >> 4 != 4) continue;
			const auto size = (data[i + 1] & 0x0F) << 8 | data[i + 2];
			if (size < 8 || size > bytes - i - 3) continue;
			if (auto md = mat_pcm::read_evolution_frame(data + i + 3, size)) return md;
		}
		return std::nullopt;
	}

	// Updates come every 512 samples and a half is 480, so the place moves by 32 each time. It is sent as the number of 32s
	// left before the last place in the half. The bits around it (the 4th byte, the low 3 of the 5th and the high 2 of the 6th)
	// are fixed within a stream but differ between streams.
	static std::optional<int> UpdatePosition(const uint8_t* data, ptrdiff_t bytes)
	{
		for (ptrdiff_t i = 0; i + 8 < bytes; ++i)
		{
			if (data[i] == 0x11 && data[i + 1] == 0x04 && (data[i + 4] & 0x80) == 0 && (data[i + 5] & 0x3F) == 0
				&& data[i + 6] == 0x04 && data[i + 7] == 0x01 && data[i + 8] == 0x42)
			{
				return std::max(0, 14 - (data[i + 4] >> 3)) * 32;
			}
		}
		return std::nullopt;
	}

	gains SpeakerGains(uint8_t speaker) const
	{
		using namespace mat_pcm;
		constexpr auto fold = 0.70794578f; // -3 dB, for the speakers that the layout does not have
		const auto heights = mLayout != SPEAKERS_7_1;
		const auto sides = mLayout != SPEAKERS_5_1_4;
		const auto left = sides ? SL : BL;
		const auto right = sides ? SR : BR;
		gains g{};
		switch (speaker)
		{
		case L: g[FL] = 1.0f;
			break;
		case R: g[FR] = 1.0f;
			break;
		case C: g[FC] = 1.0f;
			break;
		case LFE:
		case LFE2: g[SUB] = 1.0f;
			break;
		case LSS: g[left] = 1.0f;
			break;
		case RSS: g[right] = 1.0f;
			break;
		case LRS: g[BL] = 1.0f;
			break;
		case RRS: g[BR] = 1.0f;
			break;
		case LFH: g[heights ? TFL : FL] = heights ? 1.0f : fold;
			break;
		case RFH: g[heights ? TFR : FR] = heights ? 1.0f : fold;
			break;
		case LTS:
			if (heights) g[TFL] = g[TBL] = fold;
			else g[left] = fold;
			break;
		case RTS:
			if (heights) g[TFR] = g[TBR] = fold;
			else g[right] = fold;
			break;
		case LRH: g[heights ? TBL : BL] = heights ? 1.0f : fold;
			break;
		case RRH: g[heights ? TBR : BR] = heights ? 1.0f : fold;
			break;
		case LW: g[FL] = g[left] = fold;
			break;
		case RW: g[FR] = g[right] = fold;
			break;
		default: break;
		}
		return g;
	}

	// constant power between the nearest speakers: ear level or height, then front, side or back rows, then left to right
	// along the row
	gains PositionGains(const mat_pcm::object_state& o) const
	{
		constexpr auto quarter = 1.57079633f;
		const auto pair = [](gains& g, int a, int b, float f, float level)
		{
			g[a] += std::cos(f * quarter) * level;
			g[b] += std::sin(f * quarter) * level;
		};
		gains g{};
		const auto sides = mLayout != SPEAKERS_5_1_4;
		const auto heights = mLayout != SPEAKERS_7_1;
		const auto z = std::max(o.z, 0.0f);
		const auto behindSide = o.y > 0.5f;
		const auto f = behindSide ? o.y * 2.0f - 1.0f : o.y * 2.0f;
		const auto nearer = std::cos(f * quarter);
		const auto farther = std::sin(f * quarter);
		if (behindSide)
		{
			pair(g, BL, BR, o.x, farther);
		}
		else if (o.x <= 0.5f) pair(g, FL, FC, o.x * 2.0f, nearer);
		else pair(g, FC, FR, o.x * 2.0f - 1.0f, nearer);
		const auto side = behindSide ? nearer : farther;
		if (sides) pair(g, SL, SR, o.x, side);
		// one pair does for the side and the back
		else if (behindSide) g[BL] = std::cos(o.x * quarter), g[BR] = std::sin(o.x * quarter);
		else pair(g, BL, BR, o.x, side);

		auto level = o.gain;
		if (heights)
		{
			for (auto& v : g) v *= std::cos(z * quarter);
			// the height speakers are a quarter of the way in from the front and the back
			const auto back = std::clamp((o.y - 0.25f) * 2.0f, 0.0f, 1.0f);
			const auto up = std::sin(z * quarter);
			pair(g, TFL, TFR, o.x, up * std::cos(back * quarter));
			pair(g, TBL, TBR, o.x, up * std::sin(back * quarter));
		}
		else
		{
			// the same place at ear level with up to 3 dB less
			level *= std::pow(10.0f, -3.0f * z / 20.0f);
		}
		for (auto& v : g) v = v * level < 1e-4f ? 0.0f : v * level;
		return g;
	}

	void QueueUpdates(const mat_pcm::object_metadata& md, int position)
	{
		mBed = md.bed;
		mUnused |= md.unused;
		if (mChannels.size() != static_cast<size_t>(md.objectCount))
		{
			mChannels.assign(md.objectCount, {});
			mPending.clear();
			mRampLeft = 0;
			mStarted = false;
		}
		for (const auto& u : md.updates)
		{
			pending_update p{position + u.offset, std::max(u.ramp, 32), {}};
			p.target.resize(md.objectCount);
			for (auto o = 0; o < md.objectCount; ++o)
			{
				if (o < static_cast<int>(md.bed.size()))
				{
					p.target[o] = SpeakerGains(md.bed[o]);
					for (auto& v : p.target[o]) v *= u.objects[o].gain;
				}
				else p.target[o] = PositionGains(u.objects[o]);
			}
			if (!mStarted)
			{
				// nothing to move from
				mStarted = true;
				for (auto o = 0; o < md.objectCount; ++o) mChannels[o].current = mChannels[o].target = p.target[o];
				continue;
			}
			// a newer update replaces any that have not been reached by then
			while (!mPending.empty() && mPending.back().position >= p.position) mPending.pop_back();
			mPending.push_back(std::move(p));
		}
	}

	void Render()
	{
		using namespace mat_pcm;
		for (auto& m : mMix) m.fill(0.0f);
		for (size_t c = 0; c < mBlocks.size(); ++c) ReadSamples(mBlocks[c], mChannels[c], mInput[c]);
		auto at = 0;
		while (at < half_samples)
		{
			while (!mPending.empty() && mPending.front().position <= at)
			{
				const auto& p = mPending.front();
				for (size_t c = 0; c < mChannels.size(); ++c)
				{
					auto& ch = mChannels[c];
					ch.target = p.target[c];
					for (auto o = 0; o < max_output_channels; ++o)
						ch.step[o] = (ch.target[o] - ch.current[o]) / static_cast<float>(p.ramp);
				}
				mRampLeft = p.ramp;
				mPending.erase(mPending.begin());
			}
			auto until = half_samples;
			if (!mPending.empty()) until = std::min(until, mPending.front().position);
			if (mRampLeft > 0) until = std::min(until, at + mRampLeft);
			MixSamples(at, until);
			at = until;
		}
		for (auto& p : mPending) p.position -= half_samples;
	}

	bool HasOutput(int channel) const { return findSpeakerLayout(mLayout)->channelMask >> output_bits[channel] & 1; }

	void RestartTones()
	{
		mToneChannel = 0;
		mToneSample = 0;
		mToneFade = 0.0f;
		mToneLevel = mToneTarget;
	}

	// a tone from each channel in turn with a gap between them, low for the LFE
	void RenderTones()
	{
		constexpr auto gap = sample_rate / 2;
		constexpr auto fade = 1.0f / 480;
		for (auto& m : mMix) m.fill(0.0f);
		for (auto i = 0; i < mat_pcm::half_samples; ++i)
		{
			auto channel = 0;
			for (auto n = mToneChannel; channel < max_output_channels - 1; ++channel)
			{
				if (HasOutput(channel) && n-- == 0) break;
			}
			mToneFade = std::clamp(mToneFade + (mToneSample < mToneLength ? fade : -fade), 0.0f, 1.0f);
			mToneLevel += (mToneTarget - mToneLevel) * fade;
			// both frequencies fit a whole number of times in a second, so that the sine stays accurate for long tones
			const auto frequency = channel == SUB ? 50.0f : 500.0f;
			const auto at = static_cast<float>(mToneSample % sample_rate) / sample_rate;
			mMix[channel][i] = mToneLevel * mToneFade * std::sin(6.2831853f * frequency * at);
			// the length can be made shorter while it plays, so wait for it to fade
			if (++mToneSample >= mToneLength + gap && mToneFade <= 0.0f)
			{
				mToneSample = 0;
				mToneChannel = (mToneChannel + 1) % OutputChannels();
			}
		}
	}


	static void ReadSamples(const audio_block& b, channel& ch, std::array<float, mat_pcm::half_samples>& out)
	{
		const auto sample = [&b](int i)
		{
			return static_cast<float>(static_cast<int16_t>(b.data[i * 2] << 8 | b.data[i * 2 + 1]));
		};
		if (b.bytes == mat_pcm::half_samples * 2)
		{
			for (auto i = 0; i < mat_pcm::half_samples; ++i) out[i] = sample(i);
			return;
		}
		// the LFE has nothing above a few hundred Hz, so straight lines between the samples are enough
		for (auto i = 0; i < mat_pcm::half_samples / mat_pcm::lfe_ratio; ++i)
		{
			const auto next = sample(i);
			for (auto k = 0; k < mat_pcm::lfe_ratio; ++k)
			{
				out[i * mat_pcm::lfe_ratio + k] = ch.lastLfe + (next - ch.lastLfe) * static_cast<float>(k + 1) / mat_pcm::lfe_ratio;
			}
			ch.lastLfe = next;
		}
	}

	void MixSamples(int from, int to)
	{
		const auto ramping = mRampLeft > 0;
		for (size_t c = 0; c < mChannels.size(); ++c)
		{
			auto& ch = mChannels[c];
			const auto& in = mInput[c];
			for (auto o = 0; o < max_output_channels; ++o)
			{
				const auto step = ramping ? ch.step[o] : 0.0f;
				auto gain = ch.current[o];
				if (gain == 0.0f && step == 0.0f) continue;
				auto& mix = mMix[o];
				for (auto i = from; i < to; ++i)
				{
					gain += step;
					mix[i] += in[i] * gain;
				}
				ch.current[o] = gain;
			}
		}
		if (ramping)
		{
			mRampLeft -= to - from;
			if (mRampLeft == 0) for (auto& ch : mChannels) ch.current = ch.target;
		}
	}

	void WriteOutput(int start)
	{
		auto* out = mOutput.data() + static_cast<size_t>(start) * OutputChannels() * bytes_per_sample;
		std::array<int, max_output_channels> used{};
		auto channels = 0;
		for (auto o = 0; o < max_output_channels; ++o) if (HasOutput(o)) used[channels++] = o;
		for (auto i = 0; i < mat_pcm::half_samples; ++i)
		{
			auto peak = 0.0f;
			for (auto c = 0; c < channels; ++c) peak = std::max(peak, std::abs(mMix[used[c]][i]));
			const auto gain = mLimiter.Next(peak);
			auto& delayed = mDelay[mDelayPos];
			for (auto c = 0; c < channels; ++c)
			{
				// the oldest sample goes out as the newest comes in
				const auto sample = std::exchange(delayed[c], mMix[used[c]][i]);
				const auto v = static_cast<int32_t>(std::lround(
					std::clamp(sample * gain * 256.0f, -8388608.0f, 8388607.0f)));
				*out++ = static_cast<uint8_t>(v >> 16);
				*out++ = static_cast<uint8_t>(v >> 8);
				*out++ = static_cast<uint8_t>(v);
			}
			mDelayPos = (mDelayPos + 1) % delay_samples;
		}
	}


	static constexpr size_t max_metadata = 4096;
	// the bit of each output in a channel mask
	static constexpr std::array<int, max_output_channels> output_bits{0, 1, 2, 3, 4, 5, 9, 10, 12, 14, 15, 17};

	speaker_layout mLayout{SPEAKERS_7_1};
	bool mTones{false};
	int mToneSample{0};
	int mToneChannel{0};
	int mToneLength{static_cast<int>(defaultToneSeconds) * sample_rate};
	float mToneFade{0.0f};
	float mToneLevel{0.0f};
	float mToneTarget{0.0f};

	std::vector<audio_block> mBlocks;
	std::vector<uint8_t> mBed;
	std::vector<channel> mChannels;
	std::vector<pending_update> mPending;
	int mRampLeft{0};
	bool mStarted{false};
	uint32_t mUnused{0};
	peak_limiter mLimiter;
	std::array<std::array<float, max_output_channels>, delay_samples> mDelay{};
	int mDelayPos{0};
	std::array<std::array<float, mat_pcm::half_samples>, mat_pcm::max_objects> mInput{};
	std::array<std::array<float, mat_pcm::half_samples>, max_output_channels> mMix{};
	std::array<uint8_t, output_samples * max_output_channels * bytes_per_sample> mOutput{};
};
#endif
