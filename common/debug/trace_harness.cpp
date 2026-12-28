/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/debug/trace_harness.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "common/debug/frame_hash_log.h"

namespace dcx {

namespace {

/* Ends the run with message through report; fail does not return. */
void fail_run(const harness_reporter &report, const std::string &message)
{
	report.fail(message.c_str());
}

/* The file a recorder writes its trace to; a write that fails ends the
 * run, as an unwritable file at the start does.
 */
class trace_file
{
	struct closer
	{
		void operator()(std::FILE *const f) const
		{
			// NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the unique_ptr owns f; no gsl
			(void)std::fclose(f);
		}
	};
	std::unique_ptr<std::FILE, closer> file_;
	std::string path_;
	harness_reporter report_;

  public:
	trace_file(std::FILE *const file, std::string path, const harness_reporter report)
	    : file_{file}, path_{std::move(path)}, report_{report}
	{}
	void write(const std::span<const std::uint8_t> bytes) const
	{
		// NOLINTNEXTLINE(clang-diagnostic-unsafe-buffer-usage-in-libc-call): the span's own size
		if (std::fwrite(bytes.data(), 1, bytes.size(), file_.get()) != bytes.size() ||
		    std::fflush(file_.get()) != 0)
			fail_run(report_,
			         "DXX_DBG_TRACE=\"" + path_ + "\": write failed: " + std::strerror(errno));
	}
	/* The recording ended early: a call the format cannot hold ends the
	 * run, as an exception through the game would have, with a crash
	 * report.
	 */
	void stopped(const render::stop_reason r, const std::string_view why) const
	{
		switch (r)
		{
		case render::stop_reason::trace_limit:
			fail_run(report_, "DXX_DBG_TRACE=\"" + path_ + "\": " + std::string{why} +
			                      ": the trace format cannot hold it");
			return;
		case render::stop_reason::target_resized:
			report_.note(("DXX_DBG_TRACE: recording ended: " + std::string{why}).c_str());
			return;
		}
	}
};

}

harness_front::harness_front(const harness_reporter report, std::optional<trace_request> request,
                             std::optional<record_hash_request> hashes)
    : report_{report}, request_{std::move(request)}, hash_request_{std::move(hashes)}
{}

void harness_front::start_record_hashes(const record_hash_request &request, render::device &inner,
                                        const render::target_size &target)
{
	const std::string path{request.path};
	if (!request.frames)
	{
		fail_run(report_, std::string{"DXX_DBG_RECORD_HASH_FRAMES=\""} + request.frames_text +
		                      "\": not FIRST-LAST, two frame indices in order");
		return;
	}
	auto opened{frame_hash_file_writer::open(request.path)};
	if (!opened)
	{
		fail_run(report_,
		         "DXX_DBG_RECORD_HASHES=\"" + path + "\": cannot write: " + std::strerror(errno));
		return;
	}
	const auto file{std::make_shared<const frame_hash_file_writer>(std::move(opened.value()))};
	hasher_ = std::make_unique<render::record_hash_device>(
	    inner, request.frames.value(), target,
	    [file, path = std::string{path}, report = report_](const std::string_view line) {
		    if (!(*file)(line))
			    fail_run(report, "DXX_DBG_RECORD_HASHES=\"" + path +
				                     "\": write failed: " + std::strerror(errno));
	    });
}

void harness_front::bind(render::device &inner, render::target_size target)
{
	if (hash_request_)
	{
		const record_hash_request request{hash_request_.value()};
		hash_request_.reset();
		start_record_hashes(request, inner, target);
	}
	if (hasher_)
		hasher_->rebind(inner);
	/* The device the recorder, or the front end, passes its calls to. */
	render::device &below{hasher_ ? *hasher_ : inner};
	if (request_)
	{
		const trace_request request{request_.value()};
		request_.reset();
		const std::string path{request.path};
		if (!request.frames)
		{
			fail_run(report_, std::string{"DXX_DBG_TRACE_FRAMES=\""} + request.frames_text +
			                      "\": not FIRST-LAST, two frame indices in order");
			return;
		}
		std::FILE *const opened{std::fopen(request.path, "wb")};
		if (!opened)
		{
			fail_run(report_,
			         "DXX_DBG_TRACE=\"" + path + "\": cannot write: " + std::strerror(errno));
			return;
		}
		const auto file{std::make_shared<const trace_file>(opened, path, report_)};
		const auto frames{request.frames.value()};
		const std::string started{"DXX_DBG_TRACE: frames " + std::to_string(frames.first) + '-' +
		                          std::to_string(frames.last) + " to " + path};
		report_.note(started.c_str());
		recorder_ = std::make_unique<render::recording_device>(
		    below, frames, std::move(target),
		    [file](const std::span<const std::uint8_t> bytes) { file->write(bytes); },
		    [file](const render::stop_reason r, const std::string_view why) {
			    file->stopped(r, why);
		    });
	}
	watcher_.watch(inner);
	front_ = &render::front_device(below, recorder_.get());
}

harness_front::~harness_front()
{
	if (!recorder_)
		return;
	try
	{
		report_.exit_note(("DXX_DBG_TRACE: " + render::recording_summary(*recorder_)).c_str());
	}
	catch (const std::exception &)
	{
		report_.exit_note("DXX_DBG_TRACE: cannot say what was recorded");
	}
}

render::device &harness_front::get() const
{
	if (!front_)
		throw std::logic_error("ogl_device: no render device before gr_set_mode");
	return *front_;
}

void harness_front::release_texture(const render::texture_slot slot) const
{
	render::release_texture(front_, slot);
}

}
