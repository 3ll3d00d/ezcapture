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

#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <vector>

#include "gtest/gtest.h"
#include "../mwcapture/mat_pcm_decoder.h"

// All data here is generated, recordings are not committed as they contain film audio.

namespace
{
	enum out : uint8_t { FL, FR, FC, SUB, BL, BR, SL, SR };

	constexpr int half = mat_pcm::half_samples;

	class bit_writer
	{
	public:
		void put(uint32_t v, int n)
		{
			for (auto i = n - 1; i >= 0; --i)
			{
				if (mBits % 8 == 0) bytes.push_back(0);
				if (v >> i & 1) bytes.back() |= static_cast<uint8_t>(0x80 >> mBits % 8);
				++mBits;
			}
		}

		size_t bits() const { return mBits; }
		std::vector<uint8_t> bytes;

	private:
		size_t mBits{0};
	};

	struct obj
	{
		int x; // 0 to 62
		int y; // 0 to 62
		int z; // 0 to 15
		int gain{0}; // 0: 0 dB, 1: silent
		bool snap{false};
	};

	// a 7.1.4 bed, as an Apple TV sends, and objects
	std::vector<uint8_t> Oamd(const std::vector<obj>& objects, int rampCode)
	{
		constexpr auto bed = 12;
		bit_writer e; // the element after its size
		e.put(0, 1);
		e.put(0, 2); // offset
		e.put(0, 3); // blocks - 1
		e.put(0, 6);
		e.put(rampCode, 2);
		e.put(1, 1);
		for (auto i = 0; i < bed; ++i)
		{
			e.put(0, 1); // active
			e.put(0, 2); // gain
			e.put(1, 1); // priority
			e.put(0, 1);
		}
		for (const auto& o : objects)
		{
			e.put(0, 1);
			e.put(o.gain, 2);
			e.put(1, 1);
			e.put(o.x, 6);
			e.put(o.y, 6);
			e.put(1, 1);
			e.put(o.z, 4);
			e.put(0, 1); // distance
			e.put(1, 4); // zones, elevation
			e.put(0, 2); // size
			e.put(0, 1); // screen
			e.put(o.snap, 1);
			e.put(0, 1);
		}
		const auto size = static_cast<uint32_t>(e.bytes.size());

		bit_writer w;
		w.put(0, 2);
		w.put(static_cast<uint32_t>(bed + objects.size() - 1), 5);
		w.put(0, 1);
		w.put(5, 4); // a bed and objects
		w.put(1, 1);
		w.put(0, 1);
		w.put(0, 1);
		w.put(1, 1);
		w.put(0x0BF, 10);
		w.put(static_cast<uint32_t>(objects.size() - 1), 5);
		w.put(0, 1);
		w.put(1, 4);
		w.put(1, 4);
		// the size less 1 in groups of 4 bits, the inverse of variable()
		const auto v = size - 1;
		if (v < 16)
		{
			w.put(v, 4);
			w.put(0, 1);
		}
		else if (v < 272)
		{
			w.put((v - 16) >> 4, 4);
			w.put(1, 1);
			w.put(v & 15, 4);
			w.put(0, 1);
		}
		else ADD_FAILURE() << "too many objects for the test";
		for (const auto b : e.bytes) w.put(b, 8);
		return w.bytes;
	}

	// the bits around the time of an update, which differ between streams
	struct time_bits
	{
		uint8_t fourth, low, sixth;
	};

	constexpr time_bits seenTimeBits[]{{0xDC, 1, 0x40}, {0xFC, 0, 0x40}, {0x0C, 7, 0xC0}};

	std::vector<uint8_t> Metadata(const std::vector<obj>& objects, int rampCode, int position, time_bits t = seenTimeBits[0])
	{
		const auto oamd = Oamd(objects, rampCode);
		bit_writer f;
		f.put(0, 2);
		f.put(0, 3);
		f.put(11, 5);
		f.put(0, 4); // no offset, duration, group or codec data
		f.put(1, 1);
		f.put(static_cast<uint32_t>(oamd.size()), 8);
		f.put(0, 1);
		for (const auto b : oamd) f.put(b, 8);
		f.put(0, 5);
		f.put(0, 4);

		std::vector<uint8_t> m{
			0x11, 0x04, 0x8C, t.fourth, static_cast<uint8_t>((14 - position / 32) << 3 | t.low), t.sixth, 0x04, 0x01, 0x42,
			0x11, 0x04, 0x8C, t.fourth, 0x80, 0x00
		};
		m.push_back(0x06);
		m.push_back(static_cast<uint8_t>(0x40 | f.bytes.size() >> 8));
		m.push_back(static_cast<uint8_t>(f.bytes.size()));
		m.insert(m.end(), f.bytes.begin(), f.bytes.end());
		m.push_back(0x85);
		return m;
	}

	// level is the value of every sample of each channel
	void AddHalf(std::vector<uint8_t>& burst, const std::vector<uint8_t>& metadata, const std::vector<int16_t>& level)
	{
		burst.insert(burst.end(), metadata.begin(), metadata.end());
		for (size_t c = 0; c < level.size(); ++c)
		{
			const auto lfe = c == 3;
			const auto samples = lfe ? half / 4 : half;
			const auto size = samples * 2 + 2;
			burst.insert(burst.end(), {
				             0x83, 0x41, static_cast<uint8_t>(0x40 | size >> 8), static_cast<uint8_t>(size),
				             static_cast<uint8_t>(lfe ? 0x0B : 0x08), 0x2F
			             });
			for (auto i = 0; i < samples; ++i)
			{
				burst.push_back(static_cast<uint8_t>(level[c] >> 8));
				burst.push_back(static_cast<uint8_t>(level[c]));
			}
			burst.push_back(0xC3);
		}
	}

	std::vector<uint8_t> Burst(const std::vector<uint8_t>& first, const std::vector<uint8_t>& second,
	                           const std::vector<int16_t>& level)
	{
		std::vector<uint8_t> b{0x07, 0x9E, 0x00, 0x09, 0x84, 0x01, 0x01, 0x02, 0x85, 0x80};
		AddHalf(b, first, level);
		b.insert(b.end(), {0xC5, 0xC1, 0x00, 0x00});
		AddHalf(b, second, level);
		b.insert(b.end(), {0xC5, 0xC2, 0xC5, 0xC0, 0xC5, 0xC4, 0x00, 0x00, 0x00});
		return b;
	}

	// in 16 bit units
	double Sample(const mat_pcm_decoder& d, int i, int channel)
	{
		const auto* p = d.Output() + (i * d.OutputChannels() + channel) * 3;
		return static_cast<int32_t>(p[2] << 8 | p[1] << 16 | static_cast<uint32_t>(p[0]) << 24) / 65536.0;
	}

	std::vector<int16_t> Level(size_t objects, size_t channel, int16_t v)
	{
		std::vector<int16_t> l(12 + objects);
		l[channel] = v;
		return l;
	}
}

TEST(MatPcmDecoder, BedChannelsGoToTheirSpeakers)
{
	constexpr auto fold = 0.70794578 * 8000;
	const struct
	{
		size_t channel;
		int output;
		double level;
	} cases[]{
		{0, FL, 8000}, {1, FR, 8000}, {2, FC, 8000}, {3, SUB, 8000}, {4, SL, 8000}, {5, SR, 8000}, {6, BL, 8000},
		{7, BR, 8000}, {8, FL, fold}, {9, FR, fold}, {10, BL, fold}, {11, BR, fold}
	};
	const auto m = Metadata({{31, 0, 0}}, 0, 0);
	for (const auto& c : cases)
	{
		const auto d = std::make_unique<mat_pcm_decoder>();
		const auto b = Burst(m, m, Level(1, c.channel, 8000));
		// twice, as the output is behind
		ASSERT_TRUE(d->Decode(b.data(), b.size()));
		ASSERT_TRUE(d->Decode(b.data(), b.size()));
		EXPECT_EQ(d->BedChannels(), 12);
		EXPECT_EQ(d->Objects(), 13);
		for (auto o = 0; o < d->OutputChannels(); ++o)
		{
			for (const auto i : {10, half - 1, half, 2 * half - 1})
			{
				EXPECT_NEAR(Sample(*d, i, o), o == c.output ? c.level : 0.0, 0.5) << c.channel << " " << o << " " << i;
			}
		}
	}
}

TEST(MatPcmDecoder, ObjectsGoToTheirPlace)
{
	const struct
	{
		obj o;
		std::vector<std::pair<int, double>> outputs;
	} cases[]{
		{{0, 0, 0}, {{FL, 1.0}}},
		{{31, 0, 0}, {{FC, 1.0}}},
		{{62, 0, 0}, {{FR, 1.0}}},
		{{0, 31, 0}, {{SL, 1.0}}},
		{{62, 31, 0}, {{SR, 1.0}}},
		{{0, 62, 0}, {{BL, 1.0}}},
		{{62, 62, 0}, {{BR, 1.0}}},
		{{31, 62, 0}, {{BL, 0.70710678}, {BR, 0.70710678}}},
		{{0, 0, 15}, {{FL, 0.70794578}}},
		{{0, 0, 0, 1}, {}},
	};
	for (const auto& c : cases)
	{
		const auto d = std::make_unique<mat_pcm_decoder>();
		const auto m = Metadata({{31, 31, 0}, c.o}, 0, 0);
		const auto b = Burst(m, m, Level(2, 13, 8000));
		ASSERT_TRUE(d->Decode(b.data(), b.size()));
		for (auto o = 0; o < d->OutputChannels(); ++o)
		{
			auto expected = 0.0;
			for (const auto& [output, gain] : c.outputs) if (output == o) expected = gain * 8000;
			EXPECT_NEAR(Sample(*d, 500, o), expected, 0.5) << c.o.x << "," << c.o.y << "," << c.o.z << " " << o;
		}
	}
}

TEST(MatPcmDecoder, MovesSmoothlyFromTheRightSample)
{
	for (const auto& bits : seenTimeBits)
	{
		const auto d = std::make_unique<mat_pcm_decoder>();
		const auto left = Metadata({{0, 0, 0}}, 1, 0, bits);
		const auto right = Metadata({{62, 0, 0}}, 1, 384, bits); // over 512 samples
		const auto none = std::vector<uint8_t>{0x33, 0x82, 0x85};
		const auto level = Level(1, 12, 8000);
		std::vector<double> fl, fr;
		for (const auto& b : {Burst(left, none, level), Burst(right, none, level), Burst(none, none, level)})
		{
			ASSERT_TRUE(d->Decode(b.data(), b.size()));
			for (auto i = 0; i < 2 * half; ++i)
			{
				fl.push_back(Sample(*d, i, FL));
				fr.push_back(Sample(*d, i, FR));
			}
		}
		constexpr auto from = mat_pcm_decoder::delay_samples;
		EXPECT_NEAR(fl[from - 1], 0, 0.5);
		EXPECT_NEAR(fl[from], 8000, 0.5);
		constexpr auto move = from + 2 * half + 384;
		EXPECT_NEAR(fl[move - 1], 8000, 0.5);
		EXPECT_NEAR(fr[move - 1], 0, 0.5);
		EXPECT_LT(fl[move], 8000);
		// half way, which is in the second half of the burst
		EXPECT_NEAR(fl[move + 255], 4000, 1);
		EXPECT_NEAR(fr[move + 255], 4000, 1);
		EXPECT_NEAR(fl[move + 511], 0, 0.5);
		EXPECT_NEAR(fr[move + 511], 8000, 0.5);
		for (size_t i = from + 1; i < fl.size(); ++i)
		{
			ASSERT_LT(std::abs(fl[i] - fl[i - 1]), 17) << i;
		}
		EXPECT_EQ(d->UnusedFields(), 0u);
	}
}

TEST(PeakLimiter, LeavesQuietAudioAlone)
{
	peak_limiter l;
	for (auto i = 0; i < 2000; ++i) ASSERT_EQ(l.Next(32767.0f), 1.0f);
	EXPECT_EQ(l.TakeStats().second, 0);
}

TEST(PeakLimiter, TurnsDownSmoothlyBeforeThePeakAndBackUp)
{
	peak_limiter l;
	constexpr auto delay = peak_limiter::look_ahead - 1;
	std::mt19937 rng(3);
	std::vector<float> peaks(80000, 1000.0f);
	peaks[5000] = 65534.0f; // needs 0.5
	for (auto i = 20000; i < 30000; ++i) peaks[i] = static_cast<float>(rng() % 90000);
	std::vector<float> gains;
	for (const auto p : peaks) gains.push_back(l.Next(p));
	for (size_t i = delay; i < gains.size(); ++i)
	{
		ASSERT_LE(peaks[i - delay] * gains[i], 32767.0f * 1.0001f) << i;
		// at most the whole way in the 5 ms, never a jump
		ASSERT_LE(std::abs(gains[i] - gains[i - 1]), 1.0f / delay) << i;
	}
	EXPECT_EQ(gains[4999], 1.0f);
	EXPECT_NEAR(gains[5000 + delay], 0.5f, 0.02f);
	EXPECT_LT(gains[5000 + delay + 2400], 0.75f);
	EXPECT_GT(gains[5000 + delay + 14400], 0.97f);
	EXPECT_EQ(gains.back(), 1.0f);
	const auto [lowest, samples] = l.TakeStats();
	EXPECT_NEAR(lowest, 32767.0f / 90000, 0.02f);
	EXPECT_GT(samples, 10000);
	EXPECT_EQ(l.TakeStats().second, 0);
}

TEST(MatPcmDecoder, ReportsMetadataItDoesNotUse)
{
	const auto d = std::make_unique<mat_pcm_decoder>();
	auto m = Metadata({{0, 0, 0}}, 0, 0);
	auto b = Burst(m, m, Level(1, 12, 8000));
	ASSERT_TRUE(d->Decode(b.data(), b.size()));
	EXPECT_EQ(d->UnusedFields(), 0u);
	m = Metadata({{0, 0, 0, 0, true}}, 0, 0);
	b = Burst(m, m, Level(1, 12, 8000));
	ASSERT_TRUE(d->Decode(b.data(), b.size()));
	EXPECT_EQ(d->UnusedFields(), static_cast<uint32_t>(mat_pcm::UNUSED_SNAP));
	// not from an object that is silent
	const auto d2 = std::make_unique<mat_pcm_decoder>();
	m = Metadata({{0, 0, 0, 1, true}}, 0, 0);
	b = Burst(m, m, Level(1, 12, 8000));
	ASSERT_TRUE(d2->Decode(b.data(), b.size()));
	EXPECT_EQ(d2->UnusedFields(), 0u);
}

TEST(MatPcmDecoder, HeightsGoToTheirSpeakers)
{
	// the outputs of 7.1.4 in order, 5.1.4 has no SL and SR so its heights are 2 earlier
	constexpr auto TFL = 8, TFR = 9, TBL = 10, TBR = 11;
	constexpr auto half_power = 0.70710678;
	const struct
	{
		obj o;
		std::vector<std::pair<int, double>> outputs;
	} cases[]{
		{{0, 0, 0}, {{FL, 1.0}}},
		{{31, 0, 0}, {{FC, 1.0}}},
		{{0, 31, 0}, {{SL, 1.0}}},
		{{62, 62, 0}, {{BR, 1.0}}},
		{{0, 0, 15}, {{TFL, 1.0}}},
		{{62, 0, 15}, {{TFR, 1.0}}},
		{{0, 62, 15}, {{TBL, 1.0}}},
		{{62, 62, 15}, {{TBR, 1.0}}},
		{{31, 31, 15}, {{TFL, 0.5}, {TFR, 0.5}, {TBL, 0.5}, {TBR, 0.5}}},
		{{0, 31, 15}, {{TFL, half_power}, {TBL, half_power}}},
	};
	for (const auto layout : {SPEAKERS_7_1_4, SPEAKERS_5_1_4})
	{
		for (const auto& c : cases)
		{
			const auto d = std::make_unique<mat_pcm_decoder>();
			d->SetLayout(layout);
			const auto m = Metadata({c.o}, 0, 0);
			const auto b = Burst(m, m, Level(1, 12, 8000));
			ASSERT_TRUE(d->Decode(b.data(), b.size()));
			ASSERT_EQ(d->OutputChannels(), layout == SPEAKERS_7_1_4 ? 12 : 10);
			ASSERT_EQ(d->OutputBytes(), 960 * d->OutputChannels() * 3);
			for (auto o = 0; o < d->OutputChannels(); ++o)
			{
				auto expected = 0.0;
				for (auto [output, gain] : c.outputs)
				{
					// SL and SR become BL and BR
					if (layout == SPEAKERS_5_1_4) output = output >= SL ? output - 2 : output;
					if (output == o) expected = gain * 8000;
				}
				EXPECT_NEAR(Sample(*d, 500, o), expected, 0.5) << layout << ": " << c.o.x << "," << c.o.y << "," << c.o.z << " " << o;
			}
		}
	}
}

TEST(MatPcmDecoder, KeepsThePowerOfAnObjectWhereverItIs)
{
	for (const auto layout : {SPEAKERS_7_1_4, SPEAKERS_5_1_4})
	{
		for (const auto& o : std::vector<obj>{{10, 5, 3}, {31, 20, 7}, {50, 40, 12}, {20, 31, 15}, {5, 62, 9}})
		{
			const auto d = std::make_unique<mat_pcm_decoder>();
			d->SetLayout(layout);
			const auto m = Metadata({o}, 0, 0);
			const auto b = Burst(m, m, Level(1, 12, 8000));
			ASSERT_TRUE(d->Decode(b.data(), b.size()));
			auto power = 0.0;
			for (auto c = 0; c < d->OutputChannels(); ++c) power += std::pow(Sample(*d, 500, c), 2);
			EXPECT_NEAR(std::sqrt(power), 8000, 2) << layout << " " << o.x << "," << o.y << "," << o.z;
		}
	}
}

TEST(MatPcmDecoder, BedHeightsGoToTheirSpeakers)
{
	const auto m = Metadata({{31, 0, 0}}, 0, 0);
	for (auto c = 0; c < 4; ++c)
	{
		const auto d = std::make_unique<mat_pcm_decoder>();
		d->SetLayout(SPEAKERS_7_1_4);
		const auto b = Burst(m, m, Level(1, 8 + c, 8000));
		ASSERT_TRUE(d->Decode(b.data(), b.size()));
		for (auto o = 0; o < 12; ++o) EXPECT_NEAR(Sample(*d, 500, o), o == 8 + c ? 8000 : 0, 0.5) << c << " " << o;
	}
}

TEST(MatPcmDecoder, TestTonesVisitEachChannelInTurn)
{
	const auto m = Metadata({{31, 0, 0}}, 0, 0);
	const auto b = Burst(m, m, Level(1, 12, 8000));
	for (const auto& layout : speakerLayouts)
	{
		const auto d = std::make_unique<mat_pcm_decoder>();
		d->SetLayout(layout.id);
		d->SetTestTones(true, -20, 2);
		// 2 seconds and the gap are 125 bursts, then round again
		for (auto turn = 0; turn <= layout.channelCount; ++turn)
		{
			std::vector<double> peak(layout.channelCount);
			auto loud = 0;
			for (auto n = 0; n < 125; ++n)
			{
				ASSERT_TRUE(d->Decode(b.data(), b.size()));
				auto any = false;
				for (auto i = 0; i < 2 * half; ++i)
				{
					for (auto c = 0; c < layout.channelCount; ++c)
					{
						const auto v = std::abs(Sample(*d, i, c));
						peak[c] = std::max(peak[c], v);
						any = any || v > 100;
					}
				}
				loud += any;
			}
			// 100 bursts, the delay puts a little of it in one more
			EXPECT_NEAR(loud, 101, 1) << layout.name << " " << turn;
			for (auto c = 0; c < layout.channelCount; ++c)
			{
				EXPECT_NEAR(peak[c], c == turn % layout.channelCount ? 3277 : 0, 10) << layout.name << " " << turn << " " << c;
			}
		}
		d->SetTestTones(false);
		ASSERT_TRUE(d->Decode(b.data(), b.size()));
		EXPECT_NEAR(Sample(*d, 500, FC), 8000, 0.5);
	}
}

TEST(MatPcmDecoder, TestTonesChangeWithoutAClick)
{
	const auto m = Metadata({{31, 0, 0}}, 0, 0);
	const auto b = Burst(m, m, Level(1, 12, 8000));
	const auto d = std::make_unique<mat_pcm_decoder>();
	auto last = std::vector<double>(8);
	// the most that a sine of this peak moves in one sample, and a bit for the fade
	const auto play = [&](int level, int seconds, int bursts, double peak)
	{
		auto seen = 0.0;
		d->SetTestTones(true, level, seconds);
		for (auto n = 0; n < bursts; ++n)
		{
			ASSERT_TRUE(d->Decode(b.data(), b.size()));
			for (auto i = 0; i < 2 * half; ++i)
			{
				for (auto c = 0; c < 8; ++c)
				{
					const auto v = Sample(*d, i, c);
					ASSERT_LT(std::abs(v - last[c]), 10362 * 0.0655 * 1.1) << level << " " << n << " " << i;
					last[c] = v;
					if (n > bursts - 5) seen = std::max(seen, std::abs(v));
				}
			}
		}
		EXPECT_NEAR(seen, peak, peak * 0.01) << level << " " << seconds;
	};
	play(-10, 10, 100, 10362);
	play(-40, 10, 100, 327.7);
	// already past its end
	play(-40, 1, 40, 327.7);
	play(-10, 1, 8, 10362);
}

TEST(MatPcmDecoder, ChangesLayoutWhileTestTonesPlay)
{
	const auto m = Metadata({{31, 0, 0}}, 0, 0);
	const auto b = Burst(m, m, Level(1, 12, 8000));
	for (const auto& from : speakerLayouts)
	{
		for (const auto& to : speakerLayouts)
		{
			if (from.id == to.id) continue;
			for (auto second = from.channelCount - 5; second < from.channelCount; ++second)
			{
				const auto d = std::make_unique<mat_pcm_decoder>();
				d->SetTestTones(true, -20, 1);
				d->SetLayout(from.id);
				for (auto n = 0; n < second * 75 + 10; ++n) ASSERT_TRUE(d->Decode(b.data(), b.size()));
				d->SetLayout(to.id);
				// starts again from the first channel
				auto peak = 0.0;
				for (auto n = 0; n < 5; ++n)
				{
					ASSERT_TRUE(d->Decode(b.data(), b.size()));
					for (auto i = 0; i < 2 * half; ++i)
					{
						peak = std::max(peak, std::abs(Sample(*d, i, FL)));
						for (auto c = 1; c < to.channelCount; ++c) ASSERT_EQ(Sample(*d, i, c), 0.0);
					}
				}
				EXPECT_NEAR(peak, 3277, 10) << from.name << " " << to.name << " " << second;
			}
		}
	}
}

TEST(MatPcmMetadata, LaterBlocksCanGoBackToTheDefaults)
{
	// one object in 3 blocks: a place, then the status that is tested, then "as the last block"
	for (const auto inactive : {false, true})
	{
		bit_writer e;
		e.put(0, 1);
		e.put(0, 2);
		e.put(2, 3); // 3 blocks
		for (auto b = 0; b < 3; ++b) e.put(b << 2, 8);
		e.put(1, 1);
		e.put(0, 1); // active
		e.put(0, 2);
		e.put(1, 1);
		e.put(62, 6);
		e.put(62, 6);
		e.put(0x1F, 5); // at the top
		e.put(0, 1);
		e.put(1, 4);
		e.put(0, 2);
		e.put(0, 1);
		e.put(1, 1); // snap
		e.put(0, 1);
		e.put(inactive, 1);
		if (!inactive)
		{
			e.put(2, 2); // gain as before
			e.put(0, 2); // default place
		}
		e.put(0, 1);
		e.put(0, 1);
		e.put(1, 2); // gain
		e.put(0, 2);
		e.put(1, 1);
		e.put(2, 2); // place as before
		e.put(0, 1);

		bit_writer w;
		w.put(0, 2);
		w.put(0, 5);
		w.put(1, 1); // positions only
		w.put(0, 1); // no LFE
		w.put(0, 1);
		w.put(1, 4);
		w.put(1, 4);
		ASSERT_LT(e.bytes.size(), 17u);
		w.put(static_cast<uint32_t>(e.bytes.size() - 1), 4);
		w.put(0, 1);
		for (const auto b : e.bytes) w.put(b, 8);
		const auto md = mat_pcm::read_oamd(w.bytes.data(), w.bytes.size());
		ASSERT_TRUE(md.has_value());
		ASSERT_EQ(md->updates.size(), 3u);
		EXPECT_EQ(md->updates[0].objects[0].x, 1.0f);
		EXPECT_EQ(md->updates[0].objects[0].z, 1.0f);
		EXPECT_EQ(md->updates[1].objects[0].gain, inactive ? 0.0f : 1.0f);
		for (const auto b : {1, 2})
		{
			EXPECT_EQ(md->updates[b].offset, b * 32);
			EXPECT_EQ(md->updates[b].objects[0].x, 0.5f) << inactive << " " << b;
			EXPECT_EQ(md->updates[b].objects[0].y, 0.5f) << inactive << " " << b;
			EXPECT_EQ(md->updates[b].objects[0].z, 0.0f) << inactive << " " << b;
		}
		EXPECT_EQ(md->updates[2].objects[0].gain, 1.0f);
	}
}

TEST(SpeakerLayouts, MasksMatchTheChannelCounts)
{
	for (const auto& l : speakerLayouts)
	{
		EXPECT_EQ(std::popcount(l.channelMask), l.channelCount) << l.name;
		EXPECT_EQ(findSpeakerLayout(l.id), &l);
	}
	EXPECT_EQ(findSpeakerLayout(0), nullptr);
	EXPECT_EQ(findSpeakerLayout(512), nullptr);
}

TEST(PcmSourceByte, SwapsAllBut16Bit)
{
	EXPECT_EQ(pcmSourceByte(0, 2), 0);
	EXPECT_EQ(pcmSourceByte(1, 2), 1);
	EXPECT_EQ(pcmSourceByte(0, 3), 2);
	EXPECT_EQ(pcmSourceByte(1, 3), 1);
	EXPECT_EQ(pcmSourceByte(2, 3), 0);
	EXPECT_EQ(pcmSourceByte(0, 4), 3);
	EXPECT_EQ(pcmSourceByte(3, 4), 0);
}

TEST(MatPcmDecoder, KeepsThePlaceWithNoMetadataInTheFirstHalf)
{
	const auto d = std::make_unique<mat_pcm_decoder>();
	const auto m = Metadata({{62, 0, 0}}, 0, 0);
	const auto none = std::vector<uint8_t>{0x33, 0x82, 0x85};
	auto b = Burst(m, m, Level(1, 12, 8000));
	ASSERT_TRUE(d->Decode(b.data(), b.size()));
	b = Burst(none, m, Level(1, 12, 8000));
	b[3] = 0x01;
	ASSERT_TRUE(d->Decode(b.data(), b.size()));
	EXPECT_NEAR(Sample(*d, 0, FR), 8000, 0.5);
	EXPECT_NEAR(Sample(*d, 2 * half - 1, FR), 8000, 0.5);
}

TEST(MatPcmDecoder, TurnsDownRatherThanClips)
{
	const auto d = std::make_unique<mat_pcm_decoder>();
	const auto m = Metadata({{0, 0, 0}, {0, 0, 0}}, 0, 0);
	auto level = Level(2, 12, 30000);
	level[13] = 30000;
	level[1] = 20000;
	const auto b = Burst(m, m, level);
	ASSERT_TRUE(d->Decode(b.data(), b.size()));
	EXPECT_NEAR(Sample(*d, 2 * half - 1, FL), 32767, 1);
	// every speaker by the same amount, or the sound would move
	EXPECT_NEAR(Sample(*d, 2 * half - 1, FR), 20000 * 32767.0 / 60000, 1);
}

TEST(MatPcmDecoder, RefusesWhatItCannotPlace)
{
	const auto level = Level(1, 12, 8000);
	const auto m = Metadata({{0, 0, 0}}, 0, 0);
	const auto none = std::vector<uint8_t>{0x33, 0x82, 0x85};
	const auto d = std::make_unique<mat_pcm_decoder>();

	// no positions yet
	auto b = Burst(none, none, level);
	EXPECT_FALSE(d->Decode(b.data(), b.size()));
	b = Burst(m, m, level);
	EXPECT_TRUE(d->Decode(b.data(), b.size()));
	EXPECT_FALSE(d->Decode(b.data(), b.size() / 2));
	EXPECT_FALSE(d->Decode(b.data(), 0));
	// the last ones still apply
	b = Burst(none, none, level);
	EXPECT_TRUE(d->Decode(b.data(), b.size()));
	// but not to another number of channels
	b = Burst(none, none, Level(2, 12, 8000));
	EXPECT_FALSE(d->Decode(b.data(), b.size()));
	d->Reset();
	b = Burst(none, none, level);
	EXPECT_FALSE(d->Decode(b.data(), b.size()));
}

TEST(MatPcmDecoder, SurvivesDamagedBursts)
{
	const auto m = Metadata({{0, 0, 0}, {62, 62, 15}, {31, 20, 3}}, 2, 96);
	const auto good = Burst(m, m, Level(3, 12, 8000));
	const auto d = std::make_unique<mat_pcm_decoder>();
	std::mt19937 rng(1);
	for (auto n = 0; n < 3000; ++n)
	{
		auto b = good;
		// mostly in the metadata, which is what decides where things are read from
		for (auto k = 0; k < 4; ++k) b[rng() % (n % 4 ? 10 + m.size() + 6 : b.size())] = static_cast<uint8_t>(rng());
		if (n % 5 == 0) b.resize(rng() % b.size());
		b.shrink_to_fit();
		d->Decode(b.data(), b.size());
	}
	// no more than the longest ramp and the release of the level later, it is right again
	for (auto n = 0; n < 60; ++n) ASSERT_TRUE(d->Decode(good.data(), good.size()));
	EXPECT_NEAR(Sample(*d, 2 * half - 1, FL), 8000, 1);
}
