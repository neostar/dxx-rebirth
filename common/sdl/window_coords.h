/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#pragma once

#include <cmath>

#include "common/sdl/dxx-sdl.h"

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

#if SDL_MAJOR_VERSION == 3
/* The pixel `p` lands on in `window`. */
[[nodiscard]]
inline pixel_point window_to_pixels(SDL_Window *const window, const window_point p)
{
	return window_to_pixels(p, window ? SDL_GetWindowPixelDensity(window) : 0.f);
}
#endif

}
