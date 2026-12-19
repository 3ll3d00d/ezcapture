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
#ifndef HBR_STATUS_TRACKER_HEADER
#define HBR_STATUS_TRACKER_HEADER

#include <cstdint>

#include "hbr_line_decoder.h"
#include "iec61937_parser.h" // domain.h and the Windows types it needs

/*
 * Works out the HBR state that is reported to automations, see E4 in docs/hbr-over-lpcm-plan.md.
 *
 * The last state is kept while a search runs, and for settle_ms while the card reports something else, so that an
 * automation that labels the audio or moves the window sees one change, to the outcome.
 *
 * Every On function returns true if the state or the attempt number changed. Times are in ms, from any origin.
 */
class hbr_status_tracker
{
public:
	static constexpr uint64_t settle_ms = 1000;
	static constexpr int search_frames = hbr_line_decoder::hold_frames;

	// the pin stopped
	bool Reset()
	{
		const auto changed = mState != hbr_audio_state::NONE || mAttempt != 0;
		*this = hbr_status_tracker{};
		return changed;
	}

	// the decoder was reset, the next decision is a new attempt even if it is the same as the last one
	void RestartSearch()
	{
		mNewSearch = true;
		mSearchFrames = 0;
		mWasLocked = false;
	}

	// the card reports no audio channels
	bool OnNoChannels(uint64_t now) { return Settle(hbr_audio_state::NO_CHANNELS, now); }

	// anything else that is not line code: ordinary audio, no signal, no frames
	bool OnOther(uint64_t now) { return Settle(hbr_audio_state::NONE, now); }

	// a frame went through the decoder
	bool OnDecoded(const hbr_line_decoder::frame_result& result, const hbr_line_decoder::state& s, uint64_t now)
	{
		if (result.act == hbr_line_decoder::action::pcm)
		{
			RestartSearch();
			return OnOther(now);
		}
		mPending = false;
		// headers went missing without a lost frame, so the window moved
		if (mWasLocked && !s.locked && !result.lostFrame) mNewSearch = true;
		mWasLocked = s.locked;

		if (s.locked)
		{
			mSearchFrames = 0;
			return Decide(s.usable ? hbr_audio_state::LOCKED : hbr_audio_state::UNUSABLE, s.slot, s.swapped);
		}
		if (mSearchFrames < search_frames && ++mSearchFrames < search_frames) return false;
		// only line code is silent, hold means the decoder has not decided what it is
		return result.act == hbr_line_decoder::action::silent && Decide(hbr_audio_state::UNUSABLE, -1, false);
	}

	hbr_audio_state State() const { return mState; }
	uint32_t Attempt() const { return mAttempt; }

private:
	bool Settle(hbr_audio_state state, uint64_t now)
	{
		if (!mPending || mPendingState != state)
		{
			mPending = true;
			mPendingState = state;
			mPendingSince = now;
		}
		if (mState == state || now - mPendingSince < settle_ms) return false;
		mState = state;
		return true;
	}

	bool Decide(hbr_audio_state state, int slot, bool swapped)
	{
		if (!mNewSearch && mState == state && mSlot == slot && mSwapped == swapped) return false;
		mNewSearch = false;
		mState = state;
		mSlot = slot;
		mSwapped = swapped;
		mAttempt++;
		return true;
	}

	hbr_audio_state mState{hbr_audio_state::NONE};
	uint32_t mAttempt{0};
	// the last decision
	int mSlot{-1};
	bool mSwapped{false};
	bool mNewSearch{true};
	bool mWasLocked{false};
	int mSearchFrames{0};
	// a state that has not lasted long enough to report yet
	bool mPending{false};
	hbr_audio_state mPendingState{hbr_audio_state::NONE};
	uint64_t mPendingSince{0};
};
#endif
