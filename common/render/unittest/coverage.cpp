/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/render/coverage.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "common/render/render_device.h"
#include "common/render/trace.h"

#define BOOST_TEST_DYN_LINK
#define BOOST_TEST_MODULE Rebirth coverage
#include <boost/test/unit_test.hpp>

namespace render = dcx::render;
namespace coverage = dcx::render::coverage;
namespace trace = dcx::render::trace;

namespace {

/* A directory of its own for a case's files, removed after it. */
struct scratch
{
	std::filesystem::path dir;
	scratch()
	{
		auto name{(std::filesystem::temp_directory_path() / "coverage-XXXXXX").string()};
		if (!mkdtemp(name.data()))
			throw std::runtime_error{"mkdtemp"};
		dir = name;
	}
	~scratch()
	{
		std::error_code ignored;
		std::filesystem::remove_all(dir, ignored);
	}
	scratch(const scratch &) = delete;
	scratch &operator=(const scratch &) = delete;
	scratch(scratch &&) = delete;
	scratch &operator=(scratch &&) = delete;
	[[nodiscard]]
	std::string path(const std::string_view name) const
	{
		return (dir / name).string();
	}
	std::string write(const std::string_view name, const std::string_view text) const
	{
		const auto p{path(name)};
		std::ofstream{p, std::ios::binary} << text;
		return p;
	}
	[[nodiscard]]
	std::string read(const std::string_view name) const
	{
		std::ifstream in{path(name), std::ios::binary};
		return {std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
	}
};

/* What a draw of a test trace varies; the rest is the draw of a sprite. */
struct drawn
{
	render::topology topology{render::topology::fan};
	std::size_t vertices{4};
	std::uint32_t slot{0};
	render::blend blend{render::blend::normal};
	render::depth depth{render::depth::off};
	float alpha_ref{render::default_alpha_ref};
	render::wrap wrap{render::wrap::clamp};
};

void add(trace::writer &w, const drawn &d)
{
	const std::vector<render::vertex> vertices(
	    d.vertices, {.pos = {{0, 0, 0}}, .rgba = {{1, 1, 1, 1}}, .uv = {{0, 0}}});
	w.draw({.topology = d.topology,
	        .vertices = vertices,
	        .texture = {d.slot},
	        .state = {.blend = d.blend, .depth = d.depth, .alpha_ref = d.alpha_ref, .wrap = d.wrap},
	        .viewport = {.x = 0, .y = 0, .size = {.width = 4, .height = 4}},
	        .transforms = {render::ortho{.right = 1, .top = 1}, render::identity{}}});
}

void add_texture(trace::writer &w, const std::uint32_t slot, const render::texture_format format,
                 const render::filter filter, const bool anisotropic)
{
	const std::array<std::uint8_t, 4> pixel{{255, 255, 255, 255}};
	const render::texture_image image{{.size = {1, 1},
	                                   .format = format,
	                                   .filter = filter,
	                                   .anisotropic = anisotropic,
	                                   .has_transparency = false},
	                                  pixel};
	w.texture({slot}, &image);
}

std::string bytes_of(trace::writer &w)
{
	const auto b{w.take()};
	return {b.begin(), b.end()};
}

std::string trace_of(const std::initializer_list<drawn> draws)
{
	trace::writer w{{.width = 4, .height = 4}};
	for (const auto &d : draws)
		add(w, d);
	return bytes_of(w);
}

struct result
{
	coverage::status status;
	std::string out;
	std::string err;
};

result run(const std::vector<std::string> &args)
{
	const std::vector<std::string_view> views{args.begin(), args.end()};
	std::ostringstream out;
	std::ostringstream err;
	const auto status{coverage::run(views, out, err)};
	return {status, out.str(), err.str()};
}

bool has_line(const std::string &text, const std::string_view line)
{
	return ('\n' + text).find('\n' + std::string{line} + '\n') != std::string::npos;
}

/* The tuple of drawn{}, a fan without a texture. */
constexpr std::string_view plain{"topology=fan blend=normal depth=off alpha_ref=default "
                                 "filter=none wrap=none aniso=none format=none"};

std::string line(const std::string_view head, const std::string_view tuple,
                 const std::string_view tail)
{
	return std::string{head} + ' ' + std::string{tuple} + std::string{tail};
}

/* A matrix in which only drawn{} is reachable. */
constexpr std::string_view only_plain{
    "reachable topology=fan blend=normal depth=off alpha_ref=default format=none : the test\n"
    "unreachable : none of the rest, see x.cpp:1\n"};

}

/* Test that a trace drawing every reachable tuple is complete coverage, and
 * the tuple is listed as hit.
 */
BOOST_AUTO_TEST_CASE(complete_coverage)
{
	const scratch s;
	const auto m{s.write("m", only_plain)};
	const auto t{s.write("t", trace_of({{}}))};
	const auto r{run({m, t})};
	BOOST_TEST((r.status == coverage::status::complete), r.err);
	BOOST_TEST(has_line(r.out, line("hit", plain, " rule=1")));
	BOOST_TEST(has_line(r.out, "# reachable: 1 hit, 0 missing"));
	BOOST_TEST(has_line(r.out, "# unreachable: 7379"));
}

/* Test that each axis of a tuple comes from the draw record and the texture
 * its slot holds at that draw.
 */
BOOST_AUTO_TEST_CASE(tuple_axes)
{
	const scratch s;
	const auto m{s.write("m", "reachable : everything\n")};
	trace::writer w{{.width = 4, .height = 4}};
	add_texture(w, 3, render::texture_format::rgb8, render::filter::trilinear, true);
	add(w, {.slot = 3,
	        .blend = render::blend::additive_c,
	        .depth = render::depth::test_and_write,
	        .alpha_ref = 0.8f,
	        .wrap = render::wrap::repeat});
	add_texture(w, 3, render::texture_format::intensity4, render::filter::nearest, false);
	add(w, {.slot = 3, .alpha_ref = render::alpha_test_off});
	/* A wrap without a texture applies to nothing. */
	add(w, {.topology = render::topology::points, .vertices = 1, .wrap = render::wrap::repeat});
	const auto r{run({m, s.write("t", bytes_of(w))})};
	BOOST_TEST(has_line(r.out,
	                    "hit topology=fan blend=additive_c depth=test_and_write "
	                    "alpha_ref=wall filter=trilinear wrap=repeat aniso=on format=rgb8 rule=1"));
	BOOST_TEST(has_line(r.out, "hit topology=fan blend=normal depth=off alpha_ref=off "
	                           "filter=nearest wrap=clamp aniso=off format=intensity4 rule=1"));
	BOOST_TEST(has_line(r.out, "hit topology=points blend=normal depth=off alpha_ref=default "
	                           "filter=none wrap=none aniso=none format=none rule=1"));
	BOOST_TEST(has_line(r.out, "# reachable: 3 hit, 7377 missing"));
	BOOST_TEST((r.status == coverage::status::missing), r.err);
}

/* Test that a draw of too few vertices to rasterize anything hits no tuple. */
BOOST_AUTO_TEST_CASE(draws_of_nothing)
{
	const scratch s;
	const auto m{s.write("m", only_plain)};
	const auto t{s.write(
	    "t", trace_of({{.vertices = 2}, {.topology = render::topology::lines, .vertices = 0}}))};
	const auto r{run({m, t})};
	BOOST_TEST((r.status == coverage::status::missing), r.err);
	BOOST_TEST(has_line(r.out, line("missing", plain, " rule=1")));
	BOOST_TEST(has_line(r.out, "# traces: 1, draws: 0, draws of too few vertices: 2"));
}

/* Test that the tuples of several traces add up, each trace with texture
 * slots of its own.
 */
BOOST_AUTO_TEST_CASE(traces_add_up)
{
	const scratch s;
	const auto m{s.write("m", "reachable topology=fan,lines blend=normal depth=off "
	                          "alpha_ref=default format=none : the test\n"
	                          "unreachable : none of the rest, see x.cpp:1\n")};
	const auto a{s.write("a", trace_of({{}}))};
	const auto b{s.write("b", trace_of({{.topology = render::topology::lines}}))};
	const auto r{run({m, a, b})};
	BOOST_TEST((r.status == coverage::status::complete), r.err);
	BOOST_TEST(has_line(r.out, "# reachable: 2 hit, 0 missing"));
}

/* Test that a hit on a tuple declared unreachable is a contradiction of the
 * matrix, listed with the rule and its reason, even with tuples missing.
 */
BOOST_AUTO_TEST_CASE(unreachable_tuple_hit)
{
	const scratch s;
	const auto m{s.write("m", "# comment\n"
	                          "unreachable topology=fan : see x.cpp:7\n"
	                          "reachable : everything else\n")};
	const auto r{run({m, s.write("t", trace_of({{}}))})};
	BOOST_TEST((r.status == coverage::status::contradicted), r.err);
	BOOST_TEST(has_line(r.out, line("contradiction", plain, " rule=1")));
	BOOST_TEST(has_line(r.out, "rule 1 unreachable: see x.cpp:7"));
}

/* Test that an open tuple counts as reachable, listed apart. */
BOOST_AUTO_TEST_CASE(open_tuple)
{
	const scratch s;
	const auto m{s.write("m", "open topology=fan,lines blend=normal depth=off "
	                          "alpha_ref=default format=none : no proof\n"
	                          "unreachable : see x.cpp:1\n")};
	const auto r{run({m, s.write("t", trace_of({{}}))})};
	BOOST_TEST((r.status == coverage::status::missing), r.err);
	BOOST_TEST(has_line(r.out, line("open-hit", plain, " rule=1")));
	BOOST_TEST(has_line(r.out, "open topology=lines blend=normal depth=off alpha_ref=default "
	                           "filter=none wrap=none aniso=none format=none rule=1"));
	BOOST_TEST(has_line(r.out, "# open: 1 hit, 1 missing"));
}

/* Test that a tuple no rule matches is listed, and fails complete coverage
 * when missed and contradicts the matrix when hit.
 */
BOOST_AUTO_TEST_CASE(undeclared_tuple)
{
	const scratch s;
	const auto m{s.write("m", "unreachable topology=strip,triangles,lines,line_loop,points "
	                          ": see x.cpp:1\n")};
	const auto r{run({m, s.write("t", trace_of({{}}))})};
	BOOST_TEST((r.status == coverage::status::contradicted), r.err);
	BOOST_TEST(has_line(r.out, line("undeclared-hit", plain, "")));
	BOOST_TEST(has_line(r.out, "undeclared topology=fan blend=none depth=off alpha_ref=default "
	                           "filter=none wrap=none aniso=none format=none"));
	const auto unhit{
	    run({m, s.write("u", trace_of({{.topology = render::topology::lines, .vertices = 0}}))})};
	BOOST_TEST((unhit.status == coverage::status::missing), unhit.err);
}

/* Test that an alpha reference the game does not draw with is reported, not
 * matched by a rule without the axis.
 */
BOOST_AUTO_TEST_CASE(unknown_alpha_ref)
{
	const scratch s;
	const auto m{s.write("m", "reachable : everything\n")};
	const auto r{run({m, s.write("t", trace_of({{.alpha_ref = 0.5f}}))})};
	BOOST_TEST((r.status == coverage::status::contradicted), r.err);
	BOOST_TEST(has_line(r.out, "undeclared-hit topology=fan blend=normal depth=off alpha_ref=0.5 "
	                           "filter=none wrap=none aniso=none format=none"));
}

/* Test that the report says it covers no sample count. */
BOOST_AUTO_TEST_CASE(msaa_is_not_covered)
{
	const scratch s;
	const auto m{s.write("m", only_plain)};
	const auto r{run({m, s.write("t", trace_of({{}}))})};
	BOOST_TEST(has_line(r.out, "# not covered: MSAA, which a trace does not record"));
}

/* Test that a reachable tuple no trace hits is missing coverage. */
BOOST_AUTO_TEST_CASE(missing_tuple)
{
	const scratch s;
	const auto m{s.write("m", only_plain)};
	const auto t{s.write("t", trace_of({{.topology = render::topology::lines}}))};
	const auto r{run({m, t})};
	BOOST_TEST(has_line(r.out, line("missing", plain, " rule=1")));
}

/* Test that no matrix or no trace is a usage error, not a coverage of 0. */
BOOST_AUTO_TEST_CASE(usage_errors)
{
	const scratch s;
	const auto m{s.write("m", only_plain)};
	const auto t{s.write("t", trace_of({{}}))};
	for (const auto &args : std::vector<std::vector<std::string>>{
	         {},
	         {m},
	         {"--previous", m, m},
	         {"--report"},
	         {"--frobnicate", m, t},
	         {"--report", s.path("a"), "--report", s.path("b"), m, t},
	     })
	{
		const auto r{run(args)};
		BOOST_TEST((r.status == coverage::status::error), r.out);
		BOOST_TEST(r.err.find("usage:") != std::string::npos, r.err);
	}
}

/* Test that a trace that cannot be read whole is an error with its name, and
 * no report is made of the traces before it.
 */
BOOST_AUTO_TEST_CASE(unreadable_traces)
{
	const scratch s;
	const auto m{s.write("m", only_plain)};
	const auto good{trace_of({{}})};
	const auto t{s.write("t", good)};
	std::string sampling;
	{
		trace::writer w{{.width = 4, .height = 4}};
		add(w, {.slot = 9});
		sampling = bytes_of(w);
	}
	std::string released;
	{
		trace::writer w{{.width = 4, .height = 4}};
		add_texture(w, 9, render::texture_format::rgba8, render::filter::nearest, false);
		w.texture({9}, nullptr);
		add(w, {.slot = 9});
		released = bytes_of(w);
	}
	for (const auto &bad : {s.path("absent"), s.write("empty", ""), s.write("freed", released),
	                        s.write("cut", good.substr(0, good.size() - 1)),
	                        s.write("slot", sampling), s.dir.string()})
	{
		const auto r{run({m, t, bad})};
		BOOST_TEST((r.status == coverage::status::error), bad);
		BOOST_TEST(r.err.find(bad) != std::string::npos, r.err);
		BOOST_TEST(r.out.empty(), r.out);
	}
}

/* Test that a matrix with a line that is no rule, a rule without a reason,
 * an unreachable rule citing no file:line, or no rule, is an error.
 */
BOOST_AUTO_TEST_CASE(malformed_matrices)
{
	const scratch s;
	const auto t{s.write("t", trace_of({{}}))};
	for (const std::string_view text : {
	         "",
	         "# only a comment\n",
	         "reachable topology=fan\n",
	         "reachable :   \n",
	         "reachable : ok\nsometimes : x\n",
	         "reachable : ok\nreachable topology : x\n",
	         "reachable : ok\nreachable colour=red : x\n",
	         "reachable : ok\nreachable topology=quads,fan : x\n",
	         "reachable : ok\nreachable topology= : x\n",
	         "reachable : ok\nreachable topology=fan topology=lines : x\n",
	         "unreachable topology=triangles : nobody draws them\n",
	         "reachable : ok\nnonsense\n",
	     })
	{
		const auto r{run({s.write("m", text), t})};
		BOOST_TEST((r.status == coverage::status::error), text);
		BOOST_TEST(r.err.find(s.path("m")) != std::string::npos, r.err);
	}
	const auto absent{run({s.path("absent"), t})};
	BOOST_TEST((absent.status == coverage::status::error), absent.out);
	BOOST_TEST(absent.err.find("cannot read") != std::string::npos, absent.err);
}

/* Test that without an earlier report the delta says there is none, and that
 * --report writes the report to its file and only its summary to stdout.
 */
BOOST_AUTO_TEST_CASE(first_report)
{
	const scratch s;
	const auto m{s.write("m", only_plain)};
	const auto t{s.write("t", trace_of({{}}))};
	const auto none{run({m, t})};
	BOOST_TEST(has_line(none.out, "# delta: no earlier report"));
	const auto r{run({"--previous", s.path("old"), "--report", s.path("new"), m, t})};
	BOOST_TEST((r.status == coverage::status::complete), r.err);
	const auto report{s.read("new")};
	BOOST_TEST(has_line(report, "# rtrace-coverage report 1"));
	BOOST_TEST(has_line(report, "# delta: no earlier report at " + s.path("old")));
	BOOST_TEST(has_line(report, line("hit", plain, " rule=1")));
	BOOST_TEST(report.ends_with("# end\n"));
	BOOST_TEST(has_line(r.out, "# reachable: 1 hit, 0 missing"));
	BOOST_TEST(!has_line(r.out, line("hit", plain, " rule=1")));
}

/* Test that the delta names the tuples hit now and not before, and those hit
 * before and not now, also when the report replaces the earlier one.
 */
BOOST_AUTO_TEST_CASE(delta_of_reports)
{
	const scratch s;
	const auto m{s.write("m", "reachable : everything\n")};
	const auto fan{s.write("fan", trace_of({{}, {.blend = render::blend::additive_a}}))};
	const auto lines{s.write("lines", trace_of({{.topology = render::topology::lines}, {}}))};
	const auto report{s.path("report")};
	(void)run({"--report", report, m, fan});
	const auto r{run({"--previous", report, "--report", report, m, lines})};
	const auto now{s.read("report")};
	BOOST_TEST(has_line(r.out, "# delta: 1 gained, 1 lost against " + report));
	BOOST_TEST(has_line(now, "gained topology=lines blend=normal depth=off alpha_ref=default "
	                         "filter=none wrap=none aniso=none format=none"));
	BOOST_TEST(has_line(now, "lost topology=fan blend=additive_a depth=off alpha_ref=default "
	                         "filter=none wrap=none aniso=none format=none"));
}

/* Test that a tuple hit against the matrix counts as hit in the next delta,
 * and a delta line of the earlier report does not.
 */
BOOST_AUTO_TEST_CASE(delta_reads_every_hit)
{
	const scratch s;
	const auto m{s.write("m", "unreachable topology=fan : see x.cpp:1\n"
	                          "open topology=lines : no proof\n")};
	const auto t{s.write("t", trace_of({{},
	                                    {.topology = render::topology::lines},
	                                    {.topology = render::topology::points, .vertices = 1}}))};
	const auto report{s.path("report")};
	(void)run({"--report", report, m, t});
	const auto again{run({"--previous", report, m, t})};
	BOOST_TEST(has_line(again.out, "# delta: 0 gained, 0 lost against " + report));
}

/* Test that an earlier report that is not one, or is cut off, is an error,
 * as is a report that cannot be written.
 */
BOOST_AUTO_TEST_CASE(bad_reports)
{
	const scratch s;
	const auto m{s.write("m", only_plain)};
	const auto t{s.write("t", trace_of({{}}))};
	for (const auto &old : {s.write("junk", "hello\n# end\n"),
	                        s.write("cut", "# rtrace-coverage report 1\n"), s.dir.string()})
	{
		const auto r{run({"--previous", old, m, t})};
		BOOST_TEST((r.status == coverage::status::error), old);
		BOOST_TEST(r.err.find(old) != std::string::npos, r.err);
	}
	const auto unwritable{run({"--report", s.path("no/such/dir"), m, t})};
	BOOST_TEST((unwritable.status == coverage::status::error), unwritable.out);
}

/* Test that a report stdout does not take is an error. */
BOOST_AUTO_TEST_CASE(unwritable_stdout)
{
	const scratch s;
	const auto m{s.write("m", only_plain)};
	const auto t{s.write("t", trace_of({{}}))};
	const std::vector<std::string_view> args{m, t};
	std::ostringstream out;
	std::ostringstream err;
	out.setstate(std::ios::badbit);
	BOOST_TEST((coverage::run(args, out, err) == coverage::status::error));
}
