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
#ifndef PATTERN_STATE_HEADER
#define PATTERN_STATE_HEADER

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

// what started a pattern session
enum class pattern_source : uint8_t
{
	NONE,
	HTTP,
	RESOLVE
};

const char* to_string(pattern_source source);

// the signal the synthetic pattern format describes
enum class pattern_signal : uint8_t
{
	SDR709,
	SDR2020,
	HDR10,
	HLG
};

const char* to_string(pattern_signal signal);
std::optional<pattern_signal> parse_pattern_signal(std::string_view s);

enum class resolve_state : uint8_t
{
	DISABLED,
	CONNECTING,
	CONNECTED
};

const char* to_string(resolve_state state);

// a window of one colour on a background of another, as calibration software sends it
struct pattern
{
	std::array<uint16_t, 3> rgb{};
	std::array<uint16_t, 3> background{};
	// the bit depth of the code values, 8 to 16
	uint8_t bits{10};
	// the window's top-left corner and size as fractions of the frame
	double x{0.0};
	double y{0.0};
	double w{1.0};
	double h{1.0};

	bool operator==(const pattern&) const = default;

	// full field 50% grey, what DisplayCAL shows first
	static pattern grey();
	// the largest code value at bits
	uint32_t max_value() const { return (1u << bits) - 1u; }
};

// the format patterns are delivered in, chosen by the filter
struct pattern_config
{
	int width{3840};
	int height{2160};
	int fpsMillihz{60000};
	pattern_signal signal{pattern_signal::SDR709};
	bool fullRange{true};
	int maxLuminance{1000};

	bool operator==(const pattern_config&) const = default;
};

// what the pin delivers for one frame
struct pattern_frame
{
	bool active{false};
	uint64_t seq{0};
	pattern pat{};
	pattern_config config{};
};

// what the state document and the property page show
struct pattern_status
{
	bool active{false};
	pattern_source source{pattern_source::NONE};
	// the latest pattern's sequence number, 0 for none
	uint64_t seq{0};
	// the sequence number of the latest pattern handed downstream, 0 for none
	uint64_t deliveredSeq{0};
	resolve_state resolve{resolve_state::DISABLED};
	// why the last session ended early, empty if it did not
	std::string error;

	bool operator==(const pattern_status&) const = default;
};

/*
 * The pattern generator's state, shared by the web API, the Resolve client and the video pin. Has no Windows
 * dependency so it can be tested. The pin reads it once per frame, nothing slow ever happens under its lock.
 */
class pattern_state
{
public:
	using clock = std::chrono::steady_clock;

	enum class result : uint8_t
	{
		OK,
		// another source owns the session
		CONFLICT,
		// the filter is being destroyed
		SHUTDOWN
	};

	enum class wait_result : uint8_t
	{
		DELIVERED,
		TIMEOUT,
		// the session ended first
		STOPPED
	};

	pattern_state() = default;
	pattern_state(const pattern_state&) = delete;
	pattern_state& operator=(const pattern_state&) = delete;
	~pattern_state();

	// enters pattern mode showing 50% grey until a pattern arrives, does nothing if source already owns the session
	result Start(pattern_source source);
	// shows a pattern, entering pattern mode first if needed
	result Show(const pattern& p, pattern_source source, uint64_t* seq = nullptr);
	// ends a session source owns, false if it did not own one
	bool Stop(pattern_source source);
	// ends any session whoever owns it, false if there was none
	bool StopAny();
	// ends the session because the pin could not deliver the pattern format
	void Fail(std::string error);

	// the pin: what to deliver now, also ends the session once it has been idle for too long
	pattern_frame Current();
	// the pin: a frame carrying pattern seq has been handed downstream
	void OnDelivered(uint64_t seq);
	// waits until the pattern with this sequence number (or a later one) has been delivered
	wait_result WaitDelivered(uint64_t seq, std::chrono::milliseconds timeout);

	void SetConfig(const pattern_config& config);
	pattern_config Config() const;
	// 0 for never
	void SetIdleTimeout(std::chrono::seconds timeout);
	void SetResolveState(resolve_state state);

	pattern_status Status() const;
	// the pattern being shown, nullopt when pattern mode is off
	std::optional<pattern> Showing() const;

	/**
	 * Called after anything Status() returns may have changed, on the thread that changed it, never with the state's
	 * lock held. Calls are serialised and always pass the latest status. Clearing it (nullptr) waits for a call in
	 * progress.
	 */
	void SetListener(std::function<void(const pattern_status&)> listener);

	// wakes anything waiting and refuses new sessions, called as the filter is destroyed
	void Shutdown();

	// tests only
	void SetClock(std::function<clock::time_point()> now);

private:
	clock::time_point Now() const;
	// call with mLock held
	void StopLocked();
	void Notify();

	mutable std::mutex mLock;
	std::condition_variable mDelivered;
	bool mShutdown{false};
	bool mActive{false};
	pattern_source mSource{pattern_source::NONE};
	pattern mPattern{};
	uint64_t mSeq{0};
	uint64_t mDeliveredSeq{0};
	clock::time_point mLastShow{};
	std::chrono::seconds mIdleTimeout{0};
	pattern_config mConfig{};
	resolve_state mResolve{resolve_state::DISABLED};
	std::string mError;
	std::function<clock::time_point()> mNow;

	std::mutex mNotifyLock;
	std::function<void(const pattern_status&)> mListener;
};

#endif
