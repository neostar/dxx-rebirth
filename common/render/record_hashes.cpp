/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/render/record_hashes.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "common/debug/frame_hash.h"
#include "common/render/readback.h"

namespace dcx::render {

record_hash_device::record_hash_device(device &inner, const frame_range range, target_size target,
                                       line_out out)
    : device{inner.caps()}, inner_{&inner}, range_{range}, target_{std::move(target)},
      out_{std::move(out)}
{
	if (range.last < range.first)
		throw std::invalid_argument("record_hash_device: last frame before the first");
}

void record_hash_device::line(const std::string_view call)
{
	const auto size{target_()};
	pixels_.resize(image_bytes(size, pixel_format::rgb8));
	inner_->read_pixels(read_source::drawing, {.x = 0, .y = 0, .size = size}, pixel_format::rgb8,
	                    pixels_);
	std::string text{std::to_string(frame_) + ' ' + std::to_string(record_) + ' '};
	text += hash_digits(frame_hash(std::as_bytes(std::span{pixels_})));
	text += ' ';
	text += call;
	text += '\n';
	out_(text);
	++record_;
}

void record_hash_device::draw(const draw_call &call)
{
	inner_->draw(call);
	/* A draw of no vertices may be left out of a trace (device.h). */
	if (in_range() && !call.vertices.empty())
		line("draw slot=" + std::to_string(call.texture.index) +
		     " topology=" + std::to_string(std::to_underlying(call.topology)) +
		     " vertices=" + std::to_string(call.vertices.size()));
}

void record_hash_device::texture(const texture_slot slot, const texture_image *const image)
{
	inner_->texture(slot, image);
}

void record_hash_device::clear(const clear_targets targets)
{
	inner_->clear(targets);
	if (in_range() && (targets.color || targets.depth))
		line(std::string{"clear"} + (targets.color ? " color" : "") +
		     (targets.depth ? " depth" : ""));
}

void record_hash_device::present()
{
	/* Before the present: it is the picture being drawn that is shown. */
	if (in_range())
		line("present");
	inner_->present();
	++frame_;
	record_ = 0;
}

void record_hash_device::read_pixels(const read_source source, const read_rect &rect,
                                     const pixel_format format,
                                     const std::span<std::uint8_t> pixels)
{
	inner_->read_pixels(source, rect, format, pixels);
}

void record_hash_device::select_eye(const eye e)
{
	inner_->select_eye(e);
}

void record_hash_device::copy_region(const copy_rect &rect, const bool from_left_eye)
{
	inner_->copy_region(rect, from_left_eye);
}

}
