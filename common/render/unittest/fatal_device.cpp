/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/render/fatal_device.h"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>

#define BOOST_TEST_DYN_LINK
#define BOOST_TEST_MODULE Rebirth fatal device
#include <boost/test/unit_test.hpp>

namespace {

namespace render = dcx::render;

/* The game's end of the run, which does not return either. */
class run_ended final : public std::runtime_error
{
  public:
	using std::runtime_error::runtime_error;
};

[[noreturn]]
void end_run(const char *const message)
{
	throw run_ended{message};
}

/* A device that counts its calls and, once broken, throws in each. */
class fake_device final : public render::device
{
	void call()
	{
		if (broken)
			throw std::runtime_error("device lost");
		++calls;
	}

  public:
	bool broken{false};
	unsigned calls{0};
	fake_device()
	    : device{{.quad_buffer_stereo = true, .copy_region = true, .sample_counts = 0b101}}
	{}
	void draw(const render::draw_call &) override
	{
		call();
	}
	void texture(render::texture_slot, const render::texture_image *) override
	{
		call();
	}
	void clear(render::clear_targets) override
	{
		call();
	}
	void present() override
	{
		call();
	}
	void read_pixels(render::read_source, const render::read_rect &, render::pixel_format,
	                 std::span<std::uint8_t> pixels) override
	{
		call();
		pixels.front() = 7;
	}
	void select_eye(render::eye) override
	{
		call();
	}
	void copy_region(const render::copy_rect &, bool) override
	{
		call();
	}
};

std::array<std::uint8_t, 3> pixel;

/* Every call the game makes to a device. */
constexpr auto every_call{std::to_array<void (*)(render::device &)>({
    [](render::device &d) { d.draw({}); },
    [](render::device &d) { d.texture({1}, nullptr); },
    [](render::device &d) { d.clear({.color = true, .depth = true}); },
    [](render::device &d) { d.present(); },
    [](render::device &d) {
	    d.read_pixels(render::read_source::drawing, {.x = 0, .y = 0, .size = {1, 1}},
		              render::pixel_format::rgb8, pixel);
    },
    [](render::device &d) { d.select_eye(render::eye::left); },
    [](render::device &d) { d.copy_region({}, false); },
})};

}

/* Test that every call reaches the device, whose caps are its own. */
BOOST_AUTO_TEST_CASE(calls_reach_the_device)
{
	render::fatal_device device{std::make_unique<fake_device>(), end_run};
	BOOST_TEST((device.caps() == device.inner().caps()));
	pixel = {};
	unsigned made{0};
	for (const auto call : every_call)
	{
		call(device);
		BOOST_TEST(device.inner().calls == ++made);
	}
	BOOST_TEST(pixel.front() == 7);
}

/* Test that a device that throws ends the run with its message, whatever the
 * call: the game catches no exception of a device.
 */
BOOST_AUTO_TEST_CASE(an_error_ends_the_run_with_its_message)
{
	render::fatal_device device{std::make_unique<fake_device>(), end_run};
	device.inner().broken = true;
	for (const auto call : every_call)
		BOOST_CHECK_EXCEPTION(call(device), run_ended, [](const run_ended &e) {
			return std::string{e.what()} == "render device: device lost";
		});
}
