/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/render/record_hashes.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "common/debug/frame_hash.h"
#include "common/render/device.h"
#include "common/render/render_device.h"

#define BOOST_TEST_DYN_LINK
#define BOOST_TEST_MODULE Rebirth record hashes
#include <boost/test/unit_test.hpp>

namespace render = dcx::render;

namespace {

constexpr render::extent target{.width = 2, .height = 2};

/* A device whose picture is one byte value, so a test knows the hash of
 * every readback: a clear sets it to 0, a draw to its texture slot.
 */
class picture_device final : public render::device
{
  public:
	std::uint8_t value{0xff};
	unsigned draws{0};
	unsigned clears{0};
	unsigned presents{0};
	unsigned textures{0};
	unsigned reads{0};
	explicit picture_device() : device{render::caps{}}
	{}
	void draw(const render::draw_call &call) override
	{
		++draws;
		value = static_cast<std::uint8_t>(call.texture.index);
	}
	void texture(render::texture_slot, const render::texture_image *) override
	{
		++textures;
	}
	void clear(render::clear_targets) override
	{
		++clears;
		value = 0;
	}
	void present() override
	{
		++presents;
		/* The back buffer holds anything after a swap. */
		value = 0x77;
	}
	void read_pixels(render::read_source, const render::read_rect &, render::pixel_format,
	                 std::span<std::uint8_t> pixels) override
	{
		++reads;
		std::ranges::fill(pixels, value);
	}
};

/* The hash of the fake's picture of one value. */
std::string hash_of(const std::uint8_t value)
{
	std::array<std::uint8_t, std::size_t{2} * 2 * 3> pixels{};
	pixels.fill(value);
	return dcx::hash_digits(dcx::frame_hash(std::as_bytes(std::span{pixels})));
}

void draw_slot(render::device &d, const std::uint32_t slot, const std::size_t vertices = 1)
{
	const std::array<render::vertex, 1> v{
	    {{.pos = {{0, 0, 0}}, .rgba = {{1, 1, 1, 1}}, .uv = {{0, 0}}}}};
	d.draw({.topology = render::topology::triangles,
	        .vertices = std::span{v}.first(vertices),
	        .texture = {slot},
	        .state = {},
	        .viewport = {.x = 0, .y = 0, .size = target},
	        .transforms = {.projection = render::ortho{}, .modelview = render::identity{}}});
}

struct hashed
{
	std::string lines;
	render::record_hash_device device;
	hashed(render::device &inner, const render::frame_range range)
	    : device{inner, range, [] { return target; },
		         [this](const std::string_view line) { lines += line; }}
	{}
};

}

/* Test that each clear, draw and present of the frames in range writes one
 * line, numbered within its frame from 0, with the picture as it is after
 * it, and that nothing is read back outside the range.
 */
BOOST_AUTO_TEST_CASE(writes_one_line_per_record_of_the_frames_in_range)
{
	picture_device inner;
	hashed h{inner, {.first = 1, .last = 2}};
	for (unsigned frame{0}; frame != 4; ++frame)
	{
		h.device.clear({.color = true, .depth = false});
		draw_slot(h.device, 5 + frame);
		h.device.present();
	}
	std::string expected;
	for (const std::uint8_t frame : {std::uint8_t{1}, std::uint8_t{2}})
	{
		const auto slot{static_cast<std::uint8_t>(5 + frame)};
		const std::string f{std::to_string(frame)};
		expected += f + " 0 " + hash_of(0) + " clear color\n" + f + " 1 " + hash_of(slot) +
		            " draw slot=" + std::to_string(slot) + " topology=2 vertices=1\n" + f + " 2 " +
		            hash_of(slot) + " present\n";
	}
	BOOST_TEST(h.lines == expected);
	BOOST_TEST(inner.draws == 4u);
	BOOST_TEST(inner.clears == 4u);
	BOOST_TEST(inner.presents == 4u);
	BOOST_TEST(inner.reads == 6u);
}

/* Test that calls a trace does not hold, a clear of nothing, a draw of no
 * vertices and a texture, are passed on without a line, so the game's lines
 * and a replay's number the same records.
 */
BOOST_AUTO_TEST_CASE(numbers_only_what_a_trace_holds)
{
	picture_device inner;
	hashed h{inner, {.first = 0, .last = 0}};
	h.device.clear({.color = false, .depth = false});
	draw_slot(h.device, 1, 0);
	h.device.texture({1}, nullptr);
	h.device.clear({.color = false, .depth = true});
	BOOST_TEST(h.lines == "0 0 " + hash_of(0) + " clear depth\n");
	BOOST_TEST(inner.clears == 2u);
	BOOST_TEST(inner.draws == 1u);
	BOOST_TEST(inner.textures == 1u);
}

/* Test that a rebound decorator passes on to the new device. */
BOOST_AUTO_TEST_CASE(rebinds_to_a_new_device)
{
	picture_device first, second;
	hashed h{first, {.first = 0, .last = 0}};
	h.device.rebind(second);
	draw_slot(h.device, 2);
	BOOST_TEST(first.draws == 0u);
	BOOST_TEST(second.draws == 1u);
}

/* Test that a range whose last frame comes before its first is refused. */
BOOST_AUTO_TEST_CASE(refuses_a_reversed_range)
{
	picture_device inner;
	BOOST_CHECK_THROW((hashed{inner, {.first = 2, .last = 1}}), std::invalid_argument);
}
