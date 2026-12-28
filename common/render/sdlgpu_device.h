/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * The SDL_GPU adapter of the render device (ADR 2): it draws into an
 * offscreen R8G8B8A8_UNORM colour target with D32_FLOAT depth, which
 * read_pixels reads (#24), and present shows the picture in the window the
 * device holds a claim on (#50), or nowhere without one.  Draws go through
 * the frame record and the GPU command seam (sdlgpu_frame.h).  Design:
 * docs/agents/sdl-gpu-backends.md.
 *
 * SDL's video subsystem must be initialised: SDL_CreateGPUDevice needs it,
 * though a device needs no window.  On macOS that makes the process a
 * foreground app; a tool or test sets SDL's background-app hint in its own
 * main(), never here, since the game is a foreground app (check.sh's
 * gpu_gate).  SDL3 only.
 */

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>

#include "common/render/device.h"
#include "common/render/sdlgpu_frame.h"
#include "common/render/sdlgpu_probe.h"

struct SDL_GPUDevice;
struct SDL_Window;

namespace dcx::render::sdlgpu {

/* The device's configuration; nothing is read from the environment, but
 * SDL itself lets SDL_GPU_DRIVER beat driver.
 */
struct config
{
	render::extent target{};
	/* SDL's GPU debug mode: on unless asked off, as SDL's own property is.
	 * Tests and checks keep it on and run under tools/dev/gpu-validate.sh,
	 * which fails a run without the `sdlgpu: debug mode on` line the device
	 * logs; the game opts out explicitly.
	 */
	bool debug_mode{true};
	/* SDL's driver name (metal, vulkan, direct3d12); empty for SDL's order:
	 * Metal, D3D12, Vulkan.
	 */
	std::string driver;
	/* Test surface: what a colour clear writes.  Zero by default, device.h's
	 * (0, 0, 0, 0), which the game keeps; tests pick an asymmetric colour so
	 * a channel swap or a missed clear shows.
	 */
	std::array<std::uint8_t, 4> clear_rgba{};
	/* Asked of every sampler, clamped to 16 by the probe. */
	float anisotropy{max_anisotropy_limit};
	/* Test surface: SDL's enable_depth_clip in every pipeline, which breaks
	 * the exact transform model (ADR 2's depth pairing rule): geometry
	 * nearer than about twice the near plane is clipped.  The game keeps
	 * it false, depth clamp.
	 */
	bool depth_clip{false};
	/* The samples wanted per pixel; the device takes what set_samples would
	 * and says which it took (device::samples).
	 */
	std::uint32_t samples{1};
	/* Test surface: a true answer fails the making of targets of that size
	 * and sample count, as missing video memory does.
	 */
	std::function<bool(render::extent, std::uint32_t)> refuse_targets{};
	/* Test surface: the same, once the colour targets are made. */
	std::function<bool(render::extent, std::uint32_t)> refuse_depth{};
	/* Test surface: a true answer fails the submit of what was recorded, as
	 * a lost device does.
	 */
	std::function<bool()> refuse_submit{};
};

/* Live SDL_GPU objects of each kind: textures (the targets), buffers
 * (transfer buffers too), samplers, graphics pipelines and shaders (alive
 * only while the pipeline set is built); and releases of a kind with none
 * alive, a double release, which a test expects none of.
 */
struct resource_counts
{
	std::size_t textures{0};
	std::size_t buffers{0};
	std::size_t samplers{0};
	std::size_t pipelines{0};
	std::size_t shaders{0};
	std::size_t bad_releases{0};
	constexpr bool operator==(const resource_counts &) const = default;
};

/* Test and measurement surface: counts every object the device creates and
 * releases.  Shared, so that a test reads it after the device is gone (the
 * resource-leak gate, #56).
 */
class resource_ledger
{
	std::array<std::size_t, 5> live_{};
	std::array<std::size_t, 5> created_{};
	std::size_t flushes_{0};
	std::size_t bad_releases_{0};

  public:
	enum class kind : std::uint8_t
	{
		texture,
		buffer,
		sampler,
		pipeline,
		shader,
	};
	void created(const kind k)
	{
		++live_.at(std::to_underlying(k));
		++created_.at(std::to_underlying(k));
	}
	/* How many objects of kind k were ever created, released or not: a
	 * test reads the difference over a run, to see that the run made none
	 * (#36: a movie frame is no new texture).
	 */
	[[nodiscard]]
	std::size_t created_count(const kind k) const
	{
		return created_.at(std::to_underlying(k));
	}
	void flushed() noexcept
	{
		++flushes_;
	}
	/* How many times the recorded frame was encoded and its command buffer
	 * submitted: a present is one, and a read_pixels of the drawing or a
	 * texture change under a recorded draw adds one.  A test reads that a
	 * movie frame adds none besides its present (#36).
	 */
	[[nodiscard]]
	std::size_t flush_count() const
	{
		return flushes_;
	}
	/* A release of a kind with none alive counts as bad, not as a wrap. */
	void released(const kind k) noexcept
	{
		const auto i{std::to_underlying(k)};
		if (i >= live_.size() || live_[i] == 0)
			++bad_releases_;
		else
			--live_[i];
	}
	[[nodiscard]]
	resource_counts counts() const
	{
		return {.textures = live_[0],
		        .buffers = live_[1],
		        .samplers = live_[2],
		        .pipelines = live_[3],
		        .shaders = live_[4],
		        .bad_releases = bad_releases_};
	}
};

/* A window claimed by a device (device::claim): what present draws into it
 * with.
 */
struct claimed_window;

struct claim_releaser
{
	std::weak_ptr<claimed_window> window;
	void operator()(const claimed_window *) const;
};

/* The owner of a window's claim, empty when the claim failed.  Its end
 * releases the window from the device, which is headless again; so does the
 * device's own end, after which the claim's does nothing.  Either comes
 * before the window's.
 */
using window_claim = std::unique_ptr<claimed_window, claim_releaser>;

class device final : public render::device
{
	struct state;
	std::unique_ptr<state> state_;
	/* Lets create() alone construct a device, through std::make_unique. */
	class passkey
	{
		friend class device;
		passkey() = default;
	};

  public:
	device(passkey, const device_caps &probed, std::unique_ptr<state> s);
	/* Creates the device, probes it, builds its targets, samplers and
	 * pipeline set.  Throws std::runtime_error, naming SDL's error or the
	 * probe's failure, when any of them cannot be had; what was made by then
	 * is released.
	 */
	[[nodiscard]]
	static std::unique_ptr<device> create(const config &c);
	~device() override;
	device(const device &) = delete;
	device &operator=(const device &) = delete;
	device(device &&) = delete;
	device &operator=(device &&) = delete;

	/* Records the call for the next flush (present, or a readback of the
	 * image being drawn).  Throws what frame::draw throws.
	 */
	void draw(const draw_call &call) override;
	/* Gives slot image, uploaded at the next flush; first flushes a
	 * recorded draw that samples the slot's earlier image.  The image's
	 * pixels upload as RGBA8, as GL samples them: an RGB image with alpha
	 * 255, a luminance image as a grey of its red, an intensity image as
	 * its red in all four channels; no format is quantized (ADR 2).  A
	 * texture whose sampler reads mipmaps also gets GL's (mipmaps.h,
	 * mip_levels_of).  Throws std::invalid_argument on texture_slot::none.
	 *
	 * A null image releases the slot and flushes nothing: draws already
	 * recorded still sample its texture.  The texture stays as a spare,
	 * which the slot's next image takes back when its size and mip levels
	 * match (a movie's frame, ogl_ubitblt_i: upload, draw, release, each
	 * frame, one texture, #36), and present destroys a spare no image
	 * took back in a whole frame, so a movie's end frees it one frame
	 * later.  Spares count as live in the ledger until then.
	 */
	void texture(texture_slot slot, const texture_image *image) override;

	void clear(clear_targets targets) override;
	/* Ends the frame: read_source::presented is now this picture.  With a
	 * claimed window it is also drawn over the window's whole swapchain
	 * texture, whose size may differ from the target's; the call may then
	 * wait for the display.  Minimised or occluded, or where SDL answers
	 * with no texture, the window's frame is skipped without an error, once
	 * the GPU is idle: it waits for no display, so the caller paces itself.
	 * On Metal SDL answers so after waiting a second for a drawable, by our
	 * patch of 3.4.22 (toolchain.pins); without it the process ends.  Throws
	 * std::runtime_error when SDL fails; what was recorded is lost when the
	 * submit does.
	 */
	void present() override;
	/* Reads rect of the target: zero outside it (readback.h).  Throws
	 * std::length_error on a buffer of the wrong size, std::runtime_error
	 * when SDL fails, releasing what the readback made.
	 */
	void read_pixels(read_source source, const read_rect &rect, pixel_format format,
	                 std::span<std::uint8_t> pixels) override;

	/* Makes the targets size: what was recorded is submitted, the slots keep
	 * their textures, the drawing starts at the clear colour and presented
	 * reads zero until the next present.  The size the device has changes
	 * nothing.  Where the targets cannot be made with the samples per pixel
	 * the device has, it takes the next lower count they can be made with.
	 * Returns the count the device now has, which set_samples can raise
	 * again.  Throws std::runtime_error when size has no pixels or its
	 * targets cannot be made with 1 sample either, leaving the device as it
	 * was; or when a submit fails, which loses what was recorded.
	 */
	std::uint32_t resize(render::extent size);
	/* Makes the targets and the pipeline set for wanted samples per pixel,
	 * as resize does: for choose_samples' answer or, where that cannot be
	 * made, for the next lower count the device supports.  Returns the count
	 * the device now has; the one it had when none could be made, with the
	 * targets and pipelines it had, but without what was recorded where a
	 * submit failed.  The count the device has changes nothing.
	 */
	std::uint32_t set_samples(std::uint32_t wanted);

	/* Claims w, which present then shows each picture in, until the claim
	 * ends.  The claim is empty when SDL refuses the window, its pipeline
	 * cannot be built or the device holds a claim already; SDL_GetError says
	 * why, and the device goes on as it was.
	 */
	[[nodiscard]]
	window_claim claim(SDL_Window *w);
	/* Presents to the claimed window as the VSync setting asks
	 * (choose_present_mode) and returns the mode it now has; a claim starts
	 * with VSYNC.  A change waits for the GPU.  Throws std::logic_error
	 * without a claimed window, std::runtime_error when SDL fails, which may
	 * leave the window without a swapchain: end the claim and claim again.
	 */
	present_mode set_vsync(bool vsync, macos_immediate m = macos_immediate::refuse);
	/* The presents since the device was made that drew into a window, and
	 * those that skipped it for want of a texture.
	 */
	struct window_frame_counts
	{
		std::size_t drawn;
		std::size_t skipped;
	};
	[[nodiscard]]
	window_frame_counts window_frames() const;
	/* Test surface, since a swapchain texture cannot be read: what present
	 * draws into one of size for the claimed window, as RGB8, top row
	 * first.  Throws std::logic_error without a claimed window and
	 * std::length_error on a buffer of the wrong size.
	 */
	void read_window_image(render::extent size, std::span<std::uint8_t> pixels);

	/* Test and measurement surface: what the probe found, the ledger, and
	 * M6's time.
	 */
	[[nodiscard]]
	const device_caps &probed() const;
	[[nodiscard]]
	std::shared_ptr<const resource_ledger> ledger() const;
	/* The slots that hold an image. */
	[[nodiscard]]
	std::size_t texture_count() const;
	/* The samples per pixel of the targets and pipelines. */
	[[nodiscard]]
	std::uint32_t samples() const;
	/* M6: how long the current pipeline set took to build, shaders
	 * included.
	 */
	[[nodiscard]]
	std::chrono::nanoseconds pipeline_build_time() const;
	/* The draws since the device was made whose viewport reached past the
	 * target: clamped to it, or dropped with no pixel of it inside (#37).
	 */
	[[nodiscard]]
	frame::fixes viewport_fixes() const;
	/* Test surface: SDL's device, which this one owns. */
	[[nodiscard]]
	SDL_GPUDevice *gpu() const;
	/* The driver SDL chose: metal, vulkan or direct3d12. */
	[[nodiscard]]
	std::string driver() const;
	/* The transfer ring's and the vertex buffer's sizes in bytes, 0 before
	 * the first frame with vertices.
	 */
	struct buffer_sizes
	{
		std::size_t transfer;
		std::size_t vertices;
		constexpr bool operator==(const buffer_sizes &) const = default;
	};
	[[nodiscard]]
	buffer_sizes upload_buffer_sizes() const;
};

}
