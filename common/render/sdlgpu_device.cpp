/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/render/sdlgpu_device.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common/render/device.h"
#include "common/render/readback.h"
#include "common/render/render_device.h"
#include "common/render/sdlgpu_clears.h"
#include "common/render/sdlgpu_frame.h"
#include "common/render/sdlgpu_probe.h"
#include "common/render/sdlgpu_window.h"
#include "common/render/transform_matrix.h"
#include "common/sdl/dxx-sdl.h"
#include "common/sdl/sdl_deleter.h"
#include "common/sdl/sdl_properties.h"
#include "common/sdl/sdl_wrap_gpu.h"
#include "shaders/generated/pos_color_uv_vert.h"
#include "shaders/generated/tex_modulate_frag.h"
#include "shaders/generated/tex_opaque_frag.h"

namespace dcx::render::sdlgpu {

namespace {

/* What SDL's call named what failed with. */
[[nodiscard]]
std::string sdl_error(const char *const what)
{
	return std::string{"sdlgpu: "} + what + ": " + SDL_GetError();
}

[[noreturn]]
void sdl_failed(const char *what)
{
	throw std::runtime_error(sdl_error(what));
}

/* Logs that the device goes on with something else than it was asked for:
 * as information, since it is no validation failure (gpu-validate.sh fails
 * on a warning).
 */
void log_fallback(const std::string &message)
{
	SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "sdlgpu: %s", message.c_str());
}

using gpu_device = sdl::sdl_unique_ptr<SDL_GPUDevice, SDL_DestroyGPUDevice>;
/* An SDL property set, destroyed with the guard. */
struct property_set : sdl::sdl_properties
{
	property_set()
	{
		if (get() == 0)
			sdl_failed("SDL_CreateProperties");
	}
};

/* An SDL_GPU object of the device, released with it and counted in the
 * ledger while it lives (a null ledger: not counted).
 */
template <typename T, void (*release)(SDL_GPUDevice *, T *), resource_ledger::kind K>
class handle
{
	SDL_GPUDevice *device_{nullptr};
	T *object_{nullptr};
	resource_ledger *ledger_{nullptr};

  public:
	handle() = default;
	/* Throws std::runtime_error, naming what, when object is null. */
	handle(SDL_GPUDevice *const d, T *const object, resource_ledger *const l, const char *what)
	    : device_{d}, object_{object}, ledger_{l}
	{
		if (object_ == nullptr)
			sdl_failed(what);
		if (ledger_)
			ledger_->created(K);
	}
	handle(handle &&other) noexcept
	    : device_{other.device_}, object_{std::exchange(other.object_, nullptr)},
	      ledger_{other.ledger_}
	{}
	handle &operator=(handle &&other) noexcept
	{
		if (this != &other)
		{
			reset();
			device_ = other.device_;
			object_ = std::exchange(other.object_, nullptr);
			ledger_ = other.ledger_;
		}
		return *this;
	}
	handle(const handle &) = delete;
	handle &operator=(const handle &) = delete;
	~handle()
	{
		reset();
	}
	void reset()
	{
		if (object_ == nullptr)
			return;
		release(device_, std::exchange(object_, nullptr));
		if (ledger_)
			ledger_->released(K);
	}
	[[nodiscard]]
	T *get() const
	{
		return object_;
	}
};

using texture_handle =
    handle<SDL_GPUTexture, SDL_ReleaseGPUTexture, resource_ledger::kind::texture>;
using buffer_handle = handle<SDL_GPUBuffer, SDL_ReleaseGPUBuffer, resource_ledger::kind::buffer>;
using transfer_handle =
    handle<SDL_GPUTransferBuffer, SDL_ReleaseGPUTransferBuffer, resource_ledger::kind::buffer>;
using sampler_handle =
    handle<SDL_GPUSampler, SDL_ReleaseGPUSampler, resource_ledger::kind::sampler>;
using pipeline_handle = handle<SDL_GPUGraphicsPipeline, SDL_ReleaseGPUGraphicsPipeline,
                               resource_ledger::kind::pipeline>;
/* Shaders live only while the pipeline set is built. */
using shader_handle = handle<SDL_GPUShader, SDL_ReleaseGPUShader, resource_ledger::kind::shader>;

/* A command buffer that is cancelled unless it was submitted, so that a
 * failed frame leaves nothing recorded behind.
 */
class command_buffer
{
	SDL_GPUCommandBuffer *buffer_;

  public:
	explicit command_buffer(SDL_GPUDevice *const d) : buffer_{SDL_AcquireGPUCommandBuffer(d)}
	{
		if (buffer_ == nullptr)
			sdl_failed("SDL_AcquireGPUCommandBuffer");
	}
	command_buffer(const command_buffer &) = delete;
	command_buffer &operator=(const command_buffer &) = delete;
	command_buffer(command_buffer &&) = delete;
	command_buffer &operator=(command_buffer &&) = delete;
	~command_buffer()
	{
		if (buffer_ != nullptr)
			if (!SDL_CancelGPUCommandBuffer(buffer_))
				sdl::log_gpu_error("SDL_CancelGPUCommandBuffer");
	}
	[[nodiscard]]
	SDL_GPUCommandBuffer *get() const
	{
		return buffer_;
	}
	void submit()
	{
		if (!SDL_SubmitGPUCommandBuffer(std::exchange(buffer_, nullptr)))
			sdl_failed("SDL_SubmitGPUCommandBuffer");
	}
	/* Submits and waits until the GPU has run the buffer. */
	void submit_and_wait(SDL_GPUDevice *const d)
	{
		SDL_GPUFence *const fence{
		    SDL_SubmitGPUCommandBufferAndAcquireFence(std::exchange(buffer_, nullptr))};
		if (fence == nullptr)
			sdl_failed("SDL_SubmitGPUCommandBufferAndAcquireFence");
		const bool waited{SDL_WaitForGPUFences(d, true, &fence, 1)};
		SDL_ReleaseGPUFence(d, fence);
		if (!waited)
			sdl_failed("SDL_WaitForGPUFences");
	}
};

[[nodiscard]]
SDL_GPUTextureFormat to_sdl(const depth_format f)
{
	return f == depth_format::d32_float ? SDL_GPU_TEXTUREFORMAT_D32_FLOAT
	                                    : SDL_GPU_TEXTUREFORMAT_D24_UNORM;
}

constexpr SDL_GPUTextureFormat color_format{SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM};

[[nodiscard]]
SDL_GPUSampleCount to_sample_count(const std::uint32_t samples)
{
	switch (samples)
	{
	case 2:
		return SDL_GPU_SAMPLECOUNT_2;
	case 4:
		return SDL_GPU_SAMPLECOUNT_4;
	case 8:
		return SDL_GPU_SAMPLECOUNT_8;
	default:
		return SDL_GPU_SAMPLECOUNT_1;
	}
}

/* The name of d's driver; empty where SDL reports none. */
[[nodiscard]]
std::string driver_name(SDL_GPUDevice *const d)
{
	const char *const name{SDL_GetGPUDeviceDriver(d)};
	return name ? name : "";
}

[[nodiscard]]
format_queries queries_of(SDL_GPUDevice *const d)
{
	return {
	    .depth_supported =
	        [d](const depth_format f) {
		        return SDL_GPUTextureSupportsFormat(d, to_sdl(f), SDL_GPU_TEXTURETYPE_2D,
				                                    SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
	        },
	    .color_samples_supported =
	        [d](const std::uint32_t samples) {
		        return SDL_GPUTextureSupportsSampleCount(d, color_format, to_sample_count(samples));
	        },
	    .depth_samples_supported =
	        [d](const depth_format f, const std::uint32_t samples) {
		        return SDL_GPUTextureSupportsSampleCount(d, to_sdl(f), to_sample_count(samples));
	        },
	    .anisotropy_with_nearest = driver_allows_nearest_anisotropy(driver_name(d)),
	};
}

/* Creates the device through properties: debug mode as configured, every
 * shader format the generated headers carry, the configured driver.
 */
[[nodiscard]]
gpu_device create_gpu_device(const config &c)
{
	const property_set props;
	const SDL_PropertiesID id{props.get()};
	/* Explicit, from the configuration (research #71, area 8). */
	if (!SDL_SetBooleanProperty(id, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, c.debug_mode) ||
	    !SDL_SetBooleanProperty(id, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, true) ||
	    !SDL_SetBooleanProperty(id, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true) ||
	    !SDL_SetBooleanProperty(id, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN, true))
		sdl_failed("SDL_SetBooleanProperty");
	if (!c.driver.empty() &&
	    !SDL_SetStringProperty(id, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, c.driver.c_str()))
		sdl_failed("SDL_SetStringProperty");
	gpu_device d{SDL_CreateGPUDeviceWithProperties(id)};
	if (!d)
		sdl_failed("SDL_CreateGPUDeviceWithProperties");
	/* SDL tells nothing of debug mode on Metal: gpu-validate.sh fails a run
	 * without this line.
	 */
	if (c.debug_mode)
		SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "sdlgpu: debug mode on");
	return d;
}

/* What a sampled texture, which is no target, is created with: no clear
 * value is read for it.
 */
constexpr target_clears no_clears{target_clears_of({})};

/* A texture of usage and levels mip levels; a colour or depth target gets
 * the D3D12 clear value of clears (sdlgpu_clears.h), the one its passes
 * clear to.
 */
[[nodiscard]]
texture_handle create_target(SDL_GPUDevice *const d, resource_ledger &l,
                             const SDL_GPUTextureFormat format,
                             const SDL_GPUTextureUsageFlags usage, const render::extent size,
                             const target_clears &clears, const std::uint32_t levels = 1,
                             const std::uint32_t samples = 1)
{
	const property_set props;
	if (!set_creation_clears(props.get(), usage, clears))
		sdl_failed("SDL_SetFloatProperty");
	SDL_GPUTextureCreateInfo info{};
	info.props = props.get();
	info.type = SDL_GPU_TEXTURETYPE_2D;
	info.format = format;
	info.usage = usage;
	info.width = size.width;
	info.height = size.height;
	info.layer_count_or_depth = 1;
	info.num_levels = levels;
	info.sample_count = to_sample_count(samples);
	return {d, SDL_CreateGPUTexture(d, &info), &l, "SDL_CreateGPUTexture"};
}

/* The sampler of key: choose_sampler's choice mapped to SDL's create info. */
[[nodiscard]]
sampler_handle create_sampler(SDL_GPUDevice *const d, resource_ledger &l, const sampler_key &key,
                              const device_caps &caps)
{
	const auto choice{choose_sampler(key.filter, key.anisotropic, caps)};
	const auto address{key.wrap == render::wrap::repeat ? SDL_GPU_SAMPLERADDRESSMODE_REPEAT
	                                                    : SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE};
	SDL_GPUSamplerCreateInfo info{};
	info.min_filter = choice.linear ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
	info.mag_filter = info.min_filter;
	info.mipmap_mode =
	    choice.linear_mipmap ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
	info.address_mode_u = address;
	info.address_mode_v = address;
	info.address_mode_w = address;
	info.max_anisotropy = choice.anisotropic ? caps.max_anisotropy : 1.f;
	info.enable_anisotropy = choice.anisotropic;
	/* Without linear mipmaps the sampler is GL_NEAREST's, which reads the
	 * base level alone; its texture keeps that level alone too
	 * (mip_levels_of), also where the sampler dropped the anisotropy it
	 * asked for (D3D12, or no anisotropy at all).
	 */
	info.max_lod = choice.linear_mipmap ? 1000.f : 0.f;
	return {d, SDL_CreateGPUSampler(d, &info), &l, "SDL_CreateGPUSampler"};
}

/* Runs copy, which records into the copy pass it is given an upload from
 * the transfer buffer it is given, holding bytes, and waits for the GPU: for
 * what the device uploads once.
 */
template <typename F>
void upload_once(SDL_GPUDevice *const d, resource_ledger &l, const std::span<const std::byte> bytes,
                 const F &copy)
{
	SDL_GPUTransferBufferCreateInfo info{};
	info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	info.size = static_cast<std::uint32_t>(bytes.size());
	const transfer_handle upload{d, SDL_CreateGPUTransferBuffer(d, &info), &l,
	                             "SDL_CreateGPUTransferBuffer"};
	const auto mapped{sdl::map_for_writing(d, upload.get(), bytes.size(), false)};
	if (mapped.empty())
		sdl_failed("SDL_MapGPUTransferBuffer");
	std::ranges::copy(bytes, mapped.begin());
	SDL_UnmapGPUTransferBuffer(d, upload.get());
	command_buffer cb{d};
	SDL_GPUCopyPass *const pass{SDL_BeginGPUCopyPass(cb.get())};
	if (pass == nullptr)
		sdl_failed("SDL_BeginGPUCopyPass");
	copy(pass, upload.get());
	SDL_EndGPUCopyPass(pass);
	cb.submit_and_wait(d);
}

/* The 1x1 opaque white texture untextured draws bind (sdlgpu_frame.h),
 * uploaded before the device is handed out.
 */
[[nodiscard]]
texture_handle create_white(SDL_GPUDevice *const d, resource_ledger &l)
{
	texture_handle white{
	    create_target(d, l, color_format, SDL_GPU_TEXTUREUSAGE_SAMPLER, {1, 1}, no_clears)};
	constexpr std::array<std::uint8_t, 4> pixel{{255, 255, 255, 255}};
	upload_once(d, l, std::as_bytes(std::span{pixel}),
	            [&white](SDL_GPUCopyPass *const pass, SDL_GPUTransferBuffer *const upload) {
		            SDL_GPUTextureTransferInfo from{};
		            from.transfer_buffer = upload;
		            SDL_GPUTextureRegion to{};
		            to.texture = white.get();
		            to.w = 1;
		            to.h = 1;
		            to.d = 1;
		            SDL_UploadToGPUTexture(pass, &from, &to, false);
	            });
	return white;
}

/* The shader format the device takes, asked of the device rather than read
 * from its backend's name: MSL, then SPIR-V, then DXIL.
 */
struct shader_code
{
	SDL_GPUShaderFormat format;
	std::span<const std::uint8_t> code;
	/* NUL-terminated for SDL. */
	std::string entry_point;
};

template <typename blobs>
[[nodiscard]]
shader_code pick_code(const SDL_GPUShaderFormat formats)
{
	if (formats & SDL_GPU_SHADERFORMAT_MSL)
		return {SDL_GPU_SHADERFORMAT_MSL, blobs::msl, std::string{blobs::msl_entry_point}};
	if (formats & SDL_GPU_SHADERFORMAT_SPIRV)
		return {SDL_GPU_SHADERFORMAT_SPIRV, blobs::spirv, std::string{blobs::spirv_entry_point}};
	if (formats & SDL_GPU_SHADERFORMAT_DXIL)
		return {SDL_GPU_SHADERFORMAT_DXIL, blobs::dxil, std::string{blobs::dxil_entry_point}};
	throw std::runtime_error("sdlgpu: the device takes none of MSL, SPIR-V and DXIL");
}

struct vertex_blobs
{
	static constexpr auto &msl{shaders::pos_color_uv_vert::msl};
	static constexpr auto &spirv{shaders::pos_color_uv_vert::spirv};
	static constexpr auto &dxil{shaders::pos_color_uv_vert::dxil};
	static constexpr auto msl_entry_point{shaders::pos_color_uv_vert::msl_entry_point};
	static constexpr auto spirv_entry_point{shaders::pos_color_uv_vert::spirv_entry_point};
	static constexpr auto dxil_entry_point{shaders::pos_color_uv_vert::dxil_entry_point};
};

/* The fragment shader with the alpha test (discard below alpha_ref), and
 * the one without it, which draws that the test cannot change use (#29).
 */
struct fragment_blobs
{
	static constexpr auto &msl{shaders::tex_modulate_frag::msl};
	static constexpr auto &spirv{shaders::tex_modulate_frag::spirv};
	static constexpr auto &dxil{shaders::tex_modulate_frag::dxil};
	static constexpr auto msl_entry_point{shaders::tex_modulate_frag::msl_entry_point};
	static constexpr auto spirv_entry_point{shaders::tex_modulate_frag::spirv_entry_point};
	static constexpr auto dxil_entry_point{shaders::tex_modulate_frag::dxil_entry_point};
};

struct opaque_fragment_blobs
{
	static constexpr auto &msl{shaders::tex_opaque_frag::msl};
	static constexpr auto &spirv{shaders::tex_opaque_frag::spirv};
	static constexpr auto &dxil{shaders::tex_opaque_frag::dxil};
	static constexpr auto msl_entry_point{shaders::tex_opaque_frag::msl_entry_point};
	static constexpr auto spirv_entry_point{shaders::tex_opaque_frag::spirv_entry_point};
	static constexpr auto dxil_entry_point{shaders::tex_opaque_frag::dxil_entry_point};
};

[[nodiscard]]
shader_handle create_shader(SDL_GPUDevice *const d, resource_ledger &l, const shader_code &code,
                            const SDL_GPUShaderStage stage, const std::uint32_t samplers,
                            const std::uint32_t uniform_buffers)
{
	SDL_GPUShaderCreateInfo info{};
	info.code_size = code.code.size();
	info.code = code.code.data();
	info.entrypoint = code.entry_point.c_str();
	info.format = code.format;
	info.stage = stage;
	info.num_samplers = samplers;
	info.num_uniform_buffers = uniform_buffers;
	return {d, SDL_CreateGPUShader(d, &info), &l, "SDL_CreateGPUShader"};
}

[[nodiscard]]
SDL_GPUColorTargetBlendState blend_state(const render::blend b)
{
	SDL_GPUColorTargetBlendState s{};
	s.color_blend_op = SDL_GPU_BLENDOP_ADD;
	s.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
	s.enable_blend = b != render::blend::none;
	const auto factors{[&s](const SDL_GPUBlendFactor src, const SDL_GPUBlendFactor dst) {
		/* glBlendFunc sets the alpha factors with the colour ones. */
		s.src_color_blendfactor = src;
		s.src_alpha_blendfactor = src;
		s.dst_color_blendfactor = dst;
		s.dst_alpha_blendfactor = dst;
	}};
	switch (b)
	{
	case render::blend::normal:
		factors(SDL_GPU_BLENDFACTOR_SRC_ALPHA, SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA);
		break;
	case render::blend::additive_a:
		factors(SDL_GPU_BLENDFACTOR_SRC_ALPHA, SDL_GPU_BLENDFACTOR_ONE);
		break;
	case render::blend::additive_c:
		factors(SDL_GPU_BLENDFACTOR_ONE, SDL_GPU_BLENDFACTOR_ONE);
		break;
	case render::blend::palfx_neg:
		factors(SDL_GPU_BLENDFACTOR_ZERO, SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR);
		break;
	case render::blend::none:
		factors(SDL_GPU_BLENDFACTOR_ONE, SDL_GPU_BLENDFACTOR_ZERO);
		break;
	}
	return s;
}

/* Every pipeline's vertices: render::vertex, from slot 0. */
constexpr SDL_GPUVertexBufferDescription vertex_buffer{.slot = 0,
                                                       .pitch = sizeof(render::vertex),
                                                       .input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX,
                                                       .instance_step_rate = 0};
constexpr std::array<SDL_GPUVertexAttribute, 3> vertex_attributes{{
    {.location = 0,
	 .buffer_slot = 0,
	 .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
	 .offset = offsetof(render::vertex, pos)},
    {.location = 1,
	 .buffer_slot = 0,
	 .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
	 .offset = offsetof(render::vertex, rgba)},
    {.location = 2,
	 .buffer_slot = 0,
	 .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
	 .offset = offsetof(render::vertex, uv)},
}};
constexpr SDL_GPUVertexInputState vertex_input{.vertex_buffer_descriptions = &vertex_buffer,
                                               .num_vertex_buffers = 1,
                                               .vertex_attributes = vertex_attributes.data(),
                                               .num_vertex_attributes = vertex_attributes.size()};

[[nodiscard]]
shader_handle create_vertex_shader(SDL_GPUDevice *const d, resource_ledger &l,
                                   const SDL_GPUShaderFormat formats)
{
	return create_shader(d, l, pick_code<vertex_blobs>(formats), SDL_GPU_SHADERSTAGE_VERTEX,
	                     shaders::pos_color_uv_vert::samplers,
	                     shaders::pos_color_uv_vert::uniform_buffers);
}

/* The fragment shader without the alpha test. */
[[nodiscard]]
shader_handle create_opaque_shader(SDL_GPUDevice *const d, resource_ledger &l,
                                   const SDL_GPUShaderFormat formats)
{
	return create_shader(d, l, pick_code<opaque_fragment_blobs>(formats),
	                     SDL_GPU_SHADERSTAGE_FRAGMENT, shaders::tex_opaque_frag::samplers,
	                     shaders::tex_opaque_frag::uniform_buffers);
}

/* The closed pipeline set, indexed by (blend, depth, cull, alpha test), for targets of
 * samples samples, clipping depth as asked; returns how long it took, shaders included
 * (M6).
 */
std::chrono::nanoseconds build_pipelines(SDL_GPUDevice *const d, resource_ledger &l,
                                         const device_caps &caps, const std::uint32_t samples,
                                         const bool depth_clip,
                                         std::vector<pipeline_handle> &pipelines)
{
	const auto start{std::chrono::steady_clock::now()};
	const auto formats{SDL_GetGPUShaderFormats(d)};
	const auto vertex{create_vertex_shader(d, l, formats)};
	const auto fragment{create_shader(
	    d, l, pick_code<fragment_blobs>(formats), SDL_GPU_SHADERSTAGE_FRAGMENT,
	    shaders::tex_modulate_frag::samplers, shaders::tex_modulate_frag::uniform_buffers)};
	const auto opaque_fragment{create_opaque_shader(d, l, formats)};
	pipelines.reserve(pipeline_set_size);
	/* In the set's order, so that index_of finds each key's pipeline. */
	for (std::size_t i{0}; i != pipeline_set_size; ++i)
	{
		const auto [b, z, c, alpha_test]{key_at(i)};
		SDL_GPUColorTargetDescription target{};
		target.format = color_format;
		target.blend_state = blend_state(b);
		SDL_GPUGraphicsPipelineCreateInfo info{};
		info.vertex_shader = vertex.get();
		info.fragment_shader = alpha_test ? fragment.get() : opaque_fragment.get();
		info.vertex_input_state = vertex_input;
		info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
		info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
		info.rasterizer_state.cull_mode =
		    c == render::cull::front ? SDL_GPU_CULLMODE_FRONT : SDL_GPU_CULLMODE_NONE;
		info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
		/* Depth clamp: the exact transform model (pos_color_uv.vert.hlsl,
		 * ADR 2's depth pairing rule); depth_clip only to show the rule.
		 */
		info.rasterizer_state.enable_depth_clip = depth_clip;
		info.multisample_state.sample_count = to_sample_count(samples);
		info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
		info.depth_stencil_state.enable_depth_test = z == render::depth::test_and_write;
		info.depth_stencil_state.enable_depth_write = z == render::depth::test_and_write;
		info.target_info.color_target_descriptions = &target;
		info.target_info.num_color_targets = 1;
		info.target_info.depth_stencil_format = to_sdl(caps.depth);
		info.target_info.has_depth_stencil_target = true;
		pipelines.emplace_back(d, SDL_CreateGPUGraphicsPipeline(d, &info), &l,
		                       "SDL_CreateGPUGraphicsPipeline");
	}
	return std::chrono::steady_clock::now() - start;
}

/* A texture slot's SDL texture, its size and its mip levels. */
struct slot_texture
{
	texture_handle handle;
	render::extent size{};
	std::uint32_t levels{0};
};

/* A released slot whose texture stays as a spare (device::texture): the slot,
 * and whether a present has ended since the release.
 */
struct spare_slot
{
	std::uint32_t slot;
	bool survived_a_present;
};

/* The GPU command seam's SDL_GPU adapter (sdlgpu_frame.h): one frame's
 * calls into one command buffer.  The upload is the transfer ring: the
 * frame's one transfer buffer, laid out by the frame's upload plan, is
 * mapped with cycle=true, so a buffer still in flight is never written, and
 * copied to the vertex buffer and the textures (cycle=true) in a copy pass
 * of its own before the frame's first render pass (research #71, area 2).
 * Both buffers grow by grown_capacity and keep their size.
 */
class sdl_commands final : public commands
{
  public:
	/* What the commands draw with, owned by the device. */
	struct resources
	{
		resource_ledger &ledger;
		transfer_handle &transfer;
		std::size_t &transfer_capacity;
		buffer_handle &vertices;
		std::size_t &vertex_capacity;
		const std::vector<pipeline_handle> &pipelines;
		SDL_GPUTexture *color;
		/* A multisampled color's single-sample texture; null at 1 sample. */
		SDL_GPUTexture *resolve;
		SDL_GPUTexture *depth;
		SDL_GPUTexture *white;
		const std::array<sampler_handle, sampler_set_size> &samplers;
		const std::map<std::uint32_t, slot_texture> &textures;
		const target_clears &clears;
	};

  private:
	SDL_GPUDevice *device_;
	SDL_GPUCommandBuffer *cb_;
	const resources &r_;
	SDL_GPURenderPass *pass_{nullptr};

  public:
	sdl_commands(SDL_GPUDevice *const d, SDL_GPUCommandBuffer *const cb, const resources &r)
	    : device_{d}, cb_{cb}, r_{r}
	{}
	sdl_commands(const sdl_commands &) = delete;
	sdl_commands &operator=(const sdl_commands &) = delete;
	sdl_commands(sdl_commands &&) = delete;
	sdl_commands &operator=(sdl_commands &&) = delete;
	/* A pass left open by an exception is ended, so that the command
	 * buffer can be cancelled.
	 */
	~sdl_commands() override
	{
		if (pass_ != nullptr)
			SDL_EndGPURenderPass(pass_);
	}

	void upload(const frame_uploads &u) override
	{
		const auto vertex_bytes{std::as_bytes(u.vertices)};
		const std::size_t transfer_size{grown_capacity(r_.transfer_capacity, u.size)};
		if (transfer_size > std::numeric_limits<std::uint32_t>::max())
			throw std::length_error("sdlgpu: a frame's uploads past a transfer buffer's size");
		if (transfer_size != r_.transfer_capacity)
		{
			SDL_GPUTransferBufferCreateInfo info{};
			info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
			info.size = static_cast<std::uint32_t>(transfer_size);
			r_.transfer = {device_, SDL_CreateGPUTransferBuffer(device_, &info), &r_.ledger,
			               "SDL_CreateGPUTransferBuffer"};
			r_.transfer_capacity = transfer_size;
		}
		if (const auto c{grown_capacity(r_.vertex_capacity, vertex_bytes.size())};
		    c != r_.vertex_capacity)
		{
			SDL_GPUBufferCreateInfo info{};
			info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
			info.size = static_cast<std::uint32_t>(c);
			r_.vertices = {device_, SDL_CreateGPUBuffer(device_, &info), &r_.ledger,
			               "SDL_CreateGPUBuffer"};
			r_.vertex_capacity = c;
		}
		/* Checked before the buffer is mapped, so that the throw leaves it
		 * unmapped.
		 */
		for (const auto &t : u.textures)
			if (t.rgba.size() != std::size_t{t.size.width} * t.size.height * 4)
				throw std::length_error("sdlgpu: texture rows that do not match their size");
		const auto mapped{sdl::map_for_writing(device_, r_.transfer.get(), u.size, true)};
		if (mapped.empty())
			sdl_failed("SDL_MapGPUTransferBuffer");
		std::ranges::copy(vertex_bytes,
		                  mapped.subspan(u.vertex_offset, vertex_bytes.size()).begin());
		for (const auto &t : u.textures)
			std::ranges::copy(std::as_bytes(t.rgba),
			                  mapped.subspan(t.offset, t.rgba.size()).begin());
		SDL_UnmapGPUTransferBuffer(device_, r_.transfer.get());
		SDL_GPUCopyPass *const copy{SDL_BeginGPUCopyPass(cb_)};
		if (copy == nullptr)
			sdl_failed("SDL_BeginGPUCopyPass");
		if (!vertex_bytes.empty())
		{
			SDL_GPUTransferBufferLocation from{};
			from.transfer_buffer = r_.transfer.get();
			from.offset = static_cast<std::uint32_t>(u.vertex_offset);
			SDL_GPUBufferRegion to{};
			to.buffer = r_.vertices.get();
			to.size = static_cast<std::uint32_t>(vertex_bytes.size());
			SDL_UploadToGPUBuffer(copy, &from, &to, true);
		}
		for (const auto &t : u.textures)
		{
			/* Tight rows: pixels_per_row 0 (SDL #16474). */
			SDL_GPUTextureTransferInfo from{};
			from.transfer_buffer = r_.transfer.get();
			from.offset = static_cast<std::uint32_t>(t.offset);
			SDL_GPUTextureRegion to{};
			to.texture = r_.textures.at(t.slot.index).handle.get();
			to.mip_level = t.level;
			to.w = t.size.width;
			to.h = t.size.height;
			to.d = 1;
			/* Cycling replaces the whole texture (SDL_gpu.h): cycle at the
			 * base level only, which comes first, so its other levels land
			 * in the texture the base went to.
			 */
			SDL_UploadToGPUTexture(copy, &from, &to, t.level == 0);
		}
		SDL_EndGPUCopyPass(copy);
	}
	void begin_pass(const pass_ops &ops) override
	{
		const auto t{pass_targets_of(r_.color, r_.depth, ops, r_.clears, r_.resolve)};
		pass_ = SDL_BeginGPURenderPass(cb_, &t.color, 1, &t.depth);
		if (pass_ == nullptr)
			sdl_failed("SDL_BeginGPURenderPass");
	}
	void end_pass() override
	{
		SDL_EndGPURenderPass(std::exchange(pass_, nullptr));
	}
	void bind_pipeline(const pipeline_key &key) override
	{
		SDL_BindGPUGraphicsPipeline(pass_, r_.pipelines.at(index_of(key)).get());
	}
	void set_viewport(const gpu_viewport &v) override
	{
		const SDL_GPUViewport viewport{.x = v.x,
		                               .y = v.y,
		                               .w = v.w,
		                               .h = v.h,
		                               .min_depth = v.min_depth,
		                               .max_depth = v.max_depth};
		SDL_SetGPUViewport(pass_, &viewport);
	}
	void bind_vertex_buffer() override
	{
		const SDL_GPUBufferBinding binding{.buffer = r_.vertices.get(), .offset = 0};
		SDL_BindGPUVertexBuffers(pass_, 0, &binding, 1);
	}
	void bind_untextured() override
	{
		const SDL_GPUTextureSamplerBinding binding{
		    .texture = r_.white, .sampler = r_.samplers[index_of(sampler_key{})].get()};
		SDL_BindGPUFragmentSamplers(pass_, 0, &binding, 1);
	}
	void bind_texture(const texture_slot slot, const sampler_key &key) override
	{
		const SDL_GPUTextureSamplerBinding binding{.texture =
		                                               r_.textures.at(slot.index).handle.get(),
		                                           .sampler = r_.samplers.at(index_of(key)).get()};
		SDL_BindGPUFragmentSamplers(pass_, 0, &binding, 1);
	}
	void push_vertex_uniforms(const vertex_uniforms &u) override
	{
		SDL_PushGPUVertexUniformData(cb_, 0, &u, sizeof u);
	}
	void push_fragment_uniforms(const fragment_uniforms &u) override
	{
		SDL_PushGPUFragmentUniformData(cb_, 0, &u, sizeof u);
	}
	void draw(const std::uint32_t first_vertex, const std::uint32_t count) override
	{
		SDL_DrawGPUPrimitives(pass_, count, 1, first_vertex, 0);
	}
};

/* Records into cb the download of texture's pixels c, RGBA8, into the
 * transfer buffer it returns, for take_download once cb has run.
 */
[[nodiscard]]
transfer_handle record_download(SDL_GPUDevice *const d, resource_ledger &l,
                                SDL_GPUCommandBuffer *const cb, SDL_GPUTexture *const texture,
                                const read_clip &c)
{
	const std::size_t bytes{image_bytes(c.size, pixel_format::rgba8)};
	if (bytes > std::numeric_limits<std::uint32_t>::max())
		throw std::length_error("read_pixels: the rectangle is too large for a transfer buffer");
	SDL_GPUTransferBufferCreateInfo info{};
	info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
	info.size = static_cast<std::uint32_t>(bytes);
	transfer_handle download{d, SDL_CreateGPUTransferBuffer(d, &info), &l,
	                         "SDL_CreateGPUTransferBuffer"};
	SDL_GPUCopyPass *const copy{SDL_BeginGPUCopyPass(cb)};
	if (copy == nullptr)
		sdl_failed("SDL_BeginGPUCopyPass");
	SDL_GPUTextureRegion region{};
	region.texture = texture;
	region.x = c.source_x;
	region.y = c.source_y;
	region.w = c.size.width;
	region.h = c.size.height;
	region.d = 1;
	SDL_GPUTextureTransferInfo destination{};
	destination.transfer_buffer = download.get();
	/* Tightly packed rows, top row first: SDL_GPU's textures are top-down. */
	SDL_DownloadFromGPUTexture(copy, &region, &destination);
	SDL_EndGPUCopyPass(copy);
	return download;
}

/* Writes the pixels c of download into pixels, the image of a rectangle of
 * size (place_rows).
 */
void take_download(SDL_GPUDevice *const d, const transfer_handle &download, const read_clip &c,
                   const render::extent size, const pixel_format format,
                   const std::span<std::uint8_t> pixels)
{
	const auto mapped{
	    sdl::map_for_reading(d, download.get(), image_bytes(c.size, pixel_format::rgba8))};
	if (mapped.empty())
		sdl_failed("SDL_MapGPUTransferBuffer");
	try
	{
		place_rows(mapped, c, size, format, pixels);
	}
	catch (...)
	{
		SDL_UnmapGPUTransferBuffer(d, download.get());
		throw;
	}
	SDL_UnmapGPUTransferBuffer(d, download.get());
}

/* The pipeline that draws the presented picture into a swapchain texture of
 * format: textured, opaque, no depth.
 */
[[nodiscard]]
pipeline_handle build_window_pipeline(SDL_GPUDevice *const d, resource_ledger &l,
                                      const SDL_GPUTextureFormat format)
{
	const auto formats{SDL_GetGPUShaderFormats(d)};
	const auto vertex{create_vertex_shader(d, l, formats)};
	const auto fragment{create_opaque_shader(d, l, formats)};
	SDL_GPUColorTargetDescription target{};
	target.format = format;
	SDL_GPUGraphicsPipelineCreateInfo info{};
	info.vertex_shader = vertex.get();
	info.fragment_shader = fragment.get();
	info.vertex_input_state = vertex_input;
	info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
	info.target_info.color_target_descriptions = &target;
	info.target_info.num_color_targets = 1;
	return {d, SDL_CreateGPUGraphicsPipeline(d, &info), &l, "SDL_CreateGPUGraphicsPipeline"};
}

/* One triangle in clip space that covers the target, which shows a texture
 * upright over all of it: v is 0 at the texture's top row.
 */
constexpr std::array<render::vertex, 3> window_triangle{{
    {.pos = {{-1, -1, 0}}, .rgba = {{1, 1, 1, 1}}, .uv = {{0, 1}}},
    {.pos = {{3, -1, 0}}, .rgba = {{1, 1, 1, 1}}, .uv = {{2, 1}}},
    {.pos = {{-1, 3, 0}}, .rgba = {{1, 1, 1, 1}}, .uv = {{0, -1}}},
}};

/* window_triangle in a vertex buffer. */
[[nodiscard]]
buffer_handle create_window_triangle(SDL_GPUDevice *const d, resource_ledger &l)
{
	SDL_GPUBufferCreateInfo info{};
	info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
	info.size = sizeof window_triangle;
	buffer_handle triangle{d, SDL_CreateGPUBuffer(d, &info), &l, "SDL_CreateGPUBuffer"};
	upload_once(d, l, std::as_bytes(std::span{window_triangle}),
	            [&triangle](SDL_GPUCopyPass *const pass, SDL_GPUTransferBuffer *const upload) {
		            const SDL_GPUTransferBufferLocation from{.transfer_buffer = upload,
					                                         .offset = 0};
		            const SDL_GPUBufferRegion to{
		                .buffer = triangle.get(), .offset = 0, .size = sizeof window_triangle};
		            SDL_UploadToGPUBuffer(pass, &from, &to, false);
	            });
	return triangle;
}

/* What the device draws into, all of one size. */
struct target_set
{
	texture_handle color;
	/* Where the passes resolve color; only with more than 1 sample. */
	texture_handle resolve;
	texture_handle depth;
	/* A copy of the colour target as the last present left it. */
	texture_handle presented;
};

/* The uniform blocks as the shaders lay them out. */
static_assert(sizeof(vertex_uniforms) == 128);
static_assert(sizeof(fragment_uniforms) == 16);

}

[[nodiscard]]
SDL_GPUPresentMode to_sdl(const present_mode m)
{
	switch (m)
	{
	case present_mode::immediate:
		return SDL_GPU_PRESENTMODE_IMMEDIATE;
	case present_mode::mailbox:
		return SDL_GPU_PRESENTMODE_MAILBOX;
	case present_mode::vsync:
		break;
	}
	return SDL_GPU_PRESENTMODE_VSYNC;
}

[[nodiscard]]
present_support present_support_of(SDL_GPUDevice *const d, SDL_Window *const w)
{
#ifdef SDL_PLATFORM_MACOS
	constexpr bool macos{true};
#else
	constexpr bool macos{false};
#endif
	return {.immediate = SDL_WindowSupportsGPUPresentMode(d, w, SDL_GPU_PRESENTMODE_IMMEDIATE),
	        .mailbox = SDL_WindowSupportsGPUPresentMode(d, w, SDL_GPU_PRESENTMODE_MAILBOX),
	        .macos = macos};
}

/* Owns the claim of window by gpu, until release or its own end. */
struct claimed_window
{
	SDL_GPUDevice *gpu;
	/* Null once released. */
	SDL_Window *window;
	/* As set_vsync left it; SDL claims a window with VSYNC. */
	present_mode mode{present_mode::vsync};
	SDL_GPUTextureFormat format{SDL_GPU_TEXTUREFORMAT_INVALID};
	pipeline_handle pipeline;
	buffer_handle triangle;

	claimed_window(SDL_GPUDevice *const d, SDL_Window *const w) : gpu{d}, window{w}
	{}
	claimed_window(const claimed_window &) = delete;
	claimed_window &operator=(const claimed_window &) = delete;
	claimed_window(claimed_window &&) = delete;
	claimed_window &operator=(claimed_window &&) = delete;
	~claimed_window()
	{
		release();
	}
	void prepare(resource_ledger &l)
	{
		match_format(l);
		triangle = create_window_triangle(gpu, l);
	}
	/* Builds the pipeline for the swapchain's format, unless it has it.  SDL
	 * may change the format when it makes the swapchain again, which an
	 * acquire can do.
	 */
	void match_format(resource_ledger &l)
	{
		const auto now{SDL_GetGPUSwapchainTextureFormat(gpu, window)};
		if (now == SDL_GPU_TEXTUREFORMAT_INVALID)
			sdl_failed("SDL_GetGPUSwapchainTextureFormat");
		if (now == format)
			return;
		pipeline = build_window_pipeline(gpu, l, now);
		format = now;
	}
	void release()
	{
		if (window == nullptr)
			return;
		pipeline.reset();
		triangle.reset();
		SDL_ReleaseWindowFromGPUDevice(gpu, std::exchange(window, nullptr));
	}
};

/* Members are released in reverse: every object before the device. */
struct device::state
{
	std::shared_ptr<resource_ledger> ledger{std::make_shared<resource_ledger>()};
	config cfg;
	/* What the targets are created with and their passes clear to. */
	target_clears clears{no_clears};
	gpu_device gpu;
	device_caps caps{};
	/* The samples per pixel of the targets' colour and depth and of the
	 * pipelines; 0 before create made any.
	 */
	std::uint32_t samples{0};
	target_set targets;
	texture_handle white;
	/* The closed sampler set, indexed by sampler_key. */
	std::array<sampler_handle, sampler_set_size> samplers;
	/* Each slot's texture, by slot index.  Invariant: it holds every slot
	 * the frame record's description does (frame::texture), at that
	 * description's size, and the spares of released slots besides, which
	 * the record has no description of; device::texture keeps the two in
	 * step by its order.
	 */
	std::map<std::uint32_t, slot_texture> textures;
	/* The released slots, each once; present sweeps only these. */
	std::vector<spare_slot> spares;
	std::vector<pipeline_handle> pipelines;
	std::chrono::nanoseconds pipeline_time{};
	/* The transfer ring and the vertex buffer, made by the first frame
	 * with vertices.
	 */
	transfer_handle transfer;
	std::size_t transfer_capacity{0};
	buffer_handle vertices;
	std::size_t vertex_capacity{0};
	/* The draws and clears since the last flush. */
	sdlgpu::frame record{{1, 1}};
	/* Targets not yet drawn to are undefined, so their first pass clears
	 * them, colour and depth alike.
	 */
	bool targets_defined{false};
	bool has_presented{false};
	/* The window last claimed; shared so that its claim may outlive the
	 * device (window_claim).
	 */
	std::shared_ptr<claimed_window> window;
	window_frame_counts window_frames{.drawn = 0, .skipped = 0};

	/* The claimed window, or null. */
	[[nodiscard]]
	claimed_window *shown_window() const
	{
		return window && window->window != nullptr ? window.get() : nullptr;
	}
	/* Records a pass that draws the presented picture over all of texture, a
	 * colour target of w's format and of size; false when SDL refuses the
	 * pass.  Not SDL_BlitGPUTexture: its pass sets the full-target viewport
	 * a second time, which Metal's validation reports ("redundant
	 * setViewport.", 3.4.22).
	 */
	[[nodiscard]]
	bool draw_presented(SDL_GPUCommandBuffer *const cb, const claimed_window &w,
	                    SDL_GPUTexture *const texture, const render::extent size) const
	{
		SDL_GPUColorTargetInfo target{};
		target.texture = texture;
		target.load_op = SDL_GPU_LOADOP_DONT_CARE;
		target.store_op = SDL_GPU_STOREOP_STORE;
		SDL_GPURenderPass *const pass{SDL_BeginGPURenderPass(cb, &target, 1, nullptr)};
		if (pass == nullptr)
			return false;
		SDL_BindGPUGraphicsPipeline(pass, w.pipeline.get());
		const SDL_GPUBufferBinding vertex_binding{.buffer = w.triangle.get(), .offset = 0};
		SDL_BindGPUVertexBuffers(pass, 0, &vertex_binding, 1);
		/* Texel for pixel where the sizes match, else smoothed. */
		const sampler_key sampler{.filter = size == cfg.target ? render::filter::nearest
		                                                       : render::filter::trilinear};
		const SDL_GPUTextureSamplerBinding picture{.texture = targets.presented.get(),
		                                           .sampler = samplers.at(index_of(sampler)).get()};
		SDL_BindGPUFragmentSamplers(pass, 0, &picture, 1);
		const vertex_uniforms clip_space{.projection = matrix_of(render::identity{}),
		                                 .modelview = matrix_of(render::identity{})};
		SDL_PushGPUVertexUniformData(cb, 0, &clip_space, sizeof clip_space);
		const fragment_uniforms textured{.alpha_ref = 0, .use_texture = 1, .pad = {}};
		SDL_PushGPUFragmentUniformData(cb, 0, &textured, sizeof textured);
		SDL_DrawGPUPrimitives(pass, window_triangle.size(), 1, 0, 0);
		SDL_EndGPURenderPass(pass);
		return true;
	}
	/* Ends a frame that no swapchain texture paces.  Only a command buffer
	 * that asked for one makes SDL's Vulkan backend free the finished ones
	 * once a window is claimed (3.4.22), and on every backend it bounds the
	 * frames in flight; each unfinished frame costs new upload buffers.
	 */
	void skip_window_frame()
	{
		++window_frames.skipped;
		if (!SDL_WaitForGPUIdle(gpu.get()))
			sdl_failed("SDL_WaitForGPUIdle");
	}
	/* Draws the presented picture into the claimed window, if there is one
	 * and it takes a frame.  Its own command buffer, so that the wait for
	 * the display holds up no draws.
	 */
	void show()
	{
		auto *const w{shown_window()};
		if (w == nullptr)
			return;
		if (!window_takes_frames(SDL_GetWindowFlags(w->window)))
		{
			skip_window_frame();
			return;
		}
		command_buffer cb{gpu.get()};
		SDL_GPUTexture *texture{nullptr};
		render::extent size{};
		if (!SDL_WaitAndAcquireGPUSwapchainTexture(cb.get(), w->window, &texture, &size.width,
		                                           &size.height))
			sdl_failed("SDL_WaitAndAcquireGPUSwapchainTexture");
		/* From here cb must be submitted: SDL refuses to cancel a buffer
		 * that acquired a texture.
		 */
		if (texture == nullptr || size.width == 0 || size.height == 0)
		{
			cb.submit();
			skip_window_frame();
			return;
		}
		bool drew{false};
		std::string failed;
		try
		{
			w->match_format(*ledger);
			drew = draw_presented(cb.get(), *w, texture, size);
			if (!drew)
				failed = sdl_error("SDL_BeginGPURenderPass");
		}
		catch (const std::runtime_error &e)
		{
			failed = e.what();
		}
		cb.submit();
		if (!drew)
			throw std::runtime_error(failed);
		++window_frames.drawn;
	}

	/* The single-sample image of what was drawn, which present copies and
	 * read_pixels downloads.
	 */
	[[nodiscard]]
	SDL_GPUTexture *resolved() const
	{
		return samples > 1 ? targets.resolve.get() : targets.color.get();
	}

	/* Targets of size with count samples per pixel.  Throws
	 * std::runtime_error when they cannot be had.
	 */
	[[nodiscard]]
	target_set make_targets(const render::extent size, const std::uint32_t count) const
	{
		if (cfg.refuse_targets && cfg.refuse_targets(size, count))
			throw std::runtime_error("sdlgpu: the configuration refuses the targets");
		const auto make{[&](const SDL_GPUTextureFormat format, const SDL_GPUTextureUsageFlags usage,
		                    const target_clears &c, const std::uint32_t n) {
			return create_target(gpu.get(), *ledger, format, usage, size, c, 1, n);
		}};
		target_set t;
		t.color = make(color_format, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, clears, count);
		if (count > 1)
			t.resolve = make(color_format, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, clears, 1);
		if (cfg.refuse_depth && cfg.refuse_depth(size, count))
			throw std::runtime_error("sdlgpu: the configuration refuses the depth target");
		t.depth =
		    make(to_sdl(caps.depth), SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET, clears, count);
		t.presented = make(color_format, SDL_GPU_TEXTUREUSAGE_SAMPLER, no_clears, 1);
		return t;
	}
	/* Takes t, make_targets' answer for size and count, for the device's
	 * targets, with nothing drawn yet, once what is recorded is submitted
	 * to the old ones.
	 */
	void take_targets(target_set t, const render::extent size, const std::uint32_t count)
	{
		if (samples != 0)
			submit_recorded();
		record.retarget(size, count > 1);
		targets = std::move(t);
		cfg.target = size;
		samples = count;
		targets_defined = false;
		has_presented = false;
	}

	/* Encodes the recorded frame into cb. */
	void flush(SDL_GPUCommandBuffer *const cb)
	{
		const sdl_commands::resources r{.ledger = *ledger,
		                                .transfer = transfer,
		                                .transfer_capacity = transfer_capacity,
		                                .vertices = vertices,
		                                .vertex_capacity = vertex_capacity,
		                                .pipelines = pipelines,
		                                .color = targets.color.get(),
		                                .resolve = targets.resolve.get(),
		                                .depth = targets.depth.get(),
		                                .white = white.get(),
		                                .samplers = samplers,
		                                .textures = textures,
		                                .clears = clears};
		sdl_commands c{gpu.get(), cb, r};
		(void)record.encode(c, {.color = !targets_defined, .depth = !targets_defined});
	}
	/* Marks the targets drawn to, once flush's buffer is submitted. */
	void flushed()
	{
		ledger->flushed();
		targets_defined = true;
	}
	/* The targets of a size and sample count, with the pipeline set for the
	 * count where the device has another one.
	 */
	struct made_targets
	{
		target_set targets;
		std::vector<pipeline_handle> pipelines;
		std::chrono::nanoseconds pipeline_time{};
	};
	/* Throws std::runtime_error when they cannot be had. */
	[[nodiscard]]
	made_targets make_for(const render::extent size, const std::uint32_t count) const
	{
		made_targets m{.targets = make_targets(size, count), .pipelines = {}};
		if (count != samples)
			m.pipeline_time =
			    build_pipelines(gpu.get(), *ledger, caps, count, cfg.depth_clip, m.pipelines);
		return m;
	}
	/* make_for's answer, or nothing where a lower count is left to try: what
	 * the failed one made is then freed, not only queued for release, since
	 * the next may need its memory.  Throws what make_for throws for 1.
	 */
	[[nodiscard]]
	std::optional<made_targets> try_to_make(const render::extent size,
	                                        const std::uint32_t count) const
	{
		try
		{
			return make_for(size, count);
		}
		catch (const std::runtime_error &e)
		{
			if (count == 1)
				throw;
			log_fallback("no " + std::to_string(count) + " samples: " + e.what());
		}
		if (!SDL_WaitForGPUIdle(gpu.get()))
			sdl::log_gpu_error("SDL_WaitForGPUIdle");
		return std::nullopt;
	}
	/* Makes targets of size, and the pipeline set where the count changes,
	 * for wanted samples per pixel or the next lower count for which they can
	 * be made; stops at what the device has.  Throws std::runtime_error,
	 * leaving targets and pipelines as they were, when size has no pixels, 1
	 * fails too or the submit of what is recorded does.
	 */
	void reach(const render::extent size, const std::uint32_t wanted)
	{
		if (size.width == 0 || size.height == 0)
			throw std::runtime_error("sdlgpu: the target has no pixels");
		for (auto n{choose_samples(wanted, caps.common)}; n != samples || size != cfg.target;
		     n = choose_samples(n - 1, caps.common))
		{
			auto made{try_to_make(size, n)};
			if (!made)
				continue;
			auto &m{made.value()};
			const bool other_count{n != samples};
			take_targets(std::move(m.targets), size, n);
			if (other_count)
			{
				pipelines = std::move(m.pipelines);
				pipeline_time = m.pipeline_time;
			}
			return;
		}
	}

	/* Encodes and submits what is recorded. */
	void submit_recorded()
	{
		if (cfg.refuse_submit && cfg.refuse_submit())
			throw std::runtime_error("sdlgpu: the configuration refuses the submit");
		command_buffer cb{gpu.get()};
		flush(cb.get());
		cb.submit();
		flushed();
	}
};

device::device(passkey, const device_caps &probed, std::unique_ptr<state> s)
    : render::device{probed.common}, state_{std::move(s)}
{}

device::~device() = default;

std::unique_ptr<device> device::create(const config &c)
{
	auto s{std::make_unique<state>()};
	s->cfg = c;
	s->gpu = create_gpu_device(c);
	SDL_GPUDevice *const d{s->gpu.get()};
	auto &l{*s->ledger};
	const auto probed{probe_caps(queries_of(d), c.anisotropy)};
	if (!probed)
		throw std::runtime_error(std::string{"sdlgpu: "} + to_string(probed.error()));
	s->caps = probed.value();
	s->clears = target_clears_of(c.clear_rgba);
	s->white = create_white(d, l);
	for (std::size_t i{0}; i != sampler_set_size; ++i)
		s->samplers.at(i) = create_sampler(d, l, sampler_key_at(i), s->caps);
	s->reach(c.target, c.samples);
	const device_caps caps{s->caps};
	return std::make_unique<device>(passkey{}, caps, std::move(s));
}

void device::draw(const draw_call &call)
{
	auto &record{state_->record};
	const auto before{record.viewport_fixes()};
	record.draw(call);
	/* Logged at the first of each, as information: a game draws the same
	 * viewport for many frames, and a fitted one draws GL's pixels, so it
	 * is no validation failure (gpu-validate.sh fails on a warning).
	 */
	const auto after{record.viewport_fixes()};
	const auto &v{call.viewport};
	if (before.clamped == 0 && after.clamped != 0)
		SDL_LogInfo(SDL_LOG_CATEGORY_GPU,
		            "sdlgpu: viewport (%d, %d, %ux%u) reaches past the %ux%u target: clamped "
		            "to it, which SDL requires; later ones are not logged",
		            v.x, v.y, v.size.width, v.size.height, state_->cfg.target.width,
		            state_->cfg.target.height);
	if (before.dropped == 0 && after.dropped != 0)
		SDL_LogInfo(SDL_LOG_CATEGORY_GPU,
		            "sdlgpu: viewport (%d, %d, %ux%u) holds no pixel of the %ux%u target: draw "
		            "dropped; later ones are not logged",
		            v.x, v.y, v.size.width, v.size.height, state_->cfg.target.width,
		            state_->cfg.target.height);
}

void device::texture(const texture_slot slot, const texture_image *const image)
{
	auto &s{*state_};
	if (slot == texture_slot::none)
		throw std::invalid_argument("sdlgpu: texture_slot::none holds no texture");
	/* A release keeps the slot's texture as a spare and flushes nothing:
	 * a draw recorded before it still samples the texture, and the frame
	 * keeps its upload (#36, a movie releases its slot after each frame's
	 * draw, and the next frame's upload takes the spare back).  present
	 * destroys a spare nothing took back in a whole frame.
	 */
	if (image == nullptr)
	{
		s.record.texture(slot, nullptr, 1);
		if (s.textures.contains(slot.index) &&
		    std::ranges::none_of(s.spares,
		                         [&](const spare_slot &p) { return p.slot == slot.index; }))
			s.spares.push_back({slot.index, false});
		return;
	}
	/* A draw recorded before this call samples the slot's earlier image:
	 * encode and submit it first (research #71, area 2, item 4).
	 */
	if (s.record.samples(slot))
		s.submit_recorded();
	const extent size{image->desc().size};
	const std::uint32_t levels{mip_levels_of(image->desc(), s.caps)};
	/* The record and the handles change together or not at all: the new
	 * handle and the map's node are made first, the record changes, and
	 * only then does the handle take the node.
	 */
	const auto [t, inserted]{s.textures.try_emplace(slot.index)};
	std::optional<texture_handle> fresh;
	try
	{
		if (inserted || t->second.size != size || t->second.levels != levels)
			fresh = create_target(s.gpu.get(), *s.ledger, color_format,
			                      SDL_GPU_TEXTUREUSAGE_SAMPLER, size, no_clears, levels);
		s.record.texture(slot, image, levels);
	}
	catch (...)
	{
		if (inserted)
			s.textures.erase(t);
		throw;
	}
	if (fresh)
		t->second = {.handle = std::move(fresh.value()), .size = size, .levels = levels};
	std::erase_if(s.spares, [&](const spare_slot &p) { return p.slot == slot.index; });
}

std::size_t device::texture_count() const
{
	return state_->textures.size() - state_->spares.size();
}

void device::clear(const clear_targets targets)
{
	state_->record.clear(targets);
}

void device::present()
{
	auto &s{*state_};
	command_buffer cb{s.gpu.get()};
	s.flush(cb.get());
	SDL_GPUCopyPass *const copy{SDL_BeginGPUCopyPass(cb.get())};
	if (copy == nullptr)
		sdl_failed("SDL_BeginGPUCopyPass");
	SDL_GPUTextureLocation from{};
	from.texture = s.resolved();
	SDL_GPUTextureLocation to{};
	to.texture = s.targets.presented.get();
	SDL_CopyGPUTextureToTexture(copy, &from, &to, s.cfg.target.width, s.cfg.target.height, 1,
	                            false);
	SDL_EndGPUCopyPass(copy);
	cb.submit();
	s.flushed();
	s.has_presented = true;
	/* The spares: kept through the frame that released them, and through the
	 * next, so that a movie's next frame takes its slot's back; destroyed
	 * when that frame ends with no image given to the slot.  Its draws are
	 * submitted, and SDL keeps a texture alive while a submitted buffer
	 * uses it.
	 */
	std::erase_if(s.spares, [&](spare_slot &p) {
		if (!p.survived_a_present)
		{
			p.survived_a_present = true;
			return false;
		}
		s.textures.erase(p.slot);
		return true;
	});
	s.show();
}

void device::read_pixels(const read_source source, const read_rect &rect, const pixel_format format,
                         const std::span<std::uint8_t> pixels)
{
	auto &s{*state_};
	if (pixels.size() != image_bytes(rect.size, format))
		throw std::length_error("read_pixels: buffer size does not match the rectangle");
	const auto clip{clip_read_rect(s.cfg.target, rect)};
	if (!clip || (source == read_source::presented && !s.has_presented))
	{
		std::ranges::fill(pixels, std::uint8_t{0});
		return;
	}
	const auto &c{clip.value()};
	SDL_GPUDevice *const d{s.gpu.get()};
	command_buffer cb{d};
	const bool drawing{source == read_source::drawing};
	if (drawing)
		s.flush(cb.get());
	const auto download{record_download(d, *s.ledger, cb.get(),
	                                    drawing ? s.resolved() : s.targets.presented.get(), c)};
	cb.submit_and_wait(d);
	if (drawing)
		s.flushed();
	take_download(d, download, c, rect.size, format, pixels);
}

std::uint32_t device::resize(const render::extent size)
{
	auto &s{*state_};
	s.reach(size, s.samples);
	return s.samples;
}

std::uint32_t device::set_samples(const std::uint32_t wanted)
{
	auto &s{*state_};
	try
	{
		s.reach(s.cfg.target, wanted);
	}
	catch (const std::runtime_error &e)
	{
		log_fallback("keeping " + std::to_string(s.samples) + " samples: " + e.what());
	}
	return s.samples;
}

void claim_releaser::operator()(const claimed_window *) const
{
	if (const auto w{window.lock()})
		w->release();
}

window_claim device::claim(SDL_Window *const w)
{
	auto &s{*state_};
	if (s.shown_window() != nullptr)
	{
		SDL_SetError("the SDL_GPU device holds a window already");
		return {};
	}
	if (!SDL_ClaimWindowForGPUDevice(s.gpu.get(), w))
		return {};
	s.window = std::make_shared<claimed_window>(s.gpu.get(), w);
	try
	{
		s.window->prepare(*s.ledger);
	}
	catch (const std::runtime_error &e)
	{
		s.window.reset();
		SDL_SetError("%s", std::string{e.what()}.c_str());
		return {};
	}
	return window_claim{s.window.get(), {.window = s.window}};
}

present_mode device::set_vsync(const bool vsync, const macos_immediate m)
{
	const auto &s{*state_};
	if (s.shown_window() == nullptr)
		throw std::logic_error("set_vsync: no claimed window");
	auto &w{*s.window};
	const auto mode{choose_present_mode(vsync, present_support_of(w.gpu, w.window), m)};
	/* SDL's Vulkan backend makes a new swapchain also for the same mode. */
	if (mode == w.mode)
		return mode;
	if (!SDL_SetGPUSwapchainParameters(w.gpu, w.window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
	                                   to_sdl(mode)))
		sdl_failed("SDL_SetGPUSwapchainParameters");
	w.mode = mode;
	return mode;
}

SDL_GPUDevice *device::gpu() const
{
	return state_->gpu.get();
}

device::window_frame_counts device::window_frames() const
{
	return state_->window_frames;
}

void device::read_window_image(const render::extent size, const std::span<std::uint8_t> pixels)
{
	const auto &s{*state_};
	const auto *const w{s.shown_window()};
	if (w == nullptr)
		throw std::logic_error("read_window_image: no claimed window");
	SDL_GPUDevice *const d{s.gpu.get()};
	const auto image{create_target(d, *s.ledger, w->format, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, size,
	                               target_clears_of({}))};
	command_buffer cb{d};
	if (!s.draw_presented(cb.get(), *w, image.get(), size))
		sdl_failed("SDL_BeginGPURenderPass");
	const read_clip whole{.source_x = 0, .source_y = 0, .size = size, .dest_x = 0, .dest_y = 0};
	const auto download{record_download(d, *s.ledger, cb.get(), image.get(), whole)};
	cb.submit_and_wait(d);
	take_download(d, download, whole, size, pixel_format::rgb8, pixels);
	if (w->format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM)
		for (std::size_t i{0}; i + 2 < pixels.size(); i += 3)
			std::swap(pixels[i], pixels[i + 2]);
}

const device_caps &device::probed() const
{
	return state_->caps;
}

std::shared_ptr<const resource_ledger> device::ledger() const
{
	return state_->ledger;
}

std::uint32_t device::samples() const
{
	return state_->samples;
}

std::chrono::nanoseconds device::pipeline_build_time() const
{
	return state_->pipeline_time;
}

frame::fixes device::viewport_fixes() const
{
	return state_->record.viewport_fixes();
}

std::string device::driver() const
{
	return driver_name(state_->gpu.get());
}

device::buffer_sizes device::upload_buffer_sizes() const
{
	return {.transfer = state_->transfer_capacity, .vertices = state_->vertex_capacity};
}

}
