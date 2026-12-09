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
#ifndef RESOLVE_CLIENT_HEADER
#define RESOLVE_CLIENT_HEADER

#include "pattern_state.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

/**
 * Reads one Resolve pattern message (the XML after the length prefix), see docs/pattern-generator-plan.md A.2.
 * Accepts the CM shape (color, background, geometry) and the LS shape (shapes/rectangle), attributes in any order,
 * single or double quotes, any whitespace and no XML declaration. A missing bits means 8, a missing background
 * means black and a missing geometry means the whole frame.
 * @return nullopt if there is no colour or a value is out of range.
 */
std::optional<pattern> parse_resolve(std::string_view xml);

/*
 * Connects out to a Resolve pattern server (e.g. DisplayCAL, HCFR, Calman, ColourSpace), retrying while it is not
 * listening, and shows every pattern it sends. Connecting starts pattern mode, so the reconnect and refresh rate switch
 * happen while the calibration software is still setting up, and the connection closing stops it.
 */
class resolve_client
{
public:
	using log_fn = std::function<void(const std::string&)>;

	/**
	 * @param state where patterns go.
	 * @param log called (on the client's thread) for connections, disconnections and messages it cannot read; refused
	 *            connections are normal while the calibration software is not running a measurement so are not logged.
	 */
	resolve_client(pattern_state& state, log_fn log);
	resolve_client(const resolve_client&) = delete;
	resolve_client& operator=(const resolve_client&) = delete;
	~resolve_client();

	// starts (or restarts, if the address changed) connecting to host:port
	void Start(const std::string& host, uint16_t port);
	// closes the connection and waits for the thread, returns within a few milliseconds
	void Stop();
	bool Running() const;

	static constexpr uint32_t maxMessageBytes{64 * 1024};

private:
	void Run(std::string host, uint16_t port);
	// false if the stop event was set during the wait
	bool Pause(uint32_t ms) const;
	// reads and shows messages until the connection closes or a stop is requested
	void Receive(uintptr_t socket);

	pattern_state& mState;
	log_fn mLog;
	mutable std::mutex mLock;
	std::thread mThread;
	std::string mHost;
	uint16_t mPort{0};
	// a WSAEVENT (manual reset) set to stop the thread
	void* mStopEvent{nullptr};
	bool mWsaStarted{false};
};

#endif
