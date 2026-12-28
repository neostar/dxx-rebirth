/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/render/rtrace/replay_file.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <expected>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "common/debug/frame_hash.h"
#include "common/debug/trace_harness.h"
#include "common/render/device.h"
#include "common/render/readback.h"
#include "common/render/record_hashes.h"
#include "common/render/replay.h"
#include "common/render/trace.h"

namespace dcx::render::rtrace {

namespace {

/* Closes a file a unique_ptr owns: a function type rather than
 * decltype(&std::fclose), whose attributes GCC drops with a warning
 * (-Wignored-attributes).
 */
struct file_closer
{
	void operator()(std::FILE *const f) const
	{
		// NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the unique_ptr owns f; no gsl
		(void)std::fclose(f);
	}
};

/* Writes f's pixels to dir/FRAME.rgb; throws std::runtime_error when they
 * cannot be written, which fails the run.
 */
void write_frame(const std::string_view dir, const render::replayed_frame &f)
{
	const std::string file{std::string{dir} + '/' + std::to_string(f.frame) + ".rgb"};
	const std::unique_ptr<std::FILE, file_closer> out{std::fopen(file.c_str(), "wb")};
	if (!out)
		throw std::runtime_error{"cannot write " + file};
	// NOLINTNEXTLINE(clang-diagnostic-unsafe-buffer-usage-in-libc-call): a vector's own size
	if (std::fwrite(f.rgb.data(), 1, f.rgb.size(), out.get()) != f.rgb.size() ||
	    std::fflush(out.get()) != 0)
		throw std::runtime_error{"cannot write " + file};
}

/* The hash of f's rows bottom first, as the game's frame hash log hashes
 * GL's readback.
 */
std::uint64_t bottom_first_hash(const render::replayed_frame &f)
{
	std::vector<std::uint8_t> flipped{f.rgb};
	render::flip_rows(flipped, std::size_t{f.size.width} * 3);
	return dcx::frame_hash(std::as_bytes(std::span{flipped}));
}

}

std::optional<std::uint32_t> parse_samples(const std::string_view text)
{
	for (const std::uint32_t n : {1u, 2u, 4u, 8u})
		if (text == std::to_string(n))
			return n;
	return {};
}

int replay_file(const std::string_view path, std::ostream &log, const device_host &host,
                const std::string_view name, const replay_outputs &outputs)
{
	std::ifstream in{std::string{path}, std::ios::binary};
	if (!in)
	{
		std::cerr << name << ": cannot open " << path << '\n';
		return 1;
	}
	const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>{in},
	                                      std::istreambuf_iterator<char>{}};
	if (in.bad())
	{
		std::cerr << name << ": cannot read " << path << '\n';
		return 1;
	}
	render::trace::reader r{bytes};
	const auto h{r.header()};
	if (!h)
	{
		std::cerr << name << ": " << path << ": " << render::trace::to_string(h.error())
		          << " header\n";
		return 1;
	}
	/* The frame hash log gives each side in 16 bits. */
	constexpr std::uint32_t max_side{std::numeric_limits<std::uint16_t>::max()};
	if (const auto t{h.value().target}; t.width > max_side || t.height > max_side)
	{
		std::cerr << name << ": " << path << ": a target side over " << max_side << " pixels\n";
		return 1;
	}
	unsigned frames{0};
	std::expected<void, render::trace::read_error> done;
	const std::uint32_t wanted{outputs.samples.value_or(1)};
	std::uint32_t got{0};
	host(h.value().target, wanted, [&](render::device &d, const std::uint32_t samples) {
		got = samples;
		if (outputs.samples)
			std::cerr << name << ": " << got << " samples\n";
		if (got != wanted)
			return;
		std::optional<render::record_hash_device> hasher;
		if (outputs.record_log)
			hasher.emplace(
			    d, outputs.record_frames, [t = h.value().target] { return t; },
			    [&outputs](const std::string_view line) { *outputs.record_log << line; });
		render::device &to{hasher ? hasher.value() : d};
		done = render::replay(r, to, [&](const render::replayed_frame &f) {
			++frames;
			if (!outputs.frames_dir.empty())
				write_frame(outputs.frames_dir, f);
			const dcx::frame_size size{.width = static_cast<std::uint16_t>(f.size.width),
			                           .height = static_cast<std::uint16_t>(f.size.height)};
			log << dcx::frame_hash_line(dcx::frame_index{f.frame}, size, f.hash);
			if (outputs.game_log)
				*outputs.game_log << dcx::frame_hash_line(dcx::frame_index{f.frame}, size,
				                                          bottom_first_hash(f));
		});
	});
	if (got != wanted)
	{
		std::cerr << name << ": " << path << ": asked for " << wanted << " samples, got " << got
		          << '\n';
		return 1;
	}
	if (!done)
	{
		std::cerr << name << ": " << path << ": " << render::trace::to_string(done.error())
		          << " at byte " << r.offset() << '\n';
		return 1;
	}
	if (frames == 0)
	{
		std::cerr << name << ": " << path << ": no frame presented\n";
		return 1;
	}
	if (!log.flush() || (outputs.game_log && !outputs.game_log->flush()) ||
	    (outputs.record_log && !outputs.record_log->flush()))
	{
		std::cerr << name << ": cannot write the frame hashes\n";
		return 1;
	}
	return 0;
}

int run(const int argc, char **const argv, const char *const name, const device_host &host)
{
	// NOLINTNEXTLINE(clang-diagnostic-unsafe-buffer-usage-in-container): argv holds argc pointers
	const std::span<char *const> args{argv, static_cast<std::size_t>(argc)};
	if (args.size() != 2 && args.size() != 3)
	{
		std::cerr << "usage: " << name << " TRACE [LOG]\n";
		return 2;
	}
	const char *const dir_env{std::getenv("RTRACE_FRAMES_DIR")};
	const char *const game_env{std::getenv("RTRACE_GAME_LOG")};
	const char *const hashes_env{std::getenv("RTRACE_RECORD_HASHES")};
	const char *const range_env{std::getenv("RTRACE_RECORD_HASH_FRAMES")};
	const bool hashes{hashes_env && *hashes_env};
	std::optional<frame_range> range;
	if (range_env && *range_env)
		range = dcx::parse_frame_range(range_env);
	if (hashes != (range_env && *range_env) || (hashes && !range))
	{
		std::cerr
		    << name
		    << ": RTRACE_RECORD_HASHES and RTRACE_RECORD_HASH_FRAMES=FIRST-LAST go together\n";
		return 2;
	}
	std::optional<std::uint32_t> samples;
	if (const char *const env{std::getenv("RTRACE_SAMPLES")})
	{
		samples = parse_samples(env);
		if (!samples)
		{
			std::cerr << name << ": RTRACE_SAMPLES=" << env << " is not 1, 2, 4 or 8\n";
			return 2;
		}
	}
	try
	{
		std::ofstream record_log;
		if (hashes)
		{
			record_log.open(hashes_env, std::ios::binary | std::ios::trunc);
			if (!record_log)
			{
				std::cerr << name << ": cannot create " << hashes_env << '\n';
				return 1;
			}
		}
		std::ofstream game_log;
		if (game_env && *game_env)
		{
			game_log.open(game_env, std::ios::binary | std::ios::trunc);
			if (!game_log)
			{
				std::cerr << name << ": cannot create " << game_env << '\n';
				return 1;
			}
		}
		const replay_outputs outputs{.frames_dir = dir_env ? dir_env : "",
		                             .game_log = game_log.is_open() ? &game_log : nullptr,
		                             .record_log = hashes ? &record_log : nullptr,
		                             .record_frames =
		                                 range.value_or(frame_range{.first = 0, .last = 0}),
		                             .samples = samples};
		int rc{0};
		if (args.size() == 2)
			rc = replay_file(args[1], std::cout, host, name, outputs);
		else
		{
			std::ofstream log{args[2], std::ios::binary | std::ios::trunc};
			if (!log)
			{
				std::cerr << name << ": cannot create " << args[2] << '\n';
				return 1;
			}
			rc = replay_file(args[1], log, host, name, outputs);
			log.close();
			if (rc == 0 && !log)
			{
				std::cerr << name << ": cannot write " << args[2] << '\n';
				return 1;
			}
		}
		if (game_log.is_open())
		{
			game_log.close();
			if (rc == 0 && !game_log)
			{
				std::cerr << name << ": cannot write " << game_env << '\n';
				return 1;
			}
		}
		if (record_log.is_open())
		{
			record_log.close();
			if (rc == 0 && !record_log)
			{
				std::cerr << name << ": cannot write " << hashes_env << '\n';
				return 1;
			}
		}
		return rc;
	}
	catch (const std::exception &e)
	{
		std::cerr << name << ": " << e.what() << '\n';
		return 1;
	}
}

}
