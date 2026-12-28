/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#pragma once

#include <cmath>

#include "common/sdl/window_state.h"

namespace dcx::sdl {

/* A point in window coordinates, as SDL3 reports the cursor: between two whole ones on a window
 * with more than one pixel to each.
 */
struct window_point
{
	float x;
	float y;
};

/* A pixel of a window. */
struct pixel_point
{
	int x;
	int y;
	constexpr bool operator==(const pixel_point &) const = default;
};

/* The pixel a point in window coordinates lands on, in a window of pixel
 * density `density` (pixels per window coordinate,
 * SDL_GetWindowPixelDensity; docs/agents/sdl-window.md section 4).  SDL
 * reports mouse positions in window coordinates, while the menus hit-test
 * canvases in pixels.  A density SDL could not report (0) counts as 1.  A
 * point left of or above the window is outside it, never on its first pixel.
 */
[[nodiscard]]
inline pixel_point window_to_pixels(const window_point p, const float density)
{
	const float scale{density > 0.f ? density : 1.f};
	return {.x = static_cast<int>(std::floor(p.x * scale)),
	        .y = static_cast<int>(std::floor(p.y * scale))};
}

/* What a window shows: a canvas, stretched over the window's pixels where the
 * sizes differ, as SDL_GPU shows one whose new size it refused.
 */
struct canvas_view
{
	/* The window's pixels per window coordinate. */
	float density{0.f};
	pixel_size window{};
	pixel_size canvas{};
};

/* The pixel of the canvas seen at a point in window coordinates. */
[[nodiscard]]
inline pixel_point window_to_canvas(const window_point p, const canvas_view &v)
{
	if (v.canvas == v.window || v.window.width <= 0 || v.window.height <= 0)
		return window_to_pixels(p, v.density);
	const auto stretched{[](const float at, const int canvas, const int window) {
		return at * static_cast<float>(canvas) / static_cast<float>(window);
	}};
	return window_to_pixels({.x = stretched(p.x, v.canvas.width, v.window.width),
	                         .y = stretched(p.y, v.canvas.height, v.window.height)},
	                        v.density);
}

}
