/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * How many draws of a replay had their viewport clamped to the target, or
 * were dropped with no pixel inside it (#37): the SDL_GPU adapter logs the
 * first of each only.  A decorator around the replayed device, which counts
 * by the adapter's own rule, a frame of its own per draw.  SDL3 only.
 */

#pragma once

#include <cstdint>
#include <span>

#include "common/render/device.h"
#include "common/render/render_device.h"
#include "common/render/sdlgpu_frame.h"

namespace dcx::render::rtrace {

class viewport_count_device final : public device
{
	device &inner_;
	extent target_;
	sdlgpu::frame::fixes fixes_{.clamped = 0, .dropped = 0};

  public:
	viewport_count_device(device &inner, const extent target)
	    : device{inner.caps()}, inner_{inner}, target_{target}
	{}
	[[nodiscard]]
	sdlgpu::frame::fixes fixes() const
	{
		return fixes_;
	}
	void draw(const draw_call &call) override
	{
		inner_.draw(call);
		/* The texture changes neither the vertices nor the viewport, and the
		 * frame of this draw holds none.
		 */
		draw_call untextured{call};
		untextured.texture = texture_slot::none;
		sdlgpu::frame one{target_};
		one.draw(untextured);
		const auto f{one.viewport_fixes()};
		fixes_.clamped += f.clamped;
		fixes_.dropped += f.dropped;
	}
	void texture(const texture_slot slot, const texture_image *const image) override
	{
		inner_.texture(slot, image);
	}
	void clear(const clear_targets targets) override
	{
		inner_.clear(targets);
	}
	void present() override
	{
		inner_.present();
	}
	void read_pixels(const read_source source, const read_rect &rect, const pixel_format format,
	                 const std::span<std::uint8_t> pixels) override
	{
		inner_.read_pixels(source, rect, format, pixels);
	}
	void select_eye(const eye e) override
	{
		inner_.select_eye(e);
	}
	void copy_region(const copy_rect &rect, const bool from_left_eye) override
	{
		inner_.copy_region(rect, from_left_eye);
	}
};

}
