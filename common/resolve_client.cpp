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
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "resolve_client.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

// explicit so every consumer of the common library links it, whichever build system made it
#pragma comment(lib, "ws2_32.lib")

namespace
{
	bool is_space(char c)
	{
		return c == ' ' || c == '\t' || c == '\r' || c == '\n';
	}

	std::string_view trim(std::string_view s)
	{
		while (!s.empty() && is_space(s.front()))
		{
			s.remove_prefix(1);
		}
		while (!s.empty() && is_space(s.back()))
		{
			s.remove_suffix(1);
		}
		return s;
	}

	// the attribute text of the first start tag called name, e.g. ` red="1" green="2"` for <color red="1" green="2"/>
	std::optional<std::string_view> find_tag(std::string_view xml, std::string_view name)
	{
		size_t pos = 0;
		while ((pos = xml.find('<', pos)) != std::string_view::npos)
		{
			const auto rest = xml.substr(pos + 1);
			if (rest.starts_with(name))
			{
				const auto after = rest.substr(name.size());
				if (!after.empty() && (is_space(after.front()) || after.front() == '/' || after.front() == '>'))
				{
					const auto end = after.find('>');
					if (end == std::string_view::npos)
					{
						return std::nullopt;
					}
					auto attrs = after.substr(0, end);
					if (!attrs.empty() && attrs.back() == '/')
					{
						attrs.remove_suffix(1);
					}
					return attrs;
				}
			}
			++pos;
		}
		return std::nullopt;
	}

	// the value of one attribute, nullopt if it is missing or the attributes are malformed
	std::optional<std::string_view> attribute(std::string_view attrs, std::string_view name)
	{
		size_t i = 0;
		const auto size = attrs.size();
		while (i < size)
		{
			while (i < size && is_space(attrs[i]))
			{
				++i;
			}
			const auto start = i;
			while (i < size && !is_space(attrs[i]) && attrs[i] != '=')
			{
				++i;
			}
			const auto n = attrs.substr(start, i - start);
			while (i < size && is_space(attrs[i]))
			{
				++i;
			}
			if (i >= size || attrs[i] != '=')
			{
				// an attribute without a value, skip it
				if (n.empty() && i < size)
				{
					++i;
				}
				continue;
			}
			++i;
			while (i < size && is_space(attrs[i]))
			{
				++i;
			}
			if (i >= size || (attrs[i] != '"' && attrs[i] != '\''))
			{
				return std::nullopt;
			}
			const char quote = attrs[i++];
			const auto end = attrs.find(quote, i);
			if (end == std::string_view::npos)
			{
				return std::nullopt;
			}
			if (n == name)
			{
				return attrs.substr(i, end - i);
			}
			i = end + 1;
		}
		return std::nullopt;
	}

	template <typename T>
	std::optional<T> number(std::optional<std::string_view> s)
	{
		if (!s)
		{
			return std::nullopt;
		}
		const auto v = trim(*s);
		T out{};
		const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), out);
		if (ec != std::errc{} || ptr != v.data() + v.size())
		{
			return std::nullopt;
		}
		return out;
	}

	struct colour
	{
		std::array<uint16_t, 3> rgb{};
		uint8_t bits{8};
	};

	std::optional<colour> read_colour(std::string_view attrs, uint8_t defaultBits)
	{
		colour c;
		c.bits = defaultBits;
		if (auto b = attribute(attrs, "bits"))
		{
			const auto bits = number<int>(b);
			if (!bits || *bits < 8 || *bits > 16)
			{
				return std::nullopt;
			}
			c.bits = static_cast<uint8_t>(*bits);
		}
		const auto max = (1 << c.bits) - 1;
		const std::string_view names[3]{"red", "green", "blue"};
		for (size_t i = 0; i < 3; ++i)
		{
			const auto v = number<int>(attribute(attrs, names[i]));
			if (!v || *v < 0 || *v > max)
			{
				return std::nullopt;
			}
			c.rgb[i] = static_cast<uint16_t>(*v);
		}
		return c;
	}

	std::string escape_for_log(std::string_view s)
	{
		std::string out;
		for (const char c : s.substr(0, 256))
		{
			out.push_back(c >= 0x20 && c < 0x7f ? c : '?');
		}
		return out;
	}
}

std::optional<pattern> parse_resolve(std::string_view xml)
{
	const auto colourTag = find_tag(xml, "color");
	if (!colourTag)
	{
		return std::nullopt;
	}
	const auto fg = read_colour(*colourTag, 8);
	if (!fg)
	{
		return std::nullopt;
	}
	pattern p;
	p.bits = fg->bits;
	p.rgb = fg->rgb;

	if (const auto bgTag = find_tag(xml, "background"))
	{
		const auto bg = read_colour(*bgTag, fg->bits);
		if (!bg)
		{
			return std::nullopt;
		}
		for (size_t i = 0; i < 3; ++i)
		{
			auto v = static_cast<uint32_t>(bg->rgb[i]);
			if (bg->bits != fg->bits)
			{
				const auto from = (1u << bg->bits) - 1u;
				v = static_cast<uint32_t>(std::lround(static_cast<double>(v) * p.max_value() / from));
			}
			p.background[i] = static_cast<uint16_t>(v);
		}
	}

	if (const auto geometry = find_tag(xml, "geometry"))
	{
		const auto x = number<double>(attribute(*geometry, "x"));
		const auto y = number<double>(attribute(*geometry, "y"));
		const auto w = number<double>(attribute(*geometry, "cx"));
		const auto h = number<double>(attribute(*geometry, "cy"));
		if (!x || !y || !w || !h)
		{
			return std::nullopt;
		}
		for (const auto v : {*x, *y, *w, *h})
		{
			if (!std::isfinite(v) || v < 0.0 || v > 1.0)
			{
				return std::nullopt;
			}
		}
		p.x = *x;
		p.y = *y;
		p.w = *w;
		p.h = *h;
	}
	return p;
}

resolve_client::resolve_client(pattern_state& state, log_fn log) :
	mState(state),
	mLog(std::move(log))
{
	WSADATA wsa;
	mWsaStarted = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
	mStopEvent = WSACreateEvent();
}

resolve_client::~resolve_client()
{
	Stop();
	if (mStopEvent != nullptr && mStopEvent != WSA_INVALID_EVENT)
	{
		WSACloseEvent(mStopEvent);
	}
	if (mWsaStarted)
	{
		WSACleanup();
	}
}

void resolve_client::Start(const std::string& host, uint16_t port)
{
	{
		std::lock_guard lock{mLock};
		if (mThread.joinable() && host == mHost && port == mPort)
		{
			return;
		}
	}
	Stop();
	if (!mWsaStarted || mStopEvent == nullptr || mStopEvent == WSA_INVALID_EVENT)
	{
		if (mLog)
		{
			mLog("Resolve client unavailable, Winsock did not start");
		}
		return;
	}
	mState.SetResolveState(resolve_state::CONNECTING);
	std::lock_guard lock{mLock};
	mHost = host;
	mPort = port;
	mThread = std::thread([this, host, port] { Run(host, port); });
}

void resolve_client::Stop()
{
	std::thread t;
	{
		std::lock_guard lock{mLock};
		if (!mThread.joinable())
		{
			return;
		}
		WSASetEvent(mStopEvent);
		t = std::move(mThread);
	}
	t.join();
	WSAResetEvent(mStopEvent);
	mState.SetResolveState(resolve_state::DISABLED);
}

bool resolve_client::Running() const
{
	std::lock_guard lock{mLock};
	return mThread.joinable();
}

bool resolve_client::Pause(uint32_t ms) const
{
	WSAEVENT ev = mStopEvent;
	return WSAWaitForMultipleEvents(1, &ev, FALSE, ms, FALSE) == WSA_WAIT_TIMEOUT;
}

void resolve_client::Run(std::string host, uint16_t port)
{
	constexpr uint32_t minRetryMs{1000};
	constexpr uint32_t maxRetryMs{10000};
	constexpr DWORD connectTimeoutMs{5000};
	uint32_t retryMs = minRetryMs;
	const auto portText = std::to_string(port);
	const auto address = std::format("{}:{}", host, port);
	WSAEVENT socketEvent = WSACreateEvent();
	if (socketEvent == WSA_INVALID_EVENT)
	{
		if (mLog)
		{
			mLog("Resolve client unavailable, no socket event");
		}
		return;
	}

	while (WSAWaitForMultipleEvents(1, &mStopEvent, FALSE, 0, FALSE) == WSA_WAIT_TIMEOUT)
	{
		mState.SetResolveState(resolve_state::CONNECTING);
		addrinfo hints{};
		hints.ai_family = AF_UNSPEC;
		hints.ai_socktype = SOCK_STREAM;
		hints.ai_protocol = IPPROTO_TCP;
		addrinfo* found = nullptr;
		SOCKET s = INVALID_SOCKET;
		bool stopping = false;
		if (getaddrinfo(host.c_str(), portText.c_str(), &hints, &found) == 0)
		{
			for (auto* ai = found; ai != nullptr && s == INVALID_SOCKET && !stopping; ai = ai->ai_next)
			{
				SOCKET candidate = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
				if (candidate == INVALID_SOCKET)
				{
					continue;
				}
				// makes the socket non-blocking, so the connect and every read can also wait on the stop event
				WSAResetEvent(socketEvent);
				WSAEventSelect(candidate, socketEvent, FD_CONNECT | FD_READ | FD_CLOSE);
				bool connected = false;
				if (connect(candidate, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0)
				{
					connected = true;
				}
				else if (WSAGetLastError() == WSAEWOULDBLOCK)
				{
					WSAEVENT events[2]{mStopEvent, socketEvent};
					const auto r = WSAWaitForMultipleEvents(2, events, FALSE, connectTimeoutMs, FALSE);
					if (r == WSA_WAIT_EVENT_0)
					{
						stopping = true;
					}
					else if (r == WSA_WAIT_EVENT_0 + 1)
					{
						WSANETWORKEVENTS ne{};
						if (WSAEnumNetworkEvents(candidate, socketEvent, &ne) == 0 &&
							(ne.lNetworkEvents & FD_CONNECT) != 0 && ne.iErrorCode[FD_CONNECT_BIT] == 0)
						{
							connected = true;
						}
					}
				}
				if (connected)
				{
					s = candidate;
				}
				else
				{
					closesocket(candidate);
				}
			}
			freeaddrinfo(found);
		}
		if (stopping)
		{
			break;
		}
		if (s == INVALID_SOCKET)
		{
			// the calibration software only listens while a measurement is starting, so this is normal
			if (!Pause(retryMs))
			{
				break;
			}
			retryMs = std::min(retryMs * 2, maxRetryMs);
			continue;
		}

		retryMs = minRetryMs;
		if (mLog)
		{
			mLog(std::format("Resolve connected to {}", address));
		}
		mState.SetResolveState(resolve_state::CONNECTED);
		// start now, so the reconnect and refresh rate switch happen before the first patch is measured
		if (mState.Start(pattern_source::RESOLVE) == pattern_state::result::CONFLICT && mLog)
		{
			mLog("Pattern mode is owned by another source, Resolve patterns are ignored until it stops");
		}
		Receive(static_cast<uintptr_t>(s));
		closesocket(s);
		mState.Stop(pattern_source::RESOLVE);
		if (mLog)
		{
			mLog(std::format("Resolve disconnected from {}", address));
		}
	}
	WSACloseEvent(socketEvent);
	mState.Stop(pattern_source::RESOLVE);
}

void resolve_client::Receive(uintptr_t socketHandle)
{
	const auto s = static_cast<SOCKET>(socketHandle);
	WSAEVENT socketEvent = WSACreateEvent();
	if (socketEvent == WSA_INVALID_EVENT)
	{
		return;
	}
	// the connect wait used another event, move the socket to this one
	WSAEventSelect(s, socketEvent, FD_READ | FD_CLOSE);

	std::string buffer;
	bool warnedConflict = false;
	char chunk[8192];
	bool open = true;
	while (open)
	{
		// read everything available, a read re-enables FD_READ so data that arrived before the wait is never missed
		while (true)
		{
			const int n = recv(s, chunk, sizeof(chunk), 0);
			if (n > 0)
			{
				buffer.append(chunk, static_cast<size_t>(n));
				continue;
			}
			if (n == 0 || WSAGetLastError() != WSAEWOULDBLOCK)
			{
				open = false;
			}
			break;
		}

		while (buffer.size() >= 4)
		{
			const auto* b = reinterpret_cast<const unsigned char*>(buffer.data());
			const uint32_t length = (static_cast<uint32_t>(b[0]) << 24) | (static_cast<uint32_t>(b[1]) << 16) |
				(static_cast<uint32_t>(b[2]) << 8) | static_cast<uint32_t>(b[3]);
			if (length == 0 || length > maxMessageBytes)
			{
				if (mLog)
				{
					mLog(std::format("Resolve message length {} is not valid, closing the connection", length));
				}
				open = false;
				buffer.clear();
				break;
			}
			if (buffer.size() < 4 + static_cast<size_t>(length))
			{
				break;
			}
			const std::string_view xml{buffer.data() + 4, length};
			if (const auto p = parse_resolve(xml))
			{
				if (mState.Show(*p, pattern_source::RESOLVE) == pattern_state::result::CONFLICT && !warnedConflict)
				{
					warnedConflict = true;
					if (mLog)
					{
						mLog("Pattern mode is owned by another source, Resolve patterns are ignored until it stops");
					}
				}
			}
			else if (mLog)
			{
				mLog(std::format("Ignored a Resolve message that could not be read: {}", escape_for_log(xml)));
			}
			buffer.erase(0, 4 + static_cast<size_t>(length));
		}

		if (!open)
		{
			break;
		}
		WSAEVENT events[2]{mStopEvent, socketEvent};
		const auto r = WSAWaitForMultipleEvents(2, events, FALSE, WSA_INFINITE, FALSE);
		if (r != WSA_WAIT_EVENT_0 + 1)
		{
			break;
		}
		WSANETWORKEVENTS ne{};
		WSAEnumNetworkEvents(s, socketEvent, &ne);
	}
	WSAEventSelect(s, socketEvent, 0);
	WSACloseEvent(socketEvent);
}
