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
#include "gtest/gtest.h"

#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <streams.h>

#include "pattern_renderer.h"
#include "pattern_state.h"
#include "resolve_client.h"
#include "status_snapshot.h"
#include "web_api.h"
#include "web_json.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

using namespace std::chrono_literals;

namespace
{
	bool has(const std::string& json, const std::string& fragment)
	{
		return json.find(fragment) != std::string::npos;
	}

	pattern window_pattern(std::array<uint16_t, 3> fg, std::array<uint16_t, 3> bg, uint8_t bits, double x, double y,
	                       double w, double h)
	{
		pattern p;
		p.rgb = fg;
		p.background = bg;
		p.bits = bits;
		p.x = x;
		p.y = y;
		p.w = w;
		p.h = h;
		return p;
	}
}

//////////////////////////////////////////////////////////////////////////
// rendering
//////////////////////////////////////////////////////////////////////////

TEST(PatternRender, FullRangeScalesToSixteenBits)
{
	using pattern_render::to16;
	EXPECT_EQ(to16(0, 8, true), 0);
	EXPECT_EQ(to16(255, 8, true), 65535);
	EXPECT_EQ(to16(1023, 10, true), 65535);
	EXPECT_EQ(to16(4095, 12, true), 65535);
	EXPECT_EQ(to16(512, 10, true), 32800); // 512 * 65535 / 1023 = 32799.5
	EXPECT_EQ(to16(128, 8, true), 32896);
	EXPECT_EQ(to16(2000, 10, true), 65535) << "clamped";
	EXPECT_EQ(to16(40000, 16, true), 40000);
}

TEST(PatternRender, LimitedRangeShifts)
{
	using pattern_render::to16;
	EXPECT_EQ(to16(64, 10, false), 4096);
	EXPECT_EQ(to16(940, 10, false), 60160);
	EXPECT_EQ(to16(16, 8, false), 4096);
	EXPECT_EQ(to16(235, 8, false), 60160);
	EXPECT_EQ(to16(3760, 12, false), 60160);
}

TEST(PatternRender, WindowBounds)
{
	using pattern_render::bounds;
	using pattern_render::window;
	EXPECT_EQ(bounds(window_pattern({}, {}, 10, 0, 0, 1, 1), 3840, 2160), (window{0, 3840, 0, 2160}));
	EXPECT_EQ(bounds(window_pattern({}, {}, 10, 0.45, 0.45, 0.1, 0.1778), 3840, 2160),
	          (window{1728, 2112, 972, 1356}));
	// past the edge is clamped
	EXPECT_EQ(bounds(window_pattern({}, {}, 10, 0.9, 0.9, 0.5, 0.5), 100, 100), (window{90, 100, 90, 100}));
	EXPECT_TRUE(bounds(window_pattern({}, {}, 10, 0.5, 0.5, 0, 0.5), 100, 100).empty());
}

TEST(PatternRender, WindowOnBackgroundAsRgb48)
{
	constexpr int cx = 10;
	constexpr int cy = 6;
	// two pixels of padding per row that must be left alone
	constexpr size_t stride = (cx + 2) * 6;
	std::vector<uint16_t> frame(stride / 2 * cy, 0xBEEF);
	const auto p = window_pattern({1023, 512, 0}, {64, 64, 64}, 10, 0.2, 0.5, 0.3, 0.5);
	pattern_render::render_rgb48(p, cx, cy, true, frame.data(), stride);

	const uint16_t fg[3]{65535, 32800, 0};
	const auto bgv = pattern_render::to16(64, 10, true);
	for (int y = 0; y < cy; ++y)
	{
		const auto* row = frame.data() + y * stride / 2;
		for (int x = 0; x < cx; ++x)
		{
			const bool in = x >= 2 && x < 5 && y >= 3 && y < 6;
			for (int c = 0; c < 3; ++c)
			{
				EXPECT_EQ(row[x * 3 + c], in ? fg[c] : bgv) << x << "," << y << "," << c;
			}
		}
		for (int i = cx * 3; i < static_cast<int>(stride / 2); ++i)
		{
			EXPECT_EQ(row[i], 0xBEEF) << "padding " << y;
		}
	}
}

TEST(PatternRender, EmptyWindowIsAllBackground)
{
	std::vector<uint16_t> frame(4 * 4 * 3, 1);
	pattern_render::render_rgb48(window_pattern({255, 255, 255}, {0, 0, 0}, 8, 0.5, 0.5, 0, 0), 4, 4, true,
	                             frame.data(), 4 * 6);
	for (const auto v : frame)
	{
		EXPECT_EQ(v, 0);
	}
}

//////////////////////////////////////////////////////////////////////////
// state
//////////////////////////////////////////////////////////////////////////

TEST(PatternState, StartShowsGreyAndBumpsSeq)
{
	pattern_state s;
	EXPECT_FALSE(s.Current().active);
	EXPECT_FALSE(s.Showing());
	ASSERT_EQ(s.Start(pattern_source::HTTP), pattern_state::result::OK);
	auto f = s.Current();
	EXPECT_TRUE(f.active);
	EXPECT_EQ(f.seq, 1u);
	EXPECT_EQ(f.pat, pattern::grey());
	// starting again from the same source changes nothing
	ASSERT_EQ(s.Start(pattern_source::HTTP), pattern_state::result::OK);
	EXPECT_EQ(s.Current().seq, 1u);

	uint64_t seq = 0;
	const auto red = window_pattern({1023, 0, 0}, {}, 10, 0, 0, 1, 1);
	ASSERT_EQ(s.Show(red, pattern_source::HTTP, &seq), pattern_state::result::OK);
	EXPECT_EQ(seq, 2u);
	EXPECT_EQ(s.Current().pat, red);
	EXPECT_EQ(*s.Showing(), red);
}

TEST(PatternState, ShowStartsPatternMode)
{
	pattern_state s;
	ASSERT_EQ(s.Show(pattern::grey(), pattern_source::RESOLVE), pattern_state::result::OK);
	const auto st = s.Status();
	EXPECT_TRUE(st.active);
	EXPECT_EQ(st.source, pattern_source::RESOLVE);
}

TEST(PatternState, TheStartingSourceOwnsTheSession)
{
	pattern_state s;
	s.Start(pattern_source::RESOLVE);
	EXPECT_EQ(s.Show(pattern::grey(), pattern_source::HTTP), pattern_state::result::CONFLICT);
	EXPECT_EQ(s.Start(pattern_source::HTTP), pattern_state::result::CONFLICT);
	// only the owner's disconnect stops it
	EXPECT_FALSE(s.Stop(pattern_source::HTTP));
	EXPECT_TRUE(s.Current().active);
	// a manual stop works whoever owns it
	EXPECT_TRUE(s.StopAny());
	EXPECT_FALSE(s.Current().active);
	EXPECT_FALSE(s.StopAny());
	EXPECT_EQ(s.Show(pattern::grey(), pattern_source::HTTP), pattern_state::result::OK);
	EXPECT_TRUE(s.Stop(pattern_source::HTTP));
}

TEST(PatternState, IdleTimeout)
{
	pattern_state s;
	auto now = pattern_state::clock::now();
	s.SetClock([&now] { return now; });
	s.SetIdleTimeout(10s);
	s.Start(pattern_source::HTTP);
	now += 9s;
	EXPECT_TRUE(s.Current().active);
	s.Show(pattern::grey(), pattern_source::HTTP);
	now += 9s;
	EXPECT_TRUE(s.Current().active) << "a pattern restarts the countdown";
	now += 1s;
	EXPECT_FALSE(s.Current().active);

	// off by default
	pattern_state never;
	never.SetClock([&now] { return now; });
	never.Start(pattern_source::HTTP);
	now += 24h;
	EXPECT_TRUE(never.Current().active);
}

TEST(PatternState, WaitsForDelivery)
{
	pattern_state s;
	uint64_t seq = 0;
	s.Show(pattern::grey(), pattern_source::HTTP, &seq);
	EXPECT_EQ(s.WaitDelivered(seq, 10ms), pattern_state::wait_result::TIMEOUT);

	auto waiter = std::async(std::launch::async, [&] { return s.WaitDelivered(seq, 5s); });
	std::this_thread::sleep_for(20ms);
	s.OnDelivered(seq);
	EXPECT_EQ(waiter.get(), pattern_state::wait_result::DELIVERED);
	EXPECT_EQ(s.Status().deliveredSeq, seq);
	// a later pattern counts
	uint64_t older = seq;
	s.Show(pattern::grey(), pattern_source::HTTP, &seq);
	s.OnDelivered(seq);
	EXPECT_EQ(s.WaitDelivered(older, 0ms), pattern_state::wait_result::DELIVERED);
	// delivery never goes backwards
	s.OnDelivered(older);
	EXPECT_EQ(s.Status().deliveredSeq, seq);
}

TEST(PatternState, StoppingOrFailingWakesWaiters)
{
	pattern_state s;
	uint64_t seq = 0;
	s.Show(pattern::grey(), pattern_source::HTTP, &seq);
	auto waiter = std::async(std::launch::async, [&] { return s.WaitDelivered(seq, 5s); });
	std::this_thread::sleep_for(20ms);
	s.Fail("renderer said no");
	EXPECT_EQ(waiter.get(), pattern_state::wait_result::STOPPED);
	EXPECT_EQ(s.Status().error, "renderer said no");
	EXPECT_FALSE(s.Status().active);
	// the next session clears the error
	s.Start(pattern_source::HTTP);
	EXPECT_EQ(s.Status().error, "");

	s.Show(pattern::grey(), pattern_source::HTTP, &seq);
	auto shutdownWaiter = std::async(std::launch::async, [&] { return s.WaitDelivered(seq, 5s); });
	std::this_thread::sleep_for(20ms);
	s.Shutdown();
	EXPECT_NE(shutdownWaiter.get(), pattern_state::wait_result::DELIVERED);
	EXPECT_EQ(s.Start(pattern_source::HTTP), pattern_state::result::SHUTDOWN);
}

TEST(PatternState, ListenerSeesEveryChange)
{
	pattern_state s;
	std::vector<pattern_status> seen;
	s.SetListener([&seen](const pattern_status& st) { seen.push_back(st); });
	s.Start(pattern_source::RESOLVE);
	s.OnDelivered(1);
	s.SetResolveState(resolve_state::CONNECTED);
	s.SetResolveState(resolve_state::CONNECTED);
	s.Stop(pattern_source::RESOLVE);
	ASSERT_EQ(seen.size(), 4u);
	EXPECT_TRUE(seen[0].active);
	EXPECT_EQ(seen[1].deliveredSeq, 1u);
	EXPECT_EQ(seen[2].resolve, resolve_state::CONNECTED);
	EXPECT_FALSE(seen[3].active);
	s.SetListener(nullptr);
	s.Start(pattern_source::HTTP);
	EXPECT_EQ(seen.size(), 4u);
}

TEST(PatternState, Signals)
{
	EXPECT_EQ(parse_pattern_signal("hdr10"), pattern_signal::HDR10);
	EXPECT_EQ(parse_pattern_signal("HDR10"), std::nullopt);
	for (auto sig : {pattern_signal::SDR709, pattern_signal::SDR2020, pattern_signal::HDR10, pattern_signal::HLG})
	{
		EXPECT_EQ(parse_pattern_signal(to_string(sig)), sig);
	}
}

//////////////////////////////////////////////////////////////////////////
// Resolve parsing, the strings are exactly what DisplayCAL sends
//////////////////////////////////////////////////////////////////////////

TEST(ResolveParse, DisplayCalCm)
{
	const auto p = parse_resolve(
		R"(<?xml version="1.0" encoding="utf-8"?><calibration><color red="512" green="512" blue="512" bits="10"/><background red="225" green="225" blue="225" bits="10"/><geometry x="0.4500" y="0.4500" cx="0.1000" cy="0.1778"/></calibration>)");
	ASSERT_TRUE(p);
	EXPECT_EQ(p->bits, 10);
	EXPECT_EQ(p->rgb, (std::array<uint16_t, 3>{512, 512, 512}));
	EXPECT_EQ(p->background, (std::array<uint16_t, 3>{225, 225, 225}));
	EXPECT_DOUBLE_EQ(p->x, 0.45);
	EXPECT_DOUBLE_EQ(p->y, 0.45);
	EXPECT_DOUBLE_EQ(p->w, 0.1);
	EXPECT_DOUBLE_EQ(p->h, 0.1778);
}

TEST(ResolveParse, DisplayCalLs)
{
	const auto p = parse_resolve(
		R"(<?xml version="1.0" encoding="UTF-8" ?><calibration><shapes><rectangle><color red="128" green="64" blue="32" /><geometry x="0.4500" y="0.4500" cx="0.1000" cy="0.1778" /></rectangle></shapes></calibration>)");
	ASSERT_TRUE(p);
	EXPECT_EQ(p->bits, 8);
	EXPECT_EQ(p->rgb, (std::array<uint16_t, 3>{128, 64, 32}));
	EXPECT_EQ(p->background, (std::array<uint16_t, 3>{0, 0, 0}));
	EXPECT_DOUBLE_EQ(p->h, 0.1778);
}

TEST(ResolveParse, FullFieldBlackAtTheEndOfARun)
{
	const auto p = parse_resolve(
		R"(<?xml version="1.0" encoding="utf-8"?><calibration><color red="0" green="0" blue="0" bits="10"/><background red="0" green="0" blue="0" bits="10"/><geometry x="0.0000" y="0.0000" cx="1.0000" cy="1.0000"/></calibration>)");
	ASSERT_TRUE(p);
	EXPECT_EQ(p->rgb, (std::array<uint16_t, 3>{0, 0, 0}));
	EXPECT_DOUBLE_EQ(p->w, 1.0);
	EXPECT_DOUBLE_EQ(p->h, 1.0);
}

TEST(ResolveParse, ToleratesOtherSenders)
{
	// any attribute order, single quotes, whitespace and newlines, no declaration, no geometry
	const auto p = parse_resolve("<calibration>\n  <color bits='10' blue='3'\n green = '2' red='1' />\n</calibration>");
	ASSERT_TRUE(p);
	EXPECT_EQ(p->rgb, (std::array<uint16_t, 3>{1, 2, 3}));
	EXPECT_EQ(p->bits, 10);
	EXPECT_DOUBLE_EQ(p->x, 0.0);
	EXPECT_DOUBLE_EQ(p->w, 1.0);
	// an element whose name only starts with color is not the colour
	const auto q = parse_resolve(R"(<calibration><colorspace red="9"/><color red="4" green="5" blue="6"></color></calibration>)");
	ASSERT_TRUE(q);
	EXPECT_EQ(q->rgb, (std::array<uint16_t, 3>{4, 5, 6}));
}

TEST(ResolveParse, BackgroundAtAnotherDepthIsRescaled)
{
	const auto p = parse_resolve(R"(<color red="1023" green="0" blue="0" bits="10"/><background red="255" green="0" blue="0" bits="8"/>)");
	ASSERT_TRUE(p);
	EXPECT_EQ(p->background[0], 1023);
}

TEST(ResolveParse, RejectsMalformedInput)
{
	EXPECT_FALSE(parse_resolve(""));
	EXPECT_FALSE(parse_resolve("not xml"));
	EXPECT_FALSE(parse_resolve(R"(<calibration><geometry x="0" y="0" cx="1" cy="1"/></calibration>)"));
	EXPECT_FALSE(parse_resolve(R"(<color red="256" green="0" blue="0"/>)")) << "8-bit out of range";
	EXPECT_FALSE(parse_resolve(R"(<color red="1" green="0"/>)")) << "missing blue";
	EXPECT_FALSE(parse_resolve(R"(<color red="-1" green="0" blue="0"/>)"));
	EXPECT_FALSE(parse_resolve(R"(<color red="1x" green="0" blue="0"/>)"));
	EXPECT_FALSE(parse_resolve(R"(<color red="1" green="0" blue="0" bits="4"/>)"));
	EXPECT_FALSE(parse_resolve(R"(<color red="1" green="0" blue="0)"));
	EXPECT_FALSE(parse_resolve(R"(<color red=1 green="0" blue="0"/>)"));
	EXPECT_FALSE(parse_resolve(R"(<color red="1" green="0" blue="0"/><geometry x="0.1" y="0.1" cx="2" cy="0.1"/>)"));
	EXPECT_FALSE(parse_resolve(R"(<color red="1" green="0" blue="0"/><geometry x="0.1" y="0.1" cx="0.1"/>)"));
	EXPECT_FALSE(parse_resolve(R"(<color red="1" green="0" blue="0"/><background red="1"/>)"));
}

//////////////////////////////////////////////////////////////////////////
// Resolve client against a fake DisplayCAL, see docs/pattern-generator-plan.md Appendix B
//////////////////////////////////////////////////////////////////////////

namespace
{
	std::string resolve_frame(const std::string& xml)
	{
		std::string out(4, '\0');
		const auto n = static_cast<uint32_t>(xml.size());
		out[0] = static_cast<char>(n >> 24);
		out[1] = static_cast<char>(n >> 16);
		out[2] = static_cast<char>(n >> 8);
		out[3] = static_cast<char>(n);
		return out + xml;
	}

	std::string cm(int r, int g, int b)
	{
		return std::format(
			R"(<?xml version="1.0" encoding="utf-8"?><calibration><color red="{}" green="{}" blue="{}" bits="10"/><background red="0" green="0" blue="0" bits="10"/><geometry x="0.0000" y="0.0000" cx="1.0000" cy="1.0000"/></calibration>)",
			r, g, b);
	}

	// listens on 127.0.0.1 like DisplayCAL, accepting one connection
	struct fake_resolve_server
	{
		SOCKET listener{INVALID_SOCKET};
		SOCKET conn{INVALID_SOCKET};
		uint16_t port{0};

		fake_resolve_server()
		{
			WSADATA wsa;
			WSAStartup(MAKEWORD(2, 2), &wsa);
			listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			sockaddr_in addr{};
			addr.sin_family = AF_INET;
			inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
			bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
			int len = sizeof(addr);
			getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len);
			port = ntohs(addr.sin_port);
			listen(listener, 1);
		}

		bool accept_within(std::chrono::milliseconds timeout)
		{
			fd_set fds;
			FD_ZERO(&fds);
			FD_SET(listener, &fds);
			timeval tv{static_cast<long>(timeout.count() / 1000), static_cast<long>(timeout.count() % 1000 * 1000)};
			if (select(0, &fds, nullptr, nullptr, &tv) != 1)
			{
				return false;
			}
			conn = accept(listener, nullptr, nullptr);
			return conn != INVALID_SOCKET;
		}

		void send_all(const std::string& data) const
		{
			send(conn, data.data(), static_cast<int>(data.size()), 0);
		}

		void close_connection()
		{
			closesocket(conn);
			conn = INVALID_SOCKET;
		}

		~fake_resolve_server()
		{
			if (conn != INVALID_SOCKET) closesocket(conn);
			closesocket(listener);
			WSACleanup();
		}
	};

	// counts sessions ending, the client reconnects at once so polling the state could miss one
	struct stop_counter
	{
		std::atomic<int> stops{0};
		bool wasActive{false};

		explicit stop_counter(pattern_state& state)
		{
			state.SetListener([this](const pattern_status& st)
			{
				if (wasActive && !st.active)
				{
					++stops;
				}
				wasActive = st.active;
			});
		}
	};

	template <typename F>
	bool eventually(F&& f, std::chrono::milliseconds timeout = 3s)
	{
		const auto until = std::chrono::steady_clock::now() + timeout;
		while (std::chrono::steady_clock::now() < until)
		{
			if (f())
			{
				return true;
			}
			std::this_thread::sleep_for(5ms);
		}
		return f();
	}
}

TEST(ResolveClient, FollowsTheDisplayCalLifecycle)
{
	fake_resolve_server server;
	pattern_state state;
	stop_counter counter{state};
	std::mutex logLock;
	std::vector<std::string> logs;
	resolve_client client(state, [&](const std::string& m)
	{
		std::lock_guard lock{logLock};
		logs.push_back(m);
	});
	client.Start("127.0.0.1", server.port);
	ASSERT_TRUE(server.accept_within(3s));

	// connecting starts pattern mode before any pattern arrives
	ASSERT_TRUE(eventually([&] { return state.Status().active; }));
	EXPECT_EQ(state.Status().source, pattern_source::RESOLVE);
	EXPECT_TRUE(eventually([&] { return state.Status().resolve == resolve_state::CONNECTED; }));

	// one message split across two sends, then two in one send, then one that cannot be read
	const auto first = resolve_frame(cm(512, 512, 512));
	server.send_all(first.substr(0, 7));
	std::this_thread::sleep_for(20ms);
	server.send_all(first.substr(7));
	ASSERT_TRUE(eventually([&] { auto p = state.Showing(); return p && p->rgb[0] == 512; }));
	server.send_all(resolve_frame(cm(1, 2, 3)) + resolve_frame(cm(1023, 0, 0)));
	ASSERT_TRUE(eventually([&] { auto p = state.Showing(); return p && p->rgb[0] == 1023; }));
	server.send_all(resolve_frame("<calibration/>"));
	server.send_all(resolve_frame(cm(0, 0, 0)));
	ASSERT_TRUE(eventually([&] { auto p = state.Showing(); return p && p->rgb[0] == 0; }));
	{
		std::lock_guard lock{logLock};
		EXPECT_TRUE(std::ranges::any_of(logs, [](const std::string& l) { return l.starts_with("Ignored"); }));
	}

	// the end of a run leaves the connection open on black, pattern mode stays on
	std::this_thread::sleep_for(50ms);
	EXPECT_TRUE(state.Status().active);

	// DisplayCAL closing ends the session
	server.close_connection();
	ASSERT_TRUE(eventually([&] { return counter.stops == 1; }));

	// and the client goes back to waiting for the next run
	ASSERT_TRUE(server.accept_within(5s));
	ASSERT_TRUE(eventually([&] { return state.Status().active; }));

	const auto t0 = std::chrono::steady_clock::now();
	client.Stop();
	EXPECT_LT(std::chrono::steady_clock::now() - t0, 500ms) << "stopping must not wait for a read timeout";
	EXPECT_FALSE(state.Status().active);
	EXPECT_EQ(state.Status().resolve, resolve_state::DISABLED);
}

TEST(ResolveClient, BadLengthClosesTheConnection)
{
	fake_resolve_server server;
	pattern_state state;
	stop_counter counter{state};
	resolve_client client(state, nullptr);
	client.Start("127.0.0.1", server.port);
	ASSERT_TRUE(server.accept_within(3s));
	ASSERT_TRUE(eventually([&] { return state.Status().active; }));
	server.send_all(std::string("\x7f\xff\xff\xff", 4));
	EXPECT_TRUE(eventually([&] { return counter.stops == 1; }));
	client.Stop();
}

TEST(ResolveClient, LeavesAnHttpSessionAlone)
{
	fake_resolve_server server;
	pattern_state state;
	state.Start(pattern_source::HTTP);
	resolve_client client(state, nullptr);
	client.Start("127.0.0.1", server.port);
	ASSERT_TRUE(server.accept_within(3s));
	server.send_all(resolve_frame(cm(1023, 0, 0)));
	std::this_thread::sleep_for(100ms);
	EXPECT_EQ(state.Status().source, pattern_source::HTTP);
	EXPECT_EQ(state.Showing()->rgb, pattern::grey().rgb);
	server.close_connection();
	std::this_thread::sleep_for(100ms);
	EXPECT_TRUE(state.Status().active) << "only a session Resolve owns ends when it disconnects";
	client.Stop();
}

TEST(ResolveClient, StopsQuicklyWhileNothingIsListening)
{
	pattern_state state;
	resolve_client client(state, nullptr);
	// a port nothing listens on, the client keeps retrying
	fake_resolve_server unused;
	const auto port = unused.port;
	closesocket(unused.listener);
	unused.listener = INVALID_SOCKET;
	client.Start("127.0.0.1", port);
	EXPECT_TRUE(client.Running());
	std::this_thread::sleep_for(100ms);
	EXPECT_EQ(state.Status().resolve, resolve_state::CONNECTING);
	const auto t0 = std::chrono::steady_clock::now();
	client.Stop();
	EXPECT_LT(std::chrono::steady_clock::now() - t0, 500ms);
	EXPECT_FALSE(client.Running());
}

//////////////////////////////////////////////////////////////////////////
// HTTP API
//////////////////////////////////////////////////////////////////////////

namespace
{
	constexpr auto patternToken = "0123456789abcdef0123456789abcdef";

	struct pattern_target : web_target
	{
		status_snapshot snap;
		std::shared_ptr<pattern_state> state{std::make_shared<pattern_state>()};

		const status_snapshot& Status() const override { return snap; }
		control_value GetControl(const control_def&) const override { return false; }
		bool SetControl(const control_def&, const control_value&) override { return true; }
		bool ControlPending(const control_def&) const override { return false; }
		std::shared_ptr<pattern_state> Pattern() override { return state; }
	};

	http_request request(std::string method, std::string path, std::string body = {}, bool withToken = true)
	{
		http_request r;
		r.method = std::move(method);
		const auto q = path.find('?');
		if (q != std::string::npos)
		{
			r.query = path.substr(q + 1);
			path.resize(q);
		}
		r.path = std::move(path);
		r.host = "127.0.0.1:9474";
		if (withToken)
		{
			r.authorization = std::string{"Bearer "} + patternToken;
		}
		r.body = std::move(body);
		return r;
	}

	struct pattern_api
	{
		web_api api{true, 9474, "1.0"};
		pattern_target target;

		pattern_api()
		{
			api.Register(&target, "magewell-abc", "Magewell", patternToken);
		}

		http_response operator()(const http_request& r) const { return api.Handle(r); }
	};
}

TEST(PatternApi, GetWhenIdle)
{
	pattern_api api;
	const auto r = api(request("GET", "/api/v1/filters/default/pattern", {}, false));
	ASSERT_EQ(r.status, 200) << r.body;
	EXPECT_EQ(r.body,
	          R"({"active":false,"source":null,"seq":null,"delivered_seq":null,"pattern":null,)"
	          R"("format":{"width":3840,"height":2160,"fps":60,"signal":"sdr709","range":"full","max_luminance":1000},)"
	          R"("resolve":"disabled","error":null})");
}

TEST(PatternApi, ShowStartAndStop)
{
	pattern_api api;
	auto r = api(request("PUT", "/api/v1/filters/default/pattern",
	                     R"({"rgb": [940, 940, 940], "background": [64, 64, 64], "bits": 10, "x": 0.4, "y": 0.4, "w": 0.2, "h": 0.2})"));
	ASSERT_EQ(r.status, 200) << r.body;
	EXPECT_TRUE(has(r.body, R"("active":true,"source":"http","seq":1,"delivered_seq":null)")) << r.body;
	EXPECT_TRUE(has(r.body, R"("pattern":{"rgb":[940,940,940],"background":[64,64,64],"bits":10,"x":0.4,"y":0.4,"w":0.2,"h":0.2})")) << r.body;

	r = api(request("DELETE", "/api/v1/filters/default/pattern"));
	ASSERT_EQ(r.status, 200) << r.body;
	EXPECT_TRUE(has(r.body, R"("active":false)")) << r.body;

	r = api(request("POST", "/api/v1/filters/default/pattern/start"));
	ASSERT_EQ(r.status, 200) << r.body;
	EXPECT_TRUE(has(r.body, R"("pattern":{"rgb":[512,512,512],"background":[512,512,512],"bits":10)")) << r.body;

	r = api(request("POST", "/api/v1/filters/default/pattern/stop"));
	ASSERT_EQ(r.status, 200) << r.body;
	EXPECT_FALSE(api.target.state->Status().active);
}

TEST(PatternApi, FractionsWhenBitsIsLeftOut)
{
	pattern_api api;
	const auto r = api(request("POST", "/api/v1/filters/default/pattern", R"({"rgb": [1, 0.5, 0]})"));
	ASSERT_EQ(r.status, 200) << r.body;
	const auto p = api.target.state->Showing();
	ASSERT_TRUE(p);
	EXPECT_EQ(p->bits, 16);
	EXPECT_EQ(p->rgb, (std::array<uint16_t, 3>{65535, 32768, 0}));
	EXPECT_EQ(p->background, (std::array<uint16_t, 3>{0, 0, 0}));
	EXPECT_DOUBLE_EQ(p->w, 1.0);
}

TEST(PatternApi, WritesNeedTheToken)
{
	pattern_api api;
	EXPECT_EQ(api(request("PUT", "/api/v1/filters/default/pattern", R"({"rgb":[0,0,0]})", false)).status, 401);
	EXPECT_EQ(api(request("POST", "/api/v1/filters/default/pattern/start", {}, false)).status, 401);
	EXPECT_EQ(api(request("DELETE", "/api/v1/filters/default/pattern", {}, false)).status, 401);
	EXPECT_FALSE(api.target.state->Status().active);
}

TEST(PatternApi, BadRequests)
{
	pattern_api api;
	auto bad = [&](const std::string& body, const std::string& message)
	{
		const auto r = api(request("PUT", "/api/v1/filters/default/pattern", body));
		EXPECT_EQ(r.status, 400) << body;
		EXPECT_TRUE(has(r.body, message)) << body << " -> " << r.body;
	};
	bad("true", "Send a JSON object");
	bad("{}", "rgb is required");
	bad(R"({"rgb": [1, 2]})", "rgb must be an array of 3 numbers");
	bad(R"({"rgb": [1, 2, 3], "bits": 9})", "bits must be 8, 10 or 12");
	bad(R"({"rgb": [1024, 0, 0], "bits": 10})", "rgb values must be whole numbers from 0 to 1023");
	bad(R"({"rgb": [1.5, 0, 0], "bits": 10})", "rgb values must be whole numbers");
	bad(R"({"rgb": [2, 0, 0]})", "rgb values must be from 0 to 1 when bits is not given");
	bad(R"({"rgb": [0, 0, 0], "x": 1.5})", "x must be from 0 to 1");
	bad(R"({"rgb": [0, 0, 0], "colour": 1})", "colour is not a pattern field");
	bad(R"({"rgb": [0, 0, 0], "background": "black"})", "background must be an array of 3 numbers");

	auto r = api(request("PUT", "/api/v1/filters/default/pattern?wait=soon", R"({"rgb": [0, 0, 0]})"));
	EXPECT_EQ(r.status, 400) << r.body;
	EXPECT_EQ(api(request("PATCH", "/api/v1/filters/default/pattern", R"({"rgb": [0, 0, 0]})")).status, 405);
	EXPECT_EQ(api(request("GET", "/api/v1/filters/default/pattern/start")).status, 405);
	EXPECT_EQ(api(request("POST", "/api/v1/filters/default/pattern/nope")).status, 404);
}

TEST(PatternApi, ConflictsWithAResolveSession)
{
	pattern_api api;
	api.target.state->Start(pattern_source::RESOLVE);
	auto r = api(request("PUT", "/api/v1/filters/default/pattern", R"({"rgb": [0, 0, 0]})"));
	EXPECT_EQ(r.status, 409) << r.body;
	EXPECT_TRUE(has(r.body, "in use by resolve")) << r.body;
	EXPECT_EQ(api(request("POST", "/api/v1/filters/default/pattern/start")).status, 409);
	// DELETE is a manual override
	EXPECT_EQ(api(request("DELETE", "/api/v1/filters/default/pattern")).status, 200);
	EXPECT_FALSE(api.target.state->Status().active);
}

TEST(PatternApi, WaitsForDelivery)
{
	pattern_api api;
	// a pretend pin delivering every frame
	std::atomic<bool> running{true};
	std::thread pin([&]
	{
		while (running)
		{
			const auto f = api.target.state->Current();
			if (f.active)
			{
				api.target.state->OnDelivered(f.seq);
			}
			std::this_thread::sleep_for(5ms);
		}
	});
	auto r = api(request("PUT", "/api/v1/filters/default/pattern?wait=2000", R"({"rgb": [1, 2, 3], "bits": 8})"));
	EXPECT_EQ(r.status, 200) << r.body;
	EXPECT_TRUE(has(r.body, R"("seq":1,"delivered_seq":1)")) << r.body;
	running = false;
	pin.join();

	// nothing delivering
	r = api(request("PUT", "/api/v1/filters/default/pattern?wait=50", R"({"rgb": [1, 2, 3], "bits": 8})"));
	EXPECT_EQ(r.status, 504) << r.body;
	EXPECT_TRUE(has(r.body, "not_delivered")) << r.body;
}

TEST(PatternApi, WaitingDoesNotBlockOtherRequests)
{
	pattern_api api;
	auto waiting = std::async(std::launch::async, [&]
	{
		return api(request("PUT", "/api/v1/filters/default/pattern?wait=3000", R"({"rgb": [1, 2, 3], "bits": 8})"));
	});
	ASSERT_TRUE(eventually([&] { return api.target.state->Status().active; }));
	const auto t0 = std::chrono::steady_clock::now();
	EXPECT_EQ(api(request("GET", "/api/v1/filters/default/state")).status, 200);
	EXPECT_LT(std::chrono::steady_clock::now() - t0, 1s);
	// a stop ends the wait
	api(request("DELETE", "/api/v1/filters/default/pattern"));
	EXPECT_EQ(waiting.get().status, 409);
}

TEST(PatternApi, FiltersWithoutAGenerator)
{
	struct plain_target : web_target
	{
		status_snapshot snap;
		const status_snapshot& Status() const override { return snap; }
		control_value GetControl(const control_def&) const override { return false; }
		bool SetControl(const control_def&, const control_value&) override { return true; }
		bool ControlPending(const control_def&) const override { return false; }
	} target;
	web_api api{true, 9474, "1.0"};
	api.Register(&target, "x", "X", patternToken);
	EXPECT_EQ(api.Handle(request("GET", "/api/v1/filters/x/pattern")).status, 404);
}

TEST(PatternApi, QueryValues)
{
	EXPECT_EQ(query_value("wait=100", "wait"), "100");
	EXPECT_EQ(query_value("a=1&wait=5&b", "wait"), "5");
	EXPECT_EQ(query_value("waiting=5", "wait"), std::nullopt);
	EXPECT_EQ(query_value("", "wait"), std::nullopt);
	EXPECT_EQ(query_value("wait", "wait"), "");
}

TEST(PatternApi, EnumControls)
{
	std::string error;
	const auto* def = find_control("pattern_signal");
	ASSERT_NE(def, nullptr);
	auto v = to_control_value(*def, *web_json::parse_scalar(R"("hdr10")"), error);
	ASSERT_TRUE(v);
	EXPECT_EQ(std::get<std::string>(*v), "hdr10");
	EXPECT_FALSE(to_control_value(*def, *web_json::parse_scalar(R"("hdr")"), error));
	EXPECT_EQ(error, "pattern_signal must be one of sdr709, sdr2020, hdr10, hlg");
	EXPECT_FALSE(to_control_value(*find_control("pattern_range"), *web_json::parse_scalar(R"("video")"), error));
	// a host name is an address
	EXPECT_TRUE(to_control_value(*find_control("pattern_resolve_host"), *web_json::parse_scalar(R"("calibration-pc")"), error));
	EXPECT_FALSE(to_control_value(*find_control("pattern_resolve_host"), *web_json::parse_scalar(R"("a b")"), error));
	EXPECT_FALSE(to_control_value(*find_control("pattern_width"), *web_json::parse_scalar("639"), error));
	EXPECT_FALSE(to_control_value(*find_control("pattern_fps_millihz"), *web_json::parse_scalar("23975"), error));
	EXPECT_TRUE(to_control_value(*find_control("pattern_idle_timeout_s"), *web_json::parse_scalar("0"), error));
}

TEST(PatternApi, StateDocumentHasAPatternBlock)
{
	status_snapshot snap;
	auto json = snap.ToJson("id", "name");
	EXPECT_TRUE(has(json, R"("pattern":{"active":false,"source":null,"seq":null,"delivered_seq":null,"resolve":"disabled","error":null})")) << json;
	pattern_status st;
	st.active = true;
	st.source = pattern_source::RESOLVE;
	st.seq = 7;
	st.deliveredSeq = 6;
	st.resolve = resolve_state::CONNECTED;
	snap.ReloadPattern(&st);
	json = snap.ToJson("id", "name");
	EXPECT_TRUE(has(json, R"("pattern":{"active":true,"source":"resolve","seq":7,"delivered_seq":6,"resolve":"connected","error":null})")) << json;
}
