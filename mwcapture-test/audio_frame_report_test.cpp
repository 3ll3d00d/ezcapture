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
#define NOMINMAX

#include <cmath>
#include <cstdint>
#include <functional>
#include <numbers>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "../mwcapture/audio_frame_report.h"

namespace
{
	using words = std::vector<uint32_t>;

	// a 440 Hz tone at 24 bits in the first pair, at the top of each word
	words Tone(int frame)
	{
		words w(audio_frame_report::samples * audio_frame_report::slots);
		for (auto i = 0; i < audio_frame_report::samples; ++i)
		{
			const auto n = frame * audio_frame_report::samples + i;
			const auto v = static_cast<int32_t>(4000000.0 * std::sin(2 * std::numbers::pi * 440 * n / 48000));
			w[i * 8] = w[i * 8 + 4] = static_cast<uint32_t>(v) << 8;
		}
		return w;
	}

	std::string Report(const std::function<uint32_t(uint32_t)>& layout)
	{
		audio_frame_report r;
		std::optional<std::string> text;
		for (auto f = 0; f < audio_frame_report::frames_per_report; ++f)
		{
			EXPECT_FALSE(text);
			auto w = Tone(f);
			for (auto& v : w) v = layout(v);
			text = r.Add(w.data(), f, f * 40000LL, 1, true);
		}
		EXPECT_TRUE(text);
		return text.value_or("");
	}

	double Roughness(const std::string& text, const std::string& reading)
	{
		const auto from = text.find("slot 0:");
		const auto at = text.find(" " + reading + " ", from);
		return at == std::string::npos ? -1 : std::stod(text.substr(at + reading.size() + 2));
	}
}

TEST(AudioFrameReport, ShowsHowTheSamplesAreLaidOut)
{
	const struct
	{
		const char* reading;
		std::function<uint32_t(uint32_t)> layout;
	} layouts[]{
		{"top", [](uint32_t v) { return v; }},
		{"low24", [](uint32_t v) { return v >> 8; }},
		{"low16", [](uint32_t v) { return v >> 16; }},
		{"swapped32", [](uint32_t v) { return v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24; }},
		{"swapped24", [](uint32_t v) { return (v >> 24) << 8 | (v >> 16 & 0xFF) << 16 | (v >> 8 & 0xFF) << 24; }},
		{"swapped16", [](uint32_t v) { return (v >> 24) << 16 | (v >> 16 & 0xFF) << 24; }},
	};
	for (const auto& l : layouts)
	{
		const auto text = Report(l.layout);
		EXPECT_GT(Roughness(text, l.reading), 0.0) << text;
		EXPECT_LT(Roughness(text, l.reading), 0.1) << text;
		if (std::string{l.reading}.starts_with("swapped")) EXPECT_GT(Roughness(text, "top"), 0.5) << text;
	}
	const auto text = Report(layouts[0].layout);
	EXPECT_NE(text.find("250 frames, 250 with sound, repeated 0, same index 0, index jumps 0, steps 40000 to 40000, "
		          "not notified 0, queued up to 1, bits used ffffff00 00000000 00000000 00000000 ffffff00 00000000"),
	          std::string::npos) << text;
	EXPECT_EQ(text.find("slot 1:"), std::string::npos) << text;
}

TEST(AudioFrameReport, CountsRepeatedAndMissingFrames)
{
	audio_frame_report r;
	std::optional<std::string> text;
	auto index = 0u;
	for (auto f = 0; f < audio_frame_report::frames_per_report; ++f)
	{
		if (f == 10) index += 3;
		else if (f != 20) index++;
		const auto w = Tone(static_cast<int>(index));
		text = r.Add(w.data(), index, index * 40000LL, f == 30 ? 4 : 1, f != 20);
	}
	ASSERT_TRUE(text);
	EXPECT_NE(text->find("repeated 1, same index 1, index jumps 1, steps 0 to 120000, not notified 1, queued up to 4"),
	          std::string::npos) << *text;
}

TEST(AudioFrameReport, FindsABitstream)
{
	const auto sync = [](int shift, uint32_t a, uint32_t b)
	{
		audio_frame_report r;
		std::optional<std::string> text;
		for (auto f = 0; f < audio_frame_report::frames_per_report; ++f)
		{
			words w(audio_frame_report::samples * audio_frame_report::slots);
			// once with the first word on the left, once on the right of the sample before
			w[5 * 8] = w[7 * 8 + 4] = a << shift;
			w[5 * 8 + 4] = w[8 * 8] = b << shift;
			text = r.Add(w.data(), f, f, 1, true);
		}
		return text.value_or("");
	};
	EXPECT_NE(sync(16, 0xF872, 0x4E1F).find("sync top 500 low 0 swapped 0"), std::string::npos);
	EXPECT_NE(sync(0, 0xF872, 0x4E1F).find("sync top 0 low 500 swapped 0"), std::string::npos);
	EXPECT_NE(sync(16, 0x72F8, 0x1F4E).find("sync top 0 low 0 swapped 500"), std::string::npos);
}

TEST(AudioFrameReport, IsNotRepeatedForever)
{
	audio_frame_report r;
	const words silence(audio_frame_report::samples * audio_frame_report::slots);
	const auto tone = Tone(0);
	auto index = 0u;
	const auto seconds = [&](const words& w, int n)
	{
		auto reports = 0;
		for (auto f = 0; f < n * audio_frame_report::frames_per_report; ++f)
		{
			if (const auto text = r.Add(w.data(), ++index, index, 1, true))
			{
				reports++;
				// the later ones are measured too
				if (&w == &tone) EXPECT_GT(Roughness(*text, "top"), 0.0) << *text;
			}
		}
		return reports;
	};
	EXPECT_EQ(seconds(silence, 5), 1);
	EXPECT_EQ(seconds(tone, 3), 3);
	EXPECT_EQ(seconds(tone, 59), 0);
	EXPECT_EQ(seconds(tone, 1), 1);
	r.Reset();
	EXPECT_EQ(seconds(tone, 5), 3);
}
