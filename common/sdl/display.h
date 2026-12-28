/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "common/render/fatal_device.h"
#include "common/render/sdlgpu_canvas.h"
#include "common/render/sdlgpu_device.h"
#include "common/sdl/dxx-sdl.h"
#include "common/sdl/load_pump.h"
#include "common/sdl/sdl_deleter.h"
#include "common/sdl/window_coords.h"
#include "common/sdl/window_state.h"
#include "dxxsconf.h"

#if SDL_MAJOR_VERSION == 3

namespace dcx::sdl {

/* The platform module's window (docs/agents/sdl-window.md, Design): the
 * renderer is chosen before the window exists (section 2), the window is
 * made for it, and for GL the swap interval is set only once the context
 * is current, since SDL_GL_SetSwapInterval fails without one.
 */

enum class renderer : std::uint8_t
{
	gl,
	sdl_gpu,
};

struct display_request
{
	const char *title{""};
	/* The configured size of a windowed game, in points: window coordinates
	 * at content scale 1.  The game renders at the window's own pixels.
	 */
	pixel_size size{};
	renderer preferred{renderer::gl};
	/* SDL_GPU's driver name, or nullptr for SDL's choice; the environment's
	 * SDL_GPU_DRIVER beats it (SDL).
	 */
	const char *gpu_driver{nullptr};
	/* The samples per pixel wanted of SDL_GPU; GL takes its attributes. */
	std::uint32_t samples{1};
	/* What an error of the SDL_GPU device does once the game runs. */
	render::run_end gpu_failed{[](const char *) { std::terminate(); }};
	/* Borderless desktop fullscreen (section 3). */
	bool fullscreen{false};
	bool borderless{false};
	/* A harness run's window: SDL_WINDOW_HIDDEN, and exactly `size` in
	 * pixels on every display, so that frames compare between machines and
	 * with earlier runs.  The rest of a hidden run comes from the
	 * environment (section 7).
	 */
	bool hidden{false};
	bool vsync{false};
};

/* The window event an SDL event is, if the game acts on it. */
[[nodiscard]]
constexpr std::optional<window_event> window_event_of(const SDL_Event &e)
{
	switch (e.type)
	{
	case SDL_EVENT_WINDOW_SHOWN:
		return window_event::shown;
	case SDL_EVENT_WINDOW_HIDDEN:
		return window_event::hidden;
	case SDL_EVENT_WINDOW_EXPOSED:
		return window_event::exposed;
	case SDL_EVENT_WINDOW_OCCLUDED:
		return window_event::occluded;
	case SDL_EVENT_WINDOW_MINIMIZED:
		return window_event::minimized;
	case SDL_EVENT_WINDOW_RESTORED:
		return window_event::restored;
	case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
		return window_event::enter_fullscreen;
	case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
		return window_event::leave_fullscreen;
	case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
		return window_event::pixel_size_changed;
	default:
		return std::nullopt;
	}
}

/* What open_display built.  The members are declared in creation order, so
 * they are destroyed in reverse: the GL context, the window's claim, the
 * window, the GPU device.
 */
template <typename Ops>
struct display
{
	typename Ops::gpu_device_ptr gpu;
	typename Ops::window_ptr window;
	typename Ops::claim_ptr claim;
	typename Ops::gl_context_ptr gl;
	/* The present mode of the claimed window; none on GL. */
	std::optional<render::sdlgpu::present_mode> present;
	/* The VSync setting whose present mode SDL refused; the window then has
	 * VSYNC, until the setting changes.
	 */
	std::optional<bool> refused_vsync;
	renderer chosen{renderer::gl};
	/* display_request::hidden. */
	bool hidden{false};
	/* display_request::borderless. */
	bool borderless{false};
	/* The configured size the window was last given, in points. */
	pixel_size configured{};
	/* Why SDL_GPU was asked for and GL taken (#52), for the log. */
	std::optional<std::string> fallback_reason;
	/* Why no window was made: open_display failed. */
	std::optional<std::string> error;
	/* SDL refused the swap interval, or SDL_GPU's present mode: the game runs
	 * on, so log it.
	 */
	std::optional<std::string> swap_interval_error;
	window_state state{false};
	[[nodiscard]]
	explicit operator bool() const
	{
		return !error;
	}
};

[[nodiscard]]
constexpr SDL_WindowFlags window_flags(const display_request &r, const renderer chosen)
{
	SDL_WindowFlags flags{chosen == renderer::gl ? SDL_WINDOW_OPENGL : SDL_WindowFlags{0}};
	if (r.fullscreen)
		flags |= SDL_WINDOW_FULLSCREEN;
	if (r.borderless)
		flags |= SDL_WINDOW_BORDERLESS;
	/* Only macOS and Wayland read SDL_WINDOW_HIGH_PIXEL_DENSITY; without it
	 * they stretch a buffer of the window's size in points (section 4).
	 */
	flags |= r.hidden ? SDL_WINDOW_HIDDEN : SDL_WINDOW_HIGH_PIXEL_DENSITY;
	return flags;
}

/* The height of a window's frame above and below its content. */
struct frame_height
{
	int top{0};
	int bottom{0};
};

/* The size, in window coordinates, for the content of a window of the
 * configured size on a display of content scale `scale` (section 4): 1 on
 * macOS, the desktop's scaling on Windows and X11, whose window coordinates
 * are pixels.  A scale SDL could not report (0) counts as 1.  It fits `area`,
 * if there is one, both sides alike, even below the configured size: the
 * game's window cannot be resized, so its title bar has to be in reach.
 *
 * An eighth of the area's height stays free for the frame, whose size is known
 * only once the window exists.  That is an estimate: Windows' frame at 200% on
 * a 1080 pixel display takes about two thirds of it.  A borderless window has
 * no frame and may use the whole height.
 */
[[nodiscard]]
inline pixel_size fitting_size(const pixel_size configured, const float scale,
                               const std::optional<SDL_Rect> &area, const bool borderless)
{
	const auto width{static_cast<float>(configured.width)};
	const auto height{static_cast<float>(configured.height)};
	float fit{scale > 0.f ? scale : 1.f};
	if (area)
		fit = std::min({fit, static_cast<float>(area->w) / width,
		                static_cast<float>(area->h) * (borderless ? 1.f : 0.875f) / height});
	return {.width = static_cast<int>(std::lround(width * fit)),
	        .height = static_cast<int>(std::lround(height * fit))};
}

/* The size to give a windowed game's window, in window coordinates.  `window`
 * is the window, or null before SDL makes it: the display is then the one that
 * SDL will open it on.
 */
template <typename Ops, typename Window>
[[nodiscard]]
pixel_size windowed_size(const pixel_size configured, const bool hidden, const bool borderless,
                         Window *const window, Ops ops)
{
	if (hidden)
		return configured;
	return fitting_size(configured, ops.content_scale(window), ops.window_area(window), borderless);
}

/* Move a window whose content is `size` onto `area`, as far as it has to go;
 * the title bar comes first.  SDL_SyncWindow then waits for it.
 */
template <typename Ops, typename Window>
void move_onto(const SDL_Rect &area, Window *const window, const pixel_size size, Ops ops)
{
	const SDL_Point at{ops.window_position(window)};
	const frame_height frame{ops.window_frame(window)};
	const SDL_Point to{
	    .x = std::max(area.x, std::min(at.x, area.x + area.w - size.width)),
	    .y = std::max(area.y + frame.top,
		              std::min(at.y, area.y + area.h - frame.bottom - size.height)),
	};
	if (to.x != at.x || to.y != at.y)
		ops.set_window_position(window, to);
}

/* Has d's claimed window present as the VSync setting asks: d.present says
 * with which mode, d.swap_interval_error why it is not the one asked for.
 * A setting that was refused is not asked for again until another one was.
 * False when the window has lost its swapchain for good.
 */
template <typename Ops>
[[nodiscard]]
bool set_gpu_vsync(display<Ops> &d, const bool vsync, Ops ops)
{
	d.swap_interval_error.reset();
	if (d.claim && d.refused_vsync == vsync)
		return true;
	d.refused_vsync.reset();
	d.present = ops.set_gpu_vsync(*d.gpu, vsync);
	if (!d.present)
	{
		/* The window may have no swapchain now.  A new claim starts with
		 * VSYNC, which every window has, and stays there: asking again
		 * would lose the swapchain again.
		 */
		d.swap_interval_error = ops.last_error();
		d.refused_vsync = vsync;
		d.claim = {};
		d.claim = ops.claim_window(*d.gpu, d.window.get());
		d.present = render::sdlgpu::present_mode::vsync;
	}
	return static_cast<bool>(d.claim);
}

/* Claims d's window for its device and applies the VSync setting; false when
 * SDL gives the window no swapchain.
 */
template <typename Ops>
[[nodiscard]]
bool claim_for_gpu(display<Ops> &d, const bool vsync, Ops ops)
{
	d.claim = ops.claim_window(*d.gpu, d.window.get());
	return d.claim && set_gpu_vsync(d, vsync, ops);
}

/* The size to draw at in a window of `pixels`: its own, or the configured size
 * for a window without any, as a minimised one can be.
 */
[[nodiscard]]
constexpr pixel_size canvas_size_for(const pixel_size pixels, const pixel_size configured)
{
	return pixels.width > 0 && pixels.height > 0 ? pixels : configured;
}

/* Makes d's device draw at its window's size, once the window has it: at
 * startup, where there is no earlier canvas to keep; false when it cannot.
 */
template <typename Ops>
[[nodiscard]]
bool fit_first_canvas(display<Ops> &d, const display_request &r, Ops ops)
{
	ops.sync_window(d.window.get());
	return ops.fit_gpu_canvas(*d.gpu, canvas_size_for(ops.window_pixels(d.window.get()), r.size),
	                          r.samples);
}

template <typename Ops>
[[nodiscard]]
display<Ops> open_display(const display_request &r, Ops ops)
{
	display<Ops> d;
	/* What was made for SDL_GPU goes, the window too: a window is made for
	 * one renderer.
	 */
	const auto fall_back{[&](const char *const what) {
		d.fallback_reason = std::string{what} + " (" + ops.last_error() + "), using OpenGL";
		d.chosen = renderer::gl;
		d.swap_interval_error.reset();
		d.present.reset();
		d.refused_vsync.reset();
		d.claim = {};
		d.window = {};
		d.gpu = {};
	}};
	if (r.preferred == renderer::sdl_gpu)
	{
		d.chosen = renderer::sdl_gpu;
		d.gpu = ops.create_gpu_device(r);
		if (!d.gpu)
			fall_back("no SDL_GPU device");
	}
	d.hidden = r.hidden;
	d.borderless = r.borderless;
	d.configured = r.size;
	const auto size{windowed_size(r.size, d.hidden, d.borderless, d.window.get(), ops)};
	d.window = ops.create_window(r.title, size, window_flags(r, d.chosen));
	if (d.window && d.chosen == renderer::sdl_gpu)
	{
		if (!claim_for_gpu(d, r.vsync, ops))
			fall_back("cannot claim the window for SDL_GPU");
		else if (!fit_first_canvas(d, r, ops))
			fall_back("SDL_GPU cannot draw at the window's size");
		if (d.chosen == renderer::gl)
			d.window = ops.create_window(r.title, size, window_flags(r, d.chosen));
	}
	if (!d.window)
	{
		d.error = std::string{"cannot create the window: "} + ops.last_error();
		return d;
	}
	if (d.chosen == renderer::gl)
	{
		d.gl = ops.create_gl_context(d.window.get());
		if (!d.gl || !ops.make_current(d.window.get(), d.gl.get()))
			d.error = std::string{"cannot create the GL context: "} + ops.last_error();
		else if (!ops.set_swap_interval(r.vsync ? 1 : 0))
			d.swap_interval_error = ops.last_error();
	}
	if (!d.error)
	{
		/* Fullscreen is asynchronous; at startup the game waits for it
		 * so that the first mode is the fullscreen size (section 3).
		 * What SDL then reports, a hidden window's pending flag included,
		 * is where toggles start: the request may have been refused.
		 */
		const auto window{d.window.get()};
		ops.sync_window(window);
		d.state = window_state{ops.fullscreen(window)};
		/* SDL centres the content, not the frame, so the title bar can be
		 * off screen (on X11 the window manager places the window).
		 */
		if (const auto area{ops.window_area(window)}; area && !r.hidden)
		{
			if (d.state.requested_fullscreen())
				/* Leaving fullscreen then does all of it. */
				d.configured = {};
			else
			{
				move_onto(*area, window, size, ops);
				ops.sync_window(window);
			}
		}
	}
	return d;
}

/* Make a windowed game's window the size `configured` asks for, as
 * open_display did, and keep it on its display.  It has that size on return,
 * or the nearest the window manager allows: the canvas takes its size from the
 * window.
 *
 * Two windows are left alone.  One that already has this configured size:
 * after a move to a display of another content scale SDL keeps its pixels, and
 * it changes only with the resolution.  And one that is fullscreen, or asked
 * to be: it covers its display, and SDL drops the size of one that has not
 * left it yet; call this again when it leaves fullscreen.
 */
template <typename Ops>
void set_windowed_size(display<Ops> &d, const pixel_size configured, Ops ops)
{
	if (d.configured == configured)
		return;
	const auto window{d.window.get()};
	/* Cocoa drops a request to enter fullscreen that fails and sends no event
	 * (SDL_cocoawindow.m, windowDidFailToEnterFullScreen).
	 */
	if (d.state.fullscreen_unconfirmed() && ops.sync_window(window))
		d.state.end_fullscreen_request(ops.fullscreen(window));
	if (d.state.requested_fullscreen() || ops.fullscreen(window))
		return;
	d.configured = configured;
	/* Before the window grows, and may lie more on another display. */
	const auto area{ops.window_area(window)};
	const auto size{windowed_size(configured, d.hidden, d.borderless, window, ops)};
	ops.set_window_size(window, size);
	if (area && !d.hidden)
		move_onto(*area, window, size, ops);
	ops.sync_window(window);
}

/* The two templates below are how a window changes the game's canvas.  Theirs
 * is the interplay of points, pixels and SDL's events, so it is tested here;
 * the game brings `Game` (similar/arch/ogl/gr.cpp):
 *
 * - canvas_size() is the size the game draws at now.
 * - set_canvas(size) makes it draw at `size` pixels; false where the renderer
 *   cannot, and it goes on drawing at the size it had.
 * - canvas_resized(size) tells the game's windows about a size SDL sent.
 * - fullscreen_changed(fullscreen) follows a change SDL confirmed.
 *
 * `configured` is the configured resolution at the time of the call.
 */

/* Set the configured resolution: size the window, then make the canvas cover it
 * at its own pixels.  A window without any, as a minimised one can be, leaves
 * the canvas the configured size.
 */
template <typename Ops, typename Game>
void set_mode(display<Ops> &d, const pixel_size configured, Ops ops, Game &&game)
{
	set_windowed_size(d, configured, ops);
	(void)game.set_canvas(canvas_size_for(ops.window_pixels(d.window.get()), configured));
}

/* What the game does about one SDL event: nothing unless it is a window event
 * the game acts on, for its own window.  A new pixel size is the window's size
 * now, not the event's, which a burst of events makes stale
 * (docs/agents/sdl-window.md section 4): the first event of a burst sets the
 * final size, the rest find the canvas there.
 */
template <typename Ops, typename Game>
void handle_window_event(display<Ops> &d, const SDL_Event &e, const pixel_size configured, Ops ops,
                         Game &&game)
{
	const auto window{d.window.get()};
	const auto kind{window_event_of(e)};
	if (!kind || e.window.windowID != ops.window_id(window))
		return;
	const auto reaction{d.state.handle(
	    *kind, *kind == window_event::pixel_size_changed ? ops.window_pixels(window) : pixel_size{},
	    game.canvas_size())};
	if (reaction.fullscreen)
	{
		game.fullscreen_changed(*reaction.fullscreen);
		/* The resolution may have changed since the window was last windowed. */
		set_windowed_size(d, configured, ops);
	}
	if (reaction.resize)
	{
		if (game.set_canvas(*reaction.resize))
			game.canvas_resized(*reaction.resize);
	}
}

/* SDL_GPU's debug mode, on in the builds the checks run, as GPU validation
 * needs (ADR 5), and off in the ones that are played: it checks every call.
 * NDEBUG does not tell them apart, since every build.sh profile sets it.
 */
#if DXX_USE_DBG_HARNESS
inline constexpr bool gpu_debug_mode{true};
#else
inline constexpr bool gpu_debug_mode{false};
#endif

/* SDL's side of open_display. */
struct sdl_display_ops
{
	/* The game's renderer (ADR 2), which the game draws through as well. */
	using gpu_device = render::fatal_device<render::sdlgpu::device>;
	using gpu_device_ptr = std::unique_ptr<gpu_device>;
	using window_ptr = sdl_unique_ptr<SDL_Window, SDL_DestroyWindow>;
	using claim_ptr = render::sdlgpu::window_claim;
	using gl_context_ptr = sdl_unique_ptr<SDL_GLContextState, SDL_GL_DestroyContext>;

	/* Makes last_error say what e does; false. */
	static bool set_error(const std::exception &e)
	{
		// NOLINTNEXTLINE(clang-diagnostic-unsafe-buffer-usage-in-format-attr-call): a C string
		return SDL_SetError("%s", e.what());
	}
	/* Null when the device, its probe or its first targets fail. */
	static gpu_device_ptr create_gpu_device(const display_request &r)
	{
		try
		{
			return std::make_unique<gpu_device>(
			    render::sdlgpu::device::create({
			        .target = {.width = static_cast<std::uint32_t>(r.size.width),
					           .height = static_cast<std::uint32_t>(r.size.height)},
			        .debug_mode = gpu_debug_mode,
			        .driver = r.gpu_driver ? r.gpu_driver : "",
			        .samples = r.samples,
			    }),
			    r.gpu_failed);
		}
		catch (const std::exception &e)
		{
			set_error(e);
			return nullptr;
		}
	}
	static claim_ptr claim_window(const gpu_device &device, SDL_Window *const window)
	{
		return device.inner().claim(window);
	}
	/* The mode the claimed window now has; none when it may have lost its
	 * swapchain.
	 */
	static std::optional<render::sdlgpu::present_mode> set_gpu_vsync(const gpu_device &device,
	                                                                 const bool vsync)
	{
		try
		{
			return device.inner().set_vsync(vsync);
		}
		catch (const std::exception &e)
		{
			set_error(e);
			return std::nullopt;
		}
	}
	static bool fit_gpu_canvas(const gpu_device &device, const pixel_size size,
	                           const std::uint32_t samples)
	{
		const auto refused{
		    render::sdlgpu::fit_canvas(device.inner(),
			                           {.width = static_cast<std::uint32_t>(size.width),
			                            .height = static_cast<std::uint32_t>(size.height)},
			                           samples)};
		// NOLINTNEXTLINE(clang-diagnostic-unsafe-buffer-usage-in-format-attr-call): a C string
		return !refused || SDL_SetError("%s", refused->c_str());
	}
	static window_ptr create_window(const char *const title, const pixel_size size,
	                                const SDL_WindowFlags flags)
	{
		return window_ptr{SDL_CreateWindow(title, size.width, size.height, flags)};
	}
	static gl_context_ptr create_gl_context(SDL_Window *const window)
	{
		return gl_context_ptr{SDL_GL_CreateContext(window)};
	}
	static bool make_current(SDL_Window *const window, SDL_GLContextState *const context)
	{
		return SDL_GL_MakeCurrent(window, context);
	}
	static bool set_swap_interval(const int interval)
	{
		return SDL_GL_SetSwapInterval(interval);
	}
	/* The display `window` is on, or without a window the primary one, where
	 * SDL_CreateWindow puts it.
	 */
	static SDL_DisplayID display_of(SDL_Window *const window)
	{
		return window ? SDL_GetDisplayForWindow(window) : SDL_GetPrimaryDisplay();
	}
	static float content_scale(SDL_Window *const window)
	{
		return SDL_GetDisplayContentScale(display_of(window));
	}
	/* The display without the taskbar, on Windows and X11, where window
	 * coordinates are pixels and the game keeps its window on the display.
	 * Nothing on macOS and Wayland, whose windows it leaves alone.
	 */
	static std::optional<SDL_Rect> window_area(SDL_Window *const window)
	{
		const char *const driver{SDL_GetCurrentVideoDriver()};
		if (!driver || (std::string_view{driver} != "windows" && std::string_view{driver} != "x11"))
			return std::nullopt;
		SDL_Rect r;
		if (!SDL_GetDisplayUsableBounds(display_of(window), &r) || r.w <= 0 || r.h <= 0)
			return std::nullopt;
		return r;
	}
	/* Where the window's content is, its frame outside. */
	static SDL_Point window_position(SDL_Window *const window)
	{
		SDL_Point p{0, 0};
		SDL_GetWindowPosition(window, &p.x, &p.y);
		return p;
	}
	static void set_window_position(SDL_Window *const window, const SDL_Point at)
	{
		SDL_SetWindowPosition(window, at.x, at.y);
	}
	/* 0 if SDL cannot say. */
	static frame_height window_frame(SDL_Window *const window)
	{
		frame_height f;
		SDL_GetWindowBordersSize(window, &f.top, nullptr, &f.bottom, nullptr);
		return f;
	}
	/* 0x0 if SDL cannot say. */
	static pixel_size window_pixels(SDL_Window *const window)
	{
		pixel_size size;
		SDL_GetWindowSizeInPixels(window, &size.width, &size.height);
		return size;
	}
	static SDL_WindowID window_id(SDL_Window *const window)
	{
		return SDL_GetWindowID(window);
	}
	static void set_window_size(SDL_Window *const window, const pixel_size size)
	{
		SDL_SetWindowSize(window, size.width, size.height);
	}
	/* False if the window's changes were not done in SDL's time limit. */
	static bool sync_window(SDL_Window *const window)
	{
		return SDL_SyncWindow(window);
	}
	/* SDL_GetWindowFlags includes the pending flags of a hidden window
	 * (SDL_video.c, SDL_GetWindowFlags).
	 */
	static bool fullscreen(SDL_Window *const window)
	{
		return SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN;
	}
	static const char *last_error()
	{
		return SDL_GetError();
	}
};

/* One step of a long load: pumps SDL's events at most every 100 ms
 * (load_pump.h).
 */
inline void pump_during_load()
{
	static load_pump step{[] { return SDL_GetTicksNS(); }, [] { SDL_PumpEvents(); }};
	step();
}

}

namespace dcx {

/* The game's side, in similar/arch/ogl/gr.cpp.  event_poll hands it every
 * SDL window event; it keeps main_display's window_state, follows a
 * confirmed fullscreen change into CGameCfg.WindowMode and a new pixel
 * size into the canvas, then sends d_window_size_event.
 */
void gr_handle_window_event(const SDL_Event &event);

/* The SDL_GPU device the game draws through, null when the renderer is GL. */
[[nodiscard]]
sdl::sdl_display_ops::gpu_device *gr_gpu_device();

/* The canvas pixel seen at p in the game's window. */
[[nodiscard]]
sdl::pixel_point gr_canvas_point(sdl::window_point p);

/* The window's visibility for the frame pacer: visible before the window
 * exists.
 */
[[nodiscard]]
visibility gr_window_visibility();

}

#endif
