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
#include <optional>
#include <string>
#include <utility>

#include "common/sdl/dxx-sdl.h"
#include "common/sdl/load_pump.h"
#include "common/sdl/sdl_deleter.h"
#include "common/sdl/window_state.h"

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
	/* SDL_GPU's driver name, or nullptr for SDL's choice. */
	const char *gpu_driver{nullptr};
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
	renderer chosen{renderer::gl};
	/* display_request::hidden. */
	bool hidden{false};
	/* The configured size the window was last given, in points. */
	pixel_size configured{};
	/* Why SDL_GPU was asked for and GL taken (#52), for the log. */
	std::optional<std::string> fallback_reason;
	/* Why no window was made: open_display failed. */
	std::optional<std::string> error;
	/* SDL refused the swap interval: the game runs on, so log it. */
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

/* The window size, in window coordinates, for the configured size on a
 * display of content scale `scale` (section 4): 1 on macOS, the desktop's
 * scaling on Windows and X11, whose window coordinates are pixels.  A scale
 * SDL could not report (0) counts as 1.
 */
[[nodiscard]]
inline pixel_size scaled_window_size(const pixel_size configured, const float scale)
{
	if (!(scale > 0.f))
		return configured;
	const auto scaled{[scale](const int n) {
		return static_cast<int>(std::lround(static_cast<float>(n) * scale));
	}};
	return {.width = scaled(configured.width), .height = scaled(configured.height)};
}

/* The content scale to size a window of the configured size with, on a display
 * with `usable` room for windows: `scale`, or the largest that fits, but at
 * least 1, since the player chose the configured size itself.  Size 0x0, when
 * SDL cannot say, limits nothing.
 *
 * SDL centres a new window's content, not its frame, so content as high as the
 * room would push the title bar off the top, and the game's window cannot be
 * resized.  The frame's size is known only once the window exists; an eighth
 * of the height, half of it above, holds a title bar at 150% on a 1080 pixel
 * display.
 */
[[nodiscard]]
constexpr float fitting_scale(const pixel_size configured, const float scale,
                              const pixel_size usable)
{
	if (!(scale > 1.f) || usable.width <= 0 || usable.height <= 0)
		return scale;
	const float width{static_cast<float>(usable.width) / static_cast<float>(configured.width)};
	const float height{static_cast<float>(usable.height) * 0.875f /
	                   static_cast<float>(configured.height)};
	return std::max(1.f, std::min({scale, width, height}));
}

/* The size to give a windowed game's window, in window coordinates.  `window`
 * is the window, or null before SDL makes it: the scale is then the display's
 * that SDL will open it on.
 */
template <typename Ops, typename Window>
[[nodiscard]]
pixel_size windowed_size(const pixel_size configured, const bool hidden, Window *const window,
                         Ops ops)
{
	if (hidden)
		return configured;
	return scaled_window_size(
	    configured, fitting_scale(configured, ops.content_scale(window), ops.usable_size(window)));
}

template <typename Ops>
[[nodiscard]]
display<Ops> open_display(const display_request &r, Ops ops)
{
	display<Ops> d;
	if (r.preferred == renderer::sdl_gpu)
	{
		d.gpu = ops.create_gpu_device(r.gpu_driver);
		if (d.gpu)
			d.chosen = renderer::sdl_gpu;
		else
			d.fallback_reason =
			    std::string{"no SDL_GPU device ("} + ops.last_error() + "), using OpenGL";
	}
	d.hidden = r.hidden;
	d.configured = r.size;
	d.window = ops.create_window(r.title, windowed_size(r.size, r.hidden, d.window.get(), ops),
	                             window_flags(r, d.chosen));
	if (!d.window)
	{
		d.error = std::string{"cannot create the window: "} + ops.last_error();
		return d;
	}
	if (d.chosen == renderer::sdl_gpu)
	{
		d.claim = ops.claim_window(d.gpu.get(), d.window.get());
		if (!d.claim)
			d.error = std::string{"cannot claim the window for SDL_GPU: "} + ops.last_error();
	}
	else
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
		ops.sync_window(d.window.get());
		d.state = window_state{ops.fullscreen(d.window.get())};
	}
	return d;
}

/* Make a windowed game's window the size `configured` asks for, as
 * open_display did.  It has that size on return, or the nearest the window
 * manager allows: the canvas takes its size from the window.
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
	ops.set_window_size(window, windowed_size(configured, d.hidden, window, ops));
	ops.sync_window(window);
}

/* The two templates below are how a window changes the game's canvas.  Theirs
 * is the interplay of points, pixels and SDL's events, so it is tested here;
 * the game brings `Game` (similar/arch/ogl/gr.cpp):
 *
 * - canvas_size() is the size the game draws at now.
 * - set_canvas(size) makes it draw at `size` pixels.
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
	const auto pixels{ops.window_pixels(d.window.get())};
	game.set_canvas(pixels.width > 0 && pixels.height > 0 ? pixels : configured);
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
		game.set_canvas(*reaction.resize);
		game.canvas_resized(*reaction.resize);
	}
}

/* SDL_GPU's debug mode, on as GPU validation needs (ADR 5); a release
 * build may define it false, and #50, which gives the game this device,
 * decides whether release builds do.
 */
inline constexpr bool gpu_debug_mode{true};

/* SDL's side of open_display. */
struct sdl_display_ops
{
	using gpu_device_ptr = sdl_unique_ptr<SDL_GPUDevice, SDL_DestroyGPUDevice>;
	using window_ptr = sdl_unique_ptr<SDL_Window, SDL_DestroyWindow>;
	using gl_context_ptr = sdl_unique_ptr<SDL_GLContextState, SDL_GL_DestroyContext>;
	/* A window claimed by an SDL_GPU device; destroying it releases the
	 * window from the device.
	 */
	class claim_ptr
	{
		SDL_GPUDevice *device{nullptr};
		SDL_Window *window{nullptr};

	  public:
		claim_ptr() = default;
		claim_ptr(SDL_GPUDevice *const d, SDL_Window *const w) : device{d}, window{w}
		{}
		claim_ptr(claim_ptr &&o) noexcept
		    : device{std::exchange(o.device, nullptr)}, window{std::exchange(o.window, nullptr)}
		{}
		claim_ptr &operator=(claim_ptr &&o) noexcept
		{
			std::swap(device, o.device);
			std::swap(window, o.window);
			return *this;
		}
		claim_ptr(const claim_ptr &) = delete;
		claim_ptr &operator=(const claim_ptr &) = delete;
		~claim_ptr()
		{
			if (device)
				SDL_ReleaseWindowFromGPUDevice(device, window);
		}
		explicit operator bool() const
		{
			return device != nullptr;
		}
	};

	static gpu_device_ptr create_gpu_device(const char *const driver)
	{
		return gpu_device_ptr{SDL_CreateGPUDevice(
		    SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL | SDL_GPU_SHADERFORMAT_MSL,
		    gpu_debug_mode, driver)};
	}
	static window_ptr create_window(const char *const title, const pixel_size size,
	                                const SDL_WindowFlags flags)
	{
		return window_ptr{SDL_CreateWindow(title, size.width, size.height, flags)};
	}
	static claim_ptr claim_window(SDL_GPUDevice *const device, SDL_Window *const window)
	{
		if (!SDL_ClaimWindowForGPUDevice(device, window))
			return {};
		return {device, window};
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
	/* The display's size without the taskbar, menu bar and dock, in window
	 * coordinates; 0x0 if SDL cannot say.
	 */
	static pixel_size usable_size(SDL_Window *const window)
	{
		SDL_Rect r;
		if (!SDL_GetDisplayUsableBounds(display_of(window), &r))
			return {};
		return {.width = r.w, .height = r.h};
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

/* The window's visibility for the frame pacer: visible before the window
 * exists.
 */
[[nodiscard]]
visibility gr_window_visibility();

}

#endif
