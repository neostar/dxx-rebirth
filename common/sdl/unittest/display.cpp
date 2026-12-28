/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/sdl/display.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#define BOOST_TEST_DYN_LINK
#define BOOST_TEST_MODULE Rebirth display
#include <boost/test/unit_test.hpp>

namespace {

using dcx::render::sdlgpu::present_mode;
using dcx::sdl::display_request;
using dcx::sdl::pixel_size;
using dcx::sdl::renderer;

constexpr SDL_WindowID main_window{7};

/* A fake SDL that keeps the rules open_display has to respect: the swap
 * interval needs a current GL context (SDL_video.h, SDL_GL_SetSwapInterval),
 * and an SDL_GPU device or a window can fail to come up.  Tests read what
 * the fake SDL ended up with, not the calls that got it there.
 */
struct fake_sdl
{
	bool gpu_available{true};
	/* SDL_GPU gives a window up: no swapchain format, a refused surface. */
	bool claim_possible{true};
	/* SDL fails to change a claimed window's present mode, which leaves the
	 * window without a swapchain until it is claimed again.
	 */
	bool present_mode_changes{true};
	/* The device has no memory for targets of the window's size. */
	bool canvas_possible{true};
	bool window_possible{true};
	bool swap_interval_supported{true};
	/* The window manager refuses fullscreen: SDL drops the flag by the
	 * time SDL_SyncWindow returns.
	 */
	bool fullscreen_refused{false};
	/* A change takes longer than SDL_SyncWindow waits. */
	bool sync_times_out{false};
	/* The display's content scale: 1 on macOS, 1.5 for 150% on Windows, 0 when SDL cannot say. */
	float content_scale{1.f};
	/* The display's room for windows, on Windows and X11. */
	std::optional<SDL_Rect> area{};
	/* The height of the window's frame above and below its content. */
	int frame_top{0};
	int frame_bottom{0};
	/* Pixels per point: 2 on a Retina display, 1 on Windows and X11. */
	int pixel_density{1};
	/* What SDL ended up with. */
	std::optional<SDL_WindowFlags> window_flags{};
	pixel_size window_size{};
	/* Where the window's content is. */
	SDL_Point position{};
	/* A new size or position waits for SDL_SyncWindow, as on X11. */
	std::optional<pixel_size> requested_size{};
	std::optional<SDL_Point> requested_position{};
	/* The handles alive now, by their owners. */
	int gpu_devices{0};
	int windows{0};
	int claims{0};
	bool has_swapchain{false};
	/* How often a refused present mode cost the window its swapchain. */
	int swapchains_lost{0};
	/* The size SDL_GPU draws at. */
	pixel_size gpu_canvas{};
	/* The present mode follows VSync off. */
	bool presents_at_once{false};
	bool context_current{false};
	std::optional<int> swap_interval{};
	const char *error{""};
};

/* A handle of the fake: it lives while its owner does, counted in alive. */
class fake_handle
{
	int *alive;

  public:
	explicit fake_handle(int *const count = nullptr) : alive{count}
	{
		if (alive)
			++*alive;
	}
	~fake_handle()
	{
		if (alive)
			--*alive;
	}
	fake_handle(const fake_handle &) = delete;
	fake_handle &operator=(const fake_handle &) = delete;
	fake_handle(fake_handle &&) = delete;
	fake_handle &operator=(fake_handle &&) = delete;
};

struct fake_ops
{
	fake_sdl *sdl;
	using gpu_device_ptr = std::unique_ptr<fake_handle>;
	using window_ptr = std::unique_ptr<fake_handle>;
	using claim_ptr = std::unique_ptr<fake_handle>;
	using gl_context_ptr = std::unique_ptr<fake_handle>;

	gpu_device_ptr create_gpu_device(const display_request &) const
	{
		if (!sdl->gpu_available)
		{
			sdl->error = "no supported GPU driver";
			return nullptr;
		}
		return std::make_unique<fake_handle>(&sdl->gpu_devices);
	}
	float content_scale(fake_handle *) const
	{
		return sdl->content_scale;
	}
	std::optional<SDL_Rect> window_area(fake_handle *) const
	{
		return sdl->area;
	}
	SDL_Point window_position(fake_handle *) const
	{
		return sdl->position;
	}
	dcx::sdl::frame_height window_frame(fake_handle *) const
	{
		return {.top = sdl->frame_top, .bottom = sdl->frame_bottom};
	}
	void set_window_position(fake_handle *, const SDL_Point at) const
	{
		sdl->requested_position = at;
	}
	pixel_size window_pixels(fake_handle *) const
	{
		return {sdl->window_size.width * sdl->pixel_density,
		        sdl->window_size.height * sdl->pixel_density};
	}
	SDL_WindowID window_id(fake_handle *) const
	{
		return main_window;
	}
	void set_window_size(fake_handle *, const pixel_size size) const
	{
		/* SDL drops the size of a window that is fullscreen (SDL_windowswindow.c,
		 * SDL_x11window.c).
		 */
		if (!(sdl->window_flags.value() & SDL_WINDOW_FULLSCREEN))
			sdl->requested_size = size;
	}
	window_ptr create_window(const char *, const pixel_size size, const SDL_WindowFlags flags) const
	{
		if (!sdl->window_possible)
		{
			sdl->error = "no video device";
			return nullptr;
		}
		sdl->window_flags = flags;
		sdl->window_size = size;
		if (sdl->area)
			sdl->position = {sdl->area->x + (sdl->area->w - size.width) / 2,
			                 sdl->area->y + (sdl->area->h - size.height) / 2};
		return std::make_unique<fake_handle>(&sdl->windows);
	}
	claim_ptr claim_window(fake_handle &, fake_handle *) const
	{
		/* SDL_GPU claims only a window without a graphics flag here. */
		if (sdl->window_flags.value() & SDL_WINDOW_OPENGL)
		{
			sdl->error = "window has OpenGL";
			return nullptr;
		}
		if (!sdl->claim_possible)
		{
			sdl->error = "no swapchain";
			return nullptr;
		}
		/* As render::sdlgpu::device::claim: one claim at a time. */
		if (sdl->claims != 0)
		{
			sdl->error = "claimed already";
			return nullptr;
		}
		sdl->has_swapchain = true;
		/* A claim starts with VSYNC. */
		sdl->presents_at_once = false;
		return std::make_unique<fake_handle>(&sdl->claims);
	}
	std::optional<present_mode> set_gpu_vsync(fake_handle &, const bool vsync) const
	{
		if (sdl->claims != 1)
		{
			sdl->error = "no claimed window";
			return std::nullopt;
		}
		if (!sdl->present_mode_changes)
		{
			sdl->has_swapchain = false;
			++sdl->swapchains_lost;
			sdl->error = "swapchain lost";
			return std::nullopt;
		}
		sdl->presents_at_once = !vsync;
		return vsync ? present_mode::vsync : present_mode::immediate;
	}
	bool fit_gpu_canvas(fake_handle &, const pixel_size size, std::uint32_t) const
	{
		if (!sdl->canvas_possible)
		{
			sdl->error = "no memory";
			return false;
		}
		sdl->gpu_canvas = size;
		return true;
	}
	gl_context_ptr create_gl_context(fake_handle *) const
	{
		if (!(sdl->window_flags.value() & SDL_WINDOW_OPENGL))
		{
			sdl->error = "window has no OpenGL";
			return nullptr;
		}
		sdl->context_current = true;
		return std::make_unique<fake_handle>();
	}
	bool make_current(fake_handle *, fake_handle *) const
	{
		sdl->context_current = true;
		return true;
	}
	bool set_swap_interval(const int interval) const
	{
		if (!sdl->context_current)
		{
			sdl->error = "no current context";
			return false;
		}
		if (!sdl->swap_interval_supported)
		{
			sdl->error = "unsupported";
			return false;
		}
		sdl->swap_interval = interval;
		return true;
	}
	bool sync_window(fake_handle *) const
	{
		if (sdl->sync_times_out)
			return false;
		if (sdl->fullscreen_refused)
			sdl->window_flags = sdl->window_flags.value() & ~SDL_WINDOW_FULLSCREEN;
		if (sdl->requested_size)
			sdl->window_size = sdl->requested_size.value();
		sdl->requested_size.reset();
		if (sdl->requested_position)
			sdl->position = sdl->requested_position.value();
		sdl->requested_position.reset();
		return true;
	}
	bool fullscreen(fake_handle *) const
	{
		return sdl->window_flags.value() & SDL_WINDOW_FULLSCREEN;
	}
	const char *last_error() const
	{
		return sdl->error;
	}
};

display_request gl_request()
{
	return {.title = "test", .size = {640, 480}, .vsync = true};
}

}

/* Test that a GL window gets OpenGL as its only graphics flag, every pixel of
 * its display (section 4), a current context, and the swap interval the request asks for.
 */
BOOST_AUTO_TEST_CASE(gl_window_has_its_context_and_swap_interval)
{
	fake_sdl sdl;
	const auto d{dcx::sdl::open_display(gl_request(), fake_ops{&sdl})};
	BOOST_TEST(static_cast<bool>(d));
	BOOST_TEST((d.chosen == renderer::gl));
	BOOST_TEST((sdl.window_flags ==
	            std::optional<SDL_WindowFlags>{SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY}));
	BOOST_TEST(sdl.context_current);
	BOOST_TEST((sdl.swap_interval == std::optional{1}));
	BOOST_TEST(!d.swap_interval_error.has_value());
}

/* Test that vsync off sets the swap interval to 0, not leaves it alone. */
BOOST_AUTO_TEST_CASE(vsync_off_sets_interval_zero)
{
	fake_sdl sdl;
	auto r{gl_request()};
	r.vsync = false;
	const auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST((sdl.swap_interval == std::optional{0}));
}

/* Test that a refused swap interval is reported, and the window still
 * opens: the game runs without it.
 */
BOOST_AUTO_TEST_CASE(refused_swap_interval_is_reported)
{
	fake_sdl sdl;
	sdl.swap_interval_supported = false;
	const auto d{dcx::sdl::open_display(gl_request(), fake_ops{&sdl})};
	BOOST_TEST(static_cast<bool>(d));
	BOOST_REQUIRE(d.swap_interval_error.has_value());
	BOOST_TEST(d.swap_interval_error.value() == "unsupported");
}

/* Test that a hidden request adds SDL_WINDOW_HIDDEN and gives up the pixel
 * density, so that a harness run renders the size it configures, and that
 * fullscreen and borderless add their own flags (sections 3, 4 and 7).
 */
BOOST_AUTO_TEST_CASE(request_flags_become_window_flags)
{
	fake_sdl sdl;
	auto r{gl_request()};
	r.hidden = true;
	const auto hidden{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST((sdl.window_flags ==
	            std::optional<SDL_WindowFlags>{SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN}));
	r.hidden = false;
	r.fullscreen = true;
	r.borderless = true;
	const auto full{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST((sdl.window_flags ==
	            std::optional<SDL_WindowFlags>{SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY |
	                                           SDL_WINDOW_FULLSCREEN | SDL_WINDOW_BORDERLESS}));
	BOOST_TEST(full.state.requested_fullscreen());
}

/* Test that the window opens at the configured size times the display's content
 * scale, so that it is not tiny at 200% on Windows and X11 (section 4).
 */
BOOST_AUTO_TEST_CASE(window_opens_at_the_configured_size_times_the_content_scale)
{
	const auto opened_at{[](const float scale) {
		fake_sdl sdl;
		sdl.content_scale = scale;
		const auto d{dcx::sdl::open_display(gl_request(), fake_ops{&sdl})};
		return sdl.window_size;
	}};
	BOOST_TEST((opened_at(1.f) == pixel_size{640, 480}));
	BOOST_TEST((opened_at(2.f) == pixel_size{1280, 960}));
	BOOST_TEST((opened_at(1.5f) == pixel_size{960, 720}));
	/* SDL could not tell the scale. */
	BOOST_TEST((opened_at(0.f) == pixel_size{640, 480}));
}

/* Test that a window fits its display's room, whether it opens or gets a new
 * resolution, with an eighth of the height left for its frame: 1024x768 at
 * 150% would be 1152 pixels high on a 1080 pixel display, and at 100% its
 * title bar would not fit a 1366x768 one.  Both sides give way alike.
 */
BOOST_AUTO_TEST_CASE(a_window_fits_its_display)
{
	fake_sdl sdl;
	auto r{gl_request()};
	const auto size_for{[&](const pixel_size configured) {
		r.size = configured;
		const auto opened{dcx::sdl::open_display(r, fake_ops{&sdl})};
		const auto at_opening{sdl.window_size};
		r.size = {320, 240};
		auto resized{dcx::sdl::open_display(r, fake_ops{&sdl})};
		dcx::sdl::set_windowed_size(resized, configured, fake_ops{&sdl});
		BOOST_TEST((sdl.window_size == at_opening));
		return at_opening;
	}};
	/* 1920x1080 at 150%, less the taskbar: 882 pixels of height for content. */
	sdl.content_scale = 1.5f;
	sdl.area = SDL_Rect{0, 0, 1920, 1008};
	BOOST_TEST((size_for({1024, 768}) == pixel_size{1176, 882}));
	BOOST_TEST((size_for({1920, 1080}) == pixel_size{1568, 882}));
	/* A wide one is held by the width. */
	BOOST_TEST((size_for({1600, 400}) == pixel_size{1920, 480}));
	BOOST_TEST((size_for({640, 480}) == pixel_size{960, 720}));
	/* 1366x768 at 100%, or at a scale SDL cannot tell. */
	sdl.area = SDL_Rect{0, 0, 1366, 728};
	for (const float scale : {1.f, 0.f})
	{
		sdl.content_scale = scale;
		BOOST_TEST((size_for({1024, 768}) == pixel_size{849, 637}));
		BOOST_TEST((size_for({640, 480}) == pixel_size{640, 480}));
	}
	/* macOS and Wayland windows are left alone. */
	sdl.area.reset();
	BOOST_TEST((size_for({1920, 1080}) == pixel_size{1920, 1080}));
}

/* Test that a borderless window, which has no frame to leave room for, can
 * have the whole usable height, both when it opens and when it is resized.
 */
BOOST_AUTO_TEST_CASE(a_borderless_window_fills_the_usable_area)
{
	fake_sdl sdl;
	sdl.area = SDL_Rect{0, 0, 1920, 1080};
	auto r{gl_request()};
	r.borderless = true;
	r.size = {1920, 1080};
	(void)dcx::sdl::open_display(r, fake_ops{&sdl});
	BOOST_TEST((sdl.window_size == pixel_size{1920, 1080}));
	r.size = {640, 480};
	auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	dcx::sdl::set_windowed_size(d, {1920, 1080}, fake_ops{&sdl});
	BOOST_TEST((sdl.window_size == pixel_size{1920, 1080}));
	/* A taskbar of 40 pixels still shrinks it. */
	sdl.area = SDL_Rect{0, 0, 1920, 1040};
	dcx::sdl::set_windowed_size(d, {1600, 1200}, fake_ops{&sdl});
	BOOST_TEST((sdl.window_size == pixel_size{1387, 1040}));
}

/* Test that a window grown by a new resolution moves back onto its display, as
 * far as it has to, frame included, and that one that fits stays put.  The
 * display is the right one of two, its taskbar at the top.
 */
BOOST_AUTO_TEST_CASE(a_grown_window_moves_onto_its_display)
{
	fake_sdl sdl;
	sdl.content_scale = 1.5f;
	sdl.area = SDL_Rect{1920, 72, 1920, 1008};
	sdl.frame_top = 47;
	sdl.frame_bottom = 12;
	auto d{dcx::sdl::open_display(gl_request(), fake_ops{&sdl})};
	/* 960x720, in the middle. */
	BOOST_TEST(sdl.position.x == 2400);
	BOOST_TEST(sdl.position.y == 216);
	dcx::sdl::set_windowed_size(d, {800, 480}, fake_ops{&sdl});
	BOOST_TEST(sdl.position.x == 2400);
	BOOST_TEST(sdl.position.y == 216);
	/* 1568x882: right edge at 3840, and 12 pixels of frame above 1080. */
	dcx::sdl::set_windowed_size(d, {1280, 720}, fake_ops{&sdl});
	BOOST_TEST(sdl.position.x == 3840 - 1568);
	BOOST_TEST(sdl.position.y == 1080 - 12 - 882);
	/* The player had moved it beyond the other edges. */
	sdl.position = {1000, 0};
	dcx::sdl::set_windowed_size(d, {640, 480}, fake_ops{&sdl});
	BOOST_TEST(sdl.position.x == 1920);
	BOOST_TEST(sdl.position.y == 72 + 47);
}

/* Test that a new window whose title bar SDL put off screen, by centring the
 * content, moves down, and that one opened fullscreen does so on leaving it.
 */
BOOST_AUTO_TEST_CASE(a_new_window_shows_its_title_bar)
{
	fake_sdl sdl;
	/* 1920x1080 at 200%: 861 pixels of height for content. */
	sdl.content_scale = 2.f;
	sdl.area = SDL_Rect{0, 0, 1920, 984};
	sdl.frame_top = 70;
	sdl.frame_bottom = 16;
	auto r{gl_request()};
	const auto windowed{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST(sdl.position.y == 70);
	r.fullscreen = true;
	auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST(sdl.position.y == 61);
	sdl.window_flags = SDL_WINDOW_OPENGL;
	(void)d.state.handle(dcx::sdl::window_event::leave_fullscreen, {}, {});
	dcx::sdl::set_windowed_size(d, r.size, fake_ops{&sdl});
	BOOST_TEST(sdl.position.y == 70);
}

/* Test that a hidden window has the configured size on every display: its
 * frames stay comparable between machines.
 */
BOOST_AUTO_TEST_CASE(hidden_window_ignores_the_content_scale)
{
	fake_sdl sdl;
	sdl.content_scale = 2.f;
	sdl.area = SDL_Rect{0, 0, 320, 240};
	auto r{gl_request()};
	r.hidden = true;
	auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST((sdl.window_size == pixel_size{640, 480}));
	dcx::sdl::set_windowed_size(d, {800, 600}, fake_ops{&sdl});
	BOOST_TEST((sdl.window_size == pixel_size{800, 600}));
}

/* Test that a new resolution resizes the window as opening it does, and has
 * done so on return, since the canvas then takes the window's size.
 */
BOOST_AUTO_TEST_CASE(a_new_resolution_resizes_the_window)
{
	fake_sdl sdl;
	sdl.content_scale = 2.f;
	auto d{dcx::sdl::open_display(gl_request(), fake_ops{&sdl})};
	dcx::sdl::set_windowed_size(d, {800, 600}, fake_ops{&sdl});
	BOOST_TEST((sdl.window_size == pixel_size{1600, 1200}));
}

/* Test that a new resolution leaves a fullscreen window alone: it covers the
 * display, and gets the new size when it leaves fullscreen.
 */
BOOST_AUTO_TEST_CASE(a_new_resolution_leaves_a_fullscreen_window_alone)
{
	fake_sdl sdl;
	auto r{gl_request()};
	r.fullscreen = true;
	auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	sdl.window_size = {1920, 1080};
	dcx::sdl::set_windowed_size(d, {800, 600}, fake_ops{&sdl});
	BOOST_TEST((sdl.window_size == pixel_size{1920, 1080}));
	sdl.window_flags = SDL_WINDOW_OPENGL;
	(void)d.state.handle(dcx::sdl::window_event::leave_fullscreen, {}, {});
	dcx::sdl::set_windowed_size(d, {800, 600}, fake_ops{&sdl});
	BOOST_TEST((sdl.window_size == pixel_size{800, 600}));
}

/* Test that the window's fullscreen state starts as SDL has it after the
 * sync, not as the request asked: a toggle then asks for a real change.
 */
BOOST_AUTO_TEST_CASE(fullscreen_starts_as_sdl_has_it)
{
	fake_sdl sdl;
	sdl.fullscreen_refused = true;
	auto r{gl_request()};
	r.fullscreen = true;
	const auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST(!d.state.requested_fullscreen());
}

/* Test that SDL_GPU, when a device comes up, claims a window made without
 * a graphics flag and gets no GL context (section 2).
 */
BOOST_AUTO_TEST_CASE(sdl_gpu_claims_a_window_without_graphics_flag)
{
	fake_sdl sdl;
	auto r{gl_request()};
	r.preferred = renderer::sdl_gpu;
	const auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST(static_cast<bool>(d));
	BOOST_TEST((d.chosen == renderer::sdl_gpu));
	BOOST_TEST((sdl.window_flags == std::optional<SDL_WindowFlags>{SDL_WINDOW_HIGH_PIXEL_DENSITY}));
	BOOST_TEST(sdl.gpu_devices == 1);
	BOOST_TEST(sdl.claims == 1);
	BOOST_TEST(!sdl.context_current);
	BOOST_TEST(!d.fallback_reason.has_value());
}

/* Test that the VSync setting reaches the claimed window, on and off. */
BOOST_AUTO_TEST_CASE(sdl_gpu_presents_as_the_vsync_setting_asks)
{
	for (const bool vsync : {false, true})
	{
		fake_sdl sdl;
		auto r{gl_request()};
		r.preferred = renderer::sdl_gpu;
		r.vsync = vsync;
		const auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
		BOOST_TEST(sdl.presents_at_once == !vsync);
		BOOST_TEST(!d.swap_interval_error.has_value());
	}
}

/* Test that a window that lost its swapchain with the VSync setting is
 * claimed again, and the game runs on SDL_GPU with the reason reported.
 */
BOOST_AUTO_TEST_CASE(a_lost_swapchain_is_claimed_again)
{
	fake_sdl sdl;
	sdl.present_mode_changes = false;
	auto r{gl_request()};
	r.preferred = renderer::sdl_gpu;
	r.vsync = false;
	const auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST(static_cast<bool>(d));
	BOOST_TEST((d.chosen == renderer::sdl_gpu));
	BOOST_TEST(sdl.has_swapchain);
	BOOST_TEST(sdl.claims == 1);
	BOOST_REQUIRE(d.swap_interval_error.has_value());
	BOOST_TEST(d.swap_interval_error.value() == "swapchain lost");
}

/* Test that the menu's VSync setting changes the present mode of the running
 * game's window, both ways, and that the display knows the mode.
 */
BOOST_AUTO_TEST_CASE(the_vsync_setting_changes_a_claimed_window)
{
	fake_sdl sdl;
	auto r{gl_request()};
	r.preferred = renderer::sdl_gpu;
	auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST((d.present == std::optional{present_mode::vsync}));
	for (const bool vsync : {false, true})
	{
		BOOST_TEST(dcx::sdl::set_gpu_vsync(d, vsync, fake_ops{&sdl}));
		BOOST_TEST(sdl.presents_at_once == !vsync);
		BOOST_TEST(
		    (d.present == std::optional{vsync ? present_mode::vsync : present_mode::immediate}));
		BOOST_TEST(sdl.claims == 1);
	}
}

/* Test that a window that loses its swapchain with the menu's setting is
 * claimed again and then presents with VSYNC, whatever mode it had, and that
 * a later change that works leaves no error behind.
 */
BOOST_AUTO_TEST_CASE(a_swapchain_the_menu_lost_is_claimed_again)
{
	fake_sdl sdl;
	auto r{gl_request()};
	r.preferred = renderer::sdl_gpu;
	r.vsync = false;
	auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	sdl.present_mode_changes = false;
	BOOST_TEST(dcx::sdl::set_gpu_vsync(d, true, fake_ops{&sdl}));
	BOOST_TEST(sdl.has_swapchain);
	BOOST_TEST((d.present == std::optional{present_mode::vsync}));
	BOOST_TEST(!sdl.presents_at_once);
	BOOST_REQUIRE(d.swap_interval_error.has_value());
	BOOST_TEST(d.swap_interval_error.value() == "swapchain lost");
	sdl.present_mode_changes = true;
	BOOST_TEST(dcx::sdl::set_gpu_vsync(d, false, fake_ops{&sdl}));
	BOOST_TEST(!d.swap_interval_error.has_value());
	sdl.present_mode_changes = false;
	sdl.claim_possible = false;
	BOOST_TEST(!dcx::sdl::set_gpu_vsync(d, true, fake_ops{&sdl}));
}

/* Test that a setting SDL refused is not asked for again at the next close of
 * the menu, which would lose the swapchain again, and that it is once the
 * player has changed the setting in between.
 */
BOOST_AUTO_TEST_CASE(a_refused_vsync_setting_loses_the_swapchain_once)
{
	fake_sdl sdl;
	auto r{gl_request()};
	r.preferred = renderer::sdl_gpu;
	auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	sdl.present_mode_changes = false;
	BOOST_TEST(dcx::sdl::set_gpu_vsync(d, false, fake_ops{&sdl}));
	BOOST_TEST(d.swap_interval_error.has_value());
	BOOST_TEST(dcx::sdl::set_gpu_vsync(d, false, fake_ops{&sdl}));
	BOOST_TEST(sdl.swapchains_lost == 1);
	BOOST_TEST(sdl.claims == 1);
	BOOST_TEST((d.present == std::optional{present_mode::vsync}));
	BOOST_TEST(!d.swap_interval_error.has_value());
	sdl.present_mode_changes = true;
	BOOST_TEST(dcx::sdl::set_gpu_vsync(d, true, fake_ops{&sdl}));
	BOOST_TEST(dcx::sdl::set_gpu_vsync(d, false, fake_ops{&sdl}));
	BOOST_TEST((d.present == std::optional{present_mode::immediate}));
}

/* Test that a window SDL_GPU cannot claim is replaced by one for GL: device
 * and first window are gone, and the reason is there for the log.
 */
BOOST_AUTO_TEST_CASE(a_refused_claim_falls_back_to_gl_with_a_new_window)
{
	fake_sdl sdl;
	sdl.claim_possible = false;
	auto r{gl_request()};
	r.preferred = renderer::sdl_gpu;
	const auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST(static_cast<bool>(d));
	BOOST_TEST((d.chosen == renderer::gl));
	BOOST_TEST(!d.gpu);
	BOOST_TEST(!d.claim);
	BOOST_TEST(!d.present.has_value());
	BOOST_TEST(sdl.gpu_devices == 0);
	BOOST_TEST(sdl.windows == 1);
	BOOST_TEST((sdl.window_flags ==
	            std::optional<SDL_WindowFlags>{SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY}));
	BOOST_TEST(sdl.context_current);
	BOOST_TEST((sdl.swap_interval == std::optional{1}));
	BOOST_REQUIRE(d.fallback_reason.has_value());
	BOOST_TEST(d.fallback_reason.value().contains("no swapchain"));
}

/* Test that SDL_GPU draws at the window's pixels from the start, which are not
 * the size the device was made for.
 */
BOOST_AUTO_TEST_CASE(sdl_gpu_starts_at_the_windows_pixels)
{
	fake_sdl sdl{.pixel_density = 2};
	auto r{gl_request()};
	r.preferred = renderer::sdl_gpu;
	const auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST((d.chosen == renderer::sdl_gpu));
	BOOST_TEST((sdl.gpu_canvas == pixel_size{1280, 960}));
}

/* Test that a device that cannot draw at the window's size leaves the game to
 * GL, as a refused claim does: there is no canvas to keep yet.
 */
BOOST_AUTO_TEST_CASE(a_refused_first_canvas_falls_back_to_gl_with_a_new_window)
{
	fake_sdl sdl;
	sdl.canvas_possible = false;
	auto r{gl_request()};
	r.preferred = renderer::sdl_gpu;
	const auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST(static_cast<bool>(d));
	BOOST_TEST((d.chosen == renderer::gl));
	BOOST_TEST(sdl.claims == 0);
	BOOST_TEST(sdl.gpu_devices == 0);
	BOOST_TEST(sdl.windows == 1);
	BOOST_TEST((sdl.window_flags ==
	            std::optional<SDL_WindowFlags>{SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY}));
	BOOST_TEST(sdl.context_current);
	BOOST_REQUIRE(d.fallback_reason.has_value());
	BOOST_TEST(d.fallback_reason.value().contains("no memory"));
	BOOST_TEST(!d.present.has_value());
}

/* Test that without an SDL_GPU device the window opens on GL, with the
 * device's error in the logged reason (#52).
 */
BOOST_AUTO_TEST_CASE(no_gpu_device_falls_back_to_gl_with_reason)
{
	fake_sdl sdl;
	sdl.gpu_available = false;
	auto r{gl_request()};
	r.preferred = renderer::sdl_gpu;
	const auto d{dcx::sdl::open_display(r, fake_ops{&sdl})};
	BOOST_TEST(static_cast<bool>(d));
	BOOST_TEST((d.chosen == renderer::gl));
	BOOST_TEST((sdl.window_flags ==
	            std::optional<SDL_WindowFlags>{SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY}));
	BOOST_TEST((sdl.swap_interval == std::optional{1}));
	BOOST_REQUIRE(d.fallback_reason.has_value());
	BOOST_TEST(d.fallback_reason.value().find("no supported GPU driver") != std::string::npos);
}

/* Test that a window SDL cannot create fails the open, with SDL's error. */
BOOST_AUTO_TEST_CASE(no_window_fails_with_sdl_error)
{
	fake_sdl sdl;
	sdl.window_possible = false;
	const auto d{dcx::sdl::open_display(gl_request(), fake_ops{&sdl})};
	BOOST_TEST(!static_cast<bool>(d));
	BOOST_REQUIRE(d.error.has_value());
	BOOST_TEST(d.error.value().find("no video device") != std::string::npos);
	BOOST_TEST(!sdl.context_current);
}

/* Test that the SDL events the game acts on translate, and others do not. */
BOOST_AUTO_TEST_CASE(sdl_window_events_translate)
{
	using dcx::sdl::window_event;
	SDL_Event e{};
	e.type = SDL_EVENT_WINDOW_OCCLUDED;
	BOOST_TEST((dcx::sdl::window_event_of(e) == std::optional{window_event::occluded}));
	e.type = SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
	BOOST_TEST((dcx::sdl::window_event_of(e) == std::optional{window_event::pixel_size_changed}));
	e.type = SDL_EVENT_WINDOW_MOVED;
	BOOST_TEST(!dcx::sdl::window_event_of(e).has_value());
}

namespace {

/* The game as the window's events change it. */
struct fake_game
{
	pixel_size canvas{};
	/* The sizes the game's windows were told. */
	std::vector<pixel_size> told;
	std::optional<bool> fullscreen;
	/* The renderer has no memory for a new size. */
	bool refuses_sizes{false};

	pixel_size canvas_size() const
	{
		return canvas;
	}
	bool set_canvas(const pixel_size size)
	{
		if (refuses_sizes)
			return false;
		canvas = size;
		return true;
	}
	void canvas_resized(const pixel_size size)
	{
		told.push_back(size);
	}
	void fullscreen_changed(const bool now)
	{
		fullscreen = now;
	}
};

/* A game in a window on a display of density 2 and content scale 1 (a Mac's
 * Retina display) unless a test says otherwise, with its first canvas.
 */
struct running_game
{
	fake_sdl sdl;
	pixel_size configured{640, 480};
	fake_game game;
	dcx::sdl::display<fake_ops> display;

	explicit running_game(const fake_sdl &initial = {.pixel_density = 2})
	    : sdl{initial}, display{dcx::sdl::open_display(gl_request(), fake_ops{&sdl})}
	{
		set_mode(configured);
	}
	void send(const SDL_EventType type, const SDL_WindowID id = main_window)
	{
		SDL_Event e{};
		e.type = type;
		e.window.windowID = id;
		/* A size no window here has: the event's own size is stale. */
		e.window.data1 = 123;
		e.window.data2 = 45;
		dcx::sdl::handle_window_event(display, e, configured, fake_ops{&sdl}, game);
	}
	void set_mode(const pixel_size size)
	{
		configured = size;
		dcx::sdl::set_mode(display, configured, fake_ops{&sdl}, game);
	}
	/* The player's toggle, which SDL takes and has not answered yet. */
	void request_fullscreen_toggle()
	{
		display.state.toggle_fullscreen([](bool) { return true; });
	}
	/* The window covers its display, or gets back the size it had, and SDL says so. */
	void confirm_fullscreen(const bool on)
	{
		static constexpr pixel_size display_points{1920, 1080};
		if (on)
			windowed_size = std::exchange(sdl.window_size, display_points);
		else
			sdl.window_size = windowed_size;
		sdl.window_flags = on ? sdl.window_flags.value() | SDL_WINDOW_FULLSCREEN
		                      : sdl.window_flags.value() & ~SDL_WINDOW_FULLSCREEN;
		send(on ? SDL_EVENT_WINDOW_ENTER_FULLSCREEN : SDL_EVENT_WINDOW_LEAVE_FULLSCREEN);
		send(SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED);
	}

  private:
	pixel_size windowed_size{};
};

}

/* Test that another window's events change nothing: the game reacts only
 * to its own window.
 */
BOOST_AUTO_TEST_CASE(another_windows_events_are_ignored)
{
	running_game g;
	g.send(SDL_EVENT_WINDOW_OCCLUDED, main_window + 1);
	BOOST_TEST((g.display.state.vis() == dcx::visibility::visible));
	g.send(SDL_EVENT_WINDOW_OCCLUDED);
	BOOST_TEST((g.display.state.vis() == dcx::visibility::hidden));
}

/* Test that the canvas covers the window at its pixels from the start and that
 * size events, however many, leave the window at the configured size in points.
 */
BOOST_AUTO_TEST_CASE(size_events_leave_a_dense_window_and_its_canvas_alone)
{
	running_game g;
	for (int i{0}; i < 3; ++i)
	{
		g.send(SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED);
		BOOST_TEST((g.sdl.window_size == pixel_size{640, 480}));
		BOOST_TEST((g.game.canvas == pixel_size{1280, 960}));
	}
	BOOST_TEST(g.game.told.empty());
}

/* Test that a new resolution is the window's size in points and the canvas its
 * pixels, before SDL's events of it arrive and after.
 */
BOOST_AUTO_TEST_CASE(a_new_resolution_sets_window_and_canvas)
{
	running_game g;
	g.set_mode({800, 600});
	BOOST_TEST((g.sdl.window_size == pixel_size{800, 600}));
	BOOST_TEST((g.game.canvas == pixel_size{1600, 1200}));
	g.send(SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED);
	BOOST_TEST((g.sdl.window_size == pixel_size{800, 600}));
	BOOST_TEST((g.game.canvas == pixel_size{1600, 1200}));
}

/* Test that a move to a display of another density changes the canvas only, to
 * the window's pixels now and not the event's, and tells the game once however
 * many events the move brings.
 */
BOOST_AUTO_TEST_CASE(another_density_changes_the_canvas_once)
{
	running_game g;
	g.sdl.pixel_density = 1;
	g.send(SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED);
	g.send(SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED);
	BOOST_TEST((g.sdl.window_size == pixel_size{640, 480}));
	BOOST_TEST((g.game.canvas == pixel_size{640, 480}));
	BOOST_TEST((g.game.told == std::vector<pixel_size>{{640, 480}}));
}

/* Test that the game's windows hear nothing of a size its renderer refused,
 * and that the game follows the next size it can have.
 */
BOOST_AUTO_TEST_CASE(a_refused_size_leaves_the_game_at_the_one_it_has)
{
	running_game g;
	g.game.refuses_sizes = true;
	g.sdl.pixel_density = 3;
	g.send(SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED);
	BOOST_TEST((g.game.canvas == pixel_size{1280, 960}));
	BOOST_TEST(g.game.told.empty());
	g.game.refuses_sizes = false;
	g.send(SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED);
	BOOST_TEST((g.game.told == std::vector<pixel_size>{{1920, 1440}}));
}

/* Test that a window without pixels, as a minimised one can be, leaves the
 * canvas the configured size.
 */
BOOST_AUTO_TEST_CASE(a_window_without_pixels_gets_the_configured_canvas)
{
	running_game g;
	g.sdl.pixel_density = 0;
	g.set_mode({800, 600});
	BOOST_TEST((g.game.canvas == pixel_size{800, 600}));
}

/* Test fullscreen and back at density 2: the canvas is the display's pixels,
 * then the window's, whose size is the resolution chosen in fullscreen.
 */
BOOST_AUTO_TEST_CASE(leaving_fullscreen_applies_the_resolution_chosen_there)
{
	running_game g;
	g.request_fullscreen_toggle();
	g.confirm_fullscreen(true);
	BOOST_TEST((g.game.fullscreen == std::optional{true}));
	BOOST_TEST((g.game.canvas == pixel_size{3840, 2160}));
	g.set_mode({800, 600});
	BOOST_TEST((g.sdl.window_size == pixel_size{1920, 1080}));
	BOOST_TEST((g.game.canvas == pixel_size{3840, 2160}));
	g.request_fullscreen_toggle();
	g.confirm_fullscreen(false);
	BOOST_TEST((g.game.fullscreen == std::optional{false}));
	BOOST_TEST((g.sdl.window_size == pixel_size{800, 600}));
	BOOST_TEST((g.game.canvas == pixel_size{1600, 1200}));
}

/* Test that a resolution chosen after SDL dropped a fullscreen request without
 * an event, as Cocoa does when entering fails, still applies.
 */
BOOST_AUTO_TEST_CASE(a_new_resolution_applies_after_a_dropped_fullscreen_request)
{
	running_game g;
	g.request_fullscreen_toggle();
	g.set_mode({800, 600});
	BOOST_TEST((g.sdl.window_size == pixel_size{800, 600}));
	BOOST_TEST((g.game.canvas == pixel_size{1600, 1200}));
}

/* Test that a resolution chosen while SDL is still entering fullscreen leaves
 * the window alone, and applies once it is left.
 */
BOOST_AUTO_TEST_CASE(a_new_resolution_waits_for_a_slow_fullscreen_request)
{
	running_game g;
	g.request_fullscreen_toggle();
	g.sdl.sync_times_out = true;
	g.set_mode({800, 600});
	BOOST_TEST((g.sdl.window_size == pixel_size{640, 480}));
	BOOST_TEST(!g.sdl.requested_size.has_value());
	g.sdl.sync_times_out = false;
	g.confirm_fullscreen(true);
	g.confirm_fullscreen(false);
	BOOST_TEST((g.sdl.window_size == pixel_size{800, 600}));
}

/* Test that a resolution chosen while SDL is still leaving fullscreen, when it
 * drops a new size, applies once the window is windowed.
 */
BOOST_AUTO_TEST_CASE(a_new_resolution_waits_for_a_slow_leave)
{
	running_game g;
	g.request_fullscreen_toggle();
	g.confirm_fullscreen(true);
	g.request_fullscreen_toggle();
	g.sdl.sync_times_out = true;
	g.set_mode({800, 600});
	BOOST_TEST((g.sdl.window_size == pixel_size{1920, 1080}));
	g.sdl.sync_times_out = false;
	g.confirm_fullscreen(false);
	BOOST_TEST((g.sdl.window_size == pixel_size{800, 600}));
	BOOST_TEST((g.game.canvas == pixel_size{1600, 1200}));
}

/* Test that the canvas covers a window smaller than the configured size, and
 * that setting the mode or a size event leaves both as they are.
 */
BOOST_AUTO_TEST_CASE(the_canvas_covers_a_window_smaller_than_configured)
{
	running_game g{{.area = SDL_Rect{0, 0, 1366, 728}}};
	for (int i{0}; i < 2; ++i)
	{
		g.set_mode({1024, 768});
		g.send(SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED);
		BOOST_TEST((g.sdl.window_size == pixel_size{849, 637}));
		BOOST_TEST((g.game.canvas == pixel_size{849, 637}));
	}
}

/* Test that a request SDL carried out by the time a resolution is chosen, its
 * event still in the queue, leaves the window alone and is reported to the
 * game when the event comes.
 */
BOOST_AUTO_TEST_CASE(a_fullscreen_change_still_in_the_queue_is_reported)
{
	running_game g;
	g.request_fullscreen_toggle();
	g.sdl.window_flags = g.sdl.window_flags.value() | SDL_WINDOW_FULLSCREEN;
	g.set_mode({800, 600});
	BOOST_TEST((g.sdl.window_size == pixel_size{640, 480}));
	BOOST_TEST(!g.game.fullscreen.has_value());
	g.send(SDL_EVENT_WINDOW_ENTER_FULLSCREEN);
	BOOST_TEST((g.game.fullscreen == std::optional{true}));
}

/* Test that setting the mode again, as closing the graphics menu does, leaves
 * a window alone that was moved to a display of another content scale: SDL
 * kept its size there, and so does the game until the resolution changes.
 */
BOOST_AUTO_TEST_CASE(the_same_resolution_keeps_the_size_after_a_move)
{
	running_game g{{.content_scale = 1.f}};
	g.sdl.content_scale = 1.5f;
	g.set_mode({640, 480});
	BOOST_TEST((g.sdl.window_size == pixel_size{640, 480}));
	g.set_mode({800, 600});
	BOOST_TEST((g.sdl.window_size == pixel_size{1200, 900}));
}
