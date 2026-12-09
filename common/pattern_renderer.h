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
#ifndef PATTERN_RENDERER_HEADER
#define PATTERN_RENDERER_HEADER

#include "pattern_state.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace pattern_render
{
	/**
	 * A code value at bits as a 16-bit sample. Full range scales so the largest code value is 65535, limited (video)
	 * range shifts so e.g. 10-bit 64/940 become 4096/60160, which is how video levels carry extra precision.
	 */
	inline uint16_t to16(uint32_t v, uint8_t bits, bool fullRange)
	{
		if (bits >= 16)
		{
			return static_cast<uint16_t>(std::min(v, 65535u));
		}
		const uint32_t max = (1u << bits) - 1u;
		v = std::min(v, max);
		if (fullRange)
		{
			return static_cast<uint16_t>((v * 65535u + max / 2u) / max);
		}
		return static_cast<uint16_t>(v << (16 - bits));
	}

	// the window in pixels, [x0, x1) x [y0, y1), clamped to the frame
	struct window
	{
		int x0{0};
		int x1{0};
		int y0{0};
		int y1{0};

		bool empty() const { return x1 <= x0 || y1 <= y0; }
		bool operator==(const window&) const = default;
	};

	inline window bounds(const pattern& p, int cx, int cy)
	{
		auto edge = [](double v, int size)
		{
			if (!(v > 0.0))
			{
				return 0;
			}
			return static_cast<int>(std::min<double>(std::lround(v * size), size));
		};
		window w;
		w.x0 = edge(p.x, cx);
		w.x1 = std::max(w.x0, edge(p.x + p.w, cx));
		w.y0 = edge(p.y, cy);
		w.y1 = std::max(w.y0, edge(p.y + p.h, cy));
		return w;
	}

	/**
	 * Renders the pattern as RGB48 (16-bit R, G, B per pixel, top row first), the order r210_rgb48 writes.
	 * @param strideBytes bytes from the start of one row to the next, at least cx * 6; bytes past cx * 6 are untouched.
	 */
	inline void render_rgb48(const pattern& p, int cx, int cy, bool fullRange, uint16_t* out, size_t strideBytes)
	{
		if (cx <= 0 || cy <= 0)
		{
			return;
		}
		const std::array<uint16_t, 3> fg{
			to16(p.rgb[0], p.bits, fullRange), to16(p.rgb[1], p.bits, fullRange), to16(p.rgb[2], p.bits, fullRange)
		};
		const std::array<uint16_t, 3> bg{
			to16(p.background[0], p.bits, fullRange), to16(p.background[1], p.bits, fullRange),
			to16(p.background[2], p.bits, fullRange)
		};
		const auto win = bounds(p, cx, cy);
		const size_t rowBytes = static_cast<size_t>(cx) * 6;
		auto* base = reinterpret_cast<uint8_t*>(out);
		const uint8_t* bgRow = nullptr;
		const uint8_t* winRow = nullptr;
		for (int y = 0; y < cy; ++y)
		{
			auto* row = base + static_cast<size_t>(y) * strideBytes;
			const bool inWindow = !win.empty() && y >= win.y0 && y < win.y1;
			const uint8_t*& ref = inWindow ? winRow : bgRow;
			if (ref != nullptr)
			{
				std::memcpy(row, ref, rowBytes);
				continue;
			}
			auto* px = reinterpret_cast<uint16_t*>(row);
			for (int x = 0; x < cx; ++x)
			{
				const auto& c = inWindow && x >= win.x0 && x < win.x1 ? fg : bg;
				px[0] = c[0];
				px[1] = c[1];
				px[2] = c[2];
				px += 3;
			}
			ref = row;
		}
	}
}

#endif
