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
#ifndef AUDIO_FRAME_REPORT_HEADER
#define AUDIO_FRAME_REPORT_HEADER

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <utility>

/*
 * Describes the audio frames that a Pro or Eco card provides, for the log, to find out whether they are as the SDK
 * documents them: 192 samples of 8 slots, L0-L3 then R0-R3, with each sample at the top of a 32 bit word. Only holds
 * statistics, the audio cannot be recovered from them.
 */
class audio_frame_report
{
public:
	static constexpr int samples = 192;
	static constexpr int slots = 8;
	// 1 second at 48 kHz
	static constexpr int frames_per_report = 250;
	// the first few with sound in them, then one in a while
	static constexpr int first_reports = 3;
	static constexpr int report_interval = 60;

	// ways to read a word, the first is the documented one
	static constexpr const char* reading_names[]{"top", "low24", "low16", "swapped32", "swapped24", "swapped16"};
	static constexpr size_t readings = std::size(reading_names);

	static int32_t Read(uint32_t w, size_t reading)
	{
		const auto b0 = w & 0xFF, b1 = w >> 8 & 0xFF, b2 = w >> 16 & 0xFF, b3 = w >> 24;
		switch (reading)
		{
		case 1: return static_cast<int32_t>(w << 8);
		case 2: return static_cast<int32_t>(w << 16);
		case 3: return static_cast<int32_t>(b0 << 24 | b1 << 16 | b2 << 8 | b3);
		case 4: return static_cast<int32_t>(b1 << 24 | b2 << 16 | b3 << 8);
		case 5: return static_cast<int32_t>(b2 << 24 | b3 << 16);
		default: return static_cast<int32_t>(w);
		}
	}

	// starts again, for a new signal
	void Reset() { *this = {}; }

	/**
	 * @param words samples * slots words
	 * @param index the number the card gives the frame
	 * @param timestamp in 100 ns
	 * @param queued how many frames the card says are waiting
	 * @param notified false if the frame was found by asking for another one
	 * @return the report when there is one
	 */
	std::optional<std::string> Add(const uint32_t* words, uint32_t index, int64_t timestamp, uint32_t queued,
	                               bool notified)
	{
		auto& w = mWindow;
		auto silent = true;
		for (auto i = 0; i < samples * slots; ++i)
		{
			w.bits[i % slots] |= words[i];
			silent = silent && words[i] == 0;
		}
		if (mHasPrevious)
		{
			if (index == mIndex) w.sameIndex++;
			else if (index != mIndex + 1) w.indexJumps++;
			const auto step = timestamp - mTimestamp;
			w.minStep = std::min(w.minStep, step);
			w.maxStep = std::max(w.maxStep, step);
			if (!silent && std::memcmp(words, mPrevious.data(), sizeof(mPrevious)) == 0) w.sameContent++;
		}
		if (!silent) w.withSound++;
		if (!notified) w.notNotified++;
		w.maxQueued = std::max(w.maxQueued, queued);
		// the costly part, only for what will be reported
		const auto measure = mReports < first_reports || mSkipped + 1 >= report_interval;
		for (auto s = 0; measure && s < slots; ++s)
		{
			for (size_t r = 0; r < readings; ++r)
			{
				// not across frames, one might be missing
				auto last = static_cast<double>(Read(words[s], r));
				for (auto i = 1; i < samples; ++i)
				{
					const auto v = static_cast<double>(Read(words[i * slots + s], r));
					w.level[s][r] += std::abs(v);
					w.change[s][r] += std::abs(v - last);
					last = v;
				}
			}
			for (auto i = 0; i + 1 < samples * 2; ++i)
			{
				// the IEC 61937 sync is F872 then 4E1F, in the left and then the right of a pair
				if (s >= slots / 2) break;
				const auto a = words[i / 2 * slots + s + (i % 2 ? slots / 2 : 0)];
				const auto b = words[(i + 1) / 2 * slots + s + (i % 2 ? 0 : slots / 2)];
				if (a >> 16 == 0xF872 && b >> 16 == 0x4E1F) w.syncTop++;
				else if ((a & 0xFFFF) == 0xF872 && (b & 0xFFFF) == 0x4E1F) w.syncLow++;
				else if (a >> 16 == 0x72F8 && b >> 16 == 0x1F4E) w.syncSwapped++;
			}
		}
		std::memcpy(mPrevious.data(), words, sizeof(mPrevious));
		mIndex = index;
		mTimestamp = timestamp;
		mHasPrevious = true;

		if (++w.frames < frames_per_report) return std::nullopt;
		const auto wanted = w.withSound == 0
			                    ? !std::exchange(mReportedSilence, true)
			                    : mReports < first_reports || ++mSkipped >= report_interval;
		std::optional<std::string> text;
		if (wanted)
		{
			if (w.withSound > 0) mReports++;
			mSkipped = 0;
			text = Describe();
		}
		mWindow = {};
		return text;
	}

private:
	struct window
	{
		int frames{0};
		int withSound{0};
		int sameContent{0};
		int sameIndex{0};
		int indexJumps{0};
		int notNotified{0};
		uint32_t maxQueued{0};
		int64_t minStep{INT64_MAX};
		int64_t maxStep{INT64_MIN};
		int syncTop{0};
		int syncLow{0};
		int syncSwapped{0};
		std::array<uint32_t, slots> bits{};
		std::array<std::array<double, readings>, slots> level{};
		std::array<std::array<double, readings>, slots> change{};
	};

	std::string Describe() const
	{
		const auto& w = mWindow;
		auto text = std::format(
			"{} frames, {} with sound, repeated {}, same index {}, index jumps {}, steps {} to {}, not notified {}, "
			"queued up to {}, bits used",
			w.frames, w.withSound, w.sameContent, w.sameIndex, w.indexJumps, w.minStep, w.maxStep, w.notNotified,
			w.maxQueued);
		for (const auto b : w.bits) text += std::format(" {:08x}", b);
		text += std::format(", 61937 sync top {} low {} swapped {}", w.syncTop, w.syncLow, w.syncSwapped);
		// how far it moves from one sample to the next compared to its level: well below 1 for most sound, about 1.3 for
		// noise, which is what sound turns into when it is read the wrong way
		text += ", roughness";
		for (auto s = 0; s < slots; ++s)
		{
			if (w.bits[s] == 0) continue;
			text += std::format(" slot {}:", s);
			for (size_t r = 0; r < readings; ++r)
			{
				text += w.level[s][r] > 0
					        ? std::format(" {} {:.2f}", reading_names[r], w.change[s][r] / w.level[s][r])
					        : std::format(" {} -", reading_names[r]);
			}
		}
		return text;
	}

	window mWindow{};
	std::array<uint32_t, samples * slots> mPrevious{};
	bool mHasPrevious{false};
	uint32_t mIndex{0};
	int64_t mTimestamp{0};
	int mReports{0};
	int mSkipped{0};
	bool mReportedSilence{false};
};
#endif
