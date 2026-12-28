/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * What the SDL_GPU adapter asks of the window it presents to, by value
 * (docs/agents/sdl-gpu-backends.md, area 6).  SDL3 only.
 */

#pragma once

#include "common/sdl/dxx-sdl.h"

#if SDL_MAJOR_VERSION == 3
namespace dcx::render::sdlgpu {

/* Whether a present asks a window with flags for a swapchain texture: not
 * while nobody can see it.  Metal hands out no drawable when none comes
 * free within a second, SDL's Metal backend then presents nil, and Metal
 * ends the process for it (3.4.22, probed).  A hidden window
 * (SDL_WINDOW_HIDDEN) is asked: Metal gives it drawables, which hidden test
 * runs need, and SDL's Vulkan backend answers it with no texture.
 */
[[nodiscard]]
constexpr bool window_takes_frames(const SDL_WindowFlags flags)
{
	return (flags & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED)) == 0;
}

}
#endif
