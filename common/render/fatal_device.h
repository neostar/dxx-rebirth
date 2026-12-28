/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * A device whose errors end the run.  The game calls its render device from
 * everywhere and catches none of its exceptions, so one that got out would
 * end the process without a word: each call here hands the error to the
 * game's own end of the run (UserError) instead.
 */

#pragma once

#include <concepts>
#include <cstdint>
#include <exception>
#include <memory>
#include <span>
#include <string>
#include <utility>

#include "common/render/device.h"

namespace dcx::render {

/* Ends the run with the message; does not return. */
using run_end = void (*)(const char *message);

template <std::derived_from<device> Inner>
class fatal_device final : public device
{
	std::unique_ptr<Inner> inner_;
	run_end end_;

	template <typename F>
	void guarded(F &&call)
	{
		try
		{
			std::forward<F>(call)();
		}
		catch (const std::exception &e)
		{
			end_((std::string{"render device: "} + e.what()).c_str());
		}
	}

  public:
	/* Takes inner, which may not be null. */
	fatal_device(std::unique_ptr<Inner> inner, const run_end end)
	    : device{inner->caps()}, inner_{std::move(inner)}, end_{end}
	{}
	/* The device itself, for the calls that are not render::device's, whose
	 * errors are their caller's.
	 */
	[[nodiscard]]
	Inner &inner() const
	{
		return *inner_;
	}
	void draw(const draw_call &call) override
	{
		guarded([&] { inner_->draw(call); });
	}
	void texture(const texture_slot slot, const texture_image *const image) override
	{
		guarded([&] { inner_->texture(slot, image); });
	}
	void clear(const clear_targets targets) override
	{
		guarded([&] { inner_->clear(targets); });
	}
	void present() override
	{
		guarded([&] { inner_->present(); });
	}
	void read_pixels(const read_source source, const read_rect &rect, const pixel_format format,
	                 const std::span<std::uint8_t> pixels) override
	{
		guarded([&] { inner_->read_pixels(source, rect, format, pixels); });
	}
	void select_eye(const eye e) override
	{
		guarded([&] { inner_->select_eye(e); });
	}
	void copy_region(const copy_rect &rect, const bool from_left_eye) override
	{
		guarded([&] { inner_->copy_region(rect, from_left_eye); });
	}
};

}
