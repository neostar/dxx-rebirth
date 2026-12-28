/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * Record hashes (#68): a decorator around a render device that reads the
 * picture back after every clear and draw, and at every present, of the
 * frames in range, and writes one line each:
 * "<frame> <record> <hash as 16 hex digits> <call>\n".  The game (under the
 * recorder) and rtrace (under the replay) write the same lines for the same
 * picture, so the first line that differs names the record after which a
 * replay stops matching the game (tools/dev/r2_compare.py).  A readback per
 * draw is slow: it is off unless asked for, and asked for a few frames.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

#include "common/render/device.h"
#include "common/render/recording_device.h"
#include "common/render/render_device.h"

namespace dcx::render {

/* Takes each line as it is made; throws when it cannot keep it. */
using line_out = std::function<void(std::string_view)>;

class record_hash_device final : public device
{
	device *inner_;
	frame_range range_;
	target_size target_;
	line_out out_;
	/* The index of the frame being drawn, numbered by presents as
	 * recording_device numbers it, and of its next record.
	 */
	std::uint32_t frame_{0};
	std::uint32_t record_{0};
	std::vector<std::uint8_t> pixels_;
	[[nodiscard]]
	bool in_range() const
	{
		return frame_ >= range_.first && frame_ <= range_.last;
	}
	/* Reads the picture back and writes its line. */
	void line(std::string_view call);

  public:
	/* Throws std::invalid_argument for a range whose last frame comes
	 * before its first.
	 */
	record_hash_device(device &inner, frame_range range, target_size target, line_out out);
	/* Passes the calls from now on to inner, as recording_device::rebind. */
	void rebind(device &inner)
	{
		inner_ = &inner;
		take_caps(inner);
	}
	void draw(const draw_call &call) override;
	void texture(texture_slot slot, const texture_image *image) override;
	void clear(clear_targets targets) override;
	void present() override;
	void read_pixels(read_source source, const read_rect &rect, pixel_format format,
	                 std::span<std::uint8_t> pixels) override;
	void select_eye(eye e) override;
	void copy_region(const copy_rect &rect, bool from_left_eye) override;
};

}
