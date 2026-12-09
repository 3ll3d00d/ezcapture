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
#include "pattern_state.h"

const char* to_string(pattern_source source)
{
	switch (source)
	{
	case pattern_source::NONE: return "none";
	case pattern_source::HTTP: return "http";
	case pattern_source::RESOLVE: return "resolve";
	}
	return "none";
}

const char* to_string(pattern_signal signal)
{
	switch (signal)
	{
	case pattern_signal::SDR709: return "sdr709";
	case pattern_signal::SDR2020: return "sdr2020";
	case pattern_signal::HDR10: return "hdr10";
	case pattern_signal::HLG: return "hlg";
	}
	return "sdr709";
}

std::optional<pattern_signal> parse_pattern_signal(std::string_view s)
{
	for (auto sig : {pattern_signal::SDR709, pattern_signal::SDR2020, pattern_signal::HDR10, pattern_signal::HLG})
	{
		if (s == to_string(sig))
		{
			return sig;
		}
	}
	return std::nullopt;
}

const char* to_string(resolve_state state)
{
	switch (state)
	{
	case resolve_state::DISABLED: return "disabled";
	case resolve_state::CONNECTING: return "connecting";
	case resolve_state::CONNECTED: return "connected";
	}
	return "disabled";
}

pattern pattern::grey()
{
	pattern p;
	p.bits = 10;
	p.rgb = {512, 512, 512};
	p.background = p.rgb;
	return p;
}

pattern_state::~pattern_state()
{
	SetListener(nullptr);
}

pattern_state::clock::time_point pattern_state::Now() const
{
	return mNow ? mNow() : clock::now();
}

void pattern_state::SetClock(std::function<clock::time_point()> now)
{
	std::lock_guard lock{mLock};
	mNow = std::move(now);
}

pattern_state::result pattern_state::Start(pattern_source source)
{
	{
		std::lock_guard lock{mLock};
		if (mShutdown)
		{
			return result::SHUTDOWN;
		}
		if (mActive)
		{
			return mSource == source ? result::OK : result::CONFLICT;
		}
		mActive = true;
		mSource = source;
		mPattern = pattern::grey();
		mSeq++;
		mLastShow = Now();
		mError.clear();
	}
	Notify();
	return result::OK;
}

pattern_state::result pattern_state::Show(const pattern& p, pattern_source source, uint64_t* seq)
{
	{
		std::lock_guard lock{mLock};
		if (mShutdown)
		{
			return result::SHUTDOWN;
		}
		if (mActive && mSource != source)
		{
			return result::CONFLICT;
		}
		mActive = true;
		mSource = source;
		mPattern = p;
		mSeq++;
		mLastShow = Now();
		mError.clear();
		if (seq != nullptr)
		{
			*seq = mSeq;
		}
	}
	Notify();
	return result::OK;
}

void pattern_state::StopLocked()
{
	mActive = false;
	mSource = pattern_source::NONE;
	mDelivered.notify_all();
}

bool pattern_state::Stop(pattern_source source)
{
	{
		std::lock_guard lock{mLock};
		if (!mActive || mSource != source)
		{
			return false;
		}
		StopLocked();
	}
	Notify();
	return true;
}

bool pattern_state::StopAny()
{
	{
		std::lock_guard lock{mLock};
		if (!mActive)
		{
			return false;
		}
		StopLocked();
	}
	Notify();
	return true;
}

void pattern_state::Fail(std::string error)
{
	{
		std::lock_guard lock{mLock};
		StopLocked();
		mError = std::move(error);
	}
	Notify();
}

pattern_frame pattern_state::Current()
{
	bool timedOut = false;
	pattern_frame frame;
	{
		std::lock_guard lock{mLock};
		if (mActive && mIdleTimeout.count() > 0 && Now() - mLastShow >= mIdleTimeout)
		{
			StopLocked();
			timedOut = true;
		}
		frame.active = mActive;
		frame.seq = mSeq;
		frame.pat = mPattern;
		frame.config = mConfig;
	}
	if (timedOut)
	{
		Notify();
	}
	return frame;
}

void pattern_state::OnDelivered(uint64_t seq)
{
	{
		std::lock_guard lock{mLock};
		if (seq <= mDeliveredSeq)
		{
			return;
		}
		mDeliveredSeq = seq;
		mDelivered.notify_all();
	}
	Notify();
}

pattern_state::wait_result pattern_state::WaitDelivered(uint64_t seq, std::chrono::milliseconds timeout)
{
	std::unique_lock lock{mLock};
	const bool done = mDelivered.wait_for(lock, timeout, [&]
	{
		return mDeliveredSeq >= seq || !mActive || mShutdown || mSeq < seq;
	});
	if (mDeliveredSeq >= seq)
	{
		return wait_result::DELIVERED;
	}
	return done ? wait_result::STOPPED : wait_result::TIMEOUT;
}

void pattern_state::SetConfig(const pattern_config& config)
{
	std::lock_guard lock{mLock};
	mConfig = config;
}

pattern_config pattern_state::Config() const
{
	std::lock_guard lock{mLock};
	return mConfig;
}

void pattern_state::SetIdleTimeout(std::chrono::seconds timeout)
{
	std::lock_guard lock{mLock};
	mIdleTimeout = timeout;
	// counts from when it was set so turning it on does not end a session at once
	mLastShow = Now();
}

void pattern_state::SetResolveState(resolve_state state)
{
	{
		std::lock_guard lock{mLock};
		if (mResolve == state)
		{
			return;
		}
		mResolve = state;
	}
	Notify();
}

pattern_status pattern_state::Status() const
{
	std::lock_guard lock{mLock};
	pattern_status s;
	s.active = mActive;
	s.source = mSource;
	s.seq = mSeq;
	s.deliveredSeq = mDeliveredSeq;
	s.resolve = mResolve;
	s.error = mError;
	return s;
}

std::optional<pattern> pattern_state::Showing() const
{
	std::lock_guard lock{mLock};
	return mActive ? std::optional{mPattern} : std::nullopt;
}

void pattern_state::SetListener(std::function<void(const pattern_status&)> listener)
{
	std::lock_guard lock{mNotifyLock};
	mListener = std::move(listener);
}

void pattern_state::Shutdown()
{
	{
		std::lock_guard lock{mLock};
		mShutdown = true;
		mDelivered.notify_all();
	}
	SetListener(nullptr);
}

void pattern_state::Notify()
{
	std::lock_guard lock{mNotifyLock};
	if (mListener)
	{
		mListener(Status());
	}
}
