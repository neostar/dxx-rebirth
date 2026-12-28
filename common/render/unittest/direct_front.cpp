/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/render/direct_front.h"

#include <cstdint>
#include <memory>
#include <set>
#include <span>
#include <stdexcept>

#include "common/render/caps.h"
#include "common/render/device.h"
#include "common/render/readback.h"
#include "common/render/render_device.h"

#define BOOST_TEST_DYN_LINK
#define BOOST_TEST_MODULE Rebirth direct_front
#include <boost/test/unit_test.hpp>

namespace render = dcx::render;

namespace {

/* A renderer that is not GL: it keeps which slots hold a texture. */
class fake_device final : public render::device
{
  public:
	std::set<std::uint32_t> loaded{};
	explicit fake_device(const std::set<std::uint32_t> &slots)
	    : device{render::caps{}}, loaded{slots}
	{}
	void draw(const render::draw_call &) override
	{}
	void texture(const render::texture_slot slot, const render::texture_image *const image) override
	{
		if (image)
			loaded.insert(slot.index);
		else
			loaded.erase(slot.index);
	}
	void clear(render::clear_targets) override
	{}
	void present() override
	{}
	void read_pixels(render::read_source, const render::read_rect &, render::pixel_format,
	                 std::span<std::uint8_t>) override
	{}
};

/* What the front end of an SDL3 build draws through. */
using any_front = render::direct_front<render::device>;

render::extent no_size()
{
	return {};
}

}

/* Test that a front draws through whichever renderer it was bound to last,
 * and releases a texture on that one alone.
 */
BOOST_AUTO_TEST_CASE(front_follows_the_last_bind)
{
	fake_device first{{1, 2}}, second{{1, 2}};
	any_front front;
	front.bind(first, no_size);
	BOOST_TEST(&front.get() == &first);
	front.bind(second, no_size);
	BOOST_TEST(&front.get() == &second);
	front.release_texture({2});
	BOOST_TEST((first.loaded == std::set<std::uint32_t>{1, 2}));
	BOOST_TEST((second.loaded == std::set<std::uint32_t>{1}));
}

/* Test that before the first bind there is no device to draw through, and
 * releasing a texture does nothing.
 */
BOOST_AUTO_TEST_CASE(unbound_front_has_no_device)
{
	const any_front front;
	BOOST_CHECK_THROW((void)front.get(), std::logic_error);
	front.release_texture({1});
}

/* Test that a release after the front is gone, as the fonts' static
 * destructors make at exit, reaches no device.
 */
BOOST_AUTO_TEST_CASE(release_after_the_front_reaches_no_device)
{
	fake_device device{{1}};
	{
		any_front front;
		front.bind(device, no_size);
	}
	any_front::release_texture({1});
	BOOST_TEST((device.loaded == std::set<std::uint32_t>{1}));
}

/* Test that a front lets go of a device that ends before it, as the display's
 * may at exit: no draw and no release reaches it any more, and the front
 * can be bound again.
 */
BOOST_AUTO_TEST_CASE(front_lets_go_of_a_device_that_ends)
{
	any_front front;
	{
		fake_device device{{1}};
		front.bind(device, no_size);
	}
	BOOST_CHECK_THROW((void)front.get(), std::logic_error);
	front.release_texture({1});
	fake_device next{{1}};
	front.bind(next, no_size);
	front.release_texture({1});
	BOOST_TEST(next.loaded.empty());
}

/* Test that the end of a device the front has left for another one changes
 * nothing, as when a mode change replaces GL's device.
 */
BOOST_AUTO_TEST_CASE(front_keeps_its_device_when_an_earlier_one_ends)
{
	any_front front;
	fake_device next{{1}};
	{
		fake_device first{{1}};
		front.bind(first, no_size);
		front.bind(next, no_size);
	}
	BOOST_TEST(&front.get() == &next);
}

/* Test that a device may end after its front, the other order of exit. */
BOOST_AUTO_TEST_CASE(a_device_may_outlive_its_front)
{
	const auto device{std::make_unique<fake_device>(std::set<std::uint32_t>{1})};
	{
		any_front front;
		front.bind(*device, no_size);
	}
	const any_front next;
	BOOST_CHECK_THROW((void)next.get(), std::logic_error);
}
