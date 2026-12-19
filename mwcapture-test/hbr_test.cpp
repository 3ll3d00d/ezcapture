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
#define NOMINMAX // quill does not compile without this

#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

#include "gtest/gtest.h"
#include "../mwcapture/iec61937_parser.h"
#include "../mwcapture/hbr_line_decoder.h"
#include "../mwcapture/hbr_status_tracker.h"

// All data here is generated, recordings are not committed as they contain film audio.

namespace
{
	constexpr int frameWords = hbr_line_decoder::samples_per_frame * hbr_line_decoder::channels; // 1536
	constexpr int frameBytes = frameWords * 2; // 3072, 8 channels of 16 bit at 192 kHz
	constexpr int repetitionWords = 30720; // 61440 bytes, one MAT burst every 20 ms

	struct burst
	{
		size_t wordOffset;
		uint8_t dataType;
		uint16_t pd;
		std::vector<uint8_t> payload;
	};

	// IEC 61937 words, one burst every repetition period, starting at startWord
	struct iec_stream
	{
		std::vector<uint16_t> words;
		std::vector<burst> bursts;
	};

	iec_stream MakeStream(size_t totalWords, size_t startWord, const std::vector<uint16_t>& pds, uint32_t seed,
	                      uint8_t dataType = iec61937_type::truehd, size_t period = repetitionWords)
	{
		std::mt19937 rng(seed);
		iec_stream s;
		s.words.assign(totalWords, 0);
		size_t idx = 0;
		for (size_t off = startWord; off + 4 <= totalWords; off += period, ++idx)
		{
			burst b{.wordOffset = off, .dataType = dataType, .pd = pds[idx % pds.size()]};
			s.words[off] = 0xF872;
			s.words[off + 1] = 0x4E1F;
			s.words[off + 2] = dataType;
			s.words[off + 3] = b.pd;
			const size_t payloadBytes = dataType == iec61937_type::ac3 ? b.pd / 8 : b.pd;
			b.payload.resize(payloadBytes);
			for (auto& v : b.payload) v = static_cast<uint8_t>(rng());
			for (size_t i = 0; i < payloadBytes; ++i)
			{
				const size_t w = off + 4 + i / 2;
				if (w >= totalWords) break;
				if (i % 2 == 0) s.words[w] = static_cast<uint16_t>(b.payload[i] << 8);
				else s.words[w] |= b.payload[i];
			}
			s.bursts.push_back(std::move(b));
		}
		return s;
	}

	std::vector<uint8_t> ToBigEndian(const std::vector<uint16_t>& words)
	{
		std::vector<uint8_t> out(words.size() * 2);
		for (size_t i = 0; i < words.size(); ++i)
		{
			out[i * 2] = static_cast<uint8_t>(words[i] >> 8);
			out[i * 2 + 1] = static_cast<uint8_t>(words[i] & 0xFF);
		}
		return out;
	}

	struct parse_outcome
	{
		std::vector<std::vector<uint8_t>> payloads;
		std::vector<codec> codecs;
	};

	// feeds the bytes in chunks, collecting each payload as the pin would deliver it
	parse_outcome ParseAll(iec61937_parser& parser, const std::vector<uint8_t>& bytes, size_t chunk = frameBytes,
	                       size_t from = 0)
	{
		parse_outcome out;
		codec c = PCM;
		for (size_t pos = from; pos < bytes.size(); pos += chunk)
		{
			const auto n = static_cast<uint16_t>(std::min(chunk, bytes.size() - pos));
			iec61937_parser::parse_events ev;
			parser.Parse(bytes.data() + pos, n, 192000, 192, c, ev);
			if (parser.PayloadSize() > 0)
			{
				out.payloads.emplace_back(parser.Payload(), parser.Payload() + parser.PayloadSize());
				out.codecs.push_back(c);
				parser.PayloadSent();
			}
		}
		return out;
	}

	// the bursts whose payload is wholly inside the bytes
	size_t CompleteBursts(const iec_stream& s)
	{
		size_t n = 0;
		for (const auto& b : s.bursts)
		{
			if ((b.wordOffset + 4) * 2 + b.payload.size() <= s.words.size() * 2) n++;
		}
		return n;
	}
}

//////////////////////////////////////////////////////////////////////////
// iec61937_parser
//////////////////////////////////////////////////////////////////////////

TEST(Iec61937Parser, MatWithVaryingPdIsIntact)
{
	const auto s = MakeStream(repetitionWords * 12 + 1000, 344, {53002, 53004, 52884}, 1);
	iec61937_parser parser;
	const auto out = ParseAll(parser, ToBigEndian(s.words));
	ASSERT_EQ(out.payloads.size(), CompleteBursts(s));
	for (size_t i = 0; i < out.payloads.size(); ++i)
	{
		EXPECT_EQ(out.codecs[i], TRUEHD);
		EXPECT_EQ(out.payloads[i], s.bursts[i].payload) << "burst " << i;
	}
}

TEST(Iec61937Parser, FullLengthMatAtEveryWordPosition)
{
	for (uint16_t pd : {static_cast<uint16_t>(61424), maxTrueHdDataBurstSize})
	{
		// one stream that starts a frame of zeros in, fed from a different word each time
		const auto s = MakeStream(frameWords + repetitionWords * 3 + 100, frameWords, {pd}, pd);
		const auto bytes = ToBigEndian(s.words);
		for (size_t start = 0; start < frameWords; ++start)
		{
			iec61937_parser parser;
			const auto out = ParseAll(parser, bytes, frameBytes, (frameWords - start) * 2);
			ASSERT_EQ(out.payloads.size(), CompleteBursts(s)) << "pd " << pd << " start " << start;
			for (size_t i = 0; i < out.payloads.size(); ++i)
			{
				ASSERT_EQ(out.payloads[i], s.bursts[i].payload) << "pd " << pd << " start " << start << " burst " << i;
			}
		}
	}
}

TEST(Iec61937Parser, PreambleSplitAcrossFrames)
{
	const auto s = MakeStream(repetitionWords * 4, 1000, {53002}, 7);
	const auto bytes = ToBigEndian(s.words);
	// leave 1 to 7 of the 8 preamble bytes at the end of a frame, the rest at the start of the next
	for (size_t split = 1; split < 8; ++split)
	{
		const size_t headerAt = s.bursts[1].wordOffset * 2;
		const std::vector<uint8_t> shifted(bytes.begin() + (headerAt - (frameBytes - split)), bytes.end());
		iec61937_parser parser;
		const auto out = ParseAll(parser, shifted);
		ASSERT_EQ(out.payloads.size(), CompleteBursts(s) - 1) << "split " << split;
		for (size_t i = 0; i < out.payloads.size(); ++i)
		{
			EXPECT_EQ(out.payloads[i], s.bursts[i + 1].payload) << "split " << split << " burst " << i + 1;
		}
	}
}

TEST(Iec61937Parser, RecoversAfterLossOfSync)
{
	const auto s = MakeStream(repetitionWords * 8 + 6000, 100, {53002, 53004, 52884}, 3);
	auto bytes = ToBigEndian(s.words);
	// drop 1000 bytes out of the middle of the third burst, it ends in the gap before the next header
	const size_t cutAt = s.bursts[2].wordOffset * 2 + 20000;
	bytes.erase(bytes.begin() + cutAt, bytes.begin() + cutAt + 1000);
	// and 9000 out of the fifth, which swallows the next header
	const size_t cutAt2 = s.bursts[4].wordOffset * 2 - 1000 + 20000;
	bytes.erase(bytes.begin() + cutAt2, bytes.begin() + cutAt2 + 9000);
	iec61937_parser parser;
	const auto out = ParseAll(parser, bytes);
	const auto n = CompleteBursts(s);
	// bursts 0 1 2(damaged) 3 4(damaged, swallows 5) 6 7
	ASSERT_EQ(out.payloads.size(), n - 1);
	EXPECT_EQ(out.payloads[0], s.bursts[0].payload);
	EXPECT_EQ(out.payloads[1], s.bursts[1].payload);
	EXPECT_NE(out.payloads[2], s.bursts[2].payload);
	EXPECT_EQ(out.payloads[3], s.bursts[3].payload);
	EXPECT_NE(out.payloads[4], s.bursts[4].payload);
	for (size_t i = 5; i < out.payloads.size(); ++i)
	{
		EXPECT_EQ(out.payloads[i], s.bursts[i + 1].payload) << "burst " << i + 1;
	}
}

TEST(Iec61937Parser, ResetMidBurstThenRecovers)
{
	const auto s = MakeStream(repetitionWords * 6, 100, {53002}, 4);
	const auto bytes = ToBigEndian(s.words);
	iec61937_parser parser;
	codec c = PCM;
	iec61937_parser::parse_events ev;
	// read half of the first burst then lose sync
	parser.Parse(bytes.data(), 30000, 192000, 192, c, ev);
	EXPECT_GT(parser.BurstSize(), 0);
	parser.Reset();
	EXPECT_EQ(parser.BurstSize(), 0);
	EXPECT_EQ(parser.PayloadSize(), 0);
	// carry on from somewhere else in the stream
	const auto out = ParseAll(parser, bytes, frameBytes, s.bursts[1].wordOffset * 2 + 999);
	ASSERT_EQ(out.payloads.size(), CompleteBursts(s) - 2);
	for (size_t i = 0; i < out.payloads.size(); ++i)
	{
		EXPECT_EQ(out.payloads[i], s.bursts[i + 2].payload);
	}
}

TEST(Iec61937Parser, PauseAndNullAreSkipped)
{
	auto s = MakeStream(repetitionWords * 6, 100, {53002}, 5);
	// replace bursts 1 and 3 with PAUSE and NULL, their payload is still in the stream
	s.words[s.bursts[1].wordOffset + 2] = iec61937_type::pause;
	s.words[s.bursts[3].wordOffset + 2] = iec61937_type::null_data;
	iec61937_parser parser;
	const auto out = ParseAll(parser, ToBigEndian(s.words));
	ASSERT_EQ(out.payloads.size(), CompleteBursts(s) - 2);
	EXPECT_EQ(out.payloads[0], s.bursts[0].payload);
	EXPECT_EQ(out.payloads[1], s.bursts[2].payload);
	EXPECT_EQ(out.payloads[2], s.bursts[4].payload);
	for (auto c : out.codecs) EXPECT_EQ(c, TRUEHD);
}

TEST(Iec61937Parser, OversizeTrueHdBurstIsDropped)
{
	auto s = MakeStream(repetitionWords * 4, 100, {53002}, 6);
	s.words[s.bursts[1].wordOffset + 3] = maxTrueHdDataBurstSize + 2;
	const auto bytes = ToBigEndian(s.words);
	iec61937_parser parser;
	codec c = PCM;
	bool dropped = false;
	std::vector<std::vector<uint8_t>> payloads;
	for (size_t pos = 0; pos < bytes.size(); pos += frameBytes)
	{
		iec61937_parser::parse_events ev;
		parser.Parse(bytes.data() + pos, static_cast<uint16_t>(std::min<size_t>(frameBytes, bytes.size() - pos)),
		             192000, 192, c, ev);
		dropped |= ev.droppedOversizeBurst;
		if (parser.PayloadSize() > 0)
		{
			payloads.emplace_back(parser.Payload(), parser.Payload() + parser.PayloadSize());
			parser.PayloadSent();
		}
	}
	EXPECT_TRUE(dropped);
	ASSERT_EQ(payloads.size(), CompleteBursts(s) - 1);
	EXPECT_EQ(payloads[0], s.bursts[0].payload);
	EXPECT_EQ(payloads[1], s.bursts[2].payload);
}

TEST(Iec61937Parser, TellsMatPcmFromTrueHdInMat)
{
	// the start of an Apple TV Atmos burst
	uint8_t pcm[]{
		0x07, 0x9E, 0x00, 0x09, 0x84, 0x01, 0x01, 0x02, 0x85, 0x80, 0x11, 0x04, 0x8C, 0xDC, 0x80, 0x00, 0x07, 0x03, 0x2C, 0x97
	};
	EXPECT_TRUE(iec61937_parser::IsMatPcm(pcm, sizeof(pcm)));
	// the MAT start code that comes before TrueHD
	uint8_t trueHd[]{
		0x07, 0x9E, 0x00, 0x03, 0x84, 0x01, 0x01, 0x01, 0x80, 0x00, 0x56, 0xA5, 0x3B, 0xF4, 0x81, 0x83, 0x49, 0x80, 0x77, 0xE0
	};
	EXPECT_FALSE(iec61937_parser::IsMatPcm(trueHd, sizeof(trueHd)));
	// the start varies, a burst with no metadata in the first half was taken for TrueHD
	for (auto v = 0; v < 256; ++v)
	{
		pcm[3] = static_cast<uint8_t>(v);
		EXPECT_TRUE(iec61937_parser::IsMatPcm(pcm, sizeof(pcm)));
	}
	EXPECT_FALSE(iec61937_parser::HasTrueHdSync(pcm, sizeof(pcm)));
	pcm[16] = 0xF8;
	pcm[17] = 0x72;
	pcm[18] = 0x6F;
	EXPECT_FALSE(iec61937_parser::HasTrueHdSync(pcm, sizeof(pcm)));
	pcm[19] = 0xBA;
	EXPECT_TRUE(iec61937_parser::HasTrueHdSync(pcm, sizeof(pcm)));
	EXPECT_FALSE(iec61937_parser::HasTrueHdSync(pcm, 0));
	trueHd[0] = 0;
	EXPECT_FALSE(iec61937_parser::IsMatPcm(trueHd, sizeof(trueHd)));
	EXPECT_FALSE(iec61937_parser::IsMatPcm(pcm, 3));
	EXPECT_FALSE(iec61937_parser::IsMatPcm(pcm, 0));
}

TEST(Iec61937Parser, Ac3BurstSizeIsInBits)
{
	// AC3 repeats every 1536 samples of 2 channels = 3072 words
	const auto s = MakeStream(3072 * 5, 10, {static_cast<uint16_t>(1500 * 8)}, 8, iec61937_type::ac3, 3072);
	iec61937_parser parser;
	const auto out = ParseAll(parser, ToBigEndian(s.words), 768);
	ASSERT_EQ(out.payloads.size(), CompleteBursts(s));
	for (size_t i = 0; i < out.payloads.size(); ++i)
	{
		EXPECT_EQ(out.codecs[i], AC3);
		EXPECT_EQ(out.payloads[i].size(), 1500u);
		EXPECT_EQ(out.payloads[i], s.bursts[i].payload);
	}
}

TEST(CompressedAudioBufferSize, SameForEveryTrueHdBurst)
{
	for (uint16_t pd : {0, 52884, 53002, 53004, 61424, 61432})
	{
		EXPECT_EQ(compressedAudioBufferSize(TRUEHD, pd), maxTrueHdDataBurstSize);
	}
	EXPECT_EQ(maxTrueHdDataBurstSize, 61432);
}

TEST(CompressedAudioBufferSize, BurstSizeForOtherCodecs)
{
	for (auto c : {AC3, EAC3, DTS, DTSHD})
	{
		for (uint16_t pd : {1536, 6144, 24576})
		{
			EXPECT_EQ(compressedAudioBufferSize(c, pd), pd);
		}
	}
}

//////////////////////////////////////////////////////////////////////////
// hbr_line_decoder
//////////////////////////////////////////////////////////////////////////

namespace
{
	/**
	 * Turns IEC 61937 words into the line levels of the 4 IEC 60958 lines, then into what the card delivers: a 24 bit
	 * window of line levels per subframe starting at slot S, optionally shifted by one subframe.
	 *
	 * Data bits of a subframe as seen in the recordings (1 = level did not change):
	 *   0-3: 0011 in the first subframe of a pair, 0000 in the second
	 *   4-11: 0, 12-27: the word LSB first, 28 V = 0, 29 U = 0, 30 C = any, 31 even parity over 4-31
	 */
	class hbr_encoder
	{
	public:
		hbr_encoder(const std::vector<uint16_t>& words, bool startLevel, uint32_t seed)
		{
			std::mt19937 rng(seed);
			mSamples = words.size() / hbr_line_decoder::channels;
			const size_t subframes = mSamples * 2;
			for (int p = 0; p < hbr_line_decoder::pairs; ++p)
			{
				auto& lv = mLevels[p];
				lv.resize(subframes * 32);
				bool level = startLevel;
				for (size_t k = 0; k < subframes; ++k)
				{
					const size_t n = k / 2;
					const uint16_t word = words[n * hbr_line_decoder::channels + 2 * p + (k % 2)];
					uint8_t data[32]{};
					if (k % 2 == 0)
					{
						data[2] = 1;
						data[3] = 1;
					}
					for (int b = 0; b < 16; ++b) data[12 + b] = (word >> b) & 1;
					data[30] = static_cast<uint8_t>(rng() & 1);
					int parity = 0;
					for (int t = 4; t <= 30; ++t) parity ^= data[t];
					data[31] = static_cast<uint8_t>(parity);
					for (int t = 0; t < 32; ++t)
					{
						if (!data[t]) level = !level;
						lv[k * 32 + t] = level;
					}
				}
			}
		}

		// samples that can be windowed at any slot and swap
		size_t Samples() const { return mSamples - 2; }

		// the dwords the card delivers for one frame starting at sample n0, in adwSamples order L0-L3 R0-R3
		void Frame(size_t n0, int slot, bool swapped, uint32_t* out) const
		{
			for (int i = 0; i < hbr_line_decoder::samples_per_frame; ++i)
			{
				const size_t n = n0 + i;
				for (int p = 0; p < hbr_line_decoder::pairs; ++p)
				{
					out[i * 8 + p] = Window(p, 2 * n + (swapped ? 1 : 0), slot);
					out[i * 8 + 4 + p] = Window(p, 2 * n + 1 + (swapped ? 1 : 0), slot);
				}
			}
		}

	private:
		uint32_t Window(int pair, size_t subframe, int slot) const
		{
			const auto& lv = mLevels[pair];
			const size_t base = subframe * 32 + slot;
			uint32_t v = 0;
			for (int i = 0; i < 24; ++i)
			{
				v = v << 1 | lv[base + i];
			}
			return v << 8;
		}

		size_t mSamples;
		std::array<std::vector<uint8_t>, hbr_line_decoder::pairs> mLevels;
	};

	struct run_options
	{
		size_t frames{80};
		// frames to leave out, e.g. to lose a frame
		std::vector<size_t> skip{};
		// from this frame use slot2
		size_t changeAt{SIZE_MAX};
		int slot2{-1};
	};

	struct run_outcome
	{
		// first frame that reported a lock, or -1
		int lockFrame{-1};
		hbr_line_decoder::state lockState{};
		hbr_line_decoder::state finalState{};
		std::vector<hbr_line_decoder::action> actions;
		std::vector<hbr_line_decoder::frame_result> results;
		// decoded output per frame, empty if not bitstream
		std::vector<std::vector<uint8_t>> outputs;
	};

	run_outcome RunDecoder(hbr_line_decoder& dec, const hbr_encoder& enc, int slot, bool swapped, const run_options& opt)
	{
		run_outcome o;
		std::vector<uint32_t> frame(frameWords);
		int64_t ts = 1000000;
		uint32_t iFrame = 7;
		for (size_t f = 0; f < opt.frames; ++f)
		{
			const size_t n0 = 1 + f * hbr_line_decoder::samples_per_frame;
			const bool skip = std::ranges::find(opt.skip, f) != opt.skip.end();
			ts += 10000;
			iFrame = (iFrame + 1) % 32;
			if (skip)
			{
				o.actions.push_back(hbr_line_decoder::action::hold);
				o.results.emplace_back();
				o.outputs.emplace_back();
				continue;
			}
			enc.Frame(n0, f >= opt.changeAt ? opt.slot2 : slot, swapped, frame.data());
			const auto r = dec.Process(frame.data(), iFrame, ts);
			o.actions.push_back(r.act);
			o.results.push_back(r);
			if (r.act == hbr_line_decoder::action::bitstream)
			{
				o.outputs.emplace_back(dec.Output(), dec.Output() + hbr_line_decoder::output_bytes);
			}
			else
			{
				o.outputs.emplace_back();
			}
			if (o.lockFrame < 0 && dec.State().locked)
			{
				o.lockFrame = static_cast<int>(f);
				o.lockState = dec.State();
			}
		}
		o.finalState = dec.State();
		return o;
	}

	// the words the decoder should have produced for frame f
	std::vector<uint8_t> Expected(const std::vector<uint16_t>& words, size_t f)
	{
		const size_t n0 = 1 + f * hbr_line_decoder::samples_per_frame;
		std::vector<uint16_t> w(words.begin() + n0 * 8, words.begin() + n0 * 8 + frameWords);
		return ToBigEndian(w);
	}

	// MAT bursts, the header at pair 0 of a sample as in every recording
	std::vector<uint16_t> MatWords(size_t frames, uint32_t seed, size_t startSample = 300)
	{
		return MakeStream((frames * hbr_line_decoder::samples_per_frame + 4) * 8, startSample * 8,
		                  {53002, 53004, 52884}, seed).words;
	}
}

TEST(HbrLineDecoder, EveryPositionAndOrder)
{
	const auto words = MatWords(90, 11);
	const hbr_encoder enc(words, false, 12);
	for (int slot = 0; slot < 32; ++slot)
	{
		for (bool swapped : {false, true})
		{
			hbr_line_decoder dec;
			const auto o = RunDecoder(dec, enc, slot, swapped, {.frames = 85});
			const auto where = ::testing::Message() << "slot " << slot << " swapped " << swapped;
			ASSERT_GE(o.lockFrame, 0) << where;
			EXPECT_TRUE(o.finalState.locked) << where;
			EXPECT_TRUE(o.finalState.lineCode) << where;
			const bool usable = slot >= 4 && slot <= 12;
			EXPECT_EQ(o.lockState.usable, usable) << where;
			// near 23 and 24 only 3 or 4 bits of each word are visible so the slot is a guess
			const bool guess = slot == 23 || slot == 24;
			if (!guess)
			{
				EXPECT_EQ(o.lockState.slot, slot) << where;
			}
			for (size_t f = 0; f < o.results.size(); ++f)
			{
				EXPECT_FALSE(o.results[f].lostFrame) << where << " frame " << f;
				if (!guess) EXPECT_FALSE(o.results[f].missedHeader) << where << " frame " << f;
				EXPECT_EQ(o.results[f].parityErrors, 0u) << where << " frame " << f;
			}
			if (usable)
			{
				EXPECT_EQ(o.lockState.swapped, swapped) << where;
				for (size_t f = o.lockFrame; f < o.outputs.size(); ++f)
				{
					ASSERT_EQ(o.actions[f], hbr_line_decoder::action::bitstream) << where << " frame " << f;
					ASSERT_EQ(o.outputs[f], Expected(words, f)) << where << " frame " << f;
				}
			}
			else
			{
				for (size_t f = o.lockFrame; f < o.actions.size(); ++f)
				{
					ASSERT_EQ(o.actions[f], hbr_line_decoder::action::silent) << where << " frame " << f;
				}
			}
			// nothing is ever delivered as PCM
			for (auto a : o.actions) ASSERT_NE(a, hbr_line_decoder::action::pcm) << where;
		}
	}
}

TEST(HbrLineDecoder, BothStartingPolarities)
{
	const auto words = MatWords(90, 13);
	for (bool startLevel : {false, true})
	{
		const hbr_encoder enc(words, startLevel, 14);
		for (int slot : {5, 9, 12, 14})
		{
			hbr_line_decoder dec;
			const auto o = RunDecoder(dec, enc, slot, slot == 9, {.frames = 85});
			ASSERT_GE(o.lockFrame, 0) << "slot " << slot << " level " << startLevel;
			EXPECT_EQ(o.lockState.slot, slot);
			if (o.lockState.usable)
			{
				for (size_t f = o.lockFrame; f < o.outputs.size(); ++f)
				{
					ASSERT_EQ(o.outputs[f], Expected(words, f)) << "slot " << slot << " frame " << f;
				}
			}
		}
	}
}

TEST(HbrLineDecoder, LockTakesThreeBurstsAndIFrameWraps)
{
	const auto words = MatWords(90, 15, 50);
	const hbr_encoder enc(words, false, 16);
	hbr_line_decoder dec;
	const auto o = RunDecoder(dec, enc, 8, false, {.frames = 85});
	// headers at samples 50, 3890 and 7730 relative to sample 1, the third is in frame 40
	EXPECT_EQ(o.lockFrame, static_cast<int>((50 + 2 * 3840 - 1) / 192));
	for (int f = 0; f < o.lockFrame; ++f) EXPECT_EQ(o.actions[f], hbr_line_decoder::action::hold);
	// 85 frames is more than one wrap of iFrame
	for (const auto& r : o.results) EXPECT_FALSE(r.lostFrame);
}

TEST(HbrLineDecoder, LostFrameStaysSilentThenRelocks)
{
	const auto words = MatWords(200, 17);
	const hbr_encoder enc(words, false, 18);
	hbr_line_decoder dec;
	const auto o = RunDecoder(dec, enc, 6, true, {.frames = 190, .skip = {100}});
	ASSERT_GE(o.lockFrame, 0);
	ASSERT_LT(o.lockFrame, 100);
	EXPECT_TRUE(o.results[101].lostFrame);
	EXPECT_TRUE(o.results[101].resetParser);
	bool relocked = false;
	for (size_t f = 101; f < o.actions.size(); ++f)
	{
		if (o.actions[f] == hbr_line_decoder::action::bitstream)
		{
			relocked = true;
			ASSERT_EQ(o.outputs[f], Expected(words, f)) << "frame " << f;
		}
		else
		{
			// line code never becomes PCM while searching again
			ASSERT_EQ(o.actions[f], hbr_line_decoder::action::silent) << "frame " << f;
			ASSERT_FALSE(relocked) << "frame " << f;
		}
	}
	EXPECT_TRUE(relocked);
	EXPECT_TRUE(o.finalState.locked);
	EXPECT_EQ(o.finalState.slot, 6);
	EXPECT_TRUE(o.finalState.swapped);
}

TEST(HbrLineDecoder, PositionChangeMidStream)
{
	const auto words = MatWords(260, 19);
	const hbr_encoder enc(words, true, 20);
	hbr_line_decoder dec;
	const auto o = RunDecoder(dec, enc, 6, false, {.frames = 250, .changeAt = 100, .slot2 = 9});
	ASSERT_GE(o.lockFrame, 0);
	EXPECT_EQ(o.lockState.slot, 6);
	EXPECT_TRUE(o.finalState.locked);
	EXPECT_EQ(o.finalState.slot, 9);
	bool missed = false;
	bool resetParser = false;
	for (size_t f = 100; f < o.results.size(); ++f)
	{
		missed |= o.results[f].missedHeader;
		resetParser |= o.results[f].resetParser;
	}
	EXPECT_TRUE(missed);
	EXPECT_TRUE(resetParser);
	// once relocked the output is exact again
	const auto& last = o.outputs.back();
	ASSERT_FALSE(last.empty());
	EXPECT_EQ(last, Expected(words, o.outputs.size() - 1));
}

TEST(HbrLineDecoder, MoveToUnusablePositionIsReported)
{
	const auto words = MatWords(260, 21);
	const hbr_encoder enc(words, false, 22);
	hbr_line_decoder dec;
	const auto o = RunDecoder(dec, enc, 9, true, {.frames = 250, .changeAt = 100, .slot2 = 18});
	EXPECT_TRUE(o.lockState.usable);
	EXPECT_TRUE(o.finalState.locked);
	EXPECT_FALSE(o.finalState.usable);
	EXPECT_EQ(o.finalState.slot, 18);
	EXPECT_EQ(o.actions.back(), hbr_line_decoder::action::silent);
}

TEST(HbrLineDecoder, DecoderAndParserRecoverEveryBurst)
{
	const size_t frames = 150;
	const auto stream = MakeStream((frames * hbr_line_decoder::samples_per_frame + 4) * 8, 300 * 8,
	                               {53002, 53004, 52884}, 23);
	const hbr_encoder enc(stream.words, false, 24);
	hbr_line_decoder dec;
	iec61937_parser parser;
	std::vector<uint32_t> frame(frameWords);
	std::vector<std::vector<uint8_t>> payloads;
	codec c = PCM;
	int64_t ts = 0;
	for (size_t f = 0; f < frames - 1; ++f)
	{
		enc.Frame(1 + f * hbr_line_decoder::samples_per_frame, 9, true, frame.data());
		ts += 10000;
		const auto r = dec.Process(frame.data(), static_cast<uint32_t>(f % 32), ts);
		if (r.resetParser) parser.Reset();
		if (r.act != hbr_line_decoder::action::bitstream) continue;
		iec61937_parser::parse_events ev;
		parser.Parse(dec.Output(), hbr_line_decoder::output_bytes, 192000, 192, c, ev);
		if (parser.PayloadSize() > 0)
		{
			payloads.emplace_back(parser.Payload(), parser.Payload() + parser.PayloadSize());
			parser.PayloadSent();
		}
	}
	EXPECT_EQ(c, TRUEHD);
	// the burst that completes the lock is the first one decoded
	ASSERT_GE(payloads.size(), 4u);
	for (size_t i = 0; i < payloads.size(); ++i)
	{
		EXPECT_EQ(payloads[i], stream.bursts[i + 2].payload) << "burst " << i + 2;
	}
	EXPECT_EQ(dec.ParityErrors(), 0u);
}

namespace
{
	enum class pcm_kind { random, sine, silence, near_silence, sixteen_in_24 };

	void PcmFrame(pcm_kind kind, size_t f, std::mt19937& rng, uint32_t* out)
	{
		for (int i = 0; i < hbr_line_decoder::samples_per_frame; ++i)
		{
			const size_t n = f * hbr_line_decoder::samples_per_frame + i;
			for (int c = 0; c < hbr_line_decoder::channels; ++c)
			{
				int32_t v = 0;
				switch (kind)
				{
				case pcm_kind::random:
					v = static_cast<int32_t>(rng() & 0xFFFFFF) - 0x800000;
					break;
				case pcm_kind::sine:
					v = static_cast<int32_t>(std::lround(
						0x3FFFFF * std::sin(2 * 3.14159265358979 * (220.0 * (c + 1)) * n / 192000.0)));
					break;
				case pcm_kind::silence:
					v = 0;
					break;
				case pcm_kind::near_silence:
					v = static_cast<int32_t>(rng() % 7) - 3;
					break;
				case pcm_kind::sixteen_in_24:
					v = (static_cast<int32_t>(rng() & 0xFFFF) - 0x8000) * 256;
					break;
				}
				out[i * 8 + c] = static_cast<uint32_t>(v) << 8;
			}
		}
	}
}

TEST(HbrLineDecoder, PcmNeverLocksAndIsHeldOnlyAtTheStart)
{
	for (auto kind : {pcm_kind::random, pcm_kind::sine, pcm_kind::silence, pcm_kind::near_silence,
	                  pcm_kind::sixteen_in_24})
	{
		std::mt19937 rng(25);
		hbr_line_decoder dec;
		std::vector<uint32_t> frame(frameWords);
		int held = 0;
		int64_t ts = 0;
		uint32_t iFrame = 0;
		for (size_t f = 0; f < 600; ++f)
		{
			PcmFrame(kind, f, rng, frame.data());
			ts += 10000;
			iFrame = (iFrame + 1) % 32;
			if (f == 400)
			{
				// lose a frame
				ts += 10000;
				iFrame = (iFrame + 1) % 32;
			}
			const auto r = dec.Process(frame.data(), iFrame, ts);
			ASSERT_FALSE(dec.State().locked) << static_cast<int>(kind) << " frame " << f;
			ASSERT_FALSE(dec.State().lineCode) << static_cast<int>(kind) << " frame " << f;
			if (r.act == hbr_line_decoder::action::hold)
			{
				ASSERT_EQ(held, static_cast<int>(f)) << "held after PCM was delivered, kind " << static_cast<int>(kind);
				held++;
			}
			else
			{
				ASSERT_EQ(r.act, hbr_line_decoder::action::pcm) << static_cast<int>(kind) << " frame " << f;
			}
		}
		EXPECT_LE(held, hbr_line_decoder::hold_frames) << static_cast<int>(kind);
	}
}

TEST(HbrLineDecoder, LineCodeWithoutHeadersIsSilent)
{
	std::mt19937 rng(26);
	std::vector<uint16_t> words((300 * hbr_line_decoder::samples_per_frame + 4) * 8);
	for (auto& w : words) w = static_cast<uint16_t>(rng());
	const hbr_encoder enc(words, false, 27);
	hbr_line_decoder dec;
	const auto o = RunDecoder(dec, enc, 7, false, {.frames = 290});
	EXPECT_LT(o.lockFrame, 0);
	EXPECT_TRUE(o.finalState.lineCode);
	for (size_t f = 0; f < o.actions.size(); ++f)
	{
		ASSERT_NE(o.actions[f], hbr_line_decoder::action::pcm) << "frame " << f;
		ASSERT_NE(o.actions[f], hbr_line_decoder::action::bitstream) << "frame " << f;
	}
	EXPECT_EQ(o.actions.back(), hbr_line_decoder::action::silent);
}

namespace
{
	// line code with the samples of frames [zerosFrom, zerosTo) replaced by zeros, which are PCM to the line code test.
	// No line code may be delivered as PCM, and the decoder must be locked again at the end.
	void ExpectNoLineCodeAsPcm(const hbr_encoder& enc, int slot, bool swapped, size_t zerosFrom, size_t zerosTo)
	{
		const auto where = ::testing::Message() << "slot " << slot << " swapped " << swapped << " zeros " << zerosFrom
			<< " to " << zerosTo;
		hbr_line_decoder dec;
		std::vector<uint32_t> frame(frameWords);
		auto lastZeros = hbr_line_decoder::action::hold;
		for (size_t f = 0; f < zerosTo + 100; ++f)
		{
			const bool zeros = f >= zerosFrom && f < zerosTo;
			if (zeros)
			{
				std::ranges::fill(frame, 0u);
			}
			else
			{
				enc.Frame(1 + f * hbr_line_decoder::samples_per_frame, slot, swapped, frame.data());
			}
			const auto r = dec.Process(frame.data(), static_cast<uint32_t>(f % 32), 1000000 + static_cast<int64_t>(f) * 10000);
			if (zeros)
			{
				lastZeros = r.act;
			}
			else
			{
				ASSERT_NE(r.act, hbr_line_decoder::action::pcm) << where << " frame " << f;
			}
		}
		// otherwise the zeros were too short to test anything
		EXPECT_EQ(lastZeros, hbr_line_decoder::action::pcm) << where;
		EXPECT_TRUE(dec.State().locked) << where;
		EXPECT_EQ(dec.State().slot, slot) << where;
	}
}

TEST(HbrLineDecoder, ZerosThenLineCodeAtTheStartIsNeverPcm)
{
	const auto words = MatWords(540, 29);
	const hbr_encoder enc(words, false, 30);
	// every offset into the 10 frame line code test
	for (size_t zeros = 400; zeros < 410; ++zeros)
	{
		ExpectNoLineCodeAsPcm(enc, 9, true, 0, zeros);
	}
	for (int slot : {0, 5, 12, 18, 31})
	{
		ExpectNoLineCodeAsPcm(enc, slot, false, 0, 401);
	}
}

TEST(HbrLineDecoder, ZerosThenLineCodeMidStreamIsNeverPcm)
{
	const auto words = MatWords(540, 31);
	const hbr_encoder enc(words, true, 32);
	for (size_t zeros = 85; zeros < 95; ++zeros)
	{
		ExpectNoLineCodeAsPcm(enc, 9, true, 250, 250 + zeros);
	}
	for (int slot : {0, 5, 12, 18, 31})
	{
		ExpectNoLineCodeAsPcm(enc, slot, false, 250, 341);
	}
}

TEST(HbrLineDecoder, ConstantAlternatingIsLineCode)
{
	hbr_line_decoder dec;
	std::vector<uint32_t> frame(frameWords, 0x555555u << 8);
	int64_t ts = 0;
	hbr_line_decoder::frame_result r;
	for (uint32_t f = 0; f < 250; ++f)
	{
		ts += 10000;
		r = dec.Process(frame.data(), f % 32, ts);
	}
	EXPECT_TRUE(dec.State().lineCode);
	EXPECT_EQ(r.act, hbr_line_decoder::action::silent);
}

TEST(HbrLineDecoder, DecodeWordMatchesThePlanFormula)
{
	// d = ~(v ^ (v >> 1)), bit b holds slot S + 23 - b, slot 27 - k holds word bit 15 - k
	std::mt19937 rng(28);
	for (int iter = 0; iter < 2000; ++iter)
	{
		const uint32_t dword = rng() & 0xFFFFFF00u;
		const uint32_t v = dword >> 8;
		const uint32_t d = ~(v ^ (v >> 1)) & 0x7FFFFF;
		const uint32_t r = hbr_line_decoder::DataBits(dword);
		for (int s = 4; s <= 12; ++s)
		{
			const int l = s - 4;
			uint16_t word = 0;
			for (int k = 0; k < 16; ++k)
			{
				if (l + k >= 0 && l + k <= 22) word |= static_cast<uint16_t>(((d >> (l + k)) & 1) << (15 - k));
			}
			if (s == 12)
			{
				int parity = 0;
				for (int b = 4; b <= 22; ++b) parity ^= (d >> b) & 1;
				word |= static_cast<uint16_t>(parity);
			}
			ASSERT_EQ(hbr_line_decoder::DecodeWord(r, s), word) << "slot " << s;
		}
	}
}

namespace
{
	using decoder_action = hbr_line_decoder::action;

	// feeds n frames, 1 ms apart, with the same outcome and returns how many of them changed the state
	struct tracker_fixture
	{
		hbr_status_tracker tracker;
		uint64_t now{5000};

		int Frames(int n, decoder_action act, hbr_line_decoder::state s = {}, bool lostFirst = false)
		{
			int changes = 0;
			for (int i = 0; i < n; ++i)
			{
				changes += tracker.OnDecoded({.act = act, .lostFrame = lostFirst && i == 0}, s, ++now);
			}
			return changes;
		}

		int Locked(int n, int slot, bool lostFirst = false)
		{
			const auto usable = hbr_line_decoder::IsUsable(slot);
			return Frames(n, usable ? decoder_action::bitstream : decoder_action::silent,
			              {.locked = true, .slot = slot, .usable = usable, .lineCode = true}, lostFirst);
		}

		int Searching(int n, bool lostFirst = false)
		{
			return Frames(n, decoder_action::silent, {.lineCode = true}, lostFirst);
		}

		int NoChannels(int ms)
		{
			int changes = 0;
			for (int i = 0; i < ms; ++i) changes += tracker.OnNoChannels(++now);
			return changes;
		}

		int Other(int ms)
		{
			int changes = 0;
			for (int i = 0; i < ms; ++i) changes += tracker.OnOther(++now);
			return changes;
		}

		void Expect(hbr_audio_state state, uint32_t attempt) const
		{
			EXPECT_EQ(tracker.State(), state);
			EXPECT_EQ(tracker.Attempt(), attempt);
		}
	};
}

TEST(HbrStatusTracker, NoChannelsMustLastASecond)
{
	tracker_fixture f;
	EXPECT_EQ(f.NoChannels(900), 0);
	EXPECT_EQ(f.Other(10), 0);
	EXPECT_EQ(f.NoChannels(1000), 0);
	EXPECT_EQ(f.NoChannels(1), 1);
	f.Expect(hbr_audio_state::NO_CHANNELS, 0);
	EXPECT_EQ(f.NoChannels(5000), 0);
	EXPECT_EQ(f.Other(1001), 1);
	f.Expect(hbr_audio_state::NONE, 0);
}

// what an automation sees: no_channels, a label, an unusable window, a move and a lock, with no none in between
TEST(HbrStatusTracker, LabelAndMoveNeverPassThroughNone)
{
	tracker_fixture f;
	f.NoChannels(1500);
	// the labels are written one at a time, so the card can briefly report ordinary audio
	EXPECT_EQ(f.Other(300), 0);
	f.tracker.RestartSearch();
	EXPECT_EQ(f.Frames(50, decoder_action::hold), 0);
	f.Expect(hbr_audio_state::NO_CHANNELS, 0);
	EXPECT_EQ(f.Locked(100, 18), 1);
	f.Expect(hbr_audio_state::UNUSABLE, 1);

	EXPECT_EQ(f.NoChannels(400), 0);
	f.tracker.RestartSearch();
	EXPECT_EQ(f.Frames(50, decoder_action::hold), 0);
	f.Expect(hbr_audio_state::UNUSABLE, 1);
	EXPECT_EQ(f.Locked(100, 9), 1);
	f.Expect(hbr_audio_state::LOCKED, 2);
}

TEST(HbrStatusTracker, SameWindowAfterAMoveIsANewAttempt)
{
	tracker_fixture f;
	f.Locked(10, 18);
	f.tracker.RestartSearch();
	EXPECT_EQ(f.Locked(10, 18), 1);
	f.Expect(hbr_audio_state::UNUSABLE, 2);
	// headers missed without a lost frame
	EXPECT_EQ(f.Searching(60), 0);
	EXPECT_EQ(f.Locked(10, 18), 1);
	f.Expect(hbr_audio_state::UNUSABLE, 3);
}

TEST(HbrStatusTracker, LostFrameIsOnlyAnAttemptIfTheWindowMoved)
{
	tracker_fixture f;
	EXPECT_EQ(f.Locked(10, 9), 1);
	EXPECT_EQ(f.Searching(60, true), 0);
	EXPECT_EQ(f.Locked(10, 9), 0);
	f.Expect(hbr_audio_state::LOCKED, 1);
	EXPECT_EQ(f.Searching(60, true), 0);
	EXPECT_EQ(f.Locked(10, 5), 1);
	f.Expect(hbr_audio_state::LOCKED, 2);
}

TEST(HbrStatusTracker, NoLockIsUnusableOnceAndALaterLockIsNew)
{
	tracker_fixture f;
	EXPECT_EQ(f.Frames(199, decoder_action::hold), 0);
	EXPECT_EQ(f.Searching(1), 1);
	f.Expect(hbr_audio_state::UNUSABLE, 1);
	EXPECT_EQ(f.Searching(5000), 0);
	EXPECT_EQ(f.Searching(500, true), 0);
	EXPECT_EQ(f.Locked(10, 9), 1);
	f.Expect(hbr_audio_state::LOCKED, 2);
}

TEST(HbrStatusTracker, PcmIsNoneAndResetClearsTheAttempt)
{
	tracker_fixture f;
	EXPECT_EQ(f.Frames(3000, decoder_action::pcm, {}), 0);
	f.Expect(hbr_audio_state::NONE, 0);
	f.Locked(10, 18);
	EXPECT_EQ(f.Frames(1001, decoder_action::pcm, {}), 1);
	f.Expect(hbr_audio_state::NONE, 1);
	EXPECT_TRUE(f.tracker.Reset());
	EXPECT_FALSE(f.tracker.Reset());
	f.Expect(hbr_audio_state::NONE, 0);
}

// the real decoder: an unusable window that moves with no change of signal is found again and reported
TEST(HbrStatusTracker, MoveWithTheRealDecoder)
{
	const auto words = MatWords(260, 23);
	const hbr_encoder enc(words, false, 24);
	hbr_line_decoder dec;
	hbr_status_tracker tracker;
	std::vector<uint32_t> frame(frameWords);
	std::vector<std::pair<hbr_audio_state, uint32_t>> seen;
	for (uint32_t i = 0; i < 250; ++i)
	{
		enc.Frame(1 + i * hbr_line_decoder::samples_per_frame, i >= 100 ? 9 : 18, false, frame.data());
		const auto r = dec.Process(frame.data(), i % 32, 1000000 + i * 10000);
		if (tracker.OnDecoded(r, dec.State(), i)) seen.emplace_back(tracker.State(), tracker.Attempt());
	}
	ASSERT_EQ(seen.size(), 2u);
	EXPECT_EQ(seen[0], std::pair(hbr_audio_state::UNUSABLE, 1u));
	EXPECT_EQ(seen[1], std::pair(hbr_audio_state::LOCKED, 2u));
}
