/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * How the game's canvas gets its size on SDL_GPU: the device that has been
 * there since the window follows, and GL's makes a new one instead.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

#include "common/render/render_device.h"
#include "common/render/sdlgpu_device.h"

namespace dcx::render::sdlgpu {

/* Makes d draw at size with the samples per pixel the player set, or as many
 * as it can have there: a size that had to do with fewer does not cost the
 * next one its samples.  Answers why d refused the size and keeps the one it
 * had, or nothing.
 */
[[nodiscard]]
inline std::optional<std::string> fit_canvas(device &d, const extent size,
                                             const std::uint32_t configured_samples)
{
	try
	{
		if (d.resize(size) < configured_samples)
			d.set_samples(configured_samples);
		return std::nullopt;
	}
	catch (const std::runtime_error &e)
	{
		return e.what();
	}
}

}
