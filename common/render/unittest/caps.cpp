/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/render/caps.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <ostream>
#include <stdexcept>
#include <tuple>
#include <vector>

#include "common/render/sdlgpu_probe.h"

#define BOOST_TEST_DYN_LINK
#define BOOST_TEST_MODULE Rebirth caps
#include <boost/test/unit_test.hpp>

namespace render = dcx::render;
namespace sdlgpu = dcx::render::sdlgpu;

/* Test that a GL context without GL_EXT_texture_filter_anisotropic, whose
 * limit the GL layer leaves at 0, has no anisotropy.
 */
BOOST_AUTO_TEST_CASE(gl_caps_no_anisotropy_without_extension)
{
	BOOST_TEST(!render::gl_caps(0.0f).anisotropic);
}

/* Test that a limit of exactly 1, which filters as without anisotropy, has
 * no anisotropy.
 */
BOOST_AUTO_TEST_CASE(gl_caps_no_anisotropy_at_limit_one)
{
	BOOST_TEST(!render::gl_caps(1.0f).anisotropic);
}

/* Test that a limit above 1 has anisotropy. */
BOOST_AUTO_TEST_CASE(gl_caps_anisotropy_above_one)
{
	BOOST_TEST(render::gl_caps(1.5f).anisotropic);
	BOOST_TEST(render::gl_caps(16.0f).anisotropic);
}

/* Test that quad-buffer stereo is a cap of a desktop GL context with
 * stereo buffers only, and copy_region of any desktop GL context.
 */
BOOST_AUTO_TEST_CASE(gl_caps_stereo_needs_desktop_gl_with_stereo_buffers)
{
	const auto caps_of{[](const bool stereo_buffers, const bool desktop) {
		return render::gl_caps(
		    {.max_anisotropy = 0.f, .stereo_buffers = stereo_buffers, .desktop = desktop});
	}};
	BOOST_TEST(caps_of(true, true).quad_buffer_stereo);
	BOOST_TEST(!caps_of(false, true).quad_buffer_stereo);
	BOOST_TEST(!caps_of(true, false).quad_buffer_stereo);
	BOOST_TEST(caps_of(false, true).copy_region);
	BOOST_TEST(!caps_of(true, false).copy_region);
	BOOST_TEST(!render::gl_caps(16.0f).quad_buffer_stereo);
}

namespace {

/* A device that supports the depth formats and sample counts given, kept
 * by value: an initializer_list's elements end with the call.
 */
[[nodiscard]]
sdlgpu::format_queries device_with(const std::initializer_list<sdlgpu::depth_format> depths,
                                   const std::initializer_list<std::uint32_t> samples)
{
	return {
	    .depth_supported =
	        [d = std::vector(depths)](const sdlgpu::depth_format f) {
		        return std::ranges::contains(d, f);
	        },
	    .color_samples_supported =
	        [s = std::vector(samples)](const std::uint32_t n) {
		        return std::ranges::contains(s, n);
	        },
	    .depth_samples_supported =
	        [s = std::vector(samples)](sdlgpu::depth_format, const std::uint32_t n) {
		        return std::ranges::contains(s, n);
	        },
	};
}

}

/* Test that the probe prefers D32_FLOAT depth on a device with both depth
 * formats, as Vulkan devices may have.
 */
BOOST_AUTO_TEST_CASE(probe_prefers_d32_float)
{
	const auto c{sdlgpu::probe_caps(
	    device_with({sdlgpu::depth_format::d24_unorm, sdlgpu::depth_format::d32_float}, {1}), 1)};
	BOOST_REQUIRE(c.has_value());
	BOOST_TEST((c.value().depth == sdlgpu::depth_format::d32_float));
}

/* Test that a device with D24_UNORM depth only fails the probe, naming it,
 * so the game falls back to GL until M5 decides; one without either depth
 * format fails it too.
 */
BOOST_AUTO_TEST_CASE(probe_fails_without_d32_float)
{
	const auto d24{sdlgpu::probe_caps(device_with({sdlgpu::depth_format::d24_unorm}, {1}), 1)};
	BOOST_REQUIRE(!d24.has_value());
	BOOST_TEST((d24.error() == sdlgpu::probe_failure::d24_only));
	const auto none{sdlgpu::probe_caps(device_with({}, {1}), 1)};
	BOOST_REQUIRE(!none.has_value());
	BOOST_TEST((none.error() == sdlgpu::probe_failure::no_depth_format));
}

/* Test that the probe records the sample counts the device supports among
 * 1, 2, 4 and 8: Apple GPUs up to Apple9 give 1 and 4.
 */
BOOST_AUTO_TEST_CASE(probe_records_sample_counts)
{
	const auto c{sdlgpu::probe_caps(device_with({sdlgpu::depth_format::d32_float}, {1, 4}), 1)};
	BOOST_REQUIRE(c.has_value());
	BOOST_TEST(c.value().common.supports_samples(1));
	BOOST_TEST(!c.value().common.supports_samples(2));
	BOOST_TEST(c.value().common.supports_samples(4));
	BOOST_TEST(!c.value().common.supports_samples(8));
}

/* Test that a sample count is supported only where both the colour and the
 * depth target can have it, asked of the depth format the probe chose.
 */
BOOST_AUTO_TEST_CASE(probe_needs_a_sample_count_for_color_and_depth)
{
	auto q{device_with({sdlgpu::depth_format::d32_float}, {1})};
	q.color_samples_supported = [](const std::uint32_t n) { return n == 1 || n == 2 || n == 4; };
	q.depth_samples_supported = [](const sdlgpu::depth_format f, const std::uint32_t n) {
		return f == sdlgpu::depth_format::d32_float && (n == 1 || n == 4 || n == 8);
	};
	const auto c{sdlgpu::probe_caps(q, 1)};
	BOOST_REQUIRE(c.has_value());
	BOOST_TEST(c.value().common.supports_samples(1));
	BOOST_TEST(!c.value().common.supports_samples(2));
	BOOST_TEST(c.value().common.supports_samples(4));
	BOOST_TEST(!c.value().common.supports_samples(8));
}

/* Test the fallback of a wanted sample count: the most of 8, 4 and 2
 * supported and not above the wanted one, and 1 where none is; a wanted 4
 * tries 4, then 2, then 1.
 */
BOOST_AUTO_TEST_CASE(sample_count_falls_back_to_2_then_1)
{
	const auto caps_of{[](const std::initializer_list<std::uint32_t> samples) {
		return sdlgpu::probe_caps(device_with({sdlgpu::depth_format::d32_float}, samples), 1)
		    .value()
		    .common;
	}};
	const auto all{caps_of({1, 2, 4, 8})};
	BOOST_TEST(render::choose_samples(4, all) == 4u);
	BOOST_TEST(render::choose_samples(2, all) == 2u);
	BOOST_TEST(render::choose_samples(1, all) == 1u);
	BOOST_TEST(render::choose_samples(4, caps_of({1, 2})) == 2u);
	BOOST_TEST(render::choose_samples(4, caps_of({1})) == 1u);
	BOOST_TEST(render::choose_samples(4, caps_of({})) == 1u);
	/* 2x is not on every Mac: a wanted 2 falls to 1, never up to 4. */
	BOOST_TEST(render::choose_samples(2, caps_of({1, 4})) == 1u);
	/* 8 only where the device has it, else 4. */
	BOOST_TEST(render::choose_samples(8, all) == 8u);
	BOOST_TEST(render::choose_samples(8, caps_of({1, 2, 4})) == 4u);
	BOOST_TEST(render::choose_samples(4, caps_of({1, 2, 4, 8})) == 4u);
	BOOST_TEST(render::choose_samples(0, all) == 1u);
}

/* Test that a renderer that reports no counts, as GL's caps do, has 1x
 * only.
 */
BOOST_AUTO_TEST_CASE(caps_default_to_one_sample)
{
	BOOST_TEST(render::caps{}.supports_samples(1));
	BOOST_TEST(!render::caps{}.supports_samples(4));
	BOOST_TEST(render::choose_samples(4, render::gl_caps(16.f)) == 1u);
}

/* Test that anisotropy is the requested one clamped to 16, which SDL passes
 * on unclamped, and that 1 or less counts as none in the common caps.
 */
BOOST_AUTO_TEST_CASE(probe_clamps_anisotropy_to_16)
{
	const auto d32{device_with({sdlgpu::depth_format::d32_float}, {1})};
	const auto high{sdlgpu::probe_caps(d32, 32)};
	BOOST_REQUIRE(high.has_value());
	BOOST_TEST(high.value().max_anisotropy == 16.f);
	BOOST_TEST(high.value().common.anisotropic);
	const auto four{sdlgpu::probe_caps(d32, 4)};
	BOOST_REQUIRE(four.has_value());
	BOOST_TEST(four.value().max_anisotropy == 4.f);
	const auto one{sdlgpu::probe_caps(d32, 1)};
	BOOST_REQUIRE(one.has_value());
	BOOST_TEST(!one.value().common.anisotropic);
}

/* Test that anisotropy below 1, zero, negative or NaN asks for none: 1. */
BOOST_AUTO_TEST_CASE(probe_clamps_anisotropy_up_to_1)
{
	const auto d32{device_with({sdlgpu::depth_format::d32_float}, {1})};
	for (const float requested : {0.f, -4.f, std::numeric_limits<float>::quiet_NaN()})
	{
		const auto c{sdlgpu::probe_caps(d32, requested)};
		BOOST_REQUIRE(c.has_value());
		BOOST_TEST(c.value().max_anisotropy == 1.f);
		BOOST_TEST(!c.value().common.anisotropic);
	}
}

/* Test that the probe rejects queries it cannot ask, naming them, instead
 * of calling an empty function.
 */
BOOST_AUTO_TEST_CASE(probe_rejects_missing_queries)
{
	auto q{device_with({sdlgpu::depth_format::d32_float}, {1})};
	q.color_samples_supported = nullptr;
	BOOST_CHECK_THROW(std::ignore = sdlgpu::probe_caps(q, 1), std::invalid_argument);
	auto r{device_with({sdlgpu::depth_format::d32_float}, {1})};
	r.depth_supported = nullptr;
	BOOST_CHECK_THROW(std::ignore = sdlgpu::probe_caps(r, 1), std::invalid_argument);
	auto t{device_with({sdlgpu::depth_format::d32_float}, {1})};
	t.depth_samples_supported = nullptr;
	BOOST_CHECK_THROW(std::ignore = sdlgpu::probe_caps(t, 1), std::invalid_argument);
}

namespace {

[[nodiscard]]
sdlgpu::device_caps caps_with(const bool nearest_anisotropy)
{
	return sdlgpu::device_caps{.depth = sdlgpu::depth_format::d32_float,
	                           .max_anisotropy = 16.f,
	                           .common = {.anisotropic = true},
	                           .anisotropy_with_nearest = nearest_anisotropy};
}

}

namespace dcx::render::sdlgpu {

/* Lets BOOST_TEST print a sampler_choice it finds unequal.  It sits in the
 * type's namespace so that argument-dependent lookup finds it; the
 * declaration first satisfies -Wmissing-declarations. */
std::ostream &operator<<(std::ostream &o, const sampler_choice &c);

std::ostream &operator<<(std::ostream &o, const sampler_choice &c)
{
	return o << "{linear " << c.linear << ", linear_mipmap " << c.linear_mipmap << ", anisotropic "
	         << c.anisotropic << '}';
}

}

/* Test every sampler the filter, the key's wish for anisotropy, the probe's
 * anisotropy and the device's nearest anisotropy can ask for.  A nearest
 * sampler keeps anisotropy, with linear mipmaps, only where the probe found
 * some and the device allows it with nearest filtering (Metal, Vulkan, not
 * D3D12); a trilinear sampler needs only the probe; with none the mipmaps
 * stay nearest for nearest.
 */
BOOST_AUTO_TEST_CASE(sampler_choice_over_every_combination)
{
	struct row
	{
		render::filter filter;
		bool want_anisotropy;
		bool probed_anisotropy;
		bool nearest_anisotropy;
		sdlgpu::sampler_choice expected;
	};
	constexpr auto nearest{render::filter::nearest};
	constexpr auto trilinear{render::filter::trilinear};
	constexpr sdlgpu::sampler_choice plain_nearest{false, false, false};
	constexpr sdlgpu::sampler_choice aniso_nearest{false, true, true};
	constexpr sdlgpu::sampler_choice plain_trilinear{true, true, false};
	constexpr sdlgpu::sampler_choice aniso_trilinear{true, true, true};
	constexpr std::array<row, 16> rows{{
	    row{nearest, false, false, false, plain_nearest},
	    row{nearest, false, false, true, plain_nearest},
	    row{nearest, false, true, false, plain_nearest},
	    row{nearest, false, true, true, plain_nearest},
	    row{nearest, true, false, false, plain_nearest},
	    row{nearest, true, false, true, plain_nearest},
	    row{nearest, true, true, false, plain_nearest},
	    row{nearest, true, true, true, aniso_nearest},
	    row{trilinear, false, false, false, plain_trilinear},
	    row{trilinear, false, false, true, plain_trilinear},
	    row{trilinear, false, true, false, plain_trilinear},
	    row{trilinear, false, true, true, plain_trilinear},
	    row{trilinear, true, false, false, plain_trilinear},
	    row{trilinear, true, false, true, plain_trilinear},
	    row{trilinear, true, true, false, aniso_trilinear},
	    row{trilinear, true, true, true, aniso_trilinear},
	}};
	for (const auto &r : rows)
	{
		auto caps{caps_with(r.nearest_anisotropy)};
		caps.common.anisotropic = r.probed_anisotropy;
		BOOST_TEST(sdlgpu::choose_sampler(r.filter, r.want_anisotropy, caps) == r.expected);
	}
}

/* Test that a texture keeps its whole mip chain only where its sampler
 * reads mipmaps: a trilinear one always, a nearest anisotropic one where
 * the anisotropy stays (Metal, Vulkan); on D3D12, whose nearest sampler
 * drops it, or on a device without anisotropy, it keeps its base alone,
 * as a plain nearest one does.
 */
BOOST_AUTO_TEST_CASE(texture_keeps_the_levels_its_sampler_reads)
{
	const auto desc{[](const render::filter f, const bool anisotropic) {
		return render::texture_desc{.size = {.width = 64, .height = 16},
		                            .format = render::texture_format::rgba8,
		                            .filter = f,
		                            .anisotropic = anisotropic,
		                            .has_transparency = false};
	}};
	constexpr auto nearest{render::filter::nearest};
	constexpr auto trilinear{render::filter::trilinear};
	const auto metal{caps_with(true)};
	const auto d3d12{caps_with(false)};
	auto none{caps_with(true)};
	none.common.anisotropic = false;
	BOOST_TEST(sdlgpu::mip_levels_of(desc(nearest, false), metal) == 1u);
	BOOST_TEST(sdlgpu::mip_levels_of(desc(nearest, true), metal) == 7u);
	BOOST_TEST(sdlgpu::mip_levels_of(desc(nearest, true), d3d12) == 1u);
	BOOST_TEST(sdlgpu::mip_levels_of(desc(nearest, true), none) == 1u);
	BOOST_TEST(sdlgpu::mip_levels_of(desc(trilinear, false), none) == 7u);
	BOOST_TEST(sdlgpu::mip_levels_of(desc(trilinear, true), d3d12) == 7u);
}

/* Test that the probe carries the query's answer into the caps, and that
 * only Metal and Vulkan are said to allow nearest anisotropy.
 */
BOOST_AUTO_TEST_CASE(probe_reports_anisotropy_with_nearest)
{
	auto q{device_with({sdlgpu::depth_format::d32_float}, {1})};
	BOOST_TEST(!sdlgpu::probe_caps(q, 16).value().anisotropy_with_nearest);
	q.anisotropy_with_nearest = true;
	BOOST_TEST(sdlgpu::probe_caps(q, 16).value().anisotropy_with_nearest);
	BOOST_TEST(sdlgpu::driver_allows_nearest_anisotropy("metal"));
	BOOST_TEST(sdlgpu::driver_allows_nearest_anisotropy("vulkan"));
	BOOST_TEST(!sdlgpu::driver_allows_nearest_anisotropy("direct3d12"));
	BOOST_TEST(!sdlgpu::driver_allows_nearest_anisotropy(""));
}

/* Test the present mode of the menu's VSync setting: on, VSYNC, whatever
 * the window has; off, IMMEDIATE, else MAILBOX, else VSYNC.
 */
BOOST_AUTO_TEST_CASE(present_mode_follows_the_vsync_setting)
{
	using enum sdlgpu::present_mode;
	const auto choose{[](const bool vsync_on, const bool has_immediate, const bool has_mailbox) {
		return sdlgpu::choose_present_mode(vsync_on,
		                                   {.immediate = has_immediate, .mailbox = has_mailbox});
	}};
	BOOST_TEST((choose(true, true, true) == vsync));
	BOOST_TEST((choose(false, true, true) == immediate));
	BOOST_TEST((choose(false, true, false) == immediate));
	BOOST_TEST((choose(false, false, true) == mailbox));
	BOOST_TEST((choose(false, false, false) == vsync));
}

/* Test that the log tells the modes apart and says why VSync off can leave
 * VSYNC: on macOS by our choice, elsewhere for want of another mode.
 */
BOOST_AUTO_TEST_CASE(present_report_says_why_vsync_stays)
{
	using enum sdlgpu::present_mode;
	const auto report{[](const bool vsync_on, const sdlgpu::present_mode m, const bool macos) {
		return sdlgpu::present_report(vsync_on, m, macos);
	}};
	BOOST_TEST(report(true, vsync, true) == "VSync on, present mode VSYNC");
	BOOST_TEST(report(false, immediate, false) == "VSync off, present mode IMMEDIATE");
	BOOST_TEST(report(false, mailbox, false) == "VSync off, present mode MAILBOX");
	BOOST_TEST(report(false, vsync, true).contains("#12715"));
	BOOST_TEST(report(false, vsync, false) ==
	           "VSync off, present mode VSYNC: the window has no other");
}

/* Test that VSync off stays VSYNC on macOS, where IMMEDIATE can restart
 * the machine (SDL #12715), unless the caller allows it.
 */
BOOST_AUTO_TEST_CASE(macos_keeps_vsync_until_immediate_is_allowed)
{
	using enum sdlgpu::present_mode;
	using sdlgpu::macos_immediate;
	const sdlgpu::present_support mac{.immediate = true, .mailbox = true, .macos = true};
	BOOST_TEST((sdlgpu::choose_present_mode(false, mac) == vsync));
	BOOST_TEST((sdlgpu::choose_present_mode(false, mac, macos_immediate::refuse) == vsync));
	BOOST_TEST((sdlgpu::choose_present_mode(false, mac, macos_immediate::allow) == immediate));
	BOOST_TEST((sdlgpu::choose_present_mode(true, mac, macos_immediate::allow) == vsync));
}
