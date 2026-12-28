/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * The SDL_GPU device's tests on a real GPU (#24): a headless device clears
 * its offscreen target and reads it back.  A GPU program (ADR 5): it runs
 * only through tools/dev/gpu-validate.sh, which fails it on any validation
 * message, from check.sh's gpu_tests step (tools/dev/gpu-programs).  Its
 * main() keeps the process a background app; the device never does that.
 */

#include "common/render/sdlgpu_device.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/render/ambient.h"
#include "common/render/device.h"
#include "common/render/frame_setup.h"
#include "common/render/line_quads.h"
#include "common/render/readback.h"
#include "common/render/render_device.h"
#include "common/render/replay.h"
#include "common/render/rtrace/lines_colours.h"
#include "common/render/rtrace/lines_coverage.h"
#include "common/render/rtrace/sample_trace.h"
#include "common/render/sdlgpu_canvas.h"
#include "common/render/sdlgpu_clears.h"
#include "common/render/sdlgpu_window.h"
#include "common/render/trace.h"
#include "common/render/unittest/pixel_counts.h"
#include "common/sdl/dxx-sdl.h"
#include "common/sdl/sdl_deleter.h"

#ifdef SDL_PLATFORM_MACOS
#include <objc/runtime.h>
#endif

#define BOOST_TEST_DYN_LINK
#define BOOST_TEST_NO_MAIN
#define BOOST_TEST_MODULE Rebirth sdlgpu device
#include <boost/test/unit_test.hpp>

namespace render = dcx::render;
namespace sdlgpu = dcx::render::sdlgpu;
using dcx::render::unittest::pixels_mostly;

namespace {

/* SDL_CreateGPUDevice needs the video subsystem (spike #55, K1), though no
 * window is made; one per test, so each test starts from a fresh SDL.
 */
struct video_fixture
{
	video_fixture()
	{
		if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
			throw std::runtime_error(SDL_GetError());
	}
	~video_fixture()
	{
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
	}
	video_fixture(const video_fixture &) = delete;
	video_fixture &operator=(const video_fixture &) = delete;
	video_fixture(video_fixture &&) = delete;
	video_fixture &operator=(video_fixture &&) = delete;
};

/* The live allocations SDL has made, its buffers and command buffers of
 * every backend included (a cycled buffer's copies too): the ledger counts
 * only the handles the device holds.  Counted from main() on.
 */
std::atomic<std::int64_t> live_allocations{0};
SDL_malloc_func original_malloc;
SDL_calloc_func original_calloc;
SDL_realloc_func original_realloc;
SDL_free_func original_free;

extern "C" {
void *SDLCALL counted_malloc(const std::size_t size)
{
	void *const p{original_malloc(size)};
	live_allocations += p != nullptr;
	return p;
}
void *SDLCALL counted_calloc(const std::size_t count, const std::size_t size)
{
	void *const p{original_calloc(count, size)};
	live_allocations += p != nullptr;
	return p;
}
void *SDLCALL counted_realloc(void *const old, const std::size_t size)
{
	void *const p{original_realloc(old, size)};
	live_allocations += old == nullptr && p != nullptr;
	return p;
}
void SDLCALL counted_free(void *const p)
{
	live_allocations -= p != nullptr;
	original_free(p);
}
}

/* An asymmetric clear colour, so that a channel swap or a missed clear
 * shows (the spike's K1).
 */
constexpr std::array<std::uint8_t, 4> clear_rgba{{32, 64, 96, 255}};

[[nodiscard]]
sdlgpu::config test_config(const render::extent target)
{
	return {.target = target, .debug_mode = true, .driver = {}, .clear_rgba = clear_rgba};
}

/* Keeps SDL's log lines while it lives, passing them on; one at a time. */
class logged_lines
{
	static inline std::vector<std::string> lines;
	static inline SDL_LogOutputFunction output{nullptr};
	static inline void *output_data{nullptr};
	static void SDLCALL keep(void *, const int category, const SDL_LogPriority priority,
	                         const char *const message)
	{
		lines.emplace_back(message);
		output(output_data, category, priority, message);
	}

  public:
	logged_lines()
	{
		lines.clear();
		SDL_GetLogOutputFunction(&output, &output_data);
		SDL_SetLogOutputFunction(keep, nullptr);
	}
	~logged_lines()
	{
		SDL_SetLogOutputFunction(output, output_data);
	}
	logged_lines(const logged_lines &) = delete;
	logged_lines &operator=(const logged_lines &) = delete;
	logged_lines(logged_lines &&) = delete;
	logged_lines &operator=(logged_lines &&) = delete;
	/* How many of them hold text. */
	[[nodiscard]]
	static std::size_t with(const std::string_view text)
	{
		return static_cast<std::size_t>(
		    std::ranges::count_if(lines, [&](const std::string &l) { return l.contains(text); }));
	}
};

constexpr render::extent target{.width = 64, .height = 48};
constexpr std::array<float, 2> no_uv{{0, 0}};

/* An untextured quad in the game's 2D projection from row y0 (0 the
 * bottom, 1 the top) up, in colour rgba, drawn with state s over the whole
 * target.  The call views the quad's vertices.
 */
struct quad
{
	std::array<render::vertex, 4> vertices;
	render::draw_call call;
	explicit quad(const std::array<float, 4> &rgba, const float y0 = 0,
	              const render::draw_state &s = {})
	    : vertices{{
	          {.pos = {{0, y0, 0}}, .rgba = rgba, .uv = no_uv},
	          {.pos = {{1, y0, 0}}, .rgba = rgba, .uv = no_uv},
	          {.pos = {{1, 1, 0}}, .rgba = rgba, .uv = no_uv},
	          {.pos = {{0, 1, 0}}, .rgba = rgba, .uv = no_uv},
	      }},
	      call{.topology = render::topology::fan,
		       .vertices = vertices,
		       .texture = render::texture_slot::none,
		       .state = s,
		       .viewport = {.x = 0, .y = 0, .size = target},
		       .transforms = {.projection = render::screen_ortho, .modelview = render::identity{}}}
	{}
	quad(const quad &) = delete;
	quad &operator=(const quad &) = delete;
	quad(quad &&) = delete;
	quad &operator=(quad &&) = delete;
	~quad() = default;
};

/* The image being drawn on d, a device for target, as RGB. */
[[nodiscard]]
std::vector<std::uint8_t> drawing(render::device &d)
{
	std::vector<std::uint8_t> rgb(render::image_bytes(target, render::pixel_format::rgb8));
	d.read_pixels(render::read_source::drawing, {.x = 0, .y = 0, .size = target},
	              render::pixel_format::rgb8, rgb);
	return rgb;
}

/* The image last presented by d, a device for target, as RGB. */
[[nodiscard]]
std::vector<std::uint8_t> presented(render::device &d)
{
	std::vector<std::uint8_t> rgb(render::image_bytes(target, render::pixel_format::rgb8));
	d.read_pixels(render::read_source::presented, {.x = 0, .y = 0, .size = target},
	              render::pixel_format::rgb8, rgb);
	return rgb;
}

/* How many pixels of rgb are not p. */
[[nodiscard]]
std::size_t pixels_other_than(const std::span<const std::uint8_t> rgb,
                              const std::array<std::uint8_t, 3> p)
{
	std::size_t n{0};
	for (std::size_t i{0}; i + 2 < rgb.size(); i += 3)
		if (rgb[i] != p[0] || rgb[i + 1] != p[1] || rgb[i + 2] != p[2])
			++n;
	return n;
}

constexpr std::array<std::uint8_t, 3> clear_rgb{{clear_rgba[0], clear_rgba[1], clear_rgba[2]}};

constexpr std::array<std::uint8_t, 3> red{{255, 0, 0}};
constexpr std::array<std::uint8_t, 3> green{{0, 255, 0}};
constexpr std::array<std::uint8_t, 3> blue{{0, 0, 255}};
constexpr std::array<std::uint8_t, 3> white{{255, 255, 255}};

/* A 2x2 texture image, nearest-filtered unless asked otherwise, and the
 * pixels it views: the checker's first row, at v = 0, red then green; its
 * second blue then white.
 */
struct texture_pixels
{
	std::array<std::uint8_t, 16> rgba;
	render::texture_image image;
	explicit texture_pixels(const std::array<std::uint8_t, 16> &p,
	                        const render::filter f = render::filter::nearest)
	    : rgba{p}, image{{.size = {2, 2},
		                  .format = render::texture_format::rgba8,
		                  .filter = f,
		                  .anisotropic = false,
		                  .has_transparency = false},
		                 rgba}
	{}
	texture_pixels(const texture_pixels &) = delete;
	texture_pixels &operator=(const texture_pixels &) = delete;
	texture_pixels(texture_pixels &&) = delete;
	texture_pixels &operator=(texture_pixels &&) = delete;
	~texture_pixels() = default;
};

[[nodiscard]]
texture_pixels checker(const render::filter f = render::filter::nearest)
{
	return texture_pixels{{{255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255}},
	                      f};
}

/* A white quad from row y0 up over the whole target, textured from slot
 * with uv 0 to 1 across the target.
 */
struct textured_quad : quad
{
	textured_quad(const render::texture_slot slot, const float y0 = 0) : quad{{{1, 1, 1, 1}}, y0}
	{
		vertices[0].uv = {{0, 0}};
		vertices[1].uv = {{1, 0}};
		vertices[2].uv = {{1, 1}};
		vertices[3].uv = {{0, 1}};
		vertices[0].pos[1] = 0;
		vertices[1].pos[1] = 0;
		call.texture = slot;
		/* The quad's lower rows lie under y0's viewport cut, not its uv. */
		if (y0 > 0)
			call.viewport = {.x = 0,
			                 .y = static_cast<std::int32_t>(static_cast<float>(target.height) * y0),
			                 .size = {.width = target.width,
			                          .height = static_cast<std::uint32_t>(
			                              static_cast<float>(target.height) * (1 - y0))}};
	}
};

/* How many pixels of the w x h block at column x, row y (from the top) of
 * rgb, a target-sized RGB image, are not p.
 */
[[nodiscard]]
std::size_t block_other_than(const std::span<const std::uint8_t> rgb, const std::uint32_t x,
                             const std::uint32_t y, const std::uint32_t w, const std::uint32_t h,
                             const std::array<std::uint8_t, 3> p)
{
	std::size_t n{0};
	for (std::uint32_t row{y}; row != y + h; ++row)
		n += pixels_other_than(
		    rgb.subspan((std::size_t{row} * target.width + x) * 3, std::size_t{w} * 3), p);
	return n;
}

/* The frames of trace, replayed on a device that clears to the game's
 * colour, as GL's replay clears, with SDL's depth clip as asked.
 */
[[nodiscard]]
std::vector<render::replayed_frame> replayed_frames(const std::vector<std::uint8_t> &trace,
                                                    const bool depth_clip = false,
                                                    const float anisotropy = 16)
{
	render::trace::reader r{trace};
	const auto h{r.header()};
	BOOST_REQUIRE(h.has_value());
	auto d{sdlgpu::device::create({.target = h.value().target,
	                               .debug_mode = true,
	                               .driver = {},
	                               .clear_rgba = {},
	                               .anisotropy = anisotropy,
	                               .depth_clip = depth_clip})};
	std::vector<render::replayed_frame> frames;
	const auto done{
	    render::replay(r, *d, [&frames](const render::replayed_frame &f) { frames.push_back(f); })};
	BOOST_TEST(done.has_value());
	return frames;
}

/* The frame hashes of trace, replayed on a Metal device (replayed_frames):
 * GL's pins hold bit for bit only there.
 */
[[nodiscard]]
std::vector<std::uint64_t> replayed_hashes(const std::vector<std::uint8_t> &trace)
{
	BOOST_REQUIRE(sdlgpu::device::create(test_config(target))->driver() == "metal");
	std::vector<std::uint64_t> hashes;
	for (const auto &f : replayed_frames(trace))
		hashes.push_back(f.hash);
	return hashes;
}

/* A w x h nearest-filtered movie frame: each pixel's colour tells its column
 * and row apart and the frame's number n, so a skewed row, a stale frame
 * or a swapped channel shows.
 */
struct movie_frame
{
	render::extent size;
	std::vector<std::uint8_t> rgba;
	movie_frame(const render::extent s, const unsigned n) : size{s}
	{
		for (std::uint32_t y{0}; y != s.height; ++y)
			for (std::uint32_t x{0}; x != s.width; ++x)
			{
				rgba.push_back(static_cast<std::uint8_t>(10 + n * 20 + x));
				rgba.push_back(static_cast<std::uint8_t>(40 + y * 30));
				rgba.push_back(static_cast<std::uint8_t>(200 - x * 9 - y));
				rgba.push_back(255);
			}
	}
	[[nodiscard]]
	render::texture_image image() const
	{
		return {{.size = size,
		         .format = render::texture_format::rgba8,
		         .filter = render::filter::nearest,
		         .anisotropic = false,
		         .has_transparency = false},
		        rgba};
	}
};

/* One movie frame as ogl_ubitblt_i makes it: the frame uploaded to slot,
 * drawn over the whole target with blending off, then the slot released,
 * and the frame presented.  Returns the target read back as RGB.  flushes,
 * when given, takes the device's flush count after the release and before
 * the present.
 */
[[nodiscard]]
std::vector<std::uint8_t> draw_movie_frame(sdlgpu::device &d, const render::texture_slot slot,
                                           const movie_frame &frame,
                                           std::size_t *const flushes = nullptr)
{
	const auto image{frame.image()};
	d.texture(slot, &image);
	d.clear({.color = true, .depth = true});
	textured_quad q{slot};
	q.call.state.blend = render::blend::none;
	d.draw(q.call);
	d.texture(slot, nullptr);
	if (flushes != nullptr)
		*flushes = d.ledger()->flush_count();
	d.present();
	return presented(d);
}

/* The row (0 the top) the edge of a quad from edge_y0 up halves: the game's
 * projection puts it at half of the row 24th from the bottom.
 */
constexpr float edge_y0{24.5f / target.height};
constexpr std::uint32_t edge_row{target.height - 1 - 24};

/* The red channel of rgb, a target's image, in column x of row y. */
[[nodiscard]]
unsigned red_at(const std::vector<std::uint8_t> &rgb, const std::uint32_t x, const std::uint32_t y)
{
	return rgb.at((std::size_t{y} * target.width + x) * 3);
}

/* Whether red is what two of four samples of a white quad over the clear
 * colour resolve to: between 32 and 255, at 143.5.
 */
[[nodiscard]]
bool half_covered(const unsigned value)
{
	return value >= 143 && value <= 144;
}

[[nodiscard]]
sdlgpu::config multisampled_config(const std::uint32_t samples)
{
	auto c{test_config(target)};
	c.samples = samples;
	return c;
}

/* A window that stays hidden, 320x240: SDL shows it only when asked to. */
using hidden_window = dcx::sdl::sdl_unique_ptr<SDL_Window, SDL_DestroyWindow>;

[[nodiscard]]
hidden_window make_hidden_window()
{
	hidden_window w{SDL_CreateWindow("test-sdlgpu", 320, 240, SDL_WINDOW_HIDDEN)};
	BOOST_REQUIRE(w);
	return w;
}

/* The picture d, whose window is claimed, draws into a swapchain texture
 * of size, as RGB.
 */
[[nodiscard]]
std::vector<std::uint8_t> window_image(sdlgpu::device &d, const render::extent size)
{
	std::vector<std::uint8_t> rgb(render::image_bytes(size, render::pixel_format::rgb8));
	d.read_window_image(size, rgb);
	return rgb;
}

/* M6 (research #71): how long the pipeline set took to build from MSL. */
void print_m6(const char *which, const sdlgpu::device &d)
{
	std::cout << "sdlgpu: M6, " << which << ": pipeline set of " << sdlgpu::pipeline_set_size
	          << " built in "
	          << std::chrono::duration<double, std::milli>(d.pipeline_build_time()).count()
	          << " ms\n";
}

}

BOOST_FIXTURE_TEST_SUITE(sdlgpu_device, video_fixture)

/* Test that the first frame read back is the clear colour, in every pixel:
 * SDL's Metal backend can show garbage in a first frame (SDL #8070).
 */
BOOST_AUTO_TEST_CASE(first_frame_is_the_clear_colour)
{
	auto d{sdlgpu::device::create(test_config({64, 48}))};
	print_m6("first device", *d);
	d->clear({.color = true, .depth = true});
	d->present();
	std::vector<std::uint8_t> pixels(render::image_bytes({64, 48}, render::pixel_format::rgba8));
	d->read_pixels(render::read_source::presented, {.x = 0, .y = 0, .size = {64, 48}},
	               render::pixel_format::rgba8, pixels);
	std::size_t wrong{0};
	for (std::size_t i{0}; i < pixels.size(); ++i)
		if (pixels[i] != clear_rgba[i % 4])
			++wrong;
	BOOST_TEST(wrong == 0u);
}

/* Test that the image being drawn reads back before a present, as RGB when
 * asked, and that a rectangle reaching past the target's corner reads zero
 * outside it.
 */
BOOST_AUTO_TEST_CASE(drawing_reads_back_clipped_with_zero_outside)
{
	auto d{sdlgpu::device::create(test_config({64, 48}))};
	d->clear({.color = true, .depth = true});
	/* 4x4 at (62, 46): 2x2 inside, at the rectangle's top left. */
	std::array<std::uint8_t, std::size_t{4} * 4 * 3> rgb{};
	rgb.fill(0xaa);
	d->read_pixels(render::read_source::drawing, {.x = 62, .y = 46, .size = {4, 4}},
	               render::pixel_format::rgb8, rgb);
	std::array<std::uint8_t, std::size_t{4} * 4 * 3> expected{};
	for (const std::size_t pixel : {0u, 1u, 4u, 5u})
		for (std::size_t c{0}; c < 3; ++c)
			expected[pixel * 3 + c] = clear_rgba[c];
	BOOST_TEST(rgb == expected, boost::test_tools::per_element());
}

/* Test that a readback of a buffer of the wrong size throws and that one
 * wholly outside the target reads zero.
 */
BOOST_AUTO_TEST_CASE(read_pixels_checks_its_buffer)
{
	auto d{sdlgpu::device::create(test_config({64, 48}))};
	d->clear({.color = true, .depth = true});
	std::array<std::uint8_t, 15> short_buffer{};
	BOOST_CHECK_THROW(d->read_pixels(render::read_source::drawing, {.x = 0, .y = 0, .size = {2, 2}},
	                                 render::pixel_format::rgba8, short_buffer),
	                  std::length_error);
	std::array<std::uint8_t, 16> outside{};
	outside.fill(0xaa);
	d->read_pixels(render::read_source::drawing, {.x = 64, .y = 0, .size = {2, 2}},
	               render::pixel_format::rgba8, outside);
	const std::array<std::uint8_t, 16> zero{};
	BOOST_TEST(outside == zero, boost::test_tools::per_element());
}

/* Test that the device holds its closed pipeline and sampler sets and its
 * targets while it lives, and nothing of any kind after it is gone, also
 * after a texture and readbacks (the resource-leak gate, #56).
 */
BOOST_AUTO_TEST_CASE(no_resource_outlives_the_device)
{
	auto d{sdlgpu::device::create(test_config({64, 48}))};
	const auto ledger{d->ledger()};
	const auto live{ledger->counts()};
	BOOST_TEST(live.pipelines == sdlgpu::pipeline_set_size);
	BOOST_TEST(live.samplers == sdlgpu::sampler_set_size);
	/* Colour, depth, the presented copy and the white texture. */
	BOOST_TEST(live.textures == 4u);
	/* The shaders are released once the pipeline set is built. */
	BOOST_TEST(live.shaders == 0u);
	const auto image{checker()};
	d->texture({1}, &image.image);
	BOOST_TEST(ledger->counts().textures == 5u);
	/* A release keeps the texture as a spare, which the next image takes
	 * back; the present after a frame that gave the slot none destroys it.
	 */
	d->texture({1}, nullptr);
	BOOST_TEST(ledger->counts().textures == 5u);
	d->texture({1}, &image.image);
	BOOST_TEST(ledger->counts().textures == 5u);
	d->texture({1}, nullptr);
	d->present();
	d->present();
	BOOST_TEST(ledger->counts().textures == 4u);
	d->texture({1}, &image.image);
	d->clear({.color = true, .depth = true});
	d->present();
	std::array<std::uint8_t, 4> pixel{};
	d->read_pixels(render::read_source::presented, {.x = 0, .y = 0, .size = {1, 1}},
	               render::pixel_format::rgba8, pixel);
	/* The transfer ring the texture went through; no vertex buffer, with
	 * no vertices drawn.
	 */
	BOOST_TEST(ledger->counts().buffers == 1u);
	print_m6("later device", *d);
	d.reset();
	BOOST_TEST((ledger->counts() == sdlgpu::resource_counts{}));
}

/* Test that a device asked for 4 samples draws with 4, a resolve texture
 * beside its targets, and resolves an edge's pixel to the samples' mean,
 * in the image being drawn and the presented one.
 */
BOOST_AUTO_TEST_CASE(four_samples_resolve_an_edge)
{
	auto d{sdlgpu::device::create(multisampled_config(4))};
	BOOST_TEST(d->samples() == 4u);
	/* Colour, depth, the resolved colour, the presented copy and white. */
	BOOST_TEST(d->ledger()->counts().textures == 5u);
	d->clear({.color = true, .depth = true});
	const quad q{{{1, 1, 1, 1}}, edge_y0};
	d->draw(q.call);
	BOOST_TEST(half_covered(red_at(drawing(*d), 10, edge_row)));
	BOOST_TEST(red_at(drawing(*d), 10, edge_row - 1) == 255u);
	BOOST_TEST(red_at(drawing(*d), 10, edge_row + 1) == 32u);
	d->present();
	BOOST_TEST(half_covered(red_at(presented(*d), 10, edge_row)));
}

/* Test that a 4x frame's samples are kept from pass to pass: after a
 * readback, which submits what was drawn, and after a depth clear, the
 * earlier edge still resolves to the mean of its samples under a later
 * draw of the same edge's other half.
 */
BOOST_AUTO_TEST_CASE(samples_are_kept_across_the_passes_of_a_frame)
{
	auto d{sdlgpu::device::create(multisampled_config(4))};
	d->clear({.color = true, .depth = true});
	const quad white{{{1, 1, 1, 1}}, edge_y0};
	d->draw(white.call);
	BOOST_TEST(half_covered(red_at(drawing(*d), 10, edge_row)));
	d->clear({.color = false, .depth = true});
	/* Black up to the same edge, which covers the two samples white left
	 * clear: half white, half black, if white's two are still there.
	 */
	quad black{{{0, 0, 0, 1}}};
	black.vertices[2].pos[1] = edge_y0;
	black.vertices[3].pos[1] = edge_y0;
	d->draw(black.call);
	d->present();
	const auto mixed{red_at(presented(*d), 10, edge_row)};
	BOOST_TEST(mixed >= 127u);
	BOOST_TEST(mixed <= 128u);
}

/* Test that the device takes 8 samples where it has them and else 4 (Apple
 * GPUs up to Apple9 have 4), and that 1 sample makes no resolve texture and draws
 * the edge without in-between values.
 */
BOOST_AUTO_TEST_CASE(sample_count_falls_back_and_one_sample_is_unchanged)
{
	const auto eight{sdlgpu::device::create(multisampled_config(8))};
	BOOST_TEST(eight->samples() == (eight->probed().common.supports_samples(8) ? 8u : 4u));
	std::cout << "sdlgpu: 8 samples supported: " << eight->probed().common.supports_samples(8)
	          << '\n';
	auto d{sdlgpu::device::create(multisampled_config(1))};
	BOOST_TEST(d->samples() == 1u);
	BOOST_TEST(d->ledger()->counts().textures == 4u);
	d->clear({.color = true, .depth = true});
	const quad q{{{1, 1, 1, 1}}, edge_y0};
	d->draw(q.call);
	const auto one{red_at(drawing(*d), 10, edge_row)};
	BOOST_TEST((one == 32u || one == 255u));
}

/* Test that a point into 4 samples is round, as GL's multisampled one: of
 * the 4x4 pixels a size-4 point at a pixel corner spans, the corner one is
 * partly covered and an inner one fully.
 */
BOOST_AUTO_TEST_CASE(multisampled_points_are_round)
{
	auto d{sdlgpu::device::create(multisampled_config(4))};
	d->clear({.color = true, .depth = true});
	const std::array<render::vertex, 1> v{
	    {render::vertex{.pos = {{20.f / target.width, 20.f / target.height, 0}},
		                .rgba = {{1, 1, 1, 1}},
		                .uv = no_uv}}};
	quad q{{{1, 1, 1, 1}}};
	q.call.topology = render::topology::points;
	q.call.vertices = v;
	q.call.state.line_width = 4;
	d->draw(q.call);
	const auto rgb{drawing(*d)};
	/* The pixel in column 18, row 18 from the bottom, is the corner. */
	const auto corner{red_at(rgb, 18, target.height - 1 - 18)};
	BOOST_TEST(corner > 32u);
	BOOST_TEST(corner < 255u);
	BOOST_TEST(red_at(rgb, 19, target.height - 1 - 19) == 255u);
}

/* Test that the device reports the caps the probe found: anisotropy on a
 * GPU that has D32_FLOAT depth, which every Metal GPU has.
 */
BOOST_AUTO_TEST_CASE(device_caps_come_from_the_probe)
{
	auto d{sdlgpu::device::create(test_config({8, 8}))};
	BOOST_TEST(d->caps().anisotropic);
	BOOST_TEST(d->probed().max_anisotropy == 16.f);
	BOOST_TEST(d->probed().common.supports_samples(1));
	BOOST_TEST(d->probed().anisotropy_with_nearest);
}

/* Test that the presented image reads zero before the first present, and
 * that a clear queued after a present leaves it as presented until the
 * next present, while the image being drawn reads the clear.
 */
BOOST_AUTO_TEST_CASE(presented_reads_what_was_presented)
{
	auto d{sdlgpu::device::create(test_config({8, 8}))};
	std::array<std::uint8_t, 4> pixel{};
	pixel.fill(0xaa);
	d->read_pixels(render::read_source::presented, {.x = 3, .y = 3, .size = {1, 1}},
	               render::pixel_format::rgba8, pixel);
	const std::array<std::uint8_t, 4> zero{};
	BOOST_TEST(pixel == zero, boost::test_tools::per_element());
	d->clear({.color = true, .depth = true});
	d->present();
	/* Queued, not encoded: the presented image keeps the first clear. */
	d->clear({.color = true, .depth = false});
	d->read_pixels(render::read_source::presented, {.x = 3, .y = 3, .size = {1, 1}},
	               render::pixel_format::rgba8, pixel);
	BOOST_TEST(pixel == clear_rgba, boost::test_tools::per_element());
}

/* Test that a device whose configuration does not change its clear colour
 * clears to device.h's (0, 0, 0, 0), and reads that back from the image
 * being drawn before any present.
 */
BOOST_AUTO_TEST_CASE(default_clear_is_zero)
{
	const sdlgpu::config c{.target = {8, 8}, .debug_mode = true, .driver = {}};
	auto d{sdlgpu::device::create(c)};
	d->clear({.color = true, .depth = true});
	std::array<std::uint8_t, 4> pixel{};
	pixel.fill(0xaa);
	d->read_pixels(render::read_source::drawing, {.x = 0, .y = 0, .size = {1, 1}},
	               render::pixel_format::rgba8, pixel);
	const std::array<std::uint8_t, 4> zero{};
	BOOST_TEST(pixel == zero, boost::test_tools::per_element());
}

/* Test that an untextured quad over the whole target reads back in its
 * colour, in every pixel.
 */
BOOST_AUTO_TEST_CASE(untextured_quad_reads_back_its_colour)
{
	auto d{sdlgpu::device::create(test_config(target))};
	d->clear({.color = true, .depth = true});
	const quad q{{{1, 0, 0, 1}}};
	d->draw(q.call);
	BOOST_TEST(pixels_other_than(drawing(*d), {{255, 0, 0}}) == 0u);
}

/* Test that GL's bottom-left origin holds: a quad over the top half fills
 * the first half of the rows read back, and a GL viewport of the bottom
 * half puts a full quad in the last half.
 */
BOOST_AUTO_TEST_CASE(draws_keep_gls_orientation)
{
	auto d{sdlgpu::device::create(test_config(target))};
	d->clear({.color = true, .depth = true});
	const quad top{{{1, 0, 0, 1}}, 0.5f};
	d->draw(top.call);
	quad bottom{{{0, 1, 0, 1}}};
	bottom.call.viewport = {.x = 0, .y = 0, .size = {.width = 64, .height = 24}};
	d->draw(bottom.call);
	const auto rgb{drawing(*d)};
	const std::span<const std::uint8_t> all{rgb};
	BOOST_TEST(pixels_other_than(all.first(all.size() / 2), {{255, 0, 0}}) == 0u);
	BOOST_TEST(pixels_other_than(all.subspan(all.size() / 2), {{0, 255, 0}}) == 0u);
}

/* Test that a quad whose alpha is under its alpha reference is discarded,
 * that a normal-blended half-alpha quad mixes with the clear colour and
 * that one drawn without blending replaces it: each draw state takes its
 * own pipeline.
 */
BOOST_AUTO_TEST_CASE(alpha_test_and_blend)
{
	auto d{sdlgpu::device::create(test_config(target))};
	d->clear({.color = true, .depth = true});
	const quad faint{{{1, 1, 1, 0.01f}}, 0, {.blend = render::blend::none}};
	d->draw(faint.call);
	BOOST_TEST(pixels_other_than(drawing(*d), clear_rgb) == 0u);
	const quad half{{{1, 1, 1, 0.5f}}};
	d->draw(half.call);
	const auto rgb{drawing(*d)};
	/* 0.5 * 255 + 0.5 * c, rounded either way by the GPU. */
	for (std::size_t c{0}; c != 3; ++c)
	{
		const int expected{(255 + clear_rgba[c]) / 2};
		BOOST_TEST(std::abs(int{rgb[c]} - expected) <= 1);
	}
	const quad unblended{{{1, 1, 1, 0.5f}}, 0, {.blend = render::blend::none}};
	d->draw(unblended.call);
	BOOST_TEST(pixels_other_than(drawing(*d), {{255, 255, 255}}) == 0u);
}

namespace {

/* The first pixel of an RGB image. */
[[nodiscard]]
std::array<int, 3> first_pixel(const std::vector<std::uint8_t> &rgb)
{
	return {{rgb[0], rgb[1], rgb[2]}};
}

/* The first pixel after d drew an opaque base of (0.5, 0.4, 0.3) and then a
 * quad of rgba under blend b, the way the game's flash follows a scene.
 */
[[nodiscard]]
std::array<int, 3> blended_over_base(const render::blend b, const std::array<float, 4> &rgba)
{
	auto d{sdlgpu::device::create(test_config(target))};
	d->clear({.color = true, .depth = true});
	const quad base{{{0.5f, 0.4f, 0.3f, 1}}, 0, {.blend = render::blend::none}};
	d->draw(base.call);
	const quad over{rgba, 0, {.blend = b}};
	d->draw(over.call);
	const auto rgb{drawing(*d)};
	BOOST_TEST(pixels_other_than(rgb, {{rgb[0], rgb[1], rgb[2]}}) == 0u);
	return first_pixel(rgb);
}

/* Check that each channel of pixel is within one level of expected, which
 * the GPU may round either way; a failure names the channel and both values.
 */
void expect_pixel(const std::array<int, 3> &pixel, const std::array<int, 3> &expected)
{
	for (std::size_t c{0}; c != 3; ++c)
		BOOST_TEST(std::abs(pixel[c] - expected[c]) <= 1,
		           "channel " << c << " is " << pixel[c] << ", expected " << expected[c]);
}

}

/* Test that the weapon-hit palette flash, additive_c of the mixed-sign
 * (0.6, -0.1, -0.2), adds to the scene and clamps at both ends, as GL's
 * unsigned colour does: (0.5, 0.4, 0.3) becomes (1, 0.4, 0.3).  It pins
 * the blend factors, not the vertex shader's clamp: the UNORM target clamps
 * a flat colour to [0, 1] before blending, so the lower clamp here comes
 * from the target; walls_trace_frames_match_gl pins the shader's.
 */
BOOST_AUTO_TEST_CASE(red_flash_adds_and_clamps)
{
	expect_pixel(blended_over_base(render::blend::additive_c, {{0.6f, -0.1f, -0.2f, 1}}),
	             {{255, 102, 77}});
}

/* Test that the negative palette flash, palfx_neg of (0.754, 0.397, 0) (a
 * brightness of (-19, -10, 0) out of 63, scaled by 2.5), scales the scene
 * by one minus the flash: (0.5, 0.4, 0.3) becomes (0.123, 0.241, 0.3).
 */
BOOST_AUTO_TEST_CASE(negative_flash_darkens_by_the_flash)
{
	expect_pixel(blended_over_base(render::blend::palfx_neg, {{0.754f, 0.397f, 0, 1}}),
	             {{31, 61, 77}});
}

/* Test that additive_a adds the colour scaled by its alpha, normal mixes
 * by alpha, and additive_c ignores alpha, over (0.5, 0.4, 0.3): (0, 1, 0)
 * at 0.25 under additive_a gives (0.5, 0.65, 0.3); (0, 0, 1) at 0.25 under
 * normal gives (0.375, 0.3, 0.475); (0.2, 0.2, 0.2) at 0.25 under
 * additive_c gives (0.7, 0.6, 0.5).
 */
BOOST_AUTO_TEST_CASE(blends_weigh_the_colour_by_alpha_as_gl_does)
{
	expect_pixel(blended_over_base(render::blend::additive_a, {{0, 1, 0, 0.25f}}),
	             {{128, 166, 77}});
	expect_pixel(blended_over_base(render::blend::normal, {{0, 0, 1, 0.25f}}), {{96, 77, 121}});
	expect_pixel(blended_over_base(render::blend::additive_c, {{0.2f, 0.2f, 0.2f, 0.25f}}),
	             {{179, 153, 128}});
}

/* Test that draws in every state of the pipeline set take a pipeline of
 * the set built at creation, none new, and that the frame's transfer and
 * vertex buffers die with the device.
 */
BOOST_AUTO_TEST_CASE(draws_take_pipelines_of_the_set)
{
	auto d{sdlgpu::device::create(test_config(target))};
	const auto ledger{d->ledger()};
	d->clear({.color = true, .depth = true});
	for (const auto b : {render::blend::normal, render::blend::additive_a,
	                     render::blend::additive_c, render::blend::palfx_neg, render::blend::none})
		for (const auto z : {render::depth::off, render::depth::test_and_write})
			for (const auto c : {render::cull::none, render::cull::front})
			{
				const quad q{{{0.2f, 0.2f, 0.2f, 1}}, 0, {.blend = b, .depth = z, .cull = c}};
				d->draw(q.call);
			}
	d->present();
	const auto live{ledger->counts()};
	BOOST_TEST(live.pipelines == sdlgpu::pipeline_set_size);
	BOOST_TEST(live.shaders == 0u);
	BOOST_TEST(live.buffers == 2u);
	d.reset();
	BOOST_TEST((ledger->counts() == sdlgpu::resource_counts{}));
}

/* Test R3 on the first synthetic trace: the sample trace's frames
 * (sample_trace.h, the writer of the committed
 * common/render/rtrace/synthetic/sample.rtr) hash as GL draws them.  The
 * hashes are the ones tools/dev/rtrace-tests.sh pins, from Apple's GL on
 * an M1 Max, which runs on Metal: they hold bit for bit only for SDL_GPU on
 * Metal, which the test asserts; on lavapipe (#25) R3 compares with FLIP.
 */
BOOST_AUTO_TEST_CASE(sample_trace_frames_match_gl)
{
	const std::vector<std::uint64_t> gl{0x86388f1d5003af2au, 0x9f40fbb36ef64325u};
	BOOST_TEST(replayed_hashes(dcx::render::rtrace::sample_trace()) == gl,
	           boost::test_tools::per_element());
}

/* Test R3 on the overbright trace (#27): textured quads, repeated and
 * clamped, RGBA and RGB, and an untextured triangle, under vertex colours
 * above 1, hash as GL draws them, which clamps each vertex's colour before
 * interpolating (spike T9, vclamp_off).  Pinned as the sample's are.
 */
BOOST_AUTO_TEST_CASE(overbright_trace_frames_match_gl)
{
	const std::vector<std::uint64_t> gl{0x5d1b6b445fb7f05au, 0x418a435cc9c67e56u};
	BOOST_TEST(replayed_hashes(dcx::render::rtrace::overbright_trace()) == gl,
	           boost::test_tools::per_element());
}

/* Test R3 on the flash trace (#30): the red and the negative palette flash
 * and the translucent blends over a scene hash as GL draws them.  Pinned as
 * the sample's are.
 */
BOOST_AUTO_TEST_CASE(flash_trace_frames_match_gl)
{
	const std::vector<std::uint64_t> gl{0xa088becd21e46f87u, 0x4142e7869f743d59u,
	                                    0xc33733e407fec502u};
	BOOST_TEST(replayed_hashes(dcx::render::rtrace::flash_trace()) == gl,
	           boost::test_tools::per_element());
}

/* Test R3 on the walls trace (#28): lit, textured walls in perspective,
 * depth-tested and front-culled, the near plane, and mixed-sign vertex
 * light hash as GL draws them.  Pinned as the sample's are.
 */
BOOST_AUTO_TEST_CASE(walls_trace_frames_match_gl)
{
	const std::vector<std::uint64_t> gl{0x75020e289509a104u, 0x01416b4d8a73c8c9u,
	                                    0x58f167d16748f0abu};
	BOOST_TEST(replayed_hashes(dcx::render::rtrace::walls_trace()) == gl,
	           boost::test_tools::per_element());
}

/* Test that the movie trace's seven frames hash as GL draws them (#36, R3),
 * bit for bit on Metal: the nearest-sampled movie texels of three movies of
 * two sizes, drawn with blending off, and none of the padding past them.
 * The pins are rtrace-pins.sh's expected_movie.
 */
BOOST_AUTO_TEST_CASE(movie_trace_frames_match_gl)
{
	const std::vector<std::uint64_t> gl{
	    0x7dc3eb5193ae5c05u, 0x1f4f88d2fff4aee5u, 0x6452145f9f735705u, 0xd673a38f7e296465u,
	    0x3600badcc15ecd05u, 0x6d8356161baf3415u, 0x985afdf65eb832a5u};
	BOOST_TEST(replayed_hashes(dcx::render::rtrace::movie_trace()) == gl,
	           boost::test_tools::per_element());
}

/* Test that replaying the movie trace makes one texture per size change, none
 * per frame (#36): seven frames, each releasing the slot as the game does,
 * make three textures, for the first movie, the second movie's other size and
 * the third's return to the first: the release's spare is taken back by the
 * next frame of its size and replaced by the next of another.  The last
 * frame's spare is destroyed by the present after it.
 */
BOOST_AUTO_TEST_CASE(movie_trace_makes_one_texture_per_movie)
{
	const auto trace{dcx::render::rtrace::movie_trace()};
	render::trace::reader r{trace};
	auto d{sdlgpu::device::create(test_config(target))};
	const auto ledger{d->ledger()};
	using kind = sdlgpu::resource_ledger::kind;
	const auto base_live{ledger->counts().textures};
	const auto base_created{ledger->created_count(kind::texture)};
	const auto base_flushes{ledger->flush_count()};
	std::size_t frames{0};
	const auto done{render::replay(r, *d, [&frames](const render::replayed_frame &) { ++frames; })};
	BOOST_TEST(done.has_value());
	BOOST_TEST(frames == 7u);
	BOOST_TEST(ledger->created_count(kind::texture) - base_created == 3u);
	/* Two submits per frame, the replay's readback of the drawing and the
	 * present; the release adds none.
	 */
	BOOST_TEST(ledger->flush_count() - base_flushes == 14u);
	BOOST_TEST(ledger->counts().textures == base_live + 1);
	d->present();
	BOOST_TEST(ledger->counts().textures == base_live);
}

namespace {

/* How many pixels of a frame's top-first RGB image are p. */
[[nodiscard]]
std::size_t pixels_of(const render::replayed_frame &f, const std::array<std::uint8_t, 3> p)
{
	return f.rgb.size() / 3 - pixels_other_than(f.rgb, p);
}

constexpr std::array<std::uint8_t, 3> yellow{{255, 255, 0}};

}

/* Test ADR 2's depth pairing rule on the walls trace's near-plane frame,
 * on any driver: with depth clamp and the near and far clip distances the
 * red quad at 0.15 deep and the yellow one at 0.25 both show, as on GL;
 * with SDL's enable_depth_clip on as well, the red quad, nearer than twice
 * the near plane (z_ndc < 0), vanishes and the yellow one stays.
 */
BOOST_AUTO_TEST_CASE(depth_clip_drops_what_is_nearer_than_twice_the_near_plane)
{
	const auto clamped{replayed_frames(dcx::render::rtrace::walls_trace(), false)};
	const auto clipped{replayed_frames(dcx::render::rtrace::walls_trace(), true)};
	BOOST_REQUIRE(clamped.size() == 3u);
	BOOST_REQUIRE(clipped.size() == 3u);
	BOOST_TEST(pixels_of(clamped[1], red) > 0u);
	BOOST_TEST(pixels_of(clamped[1], yellow) > 0u);
	BOOST_TEST(pixels_of(clipped[1], red) == 0u);
	BOOST_TEST(pixels_of(clipped[1], yellow) == pixels_of(clamped[1], yellow));
}

/* Test the depth band trace on Metal (#28): both quads lie between the
 * near plane and twice it, where z_ndc < 0.  Were their depths clamped to
 * the viewport's minimum, they would tie and the blue quad drawn last
 * would cover the green one; through the device they keep GL's order, no
 * blue pixel shows, and the frame has GL's hash (test-rtrace's
 * depth_band_keeps_the_nearer_on_gl).  The blue quad at the green one's
 * depth covers it (432 pixels), so the test sees a tie.
 */
BOOST_AUTO_TEST_CASE(depth_band_keeps_the_nearer)
{
	BOOST_REQUIRE(sdlgpu::device::create(test_config(target))->driver() == "metal");
	const auto frames{replayed_frames(dcx::render::rtrace::depth_band_trace())};
	BOOST_REQUIRE(frames.size() == 1u);
	BOOST_TEST(pixels_of(frames.front(), blue) == 0u);
	BOOST_TEST(frames.front().hash == 0x053439a05ecf8825u);
}

/* Test R3 on the overlay trace (#31): the game's two-pass walls, the
 * corridor with solid passes, the slanted and the distant wall, depth on
 * and off, and a mid-frame depth-only clear hash as GL draws them.  Pinned
 * as the sample's are.
 */
BOOST_AUTO_TEST_CASE(overlay_trace_frames_match_gl)
{
	const std::vector<std::uint64_t> gl{0x05e274e5f1dcfcc2u, 0x333469174330ccf5u,
	                                    0xe13acd3b02aeb89bu, 0xb4ebcd39fcdecf0du,
	                                    0xcd8367e8073a5325u};
	BOOST_TEST(replayed_hashes(dcx::render::rtrace::overlay_trace()) == gl,
	           boost::test_tools::per_element());
}

/* Test that the overlay's second pass ties nowhere, on any driver (#31):
 * in frames 1 and 2 each pixel ends in the overlay's green; a red pixel
 * is a base pixel the overlay's depth failed against (LEQUAL) because the
 * two passes computed depths that differ.  The base is opaque and the
 * overlay has transparency (alpha 254), the game's split: once the alpha
 * test is the transparent draws' alone, they run different pipelines, whose
 * vertex shaders must give one depth (the precise position of
 * shaders/hlsl/pos_color_uv.vert.hlsl, #31).  The exact transform model of
 * ADR 2 gives 0 on GL (test-rtrace) and here.
 */
BOOST_AUTO_TEST_CASE(overlay_passes_tie_nowhere)
{
	const auto frames{replayed_frames(dcx::render::rtrace::overlay_trace())};
	BOOST_REQUIRE(frames.size() == 5u);
	for (const std::size_t f : {1u, 2u})
	{
		BOOST_TEST_CONTEXT("frame " << f)
		{
			BOOST_TEST(pixels_mostly(frames[f].rgb, 0) == 0u);
			BOOST_TEST(pixels_mostly(frames[f].rgb, 1) > 0u);
		}
	}
}

/* Test depth on and off in the 3D view, on any driver (#31): a quad drawn
 * with depth off is not tested, so the blue quad behind the red one covers
 * it entirely, and it writes no depth, so the yellow quad drawn after it
 * behind the red one covers it everywhere the red one does not: blue
 * shows only inside the red quad's footprint, fewer pixels than the
 * yellow around it.
 */
BOOST_AUTO_TEST_CASE(depth_off_quad_is_untested_and_unwritten)
{
	const auto frames{replayed_frames(dcx::render::rtrace::overlay_trace())};
	BOOST_REQUIRE(frames.size() == 5u);
	BOOST_TEST(pixels_mostly(frames[3].rgb, 0) == 0u);
	BOOST_TEST(pixels_of(frames[3], blue) > 0u);
	BOOST_TEST(pixels_of(frames[3], yellow) > pixels_of(frames[3], blue));
}

/* Test a mid-frame depth-only clear on any driver (#31), which the game
 * makes at every 3D frame's start and the rear view makes in the middle of
 * one (begin_3d_frame): frame 4 draws a near red quad, clears the depth
 * alone, then draws a farther, smaller green quad over it.  The clear splits
 * the pass: it resets the depth, so the green quad shows over the red one
 * it lies behind, and loads the colour, so the red quad shows around it.
 * A clear of the colour too leaves no red pixel; a clear that is skipped
 * leaves the depth, and no green pixel.
 */
BOOST_AUTO_TEST_CASE(depth_clear_keeps_the_colour_and_resets_the_depth)
{
	const auto frames{replayed_frames(dcx::render::rtrace::overlay_trace())};
	BOOST_REQUIRE(frames.size() == 5u);
	BOOST_TEST(pixels_mostly(frames[4].rgb, 1) > 0u);
	BOOST_TEST(pixels_mostly(frames[4].rgb, 0) > 0u);
}

/* Test the winding of the walls trace's corridor, on any driver: front
 * culling drops the red quad wound counter-clockwise in front of the walls,
 * and keeps every wall wound clockwise, so no pixel keeps the clear colour.
 */
BOOST_AUTO_TEST_CASE(walls_keep_their_winding)
{
	const auto frames{replayed_frames(dcx::render::rtrace::walls_trace())};
	BOOST_REQUIRE(frames.size() == 3u);
	BOOST_TEST(pixels_of(frames[0], red) == 0u);
	BOOST_TEST(pixels_of(frames[0], {{0, 0, 0}}) == 0u);
}

/* Test R3 on the alpha trace (#29): the alpha test at 0.02 and 0.8, at
 * alpha_test_off, on a texture without transparent pixels and on vertex
 * alpha, and in the 3D view, hashes as GL draws it.  Pinned as the sample's
 * are.
 */
BOOST_AUTO_TEST_CASE(alpha_trace_frames_match_gl)
{
	const std::vector<std::uint64_t> gl{0x184a14cee6aceb25u, 0x2eea67c587ee7f25u,
	                                    0x891d9777e7a7e925u, 0xa80644d0e3157625u,
	                                    0xe2bd10483a9fad25u, 0xaf7964e69a3f7925u};
	BOOST_TEST(replayed_hashes(dcx::render::rtrace::alpha_trace()) == gl,
	           boost::test_tools::per_element());
}

/* Test R3 on the fonts trace (#33): the three font formats' colour and
 * alpha ramps and text in them hash as GL draws them.  GL keeps RGBA2,
 * LUMINANCE4_ALPHA4 and INTENSITY4 at eight bits (test-rtrace's
 * gl_keeps_the_font_formats_at_eight_bits), so the adapter quantizes
 * nothing; it samples a luminance texel as a grey of its red (frames 4
 * and 6 are frame 1's picture) and an intensity texel's alpha as its red.
 * Pinned as the sample's are.
 */
BOOST_AUTO_TEST_CASE(fonts_trace_frames_match_gl)
{
	const std::vector<std::uint64_t> gl{
	    0x49e2bd63b6ae0b25u, 0xe3483f86e1fe7b25u, 0x49e2bd63b6ae0b25u, 0xe3483f86e1fe7b25u,
	    0xe3483f86e1fe7b25u, 0xe3483f86e1fe7b25u, 0xe3483f86e1fe7b25u, 0x51a3b262cedf3725u,
	    0xd4e0fa5984a7c7e5u, 0x9514bc61e4b568fdu, 0x9514bc61e4b568fdu};
	BOOST_TEST(replayed_hashes(dcx::render::rtrace::fonts_trace()) == gl,
	           boost::test_tools::per_element());
}

/* Test R3 on the filters trace (#34): minified textures under the classic,
 * upscale and trilinear filters, each without and with anisotropy, hash as
 * SDL_GPU on Metal draws them with GL's mipmaps (mipmaps.h).  These are not
 * GL's hashes: the filtered frames differ from GL's by at most one level
 * in a channel, on 2 to 38 of 3072 pixels, and the classic frame by 5
 * pixels where a minified nearest texel ties; ADR 2 records the FLIP of
 * each against GL, the bound other drivers are held to (#37).
 */
BOOST_AUTO_TEST_CASE(filters_trace_frames_are_metals_pinned_ones)
{
	const std::vector<std::uint64_t> metal{0x0d33b500a6d9edb0u, 0x3c3b6542f0892545u,
	                                       0x94b7bb5bbc66bd40u, 0x6296affa12046ccdu,
	                                       0x5a2c8b8fdd1d6b6cu, 0x5ec9c859bccd8b27u};
	BOOST_TEST(replayed_hashes(dcx::render::rtrace::filters_trace()) == metal,
	           boost::test_tools::per_element());
}

/* Test that without anisotropy every filter looks as it does on GL
 * without it, as on a device whose caps lack anisotropy: an anisotropic
 * texture is drawn as the same texture without it.  A nearest texture
 * then samples its base level alone, as GL_NEAREST does, though the
 * adapter keeps its mipmaps; D3D12's nearest sampler, which drops
 * anisotropy (device_caps::anisotropy_with_nearest), is this sampler.
 */
BOOST_AUTO_TEST_CASE(filters_without_anisotropy_ignore_the_ask)
{
	const auto frames{replayed_frames(dcx::render::rtrace::filters_trace(), false, 1)};
	BOOST_REQUIRE(frames.size() == 6u);
	for (std::size_t i{0}; i != 6; i += 2)
		BOOST_TEST_CONTEXT("frames " << i << " and " << i + 1)
		{
			BOOST_TEST(frames[i + 1].hash == frames[i].hash);
		}
}

/* Test that a slot given a trilinear image after a nearest one of the
 * same size gets the mip levels the new image needs: the filters texture
 * drawn into 2x2 pixels, where its fourth level shows, reads back as the
 * same image drawn from a fresh slot.
 */
BOOST_AUTO_TEST_CASE(slot_taking_mipmaps_gets_its_levels)
{
	auto d{sdlgpu::device::create(test_config(target))};
	const dcx::render::rtrace::filters_texture plain{render::filter::nearest, false, 1};
	const dcx::render::rtrace::filters_texture mipmapped{render::filter::trilinear, false, 1};
	d->texture({1}, &plain.image);
	d->present();
	d->texture({1}, &mipmapped.image);
	d->texture({2}, &mipmapped.image);
	std::array<std::vector<std::uint8_t>, 2> rgb;
	for (std::uint32_t slot{1}; slot != 3; ++slot)
	{
		d->clear({.color = true, .depth = true});
		textured_quad q{{slot}};
		q.call.viewport = {.x = 0, .y = 0, .size = {.width = 2, .height = 2}};
		d->draw(q.call);
		rgb.at(slot - 1) = drawing(*d);
	}
	BOOST_TEST((rgb[0] == rgb[1]));
	BOOST_TEST(pixels_other_than(rgb[1], clear_rgb) == 4u);
}

namespace {

using coverage = dcx::render::rtrace::coverage_rows;

/* The pixels a frame covers, as lines_coverage.h has them: a row from the
 * top per entry, bit x set where pixel x is not black.
 */
[[nodiscard]]
coverage coverage_of(const render::replayed_frame &f)
{
	coverage rows{};
	for (std::size_t y{0}; y != rows.size(); ++y)
		for (std::size_t x{0}; x != 64; ++x)
		{
			const auto i{(y * 64 + x) * 3};
			if (f.rgb[i] != 0 || f.rgb[i + 1] != 0 || f.rgb[i + 2] != 0)
				rows[y] |= std::uint64_t{1} << x;
		}
	return rows;
}

[[nodiscard]]
bool covers(const coverage &c, const int x, const int y)
{
	return x >= 0 && x < 64 && y >= 0 && y < 48 &&
	       ((c[static_cast<std::size_t>(y)] >> static_cast<unsigned>(x)) & 1u) != 0;
}

/* How far a frame's coverage is from GL's: the pixels only one covers, and
 * whether each of them lies next to a pixel both cover, so that the
 * difference is at the end or the edge of a line and not a line elsewhere
 * (a mirrored endpoint).
 */
struct coverage_difference
{
	std::size_t pixels{0};
	bool only_at_edges{true};
};

[[nodiscard]]
coverage_difference compare_coverage(const coverage &gl, const coverage &gpu)
{
	coverage_difference d;
	for (int y{0}; y != 48; ++y)
		for (int x{0}; x != 64; ++x)
		{
			if (covers(gl, x, y) == covers(gpu, x, y))
				continue;
			++d.pixels;
			bool next_to_both{false};
			for (int dy{-1}; dy <= 1; ++dy)
				for (int dx{-1}; dx <= 1; ++dx)
					next_to_both =
					    next_to_both || (covers(gl, x + dx, y + dy) && covers(gpu, x + dx, y + dy));
			d.only_at_edges = d.only_at_edges && next_to_both;
		}
	return d;
}

/* The largest channel difference between a frame and GL's colours
 * (lines_colours.h), and how many pixels differ by more than 2 levels, over
 * the pixels both cover.
 */
struct colour_difference
{
	int largest{0};
	std::size_t over_two{0};
};

[[nodiscard]]
colour_difference compare_colours(const std::span<const std::uint32_t> gl, const coverage &gl_mask,
                                  const render::replayed_frame &gpu)
{
	colour_difference d;
	std::size_t next{0};
	for (std::size_t y{0}; y != 48; ++y)
		for (std::size_t x{0}; x != 64; ++x)
		{
			if (((gl_mask[y] >> x) & 1u) == 0)
				continue;
			const auto g{gl[next++]};
			const auto i{(y * 64 + x) * 3};
			if (gpu.rgb[i] == 0 && gpu.rgb[i + 1] == 0 && gpu.rgb[i + 2] == 0)
				continue;
			int largest{0};
			for (std::size_t c{0}; c != 3; ++c)
				largest =
				    std::max(largest, std::abs(static_cast<int>((g >> (16u - 8u * c)) & 0xffu) -
					                           gpu.rgb[i + c]));
			d.largest = std::max(d.largest, largest);
			d.over_two += largest > 2 ? 1u : 0u;
		}
	return d;
}

}

/* Test R3 on the lines trace on Metal (#32): the loop, strip and points of
 * frame 2 have GL's hash, and so does frame 1 (width 2).  Frames 0, 3 and 4
 * cover GL's pixels but at the ends of lines, in the diamond-exit rule's
 * ties, which quads cannot match.  Measured, frames 0-4: 14, 0, 0, 2, 1 of
 * 3072 pixels differ, each next to a pixel both cover; the limits add 3
 * (0.1 %) where a frame differs, for another driver's ties (#37).  A
 * mirrored endpoint or a misplaced line leaves many more.  On the pixels
 * both cover the colours are GL's but for 1 level in frame 0 (ADR 2: GL
 * rounds the exact interpolation to nearest, the quad's value is up to 0.6
 * level off it, cause open); a diagonal that interpolates along the wrong
 * axis is 20 levels or more off, so the limit of 1 holds the major axis
 * (`x_major`) as well.
 */
BOOST_AUTO_TEST_CASE(lines_trace_frames_match_gl_within_the_tolerance)
{
	const std::array<std::size_t, 5> limit{{17, 0, 0, 5, 4}};
	const std::array<int, 5> colour_limit{{1, 0, 0, 0, 0}};
	const std::array<std::size_t, 5> colour_count_limit{{0, 0, 0, 0, 0}};
	BOOST_REQUIRE(sdlgpu::device::create(test_config(target))->driver() == "metal");
	const auto frames{replayed_frames(dcx::render::rtrace::lines_trace())};
	BOOST_REQUIRE(frames.size() == limit.size());
	for (std::size_t f{0}; f != frames.size(); ++f)
	{
		const auto d{
		    compare_coverage(dcx::render::rtrace::lines_gl_coverage[f], coverage_of(frames[f]))};
		BOOST_TEST_CONTEXT("frame " << f)
		{
			BOOST_TEST(d.pixels <= limit[f]);
			BOOST_TEST(d.only_at_edges);
		}
		std::cout << "lines frame " << f << ": " << d.pixels << " px off GL, hash " << std::hex
		          << frames[f].hash << std::dec << "\n";
		if (f == 2)
			continue;
		const auto c{compare_colours(dcx::render::rtrace::lines_gl_colours[f],
		                             dcx::render::rtrace::lines_gl_coverage[f], frames[f])};
		BOOST_TEST_CONTEXT("frame " << f)
		{
			BOOST_TEST(c.largest <= colour_limit[f]);
			BOOST_TEST(c.over_two <= colour_count_limit[f]);
		}
		std::cout << "lines frame " << f << ": colours up to " << c.largest << " levels off, "
		          << c.over_two << " px over 2\n";
	}
	BOOST_TEST(frames[2].hash == 0x9000b78311b0898eu);
}

/* Test that lines and points draw whatever cull mode the draw asks for:
 * GL culls triangles only, and ogl_ulinec inherits the ambient mode
 * (similar/arch/ogl/gr.cpp), so the quads of a line, in either direction,
 * must not be culled.  The lines trace's spokes, drawn forward and with
 * every pair reversed, make the same frame with cull front as with none.
 */
BOOST_AUTO_TEST_CASE(lines_draw_whatever_the_cull_mode)
{
	namespace rt = dcx::render::rtrace;
	auto spokes{rt::sample_spokes(32.37f, 24.81f)};
	auto reversed{spokes};
	for (std::size_t i{0}; i + 1 < reversed.size(); i += 2)
		std::swap(reversed[i], reversed[i + 1]);
	render::trace::writer w{rt::sample_target};
	std::uint32_t frame{0};
	for (const auto *v : {&spokes, &reversed})
		for (const auto mode : {render::cull::none, render::cull::front})
		{
			w.clear({.color = true, .depth = true});
			auto c{rt::line_draw(render::topology::lines, *v, 2)};
			c.state.cull = mode;
			w.draw(c);
			w.present({.frame = frame++});
		}
	const auto frames{replayed_frames(w.take())};
	BOOST_REQUIRE(frames.size() == 4u);
	BOOST_TEST((coverage_of(frames[0]) != coverage{}));
	BOOST_TEST((coverage_of(frames[2]) != coverage{}));
	BOOST_TEST(frames[1].hash == frames[0].hash);
	BOOST_TEST(frames[3].hash == frames[2].hash);
}

namespace {

/* A device that expands lines on the CPU after the divide, as the spike's
 * push_wide_line does (replay_capture.c:352-385): each endpoint goes
 * through P * MV and is divided by w, the parallelogram is built in window
 * pixels, and the triangles are drawn in NDC.  There is no clip first, so
 * an endpoint behind the eye (w < 0) lands mirrored through the centre of
 * the screen.  A reference for the trace to catch, not an adapter.
 */
class divide_first_device final : public render::device
{
	render::device &inner_;

  public:
	explicit divide_first_device(render::device &inner)
	    : render::device{inner.caps()}, inner_{inner}
	{}
	void draw(const render::draw_call &call) override
	{
		if (call.topology != render::topology::lines)
			return inner_.draw(call);
		const auto view{render::expansion_view_of(call)};
		const double vw{static_cast<double>(call.viewport.size.width)};
		const double vh{static_cast<double>(call.viewport.size.height)};
		std::vector<render::vertex> list;
		for (std::size_t i{0}; i + 1 < call.vertices.size(); i += 2)
		{
			std::array<std::array<double, 3>, 2> w{};
			for (std::size_t k{0}; k != 2; ++k)
			{
				const auto c{render::detail::clip_of(view, call.vertices[i + k].pos)};
				w[k] = {
				    {(c[0] / c[3] * 0.5 + 0.5) * vw, (c[1] / c[3] * 0.5 + 0.5) * vh, c[2] / c[3]}};
			}
			const bool x_major{std::abs(w[1][0] - w[0][0]) >= std::abs(w[1][1] - w[0][1])};
			const double h{call.state.line_width / 2};
			const double ox{x_major ? 0 : h}, oy{x_major ? h : 0};
			const auto corner{[&](const std::size_t k, const double sign) {
				render::vertex v{call.vertices[i + k]};
				v.pos = {{static_cast<float>((w[k][0] + sign * ox) / vw * 2 - 1),
				          static_cast<float>((w[k][1] + sign * oy) / vh * 2 - 1),
				          static_cast<float>(w[k][2])}};
				return v;
			}};
			/* One at a time: GCC's -Wmissing-braces rejects the braced list. */
			for (const auto &[k, sign] : {std::pair{0u, -1}, std::pair{0u, 1}, std::pair{1u, -1},
			                              std::pair{1u, -1}, std::pair{0u, 1}, std::pair{1u, 1}})
				list.push_back(corner(k, sign));
		}
		render::draw_call out{call};
		out.topology = render::topology::triangles;
		out.vertices = list;
		out.state.cull = render::cull::none;
		out.transforms = {
		    .projection =
		        render::ortho{
		            .left = -1, .right = 1, .bottom = -1, .top = 1, .z_near = 1, .z_far = -1},
		    .modelview = render::identity{}};
		inner_.draw(out);
	}
	void texture(const render::texture_slot slot, const render::texture_image *const image) override
	{
		inner_.texture(slot, image);
	}
	void clear(const render::clear_targets targets) override
	{
		inner_.clear(targets);
	}
	void present() override
	{
		inner_.present();
	}
	void read_pixels(const render::read_source source, const render::read_rect &rect,
	                 const render::pixel_format format,
	                 const std::span<std::uint8_t> pixels) override
	{
		inner_.read_pixels(source, rect, format, pixels);
	}
};

}

/* Test that the lines trace catches a divide before the clip (#32): the
 * spike's expansion, on the CPU after the divide, mirrors the endpoint
 * behind the eye in frame 4 to the other side of the screen, so its frame
 * leaves far more than the tolerance's single pixel off GL's, while the
 * adapter's clip-space expansion stays within it.  The mirroring is derived
 * from the code (c[0] / c[3] with c[3] < 0), and this test is its
 * observation.
 */
BOOST_AUTO_TEST_CASE(dividing_before_the_clip_mirrors_an_endpoint_behind_the_eye)
{
	auto d{sdlgpu::device::create(
	    {.target = target, .debug_mode = true, .driver = {}, .clear_rgba = {}})};
	divide_first_device naive{*d};
	const auto trace{dcx::render::rtrace::lines_trace()};
	render::trace::reader r{trace};
	BOOST_REQUIRE(r.header().has_value());
	std::vector<render::replayed_frame> frames;
	const auto done{render::replay(
	    r, naive, [&frames](const render::replayed_frame &f) { frames.push_back(f); })};
	BOOST_TEST(done.has_value());
	BOOST_REQUIRE(frames.size() == 5u);
	const auto mirrored{
	    compare_coverage(dcx::render::rtrace::lines_gl_coverage[4], coverage_of(frames[4]))};
	std::cout << "lines frame 4 divided first: " << mirrored.pixels << " px off GL\n";
	BOOST_TEST(mirrored.pixels > 20u);
}

/* Test the alpha test by pixels, on any driver (#29): the 4x4 texture's
 * blocks are 16 x 12 pixels, and a texel whose alpha is below the reference
 * shows the clear colour: five blocks at 0.02, twelve at 0.8, none at
 * alpha_test_off; the opaque texture discards none at 0.8 and the untextured
 * quad of vertex alpha 0.5 is discarded whole; the discarded texels of the
 * 3D view's wall leave the far wall's grey.
 */
BOOST_AUTO_TEST_CASE(alpha_test_discards_below_the_reference)
{
	const auto frames{replayed_frames(dcx::render::rtrace::alpha_trace())};
	BOOST_REQUIRE(frames.size() == 6u);
	constexpr std::size_t block{std::size_t{16} * 12};
	BOOST_TEST(pixels_of(frames[0], {{0, 0, 0}}) == 5 * block);
	BOOST_TEST(pixels_of(frames[1], {{0, 0, 0}}) == 12 * block);
	BOOST_TEST(pixels_of(frames[2], {{0, 0, 0}}) == 0u);
	BOOST_TEST(pixels_of(frames[3], {{0, 0, 0}}) == std::size_t{32} * 48);
	BOOST_TEST(pixels_of(frames[4], {{0, 0, 0}}) == 0u);
	/* A fragment whose alpha equals the reference passes (GL_GEQUAL). */
	BOOST_TEST(pixels_of(frames[5], {{0, 0, 0}}) == 15 * block);
	BOOST_TEST(pixels_of(frames[4], {{128, 128, 128}}) + pixels_of(frames[4], {{127, 127, 127}}) >
	           0u);
}

/* Test the alpha test after a 3D frame (#29), through the front end's own
 * state: before begin_3d_frame the title and menus draw with the alpha test
 * off (ref 0) and a texel of alpha 0 shows; after it, with 0.02, the same
 * draw discards the texel; after end_3d_frame the 2D drawing keeps the test.
 */
BOOST_AUTO_TEST_CASE(alpha_test_applies_after_a_3d_frame)
{
	auto d{sdlgpu::device::create(test_config(target))};
	const dcx::render::rtrace::alpha_texture clear{true};
	d->texture({1}, &clear.image);
	render::ambient a;
	a.viewport = {.x = 0, .y = 0, .size = target};
	/* Blending off, so that a texel's colour shows whatever its alpha. */
	a.blending = false;
	const auto q{dcx::render::rtrace::sample_quad(dcx::render::rtrace::flat({{1, 1, 1, 1}}), 1)};
	const auto shown{[&] {
		d->clear({.color = true, .depth = true});
		d->draw(a.fan(q, {1}));
		return pixels_other_than(drawing(*d), clear_rgb);
	}};
	const std::size_t all{std::size_t{target.width} * target.height};
	constexpr std::size_t block{std::size_t{16} * 12};
	BOOST_TEST(shown() == all);
	render::begin_3d_frame(*d, a, 1.f);
	/* The 3D frame's state, drawn flat: only its alpha test is on trial. */
	a.blending = false;
	a.transforms = {render::screen_ortho, render::identity{}};
	a.cull = render::cull::none;
	a.depth = render::depth::off;
	BOOST_TEST(shown() == all - 5 * block);
	render::end_3d_frame(a);
	BOOST_TEST(shown() == all - 5 * block);
}

/* Test that the transfer ring grows on a GPU: after a small frame that is
 * presented and not waited for, a frame of 2000 quads (432 000 bytes of
 * vertices, past the first 64 KiB) draws its first and last quads where
 * they belong, with still one transfer and one vertex buffer, and a small
 * frame after it keeps their size.
 */
BOOST_AUTO_TEST_CASE(transfer_ring_grows_and_keeps_its_size)
{
	auto d{sdlgpu::device::create(test_config(target))};
	const auto ledger{d->ledger()};
	d->clear({.color = true, .depth = true});
	const quad small{{{0, 0, 1, 1}}};
	d->draw(small.call);
	d->present();
	const auto first{d->upload_buffer_sizes()};
	BOOST_TEST(first.vertices == 65536u);
	d->clear({.color = true, .depth = true});
	std::vector<std::unique_ptr<quad>> quads;
	for (int i{0}; i != 1999; ++i)
		quads.push_back(std::make_unique<quad>(std::array<float, 4>{{1, 0, 0, 1}}));
	quads.push_back(std::make_unique<quad>(std::array<float, 4>{{0, 1, 0, 1}}, 0.5f));
	for (const auto &q : quads)
		d->draw(q->call);
	const auto rgb{drawing(*d)};
	const std::span<const std::uint8_t> all{rgb};
	BOOST_TEST(pixels_other_than(all.first(all.size() / 2), {{0, 255, 0}}) == 0u);
	BOOST_TEST(pixels_other_than(all.subspan(all.size() / 2), {{255, 0, 0}}) == 0u);
	BOOST_TEST(ledger->counts().buffers == 2u);
	const auto grown{d->upload_buffer_sizes()};
	BOOST_TEST(grown.vertices == 524288u);
	BOOST_TEST(grown.transfer == 524288u);
	d->clear({.color = true, .depth = true});
	d->draw(small.call);
	d->present();
	BOOST_TEST((d->upload_buffer_sizes() == grown));
	BOOST_TEST(ledger->counts().buffers == 2u);
	BOOST_TEST(pixels_other_than(drawing(*d), {{0, 0, 255}}) == 0u);
}

/* Test that front culling culls counter-clockwise faces, GL's front faces:
 * the quad wound counter-clockwise draws nothing, the same quad wound
 * clockwise draws.
 */
BOOST_AUTO_TEST_CASE(front_culling_culls_counter_clockwise)
{
	auto d{sdlgpu::device::create(test_config(target))};
	d->clear({.color = true, .depth = true});
	const quad ccw{{{1, 0, 0, 1}}, 0, {.cull = render::cull::front}};
	d->draw(ccw.call);
	BOOST_TEST(pixels_other_than(drawing(*d), clear_rgb) == 0u);
	quad cw{{{1, 0, 0, 1}}, 0, {.cull = render::cull::front}};
	std::ranges::reverse(cw.vertices);
	d->draw(cw.call);
	BOOST_TEST(pixels_other_than(drawing(*d), {{255, 0, 0}}) == 0u);
}

namespace {

/* A quad over the whole target at depth z (the game's 2D ortho maps z to
 * GL's window depth (1 - z) / 2), in colour rgba, with depth mode m.
 */
struct depth_quad : quad
{
	depth_quad(const std::array<float, 4> &rgba, const float z, const render::depth m)
	    : quad{rgba, 0, {.depth = m}}
	{
		for (auto &v : vertices)
			v.pos[2] = z;
	}
};

}

/* Test that test_and_write keeps the nearer of two draws, whichever comes
 * last, and lets a draw at equal depth pass (LEQUAL), in both halves of
 * the depth range.
 */
BOOST_AUTO_TEST_CASE(depth_test_keeps_the_nearer)
{
	for (const float near_z : {0.5f, -0.2f})
	{
		BOOST_TEST_CONTEXT("near z " << near_z)
		{
			const float far_z{near_z - 0.4f};
			auto d{sdlgpu::device::create(test_config(target))};
			d->clear({.color = true, .depth = true});
			const depth_quad near_red{{{1, 0, 0, 1}}, near_z, render::depth::test_and_write};
			const depth_quad far_green{{{0, 1, 0, 1}}, far_z, render::depth::test_and_write};
			d->draw(near_red.call);
			d->draw(far_green.call);
			BOOST_TEST(pixels_other_than(drawing(*d), {{255, 0, 0}}) == 0u);
			const depth_quad equal_blue{{{0, 0, 1, 1}}, near_z, render::depth::test_and_write};
			d->draw(equal_blue.call);
			BOOST_TEST(pixels_other_than(drawing(*d), {{0, 0, 255}}) == 0u);
		}
	}
}

/* Test that a draw with depth off writes no depth: a farther draw with
 * test_and_write after it still passes against the cleared depth.
 */
BOOST_AUTO_TEST_CASE(depth_off_writes_no_depth)
{
	auto d{sdlgpu::device::create(test_config(target))};
	d->clear({.color = true, .depth = true});
	const depth_quad near_red{{{1, 0, 0, 1}}, 0.5f, render::depth::off};
	const depth_quad far_green{{{0, 1, 0, 1}}, -0.5f, render::depth::test_and_write};
	d->draw(near_red.call);
	d->draw(far_green.call);
	BOOST_TEST(pixels_other_than(drawing(*d), {{0, 255, 0}}) == 0u);
}

/* Test that a textured quad samples its texture as GL does: the texture's
 * first row at v = 0, the bottom of the target, read back last; nearest
 * filtering gives four solid quadrants.
 */
BOOST_AUTO_TEST_CASE(textured_quad_samples_its_texture)
{
	auto d{sdlgpu::device::create(test_config(target))};
	const auto image{checker()};
	d->texture({1}, &image.image);
	d->clear({.color = true, .depth = true});
	const textured_quad q{{1}};
	d->draw(q.call);
	const auto rgb{drawing(*d)};
	BOOST_TEST(block_other_than(rgb, 0, 24, 32, 24, red) == 0u);
	BOOST_TEST(block_other_than(rgb, 32, 24, 32, 24, green) == 0u);
	BOOST_TEST(block_other_than(rgb, 0, 0, 32, 24, blue) == 0u);
	BOOST_TEST(block_other_than(rgb, 32, 0, 32, 24, white) == 0u);
}

/* Test that a trilinear texture magnifies linearly: the checker drawn over
 * the target is solid near each quadrant's centre, where the clamped
 * filter reads one texel, and blends across the boundary between red and
 * green, where nearest filtering would give one or the other.
 */
BOOST_AUTO_TEST_CASE(trilinear_texture_blends_when_magnified)
{
	auto d{sdlgpu::device::create(test_config(target))};
	const auto image{checker(render::filter::trilinear)};
	d->texture({1}, &image.image);
	d->clear({.color = true, .depth = true});
	const textured_quad q{{1}};
	d->draw(q.call);
	const auto rgb{drawing(*d)};
	/* Row 36 from the top is row 11 from the bottom: texel row 0 alone. */
	BOOST_TEST(block_other_than(rgb, 15, 36, 1, 1, red) == 0u);
	BOOST_TEST(block_other_than(rgb, 48, 36, 1, 1, green) == 0u);
	BOOST_TEST(block_other_than(rgb, 15, 11, 1, 1, blue) == 0u);
	BOOST_TEST(block_other_than(rgb, 48, 11, 1, 1, white) == 0u);
	for (const std::uint32_t x : {31u, 32u})
	{
		BOOST_TEST(block_other_than(rgb, x, 36, 1, 1, red) == 1u);
		BOOST_TEST(block_other_than(rgb, x, 36, 1, 1, green) == 1u);
	}
}

/* Test that a slot given a new image after a draw sampled it, in the same
 * frame, keeps the earlier draw's image: the top half drawn before the
 * change shows the checker, the bottom half after it the new all-green
 * image.
 */
BOOST_AUTO_TEST_CASE(texture_changed_mid_frame_keeps_earlier_draws)
{
	auto d{sdlgpu::device::create(test_config(target))};
	const auto image{checker()};
	d->texture({1}, &image.image);
	d->clear({.color = true, .depth = true});
	const textured_quad top{{1}, 0.5f};
	d->draw(top.call);
	const texture_pixels all_green{
	    {{0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255}}};
	d->texture({1}, &all_green.image);
	textured_quad bottom{{1}};
	bottom.call.viewport = {.x = 0, .y = 0, .size = {.width = 64, .height = 24}};
	d->draw(bottom.call);
	d->present();
	std::vector<std::uint8_t> rgb(render::image_bytes(target, render::pixel_format::rgb8));
	d->read_pixels(render::read_source::presented, {.x = 0, .y = 0, .size = target},
	               render::pixel_format::rgb8, rgb);
	BOOST_TEST(block_other_than(rgb, 0, 0, 32, 12, blue) == 0u);
	BOOST_TEST(block_other_than(rgb, 32, 0, 32, 12, white) == 0u);
	BOOST_TEST(block_other_than(rgb, 0, 12, 32, 12, red) == 0u);
	BOOST_TEST(block_other_than(rgb, 0, 24, 64, 24, green) == 0u);
}

/* Test that the frames of a movie stream through one texture as the game
 * streams them (#36): ogl_ubitblt_i uploads each frame to the movie slot,
 * draws it and releases the slot, before the present.  Ten such frames
 * create the texture once, submit no command buffer before each present,
 * and read back as themselves.  The release keeps the texture as a spare,
 * which stays alive until a frame ends with the slot given no image: the
 * present after the last frame's destroys it.  The count is of
 * creations, not of live textures, which a texture made again each frame
 * would keep at one.
 */
BOOST_AUTO_TEST_CASE(movie_frames_stream_through_one_texture)
{
	auto d{sdlgpu::device::create(test_config(target))};
	const auto ledger{d->ledger()};
	using kind = sdlgpu::resource_ledger::kind;
	const auto base_live{ledger->counts().textures};
	const auto base_created{ledger->created_count(kind::texture)};
	constexpr render::texture_slot movie{900};
	std::vector<std::uint8_t> previous;
	for (unsigned n{0}; n != 10; ++n)
	{
		const movie_frame frame{{8, 4}, n};
		const auto before{ledger->flush_count()};
		std::size_t before_present{0};
		const auto rgb{draw_movie_frame(*d, movie, frame, &before_present)};
		BOOST_TEST_CONTEXT("frame " << n)
		{
			BOOST_TEST(before_present == before);
			BOOST_TEST(ledger->flush_count() == before + 1);
			/* The target's first pixel, top left, is the frame's last row's
			 * first texel (v grows upward, nearest filtering).
			 */
			BOOST_TEST(rgb.at(0) == frame.rgba.at(std::size_t{3} * 8 * 4));
			BOOST_TEST(rgb != previous);
			BOOST_TEST(ledger->created_count(kind::texture) - base_created == 1u);
			BOOST_TEST(ledger->counts().textures == base_live + 1);
		}
		previous = rgb;
	}
	/* The movie ends: the last frame's present left the spare alive, and
	 * the next present, of a frame that gave the slot no image, destroys
	 * it.
	 */
	BOOST_TEST(ledger->counts().textures == base_live + 1);
	d->present();
	BOOST_TEST(ledger->counts().textures == base_live);
	BOOST_TEST(ledger->created_count(kind::texture) - base_created == 1u);
}

/* Test that a movie's texture is made again when the frame size changes and
 * not otherwise (#36): a second movie of another size gets one texture of
 * its own, which replaces the first's spare, and a movie of the first size
 * after the spare's destruction makes a third.
 */
BOOST_AUTO_TEST_CASE(movie_texture_is_remade_when_the_frame_size_changes)
{
	auto d{sdlgpu::device::create(test_config(target))};
	const auto ledger{d->ledger()};
	using kind = sdlgpu::resource_ledger::kind;
	const auto base_live{ledger->counts().textures};
	const auto base_created{ledger->created_count(kind::texture)};
	constexpr render::texture_slot movie{900};
	for (unsigned n{0}; n != 3; ++n)
		(void)draw_movie_frame(*d, movie, movie_frame{{8, 4}, n});
	BOOST_TEST(ledger->created_count(kind::texture) - base_created == 1u);
	for (unsigned n{0}; n != 3; ++n)
	{
		const movie_frame frame{{16, 8}, n};
		const auto rgb{draw_movie_frame(*d, movie, frame)};
		/* The 16x8 frame's own pixels, not the 8x4 frame's: the last
		 * column of its top row, at the target's top right.
		 */
		BOOST_TEST(rgb.at(std::size_t{63} * 3) == frame.rgba.at((std::size_t{7} * 16 + 15) * 4));
	}
	BOOST_TEST(ledger->created_count(kind::texture) - base_created == 2u);
	BOOST_TEST(ledger->counts().textures == base_live + 1);
	d->present();
	BOOST_TEST(ledger->counts().textures == base_live);
	/* The next movie, of the first size, makes its own texture. */
	(void)draw_movie_frame(*d, movie, movie_frame{{8, 4}, 0});
	BOOST_TEST(ledger->created_count(kind::texture) - base_created == 3u);
}

/* Test that a spare's one-frame lifetime counts from its latest release
 * (#36): a slot released, left through a present, given an image again and
 * released a second time (twice in a row, the second a no-op) outlives that
 * present and the next, not a texture the first release's present would have
 * destroyed, and goes with the second present after the last release.
 */
BOOST_AUTO_TEST_CASE(spare_lifetime_counts_from_the_latest_release)
{
	auto d{sdlgpu::device::create(test_config(target))};
	const auto ledger{d->ledger()};
	const auto base_live{ledger->counts().textures};
	constexpr render::texture_slot movie{900};
	const auto image{movie_frame{{8, 4}, 0}.image()};
	d->texture(movie, &image);
	d->texture(movie, nullptr);
	d->present();
	d->texture(movie, &image);
	d->present();
	BOOST_TEST(ledger->counts().textures == base_live + 1);
	d->present();
	BOOST_TEST(ledger->counts().textures == base_live + 1);
	d->texture(movie, nullptr);
	d->texture(movie, nullptr);
	d->present();
	BOOST_TEST(ledger->counts().textures == base_live + 1);
	d->present();
	BOOST_TEST(ledger->counts().textures == base_live);
}

/* Test that a slot released and given an image in the same frame, after a
 * draw of it, still draws the earlier image (#36): the new image's upload
 * encodes the recorded draw first, as before the release kept a spare, and
 * the spare is taken back, not made again.
 */
BOOST_AUTO_TEST_CASE(released_slot_given_an_image_after_a_draw_keeps_the_draw)
{
	auto d{sdlgpu::device::create(test_config(target))};
	const auto ledger{d->ledger()};
	using kind = sdlgpu::resource_ledger::kind;
	const auto base_created{ledger->created_count(kind::texture)};
	constexpr render::texture_slot movie{900};
	const movie_frame first{{8, 4}, 0}, second{{8, 4}, 5};
	const auto image{first.image()};
	d->texture(movie, &image);
	d->clear({.color = true, .depth = true});
	textured_quad q{movie};
	q.call.state.blend = render::blend::none;
	d->draw(q.call);
	d->texture(movie, nullptr);
	const auto flushes{ledger->flush_count()};
	const auto again{second.image()};
	d->texture(movie, &again);
	BOOST_TEST(ledger->flush_count() == flushes + 1);
	d->present();
	const auto rgb{presented(*d)};
	BOOST_TEST(rgb.at(0) == first.rgba.at(std::size_t{3} * 8 * 4));
	BOOST_TEST(ledger->created_count(kind::texture) - base_created == 1u);
}

/* Test that a device resized to target draws and reads back at target's
 * size with the textures its slots held before: slot 1's, uploaded by an
 * earlier present, and slot 20001's, whose upload still waited beside a
 * draw.  The drawing starts at the clear colour, nothing is presented until the next
 * present, and no object is left over from the old targets.
 */
BOOST_AUTO_TEST_CASE(resized_device_keeps_its_textures)
{
	const auto d{sdlgpu::device::create(test_config({.width = 96, .height = 72}))};
	constexpr render::texture_slot movie_slot{20001};
	const auto pixels{checker()};
	d->texture({1}, &pixels.image);
	d->draw(textured_quad{{1}}.call);
	d->present();
	const texture_pixels grey{{{9, 9, 9, 255, 9, 9, 9, 255, 9, 9, 9, 255, 9, 9, 9, 255}}};
	d->texture(movie_slot, &grey.image);
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	const auto counts{d->ledger()->counts()};
	d->resize(target, 1);
	BOOST_TEST((d->ledger()->counts() == counts));
	BOOST_TEST(pixels_other_than(presented(*d), {{0, 0, 0}}) == 0u);
	d->draw(textured_quad{movie_slot, 0.5f}.call);
	const auto half{drawing(*d)};
	BOOST_TEST(block_other_than(half, 0, 0, 64, 24, {{9, 9, 9}}) == 0u);
	BOOST_TEST(block_other_than(half, 0, 24, 64, 24, clear_rgb) == 0u);
	d->draw(textured_quad{{1}}.call);
	d->present();
	const auto rgb{presented(*d)};
	BOOST_TEST(block_other_than(rgb, 0, 24, 32, 24, red) == 0u);
	BOOST_TEST(block_other_than(rgb, 32, 24, 32, 24, green) == 0u);
	BOOST_TEST(block_other_than(rgb, 0, 0, 32, 24, blue) == 0u);
	BOOST_TEST(block_other_than(rgb, 32, 0, 32, 24, white) == 0u);
}

/* Test that a resize to the size the device has keeps the image: the game
 * sets its canvas at every mode set.
 */
BOOST_AUTO_TEST_CASE(resize_to_the_same_size_changes_nothing)
{
	const auto d{sdlgpu::device::create(test_config(target))};
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	d->present();
	d->resize(target, 1);
	BOOST_TEST(pixels_other_than(presented(*d), red) == 0u);
	BOOST_TEST(pixels_other_than(drawing(*d), red) == 0u);
}

/* Test that a resize whose targets cannot be made throws and leaves the
 * device as it was, its recorded draw and presented image included; so
 * does one to no pixels.
 */
BOOST_AUTO_TEST_CASE(failed_resize_keeps_the_old_targets)
{
	auto c{test_config(target)};
	c.refuse_targets = [](const render::extent size, std::uint32_t) { return size.width > 64; };
	const auto d{sdlgpu::device::create(c)};
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	d->present();
	d->draw(quad{{{0, 1, 0, 1}}, 0.5f}.call);
	const auto counts{d->ledger()->counts()};
	BOOST_CHECK_THROW(d->resize({.width = 96, .height = 72}, 1), std::runtime_error);
	BOOST_CHECK_THROW(d->resize({.width = 0, .height = 48}, 1), std::runtime_error);
	BOOST_TEST((d->ledger()->counts() == counts));
	BOOST_TEST(pixels_other_than(presented(*d), red) == 0u);
	const auto rgb{drawing(*d)};
	BOOST_TEST(block_other_than(rgb, 0, 0, 64, 24, green) == 0u);
	BOOST_TEST(block_other_than(rgb, 0, 24, 64, 24, red) == 0u);
}

/* Test that a resize whose targets cannot be made with the samples the
 * device has takes 2, then 1, and reports the count, with the slots'
 * textures and pipelines that fit it; that a size it can have keeps the
 * count and the pipelines; and that where none can be made it throws and
 * keeps the old count, targets and image.
 */
BOOST_AUTO_TEST_CASE(resize_falls_back_to_fewer_samples)
{
	std::vector<std::uint32_t> refused;
	auto c{multisampled_config(4)};
	c.refuse_targets = [&refused](render::extent, const std::uint32_t n) {
		return std::ranges::contains(refused, n);
	};
	using kind = sdlgpu::resource_ledger::kind;
	for (const std::uint32_t reached : {2u, 1u})
	{
		refused.clear();
		const auto d{sdlgpu::device::create(c)};
		BOOST_REQUIRE(d->samples() == 4u);
		const auto pixels{checker()};
		d->texture({1}, &pixels.image);
		d->draw(textured_quad{{1}}.call);
		const auto built{d->ledger()->created_count(kind::pipeline)};
		constexpr render::extent larger{.width = 96, .height = 72};
		BOOST_TEST(d->resize(larger, 4) == 4u);
		BOOST_TEST(d->ledger()->created_count(kind::pipeline) == built);
		quad whole{{{1, 0, 0, 1}}};
		whole.call.viewport.size = larger;
		d->draw(whole.call);
		d->present();
		refused = {4, 2, 1};
		BOOST_CHECK_THROW(d->resize(target, 4), std::runtime_error);
		BOOST_TEST(d->samples() == 4u);
		BOOST_TEST(pixels_other_than(presented(*d), red) == 0u);
		refused = reached == 2 ? std::vector<std::uint32_t>{4} : std::vector<std::uint32_t>{4, 2};
		BOOST_TEST(d->resize(target, 4) == reached);
		BOOST_TEST(d->samples() == reached);
		d->draw(textured_quad{{1}}.call);
		d->present();
		BOOST_TEST(block_other_than(presented(*d), 0, 0, 32, 24, blue) == 0u);
	}
}

/* Test that resize takes a device from 1 sample to 4 and back: each
 * time an edge resolves as the count asks, a slot's texture stays, the
 * pipeline set is built once, presented reads zero until the next present
 * and no object is left over.
 */
BOOST_AUTO_TEST_CASE(another_sample_count_keeps_the_textures)
{
	const auto d{sdlgpu::device::create(multisampled_config(1))};
	const auto pixels{checker()};
	d->texture({1}, &pixels.image);
	d->present();
	const auto one_sample{d->ledger()->counts()};
	using kind = sdlgpu::resource_ledger::kind;
	for (const std::uint32_t n : {4u, 1u})
	{
		d->draw(quad{{{1, 0, 0, 1}}}.call);
		const auto built{d->ledger()->created_count(kind::pipeline)};
		BOOST_TEST(d->resize(target, n) == n);
		BOOST_TEST(d->samples() == n);
		BOOST_TEST(d->ledger()->created_count(kind::pipeline) - built == 40u);
		BOOST_TEST(d->ledger()->counts().textures == one_sample.textures + (n > 1 ? 1 : 0));
		BOOST_TEST(d->ledger()->counts().pipelines == 40u);
		BOOST_TEST(pixels_other_than(presented(*d), {{0, 0, 0}}) == 0u);
		d->draw(quad{{{1, 1, 1, 1}}, edge_y0}.call);
		BOOST_TEST(half_covered(red_at(drawing(*d), 10, edge_row)) == (n > 1));
		d->draw(textured_quad{{1}}.call);
		d->present();
		BOOST_TEST(block_other_than(presented(*d), 0, 0, 32, 24, blue) == 0u);
	}
}

/* Test that resize to the size and count the device has keeps the image and
 * builds nothing.
 */
BOOST_AUTO_TEST_CASE(the_same_sample_count_changes_nothing)
{
	const auto d{sdlgpu::device::create(multisampled_config(4))};
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	d->present();
	using kind = sdlgpu::resource_ledger::kind;
	const auto built{d->ledger()->created_count(kind::pipeline)};
	BOOST_TEST(d->resize(target, 4) == 4u);
	BOOST_TEST(d->ledger()->created_count(kind::pipeline) == built);
	BOOST_TEST(pixels_other_than(presented(*d), red) == 0u);
}

/* Test that where targets of the count wanted cannot be made, resize
 * tries 2, then 1, and reports the count it reached; where none can be, or
 * the next one is the count the device has, the device keeps its targets
 * and its image.
 */
BOOST_AUTO_TEST_CASE(another_sample_count_falls_back_to_2_then_1)
{
	std::vector<std::uint32_t> refused;
	auto c{test_config(target)};
	c.refuse_targets = [&refused](render::extent, const std::uint32_t n) {
		return std::ranges::contains(refused, n);
	};
	const auto d{sdlgpu::device::create(c)};
	BOOST_REQUIRE(d->probed().common.supports_samples(2));
	refused = {4};
	BOOST_TEST(d->resize(target, 4) == 2u);
	BOOST_TEST(d->samples() == 2u);
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	d->present();
	BOOST_TEST(d->resize(target, 4) == 2u);
	BOOST_TEST(pixels_other_than(presented(*d), red) == 0u);
	refused = {4, 2, 1};
	BOOST_CHECK_THROW(d->resize(target, 1), std::runtime_error);
	BOOST_TEST(d->samples() == 2u);
	BOOST_TEST(pixels_other_than(presented(*d), red) == 0u);
	BOOST_TEST(pixels_other_than(drawing(*d), red) == 0u);
	refused = {4};
	BOOST_TEST(d->resize(target, 1) == 1u);
	refused = {4, 2};
	BOOST_TEST(d->resize(target, 4) == 1u);
}

/* Test that a count whose targets fail halfway gives back what it made
 * before the next count is tried: SDL only queues a release, and the memory
 * may be what the next count needs.
 */
BOOST_AUTO_TEST_CASE(a_failed_count_frees_its_targets_before_the_next)
{
	std::vector<std::int64_t> at_attempt;
	auto c{test_config(target)};
	c.refuse_targets = [&at_attempt](render::extent, std::uint32_t) {
		at_attempt.push_back(live_allocations);
		return false;
	};
	c.refuse_depth = [](render::extent, const std::uint32_t n) { return n > 1; };
	const auto d{sdlgpu::device::create(c)};
	/* The first round also grows SDL's lists, which stay. */
	for (unsigned round{0}; round != 2; ++round)
	{
		d->resize(target, 1);
		at_attempt.clear();
		BOOST_TEST(d->resize(target, 4) == 1u);
	}
	BOOST_REQUIRE(at_attempt.size() == 2u);
	BOOST_TEST(at_attempt.at(1) == at_attempt.at(0));
}

/* Test that a submit that fails while the targets change is reported as
 * itself: no lower count is tried, and the device keeps the count it has.
 */
BOOST_AUTO_TEST_CASE(a_failed_submit_costs_no_samples)
{
	bool fail_next{false};
	auto c{multisampled_config(4)};
	c.refuse_submit = [&fail_next] { return std::exchange(fail_next, false); };
	const auto d{sdlgpu::device::create(c)};
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	fail_next = true;
	BOOST_CHECK_THROW(d->resize({.width = 96, .height = 72}, 4), std::runtime_error);
	BOOST_TEST(d->samples() == 4u);
	fail_next = true;
	BOOST_CHECK_THROW(d->resize(target, 2), std::runtime_error);
	BOOST_TEST(d->samples() == 4u);
	BOOST_TEST(d->resize(target, 2) == 2u);
}

/* Test that a resize to no pixels blames no sample count in the log. */
BOOST_AUTO_TEST_CASE(a_resize_to_no_pixels_logs_no_sample_count)
{
	const auto d{sdlgpu::device::create(multisampled_config(4))};
	const logged_lines log;
	BOOST_CHECK_THROW(d->resize({.width = 0, .height = 48}, 4), std::runtime_error);
	BOOST_TEST(logged_lines::with("samples") == 0u);
}

/* Test that a canvas too large for the player's sample count draws with
 * fewer, and that the next one that has room for them gets them back.
 */
BOOST_AUTO_TEST_CASE(a_canvas_gets_its_samples_back)
{
	constexpr render::extent large{.width = 128, .height = 96};
	auto c{multisampled_config(4)};
	c.refuse_targets = [&large](const render::extent size, const std::uint32_t n) {
		return size == large && n > 1;
	};
	const auto d{sdlgpu::device::create(c)};
	BOOST_TEST(!sdlgpu::fit_canvas(*d, large, 4).has_value());
	BOOST_TEST(d->samples() == 1u);
	BOOST_TEST(!sdlgpu::fit_canvas(*d, target, 4).has_value());
	BOOST_TEST(d->samples() == 4u);
}

/* Test that a canvas that cannot have the samples asked for costs one try at
 * them, however often the game sets the same one (each close of a menu does),
 * and that another count asked for is tried.
 */
BOOST_AUTO_TEST_CASE(a_count_the_size_cannot_have_is_tried_once)
{
	constexpr render::extent large{.width = 128, .height = 96};
	unsigned tried{0};
	auto c{multisampled_config(4)};
	c.refuse_targets = [&tried, &large](const render::extent size, const std::uint32_t n) {
		tried += n == 4;
		return size == large && n == 4;
	};
	const auto d{sdlgpu::device::create(c)};
	tried = 0;
	for (unsigned mode_set{0}; mode_set != 3; ++mode_set)
	{
		BOOST_TEST(!sdlgpu::fit_canvas(*d, large, 4).has_value());
		BOOST_TEST(d->samples() == 2u);
	}
	BOOST_TEST(tried == 1u);
	BOOST_TEST(!sdlgpu::fit_canvas(*d, large, 1).has_value());
	BOOST_TEST(d->samples() == 1u);
	BOOST_TEST(!sdlgpu::fit_canvas(*d, large, 4).has_value());
	BOOST_TEST(d->samples() == 2u);
	BOOST_TEST(tried == 2u);
}

/* Test that a refused canvas says why and leaves the device drawing at the
 * size it had.
 */
BOOST_AUTO_TEST_CASE(a_refused_canvas_keeps_the_size)
{
	constexpr render::extent large{.width = 128, .height = 96};
	auto c{multisampled_config(4)};
	c.refuse_targets = [&large](const render::extent size, std::uint32_t) { return size == large; };
	const auto d{sdlgpu::device::create(c)};
	const auto refused{sdlgpu::fit_canvas(*d, large, 4)};
	BOOST_REQUIRE(refused.has_value());
	BOOST_TEST(refused.value().contains("refuses the targets"));
	BOOST_TEST(d->samples() == 4u);
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	BOOST_TEST(pixels_other_than(drawing(*d), red) == 0u);
}

/* Test that the texture count is the slots with an image: a released one is
 * out of it although its texture stays for a while.
 */
BOOST_AUTO_TEST_CASE(texture_count_leaves_released_slots_out)
{
	const auto d{sdlgpu::device::create(test_config(target))};
	const std::vector<std::uint8_t> rgba(4, 255);
	const render::texture_image white{{.size = {.width = 1, .height = 1},
	                                   .format = render::texture_format::rgba8,
	                                   .filter = render::filter::nearest,
	                                   .anisotropic = false,
	                                   .has_transparency = false},
	                                  rgba};
	d->texture({1}, &white);
	d->texture({2}, &white);
	BOOST_TEST(d->texture_count() == 2u);
	d->texture({1}, nullptr);
	BOOST_TEST(d->texture_count() == 1u);
	d->texture({1}, &white);
	BOOST_TEST(d->texture_count() == 2u);
}

/* Test that a device created where 4 and 2 samples cannot be had takes 1,
 * and that its creation fails where no targets can be made.
 */
BOOST_AUTO_TEST_CASE(creation_falls_back_to_fewer_samples)
{
	auto c{multisampled_config(4)};
	c.refuse_targets = [](render::extent, const std::uint32_t n) { return n > 1; };
	const auto d{sdlgpu::device::create(c)};
	BOOST_TEST(d->samples() == 1u);
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	BOOST_TEST(pixels_other_than(drawing(*d), red) == 0u);
	c.refuse_targets = [](render::extent, std::uint32_t) { return true; };
	BOOST_CHECK_THROW((void)sdlgpu::device::create(c), std::runtime_error);
}

/* Test that the device tells how many draws had their viewport clamped to
 * the target or were dropped outside it, over its whole life: a present, a
 * resize and another sample count reset nothing.
 */
BOOST_AUTO_TEST_CASE(viewport_fixes_are_counted_for_the_devices_life)
{
	const auto d{sdlgpu::device::create(test_config(target))};
	BOOST_TEST(d->viewport_fixes().clamped == 0u);
	quad q{{{1, 0, 0, 1}}};
	q.call.viewport = {.x = 32, .y = 0, .size = target};
	d->draw(q.call);
	d->present();
	d->resize({.width = 80, .height = 48}, 1);
	BOOST_TEST(d->resize({.width = 80, .height = 48}, 4) == 4u);
	d->draw(q.call);
	q.call.viewport = {.x = 80, .y = 0, .size = target};
	d->draw(q.call);
	BOOST_TEST(d->viewport_fixes().clamped == 2u);
	BOOST_TEST(d->viewport_fixes().dropped == 1u);
}

/* Test that a device with a claimed, hidden window presents each frame into
 * it: the presented picture bit for bit where the swapchain has the
 * target's size, scaled to all of it, upright, where it has another; that
 * read_pixels still reads the presented picture; and that the window stays
 * hidden.
 */
BOOST_AUTO_TEST_CASE(presents_into_a_claimed_window)
{
	const auto w{make_hidden_window()};
	const auto d{sdlgpu::device::create(test_config(target))};
	const auto claim{d->claim(w.get())};
	BOOST_REQUIRE(claim);
	const auto pixels{checker()};
	d->texture({1}, &pixels.image);
	for (unsigned i{0}; i != 4; ++i)
	{
		d->draw(textured_quad{{1}}.call);
		d->present();
	}
	BOOST_TEST(d->window_frames().drawn == 4u);
	BOOST_TEST(d->window_frames().skipped == 0u);
	const auto rgb{presented(*d)};
	BOOST_TEST(block_other_than(rgb, 0, 0, 32, 24, blue) == 0u);
	BOOST_TEST(window_image(*d, target) == rgb, boost::test_tools::per_element());
	/* Four times as wide, twice as high; away from the quadrants' edges,
	 * where the filter mixes them.
	 */
	constexpr render::extent size{.width = 256, .height = 96};
	const auto scaled{window_image(*d, size)};
	const auto at{[&](const std::uint32_t x, const std::uint32_t y) {
		return pixels_other_than(
		    std::span{scaled}.subspan((std::size_t{y} * size.width + x) * 3, 300), blue);
	}};
	BOOST_TEST(at(0, 0) == 0u);
	BOOST_TEST(at(20, 40) == 0u);
	BOOST_TEST(at(150, 0) == 100u);
	BOOST_TEST(at(0, 60) == 100u);
	/* Smoothed: column 128, the first right of the middle, is no pure white. */
	const std::span edge{std::span{scaled}.subspan(std::size_t{128} * 3, 3)};
	BOOST_TEST(pixels_other_than(edge, white) == 1u);
	BOOST_TEST(pixels_other_than(edge, blue) == 1u);
	const std::size_t corner{std::size_t{size.width} * size.height * 3 - 3};
	BOOST_TEST(pixels_other_than(std::span{scaled}.subspan(corner, 3), green) == 0u);
	BOOST_TEST((SDL_GetWindowFlags(w.get()) & SDL_WINDOW_HIDDEN) != 0u);
}

/* Test that a window that changed its size, whose swapchain differs from the
 * target until the game follows, still gets each frame, before and after
 * the device is resized to it.
 */
BOOST_AUTO_TEST_CASE(presents_while_the_window_is_resized)
{
	const auto w{make_hidden_window()};
	const auto d{sdlgpu::device::create(test_config(target))};
	const auto claim{d->claim(w.get())};
	BOOST_REQUIRE(claim);
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	d->present();
	BOOST_REQUIRE(SDL_SetWindowSize(w.get(), 400, 300));
	SDL_PumpEvents();
	d->present();
	d->resize({.width = 400, .height = 300}, 1);
	d->present();
	BOOST_TEST(d->resize({.width = 400, .height = 300}, 4) == 4u);
	d->present();
	BOOST_TEST(d->window_frames().drawn == 4u);
}

/* Test that a minimised window's frames are skipped, without an error, while
 * the presented picture goes on for read_pixels, and that a restored one
 * gets them again.  SDL keeps the minimise of a hidden window pending, in
 * its flags, and shows nothing.
 */
BOOST_AUTO_TEST_CASE(minimised_window_skips_the_frame)
{
	const auto w{make_hidden_window()};
	const auto d{sdlgpu::device::create(test_config(target))};
	const auto claim{d->claim(w.get())};
	BOOST_REQUIRE(claim);
	BOOST_REQUIRE(SDL_MinimizeWindow(w.get()));
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	d->present();
	BOOST_TEST(d->window_frames().drawn == 0u);
	BOOST_TEST(d->window_frames().skipped == 1u);
	BOOST_TEST(pixels_other_than(presented(*d), red) == 0u);
	BOOST_REQUIRE(SDL_RestoreWindow(w.get()));
	d->present();
	BOOST_TEST(d->window_frames().drawn == 1u);
	BOOST_TEST((SDL_GetWindowFlags(w.get()) & SDL_WINDOW_HIDDEN) != 0u);
}

/* Test that a released claim makes the device headless again and frees the
 * window for another claim; that one device holds one window; that a claim
 * SDL refuses is empty, with SDL's reason, and leaves the device headless;
 * and that nothing the claim made outlives it.
 */
BOOST_AUTO_TEST_CASE(a_claim_is_released_with_its_owner)
{
	const auto w{make_hidden_window()};
	const auto other{make_hidden_window()};
	const auto d{sdlgpu::device::create(test_config(target))};
	const auto headless{d->ledger()->counts()};
	SDL_ClearError();
	BOOST_TEST(!d->claim(nullptr));
	BOOST_TEST(std::string{SDL_GetError()} != "");
	{
		const auto claim{d->claim(w.get())};
		BOOST_REQUIRE(claim);
		SDL_ClearError();
		BOOST_TEST(!d->claim(other.get()));
		BOOST_TEST(std::string{SDL_GetError()} != "");
		d->present();
	}
	BOOST_TEST((d->ledger()->counts() == headless));
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	d->present();
	BOOST_TEST(d->window_frames().drawn == 1u);
	BOOST_TEST(pixels_other_than(presented(*d), red) == 0u);
	const auto again{d->claim(w.get())};
	BOOST_TEST(!!again);
}

/* Test that a claim may outlive its device, as it does when exit destroys
 * them in the other order: the device releases the window, which another
 * device can then claim, and the claim nothing.
 */
BOOST_AUTO_TEST_CASE(a_claim_may_outlive_its_device)
{
	const auto w{make_hidden_window()};
	auto d{sdlgpu::device::create(test_config(target))};
	const auto ledger{d->ledger()};
	const auto claim{d->claim(w.get())};
	BOOST_REQUIRE(claim);
	d->present();
	d.reset();
	BOOST_TEST((ledger->counts() == sdlgpu::resource_counts{}));
	const auto next{sdlgpu::device::create(test_config(target))};
	const auto next_claim{next->claim(w.get())};
	BOOST_TEST(!!next_claim);
}

/* Test that a claimed window presents with VSYNC until set_vsync changes it;
 * that set_vsync reports the mode the window then has, VSYNC for VSync off
 * on macOS, where the caller did not allow IMMEDIATE; that presents go on
 * after it; and that it is refused without a window.
 */
BOOST_AUTO_TEST_CASE(vsync_setting_picks_the_present_mode)
{
	const auto w{make_hidden_window()};
	const auto d{sdlgpu::device::create(test_config(target))};
	BOOST_CHECK_THROW(d->set_vsync(true), std::logic_error);
	const auto claim{d->claim(w.get())};
	BOOST_REQUIRE(claim);
	BOOST_TEST((d->set_vsync(true) == sdlgpu::present_mode::vsync));
	d->present();
	const auto off{d->set_vsync(false)};
#ifdef SDL_PLATFORM_MACOS
	BOOST_TEST((off == sdlgpu::present_mode::vsync));
#else
	std::cout << "sdlgpu: VSync off gives present mode " << static_cast<unsigned>(off) << '\n';
#endif
	d->present();
	BOOST_TEST((d->set_vsync(true) == sdlgpu::present_mode::vsync));
	d->present();
	BOOST_TEST(d->window_frames().drawn == 3u);
}

/* How many allocations SDL holds more after frames presents that all skip
 * their window than after the first few, each frame blending layers quads
 * over a target of size.  The window is minimised, or gets no drawable.
 */
[[nodiscard]]
std::int64_t growth_over_skipped_frames(const render::extent size, const unsigned layers,
                                        const unsigned frames, const bool minimised = true)
{
	const auto w{make_hidden_window()};
	const auto d{sdlgpu::device::create(test_config(size))};
	const auto claim{d->claim(w.get())};
	BOOST_REQUIRE(claim);
	if (minimised)
		BOOST_REQUIRE(SDL_MinimizeWindow(w.get()));
	quad q{{{1, 1, 1, 0.5f}}, 0, {.blend = render::blend::normal}};
	q.call.viewport.size = size;
	const auto present{[&](const unsigned n) {
		for (unsigned i{0}; i != n; ++i)
		{
			for (unsigned layer{0}; layer != layers; ++layer)
				d->draw(q.call);
			d->present();
		}
	}};
	constexpr unsigned warm_up{4};
	present(warm_up);
	const auto before{live_allocations.load()};
	present(frames - warm_up);
	BOOST_TEST(d->window_frames().skipped == frames);
	return live_allocations - before;
}

/* Test that skipped frames do not pile up: the window's texture is what
 * paces the GPU, and what SDL's Vulkan backend frees finished command
 * buffers for, so without one each frame would take new buffers.  A frame
 * here keeps the GPU busy longer than the CPU, which shows it on Metal.
 */
BOOST_AUTO_TEST_CASE(skipped_frames_wait_for_the_gpu)
{
	BOOST_TEST(growth_over_skipped_frames({.width = 2048, .height = 2048}, 200, 40) <= 4);
}

/* Test the same over many cheap frames, which shows it on Vulkan, lavapipe
 * included.
 */
BOOST_AUTO_TEST_CASE(a_thousand_skipped_frames_keep_the_buffers_bounded)
{
	BOOST_TEST(growth_over_skipped_frames(target, 1, 1000) <= 4);
}

/* Test that a swapchain whose format changes under the claim, as SDL's
 * Vulkan backend may change it when it makes the swapchain again, still
 * gets each frame, through a pipeline built once for the new format.
 */
BOOST_AUTO_TEST_CASE(presents_after_the_swapchain_changes_its_format)
{
	const auto w{make_hidden_window()};
	const auto d{sdlgpu::device::create(test_config(target))};
	const auto claim{d->claim(w.get())};
	BOOST_REQUIRE(claim);
	d->present();
	constexpr auto linear{SDL_GPU_SWAPCHAINCOMPOSITION_SDR_LINEAR};
	if (!SDL_WindowSupportsGPUSwapchainComposition(d->gpu(), w.get(), linear))
	{
		std::cout << "sdlgpu: no second swapchain format to test\n";
		return;
	}
	using kind = sdlgpu::resource_ledger::kind;
	const auto built{d->ledger()->created_count(kind::pipeline)};
	const auto counts{d->ledger()->counts()};
	BOOST_REQUIRE(
	    SDL_SetGPUSwapchainParameters(d->gpu(), w.get(), linear, SDL_GPU_PRESENTMODE_VSYNC));
	d->present();
	d->present();
	BOOST_TEST(d->ledger()->created_count(kind::pipeline) - built == 1u);
	BOOST_TEST((d->ledger()->counts() == counts));
	BOOST_TEST(d->window_frames().drawn == 3u);
}

/* Test that a window of the target's size shows the presented picture bit
 * for bit, black and white by turns, at the size of a 16-inch MacBook Pro's
 * display.  A guard for GPUs whose smoothing sampler rounds between texels:
 * an M1 Max's does not, at any size tried up to 7677x4319.
 */
BOOST_AUTO_TEST_CASE(a_window_of_the_targets_size_is_not_smoothed)
{
	constexpr render::extent size{.width = 3456, .height = 2234};
	std::vector<std::uint8_t> rgba;
	rgba.reserve(render::image_bytes(size, render::pixel_format::rgba8));
	for (std::uint32_t y{0}; y != size.height; ++y)
		for (std::uint32_t x{0}; x != size.width; ++x)
		{
			const auto level{static_cast<std::uint8_t>((x + y) % 2 == 0 ? 0 : 255)};
			rgba.insert(rgba.end(), {level, level, level, 255});
		}
	const render::texture_image image{{.size = size,
	                                   .format = render::texture_format::rgba8,
	                                   .filter = render::filter::nearest,
	                                   .anisotropic = false,
	                                   .has_transparency = false},
	                                  rgba};
	const auto w{make_hidden_window()};
	const auto d{sdlgpu::device::create(test_config(size))};
	const auto claim{d->claim(w.get())};
	BOOST_REQUIRE(claim);
	d->texture({1}, &image);
	textured_quad q{{1}};
	q.call.viewport.size = size;
	d->draw(q.call);
	d->present();
	std::vector<std::uint8_t> rgb(render::image_bytes(size, render::pixel_format::rgb8));
	d->read_pixels(render::read_source::presented, {.x = 0, .y = 0, .size = size},
	               render::pixel_format::rgb8, rgb);
	BOOST_TEST(rgb.at(0) != rgb.at(3));
	const auto shown{window_image(*d, size)};
	std::size_t other{0};
	for (std::size_t i{0}; i != rgb.size(); ++i)
		other += shown.at(i) != rgb.at(i);
	BOOST_TEST(other == 0u);
}

#ifdef SDL_PLATFORM_MACOS
/* While one lives and give is set, CAMetalLayer's nextDrawable returns nil,
 * as it does after a second without a free drawable (a sleeping display).
 */
class nil_drawables
{
	using next_drawable = id (*)(id, SEL);
	static inline IMP original{nullptr};
	Method method;
	static id next(const id layer, const SEL selector)
	{
		if (give)
		{
			++given;
			return nullptr;
		}
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): IMP is untyped
		return reinterpret_cast<next_drawable>(original)(layer, selector);
	}

  public:
	static inline bool give{false};
	static inline unsigned given{0};
	nil_drawables()
	    : method{class_getInstanceMethod(objc_getClass("CAMetalLayer"),
		                                 sel_registerName("nextDrawable"))}
	{
		BOOST_REQUIRE(method != nullptr);
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): IMP is untyped
		original = method_setImplementation(method, reinterpret_cast<IMP>(&next));
		given = 0;
	}
	~nil_drawables()
	{
		give = false;
		method_setImplementation(method, original);
	}
	nil_drawables(const nil_drawables &) = delete;
	nil_drawables &operator=(const nil_drawables &) = delete;
	nil_drawables(nil_drawables &&) = delete;
	nil_drawables &operator=(nil_drawables &&) = delete;
};

/* Whether SDL answers a nil drawable with no texture, as our patch
 * (tools/dev/patches) makes it.  An SDL without it hands out a texture, and
 * the submit of its command buffer ends the process: that buffer is left
 * alone, since one that acquired a texture cannot be cancelled.
 */
[[nodiscard]]
bool sdl_survives_a_nil_drawable()
{
	const nil_drawables drawables;
	const auto w{make_hidden_window()};
	const auto d{sdlgpu::device::create(test_config(target))};
	const auto claim{d->claim(w.get())};
	BOOST_REQUIRE(claim);
	SDL_GPUCommandBuffer *const cb{SDL_AcquireGPUCommandBuffer(d->gpu())};
	BOOST_REQUIRE(cb != nullptr);
	nil_drawables::give = true;
	SDL_GPUTexture *texture{nullptr};
	BOOST_REQUIRE(SDL_AcquireGPUSwapchainTexture(cb, w.get(), &texture, nullptr, nullptr));
	return texture == nullptr && SDL_SubmitGPUCommandBuffer(cb);
}
constexpr auto unpatched_sdl{
    "this SDL presents a nil drawable, which ends the process: build it with tools/dev/deps.sh"};

/* Test that a window that gets no drawable skips that frame, without an
 * error, and gets the next one.  Needs SDL's nil check in the Metal
 * backend's acquire (our patch); without it Metal ends the process.
 */
BOOST_AUTO_TEST_CASE(a_nil_drawable_skips_the_frame)
{
	BOOST_REQUIRE_MESSAGE(sdl_survives_a_nil_drawable(), unpatched_sdl);
	const auto w{make_hidden_window()};
	const auto d{sdlgpu::device::create(test_config(target))};
	const auto claim{d->claim(w.get())};
	BOOST_REQUIRE(claim);
	const nil_drawables drawables;
	d->present();
	BOOST_TEST(d->window_frames().drawn == 1u);
	nil_drawables::give = true;
	d->draw(quad{{{1, 0, 0, 1}}}.call);
	d->present();
	BOOST_TEST(nil_drawables::given == 1u);
	BOOST_TEST(d->window_frames().drawn == 1u);
	BOOST_TEST(d->window_frames().skipped == 1u);
	BOOST_TEST(pixels_other_than(presented(*d), red) == 0u);
	nil_drawables::give = false;
	d->present();
	BOOST_TEST(d->window_frames().drawn == 2u);
	BOOST_TEST(d->window_frames().skipped == 1u);
}

/* Test that such frames do not pile up either. */
BOOST_AUTO_TEST_CASE(frames_without_a_drawable_wait_for_the_gpu)
{
	BOOST_REQUIRE_MESSAGE(sdl_survives_a_nil_drawable(), unpatched_sdl);
	const nil_drawables drawables;
	nil_drawables::give = true;
	BOOST_TEST(growth_over_skipped_frames({.width = 2048, .height = 2048}, 200, 40, false) <= 4);
}
#endif

BOOST_AUTO_TEST_SUITE_END()

/* Test the D3D12 clear-value rule (sdlgpu_clears.h) without a GPU: the
 * creation properties of the colour and the depth target carry exactly
 * the values a clearing pass clears them to, for the test configuration's
 * colour, so D3D12's debug layer finds no mismatch (#821); a sampled
 * texture gets none.
 */
BOOST_AUTO_TEST_CASE(creation_clears_are_the_pass_clears)
{
	const auto clears{sdlgpu::target_clears_of(test_config(target).clear_rgba)};
	const auto pass{sdlgpu::pass_targets_of(nullptr, nullptr,
	                                        {.clear_color = true, .clear_depth = true}, clears)};
	const auto props_of{[&clears](const SDL_GPUTextureUsageFlags usage) {
		const SDL_PropertiesID p{SDL_CreateProperties()};
		BOOST_REQUIRE(p != 0);
		BOOST_REQUIRE(sdlgpu::set_creation_clears(p, usage, clears));
		return p;
	}};
	const auto color{props_of(SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)};
	const auto read{[](const SDL_PropertiesID p, const char *name) {
		/* NaN when unset, which equals nothing. */
		return SDL_GetFloatProperty(p, name, std::numeric_limits<float>::quiet_NaN());
	}};
	BOOST_TEST(read(color, SDL_PROP_GPU_TEXTURE_CREATE_D3D12_CLEAR_R_FLOAT) ==
	           pass.color.clear_color.r);
	BOOST_TEST(read(color, SDL_PROP_GPU_TEXTURE_CREATE_D3D12_CLEAR_G_FLOAT) ==
	           pass.color.clear_color.g);
	BOOST_TEST(read(color, SDL_PROP_GPU_TEXTURE_CREATE_D3D12_CLEAR_B_FLOAT) ==
	           pass.color.clear_color.b);
	BOOST_TEST(read(color, SDL_PROP_GPU_TEXTURE_CREATE_D3D12_CLEAR_A_FLOAT) ==
	           pass.color.clear_color.a);
	BOOST_TEST(pass.color.clear_color.r == 32.f / 255.f);
	const auto depth{props_of(SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)};
	BOOST_TEST(read(depth, SDL_PROP_GPU_TEXTURE_CREATE_D3D12_CLEAR_DEPTH_FLOAT) ==
	           pass.depth.clear_depth);
	BOOST_TEST(pass.depth.clear_depth == 1.f);
	const auto sampled{props_of(SDL_GPU_TEXTUREUSAGE_SAMPLER)};
	BOOST_TEST(!SDL_HasProperty(sampled, SDL_PROP_GPU_TEXTURE_CREATE_D3D12_CLEAR_R_FLOAT));
	BOOST_TEST(!SDL_HasProperty(sampled, SDL_PROP_GPU_TEXTURE_CREATE_D3D12_CLEAR_DEPTH_FLOAT));
	for (const auto p : {color, depth, sampled})
		SDL_DestroyProperties(p);
}

/* Test that a pass into a multisampled target resolves and keeps the
 * samples, and that a single-sampled one only stores.
 */
BOOST_AUTO_TEST_CASE(multisampled_passes_resolve_and_store)
{
	const auto clears{sdlgpu::target_clears_of({})};
	constexpr sdlgpu::pass_ops ops{.clear_color = false, .clear_depth = false};
	/* A texture pointer that is only compared, never used. */
	auto *const resolve{std::bit_cast<SDL_GPUTexture *>(std::uintptr_t{1})};
	const auto multi{sdlgpu::pass_targets_of(nullptr, nullptr, ops, clears, resolve)};
	BOOST_TEST((multi.color.store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE));
	BOOST_TEST((multi.color.resolve_texture == resolve));
	/* The next pass of the frame tests against this one's depth samples. */
	BOOST_TEST((multi.depth.store_op == SDL_GPU_STOREOP_STORE));
	const auto single{sdlgpu::pass_targets_of(nullptr, nullptr, ops, clears)};
	BOOST_TEST((single.color.store_op == SDL_GPU_STOREOP_STORE));
	BOOST_TEST((single.color.resolve_texture == nullptr));
}

/* Test that a present asks for no swapchain texture while the window is
 * minimised or occluded, and does for a hidden, focused or fullscreen one.
 */
BOOST_AUTO_TEST_CASE(unseen_windows_take_no_frames)
{
	using sdlgpu::window_takes_frames;
	BOOST_TEST(window_takes_frames(0));
	BOOST_TEST(window_takes_frames(SDL_WINDOW_HIDDEN));
	BOOST_TEST(window_takes_frames(SDL_WINDOW_FULLSCREEN | SDL_WINDOW_INPUT_FOCUS));
	BOOST_TEST(!window_takes_frames(SDL_WINDOW_MINIMIZED));
	BOOST_TEST(!window_takes_frames(SDL_WINDOW_OCCLUDED | SDL_WINDOW_FULLSCREEN));
}

/* Test that the ledger counts a release of a kind with none alive as bad
 * instead of wrapping its count.
 */
BOOST_AUTO_TEST_CASE(ledger_counts_a_double_release)
{
	sdlgpu::resource_ledger l;
	l.created(sdlgpu::resource_ledger::kind::shader);
	l.released(sdlgpu::resource_ledger::kind::shader);
	l.released(sdlgpu::resource_ledger::kind::shader);
	BOOST_TEST(l.counts().shaders == 0u);
	BOOST_TEST(l.counts().bad_releases == 1u);
}

int main(const int argc, char **const argv)
{
	/* Before SDL allocates anything. */
	SDL_GetOriginalMemoryFunctions(&original_malloc, &original_calloc, &original_realloc,
	                               &original_free);
	if (!SDL_SetMemoryFunctions(counted_malloc, counted_calloc, counted_realloc, counted_free))
	{
		std::cerr << "test-sdlgpu: SDL_SetMemoryFunctions: " << SDL_GetError() << '\n';
		return EXIT_FAILURE;
	}
	/* Video init on macOS makes the process a foreground app that takes
	 * focus; this test stays in the background.  Here, never in the
	 * device: the game is a foreground app.  Overriding, since SDL refuses a
	 * plain hint that the environment (no-window.sh) already sets.
	 */
	if (!SDL_SetHintWithPriority(SDL_HINT_MAC_BACKGROUND_APP, "1", SDL_HINT_OVERRIDE))
	{
		std::cerr << "test-sdlgpu: SDL_SetHintWithPriority: " << SDL_GetError() << '\n';
		return EXIT_FAILURE;
	}
	return boost::unit_test::unit_test_main([] { return true; }, argc, argv);
}
