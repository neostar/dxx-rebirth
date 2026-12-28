/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * The front of a build without the debug harness (device_front.h): the
 * renderer itself, with no recorder in the way.
 */

#pragma once

#include <stdexcept>

#include "common/render/device.h"
#include "common/render/render_device.h"

namespace dcx::render {

/* The size of the game's screen now, for a recording's header. */
using screen_size = extent (*)();

/* Target is render::device, or an adapter's final type, which keeps the
 * front's own calls, a texture's upload and release, direct.  Draws are
 * virtual either way: they go through ogl_device's render::device.
 */
template <typename Target>
class direct_front
{
	/* Static, outside the object: GCC's lifetime dead-store elimination
	 * drops a store to a member in its object's destructor (#18), so
	 * a null stored there would not reach the destructors that run later.
	 */
	static inline Target *front{nullptr};
	/* Lets go of a device that ends before the front. */
	class ended_device_reset final : public device_watcher
	{
		void device_ended() noexcept override
		{
			front = nullptr;
		}
	};
	ended_device_reset watcher;

  public:
	direct_front() = default;
	/* Destroyed before the device (declared after it) at exit, so the
	 * texture releases that later static destructors make (the fonts')
	 * reach no device: the null is stored outside the object, and
	 * release_texture reads it without the destroyed object.
	 */
	~direct_front()
	{
		front = nullptr;
	}
	direct_front(const direct_front &) = delete;
	direct_front &operator=(const direct_front &) = delete;
	direct_front(direct_front &&) = delete;
	direct_front &operator=(direct_front &&) = delete;
	void bind(Target &inner, screen_size)
	{
		watcher.watch(inner);
		front = &inner;
	}
	/* Throws std::logic_error before the first bind. */
	[[nodiscard]]
	Target &get() const
	{
		if (!front) [[unlikely]]
			throw std::logic_error("ogl_device: no render device before gr_set_mode");
		return *front;
	}
	static void release_texture(const texture_slot slot)
	{
		if (front)
			front->texture(slot, nullptr);
	}
};

}
