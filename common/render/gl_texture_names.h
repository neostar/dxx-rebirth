/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * The GL adapter's texture names (gl_device.h): which GL texture each
 * texture slot holds.  It holds no GL type, so what it keeps is tested
 * without a GL context; the adapter makes and deletes the names.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

#include "common/render/render_device.h"

namespace dcx::render::gl {

/* A table by slot index, not a map: the front end asks for a name on every
 * textured draw, and its slots are few and start at 1 (texture_slots.h).
 */
class texture_names
{
	/* 0 for a slot that holds none. */
	std::vector<std::uint32_t> names_;

  public:
	/* The last slot that can hold a name, far above the front end's last. */
	static constexpr std::uint32_t max_slot{(1u << 20u) - 1};
	/* The name slot holds, 0 when it holds none. */
	[[nodiscard]]
	std::uint32_t find(const texture_slot slot) const
	{
		return slot.index < names_.size() ? names_[slot.index] : 0;
	}
	/* Gives slot name, or takes its name away for 0, and returns the name
	 * it held before, 0 when none.  Throws std::length_error for a name
	 * given to a slot past max_slot.
	 */
	std::uint32_t exchange(const texture_slot slot, const std::uint32_t name)
	{
		if (slot.index >= names_.size())
		{
			if (name == 0)
				return 0;
			if (slot.index > max_slot)
				throw std::length_error("texture_names::exchange: a slot past max_slot");
			names_.resize(std::size_t{slot.index} + 1);
		}
		return std::exchange(names_[slot.index], name);
	}
	/* How many slots hold a name. */
	[[nodiscard]]
	std::size_t size() const
	{
		return names_.size() - static_cast<std::size_t>(std::ranges::count(names_, 0u));
	}
	/* Takes every name of from, which is left with none: a new adapter for
	 * the same GL context keeps the textures of the one it replaces.
	 * Throws std::logic_error when this already holds names.
	 */
	void take(texture_names &from)
	{
		if (size() != 0)
			throw std::logic_error("texture_names::take: names would be lost");
		names_ = std::move(from.names_);
		from.names_.clear();
	}
};

}
