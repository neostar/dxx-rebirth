/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * The SDL_GPU adapter's capability probe (docs/agents/sdl-gpu-backends.md,
 * area 5): what a device supports, asked once at creation through the
 * queries a device answers, so that no part of the adapter branches on a
 * backend's name, except driver_allows_nearest_anisotropy (SDL has no query
 * for it).  Free of SDL: the device fills format_queries from
 * SDL_GPUTextureSupportsFormat, SDL_GPUTextureSupportsSampleCount and
 * SDL_GetGPUDeviceDriver, tests from a list.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <expected>
#include <functional>
#include <stdexcept>
#include <string_view>

#include "common/render/caps.h"
#include "common/render/mipmaps.h"
#include "common/render/render_device.h"

namespace dcx::render::sdlgpu {

enum class depth_format : std::uint8_t
{
	d32_float,
	d24_unorm,
};

/* What the probe asks a device: whether it can make a depth target of a
 * format, and whether a colour target (R8G8B8A8_UNORM) and a depth target
 * of a format can have a sample count.
 * anisotropy_with_nearest is no format query but a fact the driver gives.
 */
struct format_queries
{
	std::function<bool(depth_format)> depth_supported;
	std::function<bool(std::uint32_t samples)> color_samples_supported;
	std::function<bool(depth_format, std::uint32_t samples)> depth_samples_supported;
	/* Whether a nearest-filtered sampler may enable anisotropy; see
	 * driver_allows_nearest_anisotropy.  Without an answer: no.
	 */
	bool anisotropy_with_nearest{false};
};

/* Whether a driver accepts anisotropy on a nearest-filtered sampler.  SDL
 * has no query for it, so this is by SDL's driver name.  D3D12 allows
 * anisotropy only with linear filtering, and SDL's SDLToD3D12_Filter ORs
 * the anisotropy bit onto the basic filter, so CreateSampler fails with
 * "Filter unrecognized"; Metal and Vulkan accept it.  An unknown driver
 * gets no anisotropy on nearest samplers: the safe side.
 */
[[nodiscard]]
constexpr bool driver_allows_nearest_anisotropy(const std::string_view driver)
{
	return driver == "metal" || driver == "vulkan";
}

/* SDL_GPU accepts at most this anisotropy everywhere: Vulkan guarantees 16
 * where anisotropy is supported, and SDL has no limit query.
 */
inline constexpr float max_anisotropy_limit{16.f};

/* What the probe found: the depth format of the offscreen target, the
 * anisotropy samplers ask for, and the common caps (ADR 2), which hold the
 * targets' sample counts.
 */
struct device_caps
{
	sdlgpu::depth_format depth;
	float max_anisotropy;
	render::caps common;
	/* Anisotropy with nearest filtering: false on D3D12. */
	bool anisotropy_with_nearest{false};
};

/* Why a device cannot serve the adapter.  d24_only: the game draws on
 * 32-bit float depth, and D24_UNORM is unproven until M5 measures it, so the
 * game falls back to GL with this reason logged.
 */
enum class probe_failure : std::uint8_t
{
	d24_only,
	no_depth_format,
};

[[nodiscard]]
constexpr const char *to_string(const probe_failure f)
{
	switch (f)
	{
	case probe_failure::d24_only:
		return "the device has D24_UNORM depth only; D32_FLOAT is required until M5";
	case probe_failure::no_depth_format:
		return "the device has neither D32_FLOAT nor D24_UNORM depth";
	}
	return "unknown probe failure";
}

/* Probes a device once: D32_FLOAT depth, the sample counts 1, 2, 4 and 8,
 * and the requested anisotropy clamped to [1, max_anisotropy_limit], NaN
 * as 1 (none).  Throws std::invalid_argument when a query is missing.
 */
[[nodiscard]]
inline std::expected<device_caps, probe_failure> probe_caps(const format_queries &q,
                                                            const float requested_anisotropy)
{
	if (!q.depth_supported || !q.color_samples_supported || !q.depth_samples_supported)
		throw std::invalid_argument("probe_caps: format_queries needs all of its queries");
	if (!q.depth_supported(depth_format::d32_float))
		return std::unexpected(q.depth_supported(depth_format::d24_unorm)
		                           ? probe_failure::d24_only
								   : probe_failure::no_depth_format);
	std::uint8_t counts{0};
	for (unsigned n{0}; n < 4; ++n)
		if (q.color_samples_supported(1u << n) &&
		    q.depth_samples_supported(depth_format::d32_float, 1u << n))
			counts = static_cast<std::uint8_t>(counts | 1u << n);
	const float anisotropy{std::isnan(requested_anisotropy)
	                           ? 1.f
							   : std::clamp(requested_anisotropy, 1.f, max_anisotropy_limit)};
	return device_caps{.depth = depth_format::d32_float,
	                   .max_anisotropy = anisotropy,
	                   .common = {.anisotropic = anisotropy > 1.f, .sample_counts = counts},
	                   .anisotropy_with_nearest = q.anisotropy_with_nearest};
}

/* What a sampler asks of the device: linear or nearest min/mag, linear or
 * nearest between mipmaps, anisotropy on or off.
 */
struct sampler_choice
{
	bool linear;
	bool linear_mipmap;
	bool anisotropic;
	constexpr bool operator==(const sampler_choice &) const = default;
};

/* The sampler of a texture filter, as ogl_loadtexture sets one
 * (gl_device.cpp's upload): nearest, with anisotropy nearest between
 * mipmaps; trilinear.  Anisotropy only where the probe found it, and on a
 * nearest sampler only where the device allows it with nearest filtering.
 */
[[nodiscard]]
constexpr sampler_choice choose_sampler(const render::filter f, const bool want_anisotropy,
                                        const device_caps &caps)
{
	const bool linear{f != render::filter::nearest};
	const bool anisotropic{want_anisotropy && caps.common.anisotropic &&
	                       (linear || caps.anisotropy_with_nearest)};
	return {.linear = linear, .linear_mipmap = linear || anisotropic, .anisotropic = anisotropic};
}

/* How many levels the adapter keeps of a texture of d: GL's whole chain
 * where the texture's sampler reads mipmaps (choose_sampler), else the
 * base alone.  Like GL, which builds none for nearest without anisotropy,
 * a nearest texture whose anisotropy the device drops (D3D12, or no
 * anisotropy at all) keeps one level.
 */
[[nodiscard]]
constexpr std::uint32_t mip_levels_of(const render::texture_desc &d, const device_caps &caps)
{
	return choose_sampler(d.filter, d.anisotropic, caps).linear_mipmap
	           ? render::mip_level_count(d.size)
			   : 1u;
}

/* How a window's swapchain shows the presented picture
 * (SDL_GPUPresentMode): at the display's refresh; at once, tearing; or at
 * the refresh, the newest picture replacing one that waits.
 */
enum class present_mode : std::uint8_t
{
	vsync,
	immediate,
	mailbox,
};

/* The present modes a window has besides VSYNC, which every one has, and
 * whether it is a macOS window.
 */
struct present_support
{
	bool immediate{false};
	bool mailbox{false};
	bool macos{false};
};

/* Whether a macOS window may present with IMMEDIATE: on a 120 Hz display in
 * fullscreen it can crash and restart the Mac (SDL #12715, open; M8).
 */
enum class macos_immediate : std::uint8_t
{
	refuse,
	allow,
};

/* The present mode of the VSync setting on a window with s. */
[[nodiscard]]
constexpr present_mode choose_present_mode(const bool vsync, const present_support &s,
                                           const macos_immediate m = macos_immediate::refuse)
{
	if (vsync || (s.macos && m == macos_immediate::refuse))
		return present_mode::vsync;
	if (s.immediate)
		return present_mode::immediate;
	return s.mailbox ? present_mode::mailbox : present_mode::vsync;
}

/* What the log says of the VSync setting on a window that then has mode m. */
[[nodiscard]]
constexpr std::string_view present_report(const bool vsync, const present_mode m, const bool macos)
{
	switch (m)
	{
	case present_mode::immediate:
		return "VSync off, present mode IMMEDIATE";
	case present_mode::mailbox:
		return "VSync off, present mode MAILBOX";
	case present_mode::vsync:
		break;
	}
	if (vsync)
		return "VSync on, present mode VSYNC";
	return macos ? "VSync off, present mode VSYNC: on macOS IMMEDIATE can restart the Mac (SDL "
	               "#12715)"
	             : "VSync off, present mode VSYNC: the window has no other";
}

}
