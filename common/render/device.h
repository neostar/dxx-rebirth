/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * The render device (ADR 2, GLOSSARY.md): the seam between the front end
 * and a renderer.  Its interface is draw, texture and three frame
 * operations (clear, present, read_pixels); a draw call carries everything
 * it depends on, so no state carries from one draw to the next.  Adapters:
 * GL (gl_device.h), SDL_GPU (sdlgpu_device.h: headless, clear and
 * readback so far, #24), and later recording and fake.
 */

#pragma once

#include <cstdint>
#include <span>
#include <stdexcept>

#include "common/render/caps.h"
#include "common/render/readback.h"
#include "common/render/render_device.h"

namespace dcx::render {

/* What a clear clears, of the whole target: colour to (0, 0, 0, 0), depth
 * to 1.  The game clears depth alone in mid-frame for the rear view.
 */
struct clear_targets
{
	bool color;
	bool depth;
	constexpr bool operator==(const clear_targets &) const = default;
};

/* An eye of quad-buffer stereo. */
enum class eye : std::uint8_t
{
	left,
	right,
};

/* A rectangle of the target copied to another place of it, in pixels with
 * the origin at the bottom left (as viewport).
 */
struct copy_rect
{
	std::int32_t src_x;
	std::int32_t src_y;
	std::int32_t dest_x;
	std::int32_t dest_y;
	render::extent size;
	constexpr bool operator==(const copy_rect &) const = default;
};

class device;

/* Told when the device it watches ends, for a front that keeps a pointer to
 * a device it does not own: Error() ends the program without gr_close, and
 * static objects then go in an order no owner chose.  Either may end first.
 */
class device_watcher
{
	friend class device;
	device *watched_{nullptr};
	/* The device is ending: call nothing on it. */
	virtual void device_ended() noexcept = 0;
	void leave() noexcept;

  public:
	device_watcher() = default;
	device_watcher(const device_watcher &) = delete;
	device_watcher &operator=(const device_watcher &) = delete;
	device_watcher(device_watcher &&) = delete;
	device_watcher &operator=(device_watcher &&) = delete;
	/* Watches d instead of the device watched so far.  A device has one
	 * watcher: d's earlier one hears no more of it.
	 */
	void watch(device &d) noexcept;

  protected:
	~device_watcher()
	{
		leave();
	}
};

/* All calls run on the thread that created the device.  The caps are data
 * the adapter fixes when it is created, not an entry point.
 */
class device
{
	friend class device_watcher;
	render::caps caps_;
	device_watcher *watcher_{nullptr};

  public:
	explicit device(const render::caps &c) : caps_{c}
	{}
	virtual ~device()
	{
		if (!watcher_)
			return;
		watcher_->watched_ = nullptr;
		watcher_->device_ended();
	}
	device(const device &) = delete;
	device &operator=(const device &) = delete;
	device(device &&) = delete;
	device &operator=(device &&) = delete;
	/* Draws call.  Its vertices are read during the call only.  A call
	 * with no vertices draws nothing: an adapter or a replay may skip it.
	 */
	virtual void draw(const draw_call &call) = 0;
	/* Gives slot the image, which later draws sample; a null image releases
	 * the slot.
	 */
	virtual void texture(texture_slot slot, const texture_image *image) = 0;
	virtual void clear(clear_targets targets) = 0;
	/* Shows what was drawn since the last present. */
	virtual void present() = 0;
	/* Reads rect of source into pixels, its top row first (readback.h).
	 * Throws std::length_error when pixels is not image_bytes(rect.size,
	 * format) long.
	 */
	virtual void read_pixels(read_source source, const read_rect &rect, pixel_format format,
	                         std::span<std::uint8_t> pixels) = 0;
	/* Sends the draws that follow to the eye's buffers.  Needs
	 * caps().quad_buffer_stereo; throws std::logic_error without it.
	 */
	virtual void select_eye(eye e)
	{
		(void)e;
		throw std::logic_error("device::select_eye: no quad_buffer_stereo cap");
	}
	/* Copies rect of the target; with from_left_eye, from the left eye's
	 * buffer to the right eye's.  Needs caps().copy_region (and
	 * quad_buffer_stereo for from_left_eye); throws std::logic_error without
	 * them.
	 */
	virtual void copy_region(const copy_rect &rect, bool from_left_eye)
	{
		(void)rect, (void)from_left_eye;
		throw std::logic_error("device::copy_region: no copy_region cap");
	}
	[[nodiscard]]
	const render::caps &caps() const
	{
		return caps_;
	}

  protected:
	/* For a decorator: takes the caps of from, the device it now passes
	 * its calls to.
	 */
	void take_caps(const device &from)
	{
		caps_ = from.caps_;
	}
};

inline void device_watcher::leave() noexcept
{
	if (watched_)
		watched_->watcher_ = nullptr;
	watched_ = nullptr;
}

inline void device_watcher::watch(device &d) noexcept
{
	leave();
	if (d.watcher_)
		d.watcher_->watched_ = nullptr;
	d.watcher_ = this;
	watched_ = &d;
}

}
