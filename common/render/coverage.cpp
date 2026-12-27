/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/render/coverage.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "common/render/render_device.h"
#include "common/render/trace.h"

namespace dcx::render::coverage {

namespace {

enum class axis : std::uint8_t
{
	topology,
	blend,
	depth,
	alpha_ref,
	filter,
	wrap,
	aniso,
	format,
};

constexpr std::size_t axes{8};

constexpr std::array<std::string_view, axes> axis_names{
    {"topology", "blend", "depth", "alpha_ref", "filter", "wrap", "aniso", "format"}};

/* The names of each axis's values, in the order of the render device's
 * enums (a static_assert below holds each to its last enumerator); filter,
 * wrap, aniso and format start with none, for an untextured draw.
 */
constexpr std::array<std::string_view, 6> topology_names{
    {"fan", "strip", "triangles", "lines", "line_loop", "points"}};
constexpr std::array<std::string_view, 5> blend_names{
    {"normal", "additive_a", "additive_c", "palfx_neg", "none"}};
constexpr std::array<std::string_view, 2> depth_names{{"off", "test_and_write"}};
constexpr std::array<std::string_view, 3> alpha_ref_names{{"off", "default", "wall"}};
constexpr std::array<std::string_view, 3> filter_names{{"none", "nearest", "trilinear"}};
constexpr std::array<std::string_view, 3> wrap_names{{"none", "clamp", "repeat"}};
constexpr std::array<std::string_view, 3> aniso_names{{"none", "off", "on"}};
constexpr std::array<std::string_view, 6> format_names{
    {"none", "rgba8", "rgb8", "intensity4", "luminance4_alpha4", "rgba2"}};

static_assert(topology_names.size() == std::to_underlying(topology::points) + 1);
static_assert(blend_names.size() == std::to_underlying(blend::none) + 1);
static_assert(depth_names.size() == std::to_underlying(depth::test_and_write) + 1);
static_assert(filter_names.size() == std::to_underlying(filter::trilinear) + 2);
static_assert(wrap_names.size() == std::to_underlying(wrap::repeat) + 2);
static_assert(format_names.size() == std::to_underlying(texture_format::rgba2) + 2);

/* The alpha references the game draws with; wall is render.cpp's for
 * grates and cloaked walls in its first pass.
 */
constexpr std::array<float, 3> alpha_refs{{alpha_test_off, default_alpha_ref, 0.8f}};

constexpr std::array<std::span<const std::string_view>, axes> value_names{
    {topology_names, blend_names, depth_names, alpha_ref_names, filter_names, wrap_names,
	 aniso_names, format_names}};

/* A tuple as each axis's index into value_names.  An index past the names is
 * an alpha reference outside alpha_refs, unknown[i - size].
 */
using tuple = std::array<std::uint8_t, axes>;

[[nodiscard]]
constexpr std::size_t at(const axis a)
{
	return std::to_underlying(a);
}

/* Every tuple of the axes' values: an untextured one has filter, wrap,
 * aniso and format none, a textured one none of them.
 */
[[nodiscard]]
std::vector<tuple> all_tuples()
{
	std::vector<tuple> all;
	const auto count{[](const std::span<const std::string_view> names) {
		return static_cast<std::uint8_t>(names.size());
	}};
	for (std::uint8_t t{0}; t < count(topology_names); ++t)
		for (std::uint8_t b{0}; b < count(blend_names); ++b)
			for (std::uint8_t z{0}; z < count(depth_names); ++z)
				for (std::uint8_t r{0}; r < count(alpha_ref_names); ++r)
				{
					all.push_back({{t, b, z, r, 0, 0, 0, 0}});
					for (std::uint8_t f{1}; f < count(filter_names); ++f)
						for (std::uint8_t w{1}; w < count(wrap_names); ++w)
							for (std::uint8_t a{1}; a < count(aniso_names); ++a)
								for (std::uint8_t p{1}; p < count(format_names); ++p)
									all.push_back({{t, b, z, r, f, w, a, p}});
				}
	return all;
}

enum class declared : std::uint8_t
{
	reachable,
	unreachable,
	open,
};

constexpr std::array<std::string_view, 3> declared_names{{"reachable", "unreachable", "open"}};

struct rule
{
	declared status;
	/* For each axis the values it matches, a bit per index; 0 for any. */
	std::array<std::uint32_t, axes> match;
	std::string reason;
};

/* The first rule that matches t, nullopt for none.  A value outside the axes
 * matches no rule.
 */
[[nodiscard]]
std::optional<std::size_t> rule_of(const std::span<const rule> rules, const tuple &t)
{
	for (std::size_t a{0}; a < axes; ++a)
		if (t[a] >= value_names[a].size())
			return std::nullopt;
	for (std::size_t i{0}; i < rules.size(); ++i)
	{
		bool matches{true};
		for (std::size_t a{0}; a < axes; ++a)
			matches = matches && (rules[i].match[a] == 0 || (rules[i].match[a] >> t[a] & 1u) != 0);
		if (matches)
			return i;
	}
	return std::nullopt;
}

/* Whether text names a line of a source file, as `x.cpp:7`. */
[[nodiscard]]
bool cites_a_line(const std::string_view text)
{
	for (const std::string_view ending : {".h:", ".cpp:"})
		for (auto i{text.find(ending)}; i != text.npos; i = text.find(ending, i + 1))
			if (const auto digit{i + ending.size()};
			    digit < text.size() && text[digit] >= '1' && text[digit] <= '9')
				return true;
	return false;
}

[[nodiscard]]
std::expected<std::vector<rule>, std::string> parse_matrix(std::istream &in)
{
	std::vector<rule> rules;
	std::string text;
	for (unsigned number{1}; std::getline(in, text); ++number)
	{
		const auto fail{[number](const std::string &why) {
			return std::unexpected{"line " + std::to_string(number) + ": " + why};
		}};
		if (text.empty() || text.front() == '#')
			continue;
		const auto colon{text.find(':')};
		if (colon == std::string::npos)
			return fail("no `: reason`");
		std::istringstream words{text.substr(0, colon)};
		std::string word;
		words >> word;
		const auto status{std::ranges::find(declared_names, word)};
		if (status == declared_names.end())
			return fail("`" + word + "` is not reachable, unreachable or open");
		rule r{.status = static_cast<declared>(status - declared_names.begin()),
		       .match = {},
		       .reason = {}};
		while (words >> word)
		{
			const auto equals{word.find('=')};
			const auto name{
			    std::ranges::find(axis_names, std::string_view{word}.substr(0, equals))};
			if (equals == std::string::npos || name == axis_names.end())
				return fail("`" + word + "` is not AXIS=VALUE");
			const auto a{static_cast<std::size_t>(name - axis_names.begin())};
			if (r.match[a] != 0)
				return fail("axis " + std::string{*name} + " given twice");
			std::istringstream values{word.substr(equals + 1) + ','};
			for (std::string value; std::getline(values, value, ',');)
			{
				const auto v{std::ranges::find(value_names[a], value)};
				if (v == value_names[a].end())
					return fail("`" + value + "` is not a value of " + std::string{*name});
				r.match[a] |= 1u << static_cast<unsigned>(v - value_names[a].begin());
			}
		}
		const auto start{text.find_first_not_of(" \t", colon + 1)};
		if (start == std::string::npos)
			return fail("an empty reason");
		r.reason = text.substr(start);
		if (r.status == declared::unreachable && !cites_a_line(r.reason))
			return fail("an unreachable rule cites no file:line");
		rules.push_back(std::move(r));
	}
	if (rules.empty())
		return std::unexpected{std::string{"no rule"}};
	return rules;
}

/* What the traces drew. */
struct drawn
{
	std::set<tuple> hits;
	std::vector<float> unknown;
	std::size_t traces{0};
	std::size_t draws{0};
	std::size_t empty_draws{0};
};

/* The fewest vertices topology t rasterizes anything with. */
[[nodiscard]]
constexpr std::size_t fewest_vertices(const topology t)
{
	switch (t)
	{
	case topology::fan:
	case topology::strip:
	case topology::triangles:
		return 3;
	case topology::lines:
	case topology::line_loop:
		return 2;
	case topology::points:
		break;
	}
	return 1;
}

[[nodiscard]]
std::uint8_t alpha_ref_index(const float ref, std::vector<float> &unknown)
{
	if (const auto i{std::ranges::find(alpha_refs, ref)}; i != alpha_refs.end())
		return static_cast<std::uint8_t>(i - alpha_refs.begin());
	auto i{std::ranges::find(unknown, ref)};
	if (i == unknown.end())
		i = unknown.insert(i, ref);
	/* Past the tuple's index type, further values share its last index. */
	return static_cast<std::uint8_t>(std::min<std::size_t>(
	    alpha_refs.size() + static_cast<std::size_t>(i - unknown.begin()), 255));
}

/* Adds the tuples of the trace in bytes to d, or says why it cannot. */
[[nodiscard]]
std::expected<void, std::string> collect(const std::span<const std::uint8_t> bytes, drawn &d)
{
	trace::reader r{bytes};
	const auto fail{[&r](const std::string &why) {
		return std::unexpected{why + " at byte " + std::to_string(r.offset())};
	}};
	std::map<std::uint32_t, texture_desc> textures;
	for (;;)
	{
		const auto next{r.next()};
		if (!next)
			return fail(std::string{trace::to_string(next.error())});
		if (!next.value())
			break;
		const auto &record{*next.value()};
		if (const auto *const t{std::get_if<trace::texture>(&record)})
		{
			if (t->desc)
				textures.insert_or_assign(t->slot.index, *t->desc);
			else
				textures.erase(t->slot.index);
		}
		else if (const auto *const draw{std::get_if<trace::draw>(&record)})
		{
			if (draw->vertices.size() < fewest_vertices(draw->topology))
			{
				++d.empty_draws;
				continue;
			}
			tuple u{{std::to_underlying(draw->topology), std::to_underlying(draw->state.blend),
			         std::to_underlying(draw->state.depth),
			         alpha_ref_index(draw->state.alpha_ref, d.unknown), 0, 0, 0, 0}};
			if (draw->texture != texture_slot::none)
			{
				const auto image{textures.find(draw->texture.index)};
				if (image == textures.end())
					return fail("a draw samples slot " + std::to_string(draw->texture.index) +
					            ", which holds no image,");
				u[at(axis::filter)] =
				    static_cast<std::uint8_t>(std::to_underlying(image->second.filter) + 1);
				u[at(axis::wrap)] =
				    static_cast<std::uint8_t>(std::to_underlying(draw->state.wrap) + 1);
				u[at(axis::aniso)] = image->second.anisotropic ? 2 : 1;
				u[at(axis::format)] =
				    static_cast<std::uint8_t>(std::to_underlying(image->second.format) + 1);
			}
			d.hits.insert(u);
			++d.draws;
		}
	}
	++d.traces;
	return {};
}

[[nodiscard]]
std::string name_of(const tuple &t, const std::span<const float> unknown)
{
	std::ostringstream out;
	for (std::size_t a{0}; a < axes; ++a)
	{
		out << (a == 0 ? "" : " ") << axis_names[a] << '=';
		if (t[a] < value_names[a].size())
			out << value_names[a][t[a]];
		else
			out << unknown[t[a] - value_names[a].size()];
	}
	return out.str();
}

/* A report: its summary, its tuple lines and the names of those hit. */
struct report
{
	std::string summary;
	std::string tuples;
	std::set<std::string> hits;
	status result;
};

[[nodiscard]]
report write_report(const std::span<const rule> rules, const drawn &d)
{
	auto all{all_tuples()};
	/* The hits outside the axes' values. */
	for (const auto &t : d.hits)
		if (std::ranges::find(all, t) == all.end())
			all.push_back(t);
	/* [declared][hit] */
	std::array<std::array<std::size_t, 2>, 3> counts{};
	std::size_t undeclared{0}, undeclared_hits{0};
	std::ostringstream lines;
	std::set<std::string> hits;
	for (const auto &t : all)
	{
		const bool hit{d.hits.contains(t)};
		if (hit)
			hits.insert(name_of(t, d.unknown));
		const auto i{rule_of(rules, t)};
		if (!i)
		{
			++(hit ? undeclared_hits : undeclared);
			lines << (hit ? "undeclared-hit " : "undeclared ") << name_of(t, d.unknown) << '\n';
			continue;
		}
		const auto s{rules[*i].status};
		++counts[std::to_underlying(s)][hit];
		/* [declared][hit] */
		constexpr std::array<std::array<std::string_view, 2>, 3> words{
		    {{{"missing", "hit"}}, {{"unreachable", "contradiction"}}, {{"open", "open-hit"}}}};
		lines << words[std::to_underlying(s)][hit] << ' ' << name_of(t, d.unknown)
		      << " rule=" << *i + 1 << '\n';
	}
	const auto &reachable{counts[std::to_underlying(declared::reachable)]};
	const auto &unreachable{counts[std::to_underlying(declared::unreachable)]};
	const auto &open{counts[std::to_underlying(declared::open)]};
	std::ostringstream summary;
	summary << "# traces: " << d.traces << ", draws: " << d.draws
	        << ", draws of too few vertices: " << d.empty_draws << '\n'
	        << "# reachable: " << reachable[1] << " hit, " << reachable[0] << " missing\n"
	        << "# open: " << open[1] << " hit, " << open[0] << " missing\n"
	        << "# unreachable: " << unreachable[0] + unreachable[1] << '\n'
	        << "# contradictions: " << unreachable[1] << " unreachable hit, " << undeclared_hits
	        << " undeclared hit\n"
	        << "# undeclared, not hit: " << undeclared << '\n'
	        << "# not covered: MSAA, which a trace does not record\n";
	const auto result{unreachable[1] != 0 || undeclared_hits != 0            ? status::contradicted
	                  : reachable[0] != 0 || open[0] != 0 || undeclared != 0 ? status::missing
	                                                                         : status::complete};
	return {
	    .summary = summary.str(), .tuples = lines.str(), .hits = std::move(hits), .result = result};
}

[[nodiscard]]
std::optional<std::vector<std::uint8_t>> read_file(const std::string_view path)
{
	/* libstdc++ opens a directory and throws from the read below. */
	std::error_code e;
	std::ifstream in{std::string{path}, std::ios::binary};
	if (!in || std::filesystem::is_directory(path, e))
		return std::nullopt;
	std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>{in},
	                                std::istreambuf_iterator<char>{}};
	if (in.bad())
		return std::nullopt;
	return bytes;
}

constexpr std::string_view report_head{"# rtrace-coverage report 1"};
constexpr std::string_view report_end{"# end"};

/* The names of the tuples an earlier report lists as hit, nullopt when it is
 * not a whole report.
 */
[[nodiscard]]
std::optional<std::set<std::string>> hits_of(std::istream &in)
{
	std::string text;
	if (!std::getline(in, text) || text != report_head)
		return std::nullopt;
	std::set<std::string> hits;
	bool ended{false};
	while (std::getline(in, text))
	{
		ended = text == report_end;
		const auto space{text.find(' ')};
		const std::string_view word{std::string_view{text}.substr(0, space)};
		if (word == "hit" || word == "open-hit" || word == "contradiction" ||
		    word == "undeclared-hit")
			hits.insert(text.substr(space + 1, text.find(" rule=") - space - 1));
	}
	if (!ended || in.bad())
		return std::nullopt;
	return hits;
}

/* The delta of hits against before, the earlier report at path. */
[[nodiscard]]
std::string delta_of(const std::set<std::string> &hits,
                     const std::optional<std::set<std::string>> &before,
                     const std::string_view path)
{
	std::ostringstream out;
	if (!before)
	{
		out << "# delta: no earlier report";
		if (!path.empty())
			out << " at " << path;
		out << '\n';
		return out.str();
	}
	std::vector<std::string> gained, lost;
	std::ranges::set_difference(hits, *before, std::back_inserter(gained));
	std::ranges::set_difference(*before, hits, std::back_inserter(lost));
	out << "# delta: " << gained.size() << " gained, " << lost.size() << " lost against " << path
	    << '\n';
	for (const auto &t : gained)
		out << "gained " << t << '\n';
	for (const auto &t : lost)
		out << "lost " << t << '\n';
	return out.str();
}

struct arguments
{
	std::string_view previous;
	std::string_view report;
	std::string_view matrix;
	std::span<const std::string_view> traces;
};

[[nodiscard]]
std::optional<arguments> parse_arguments(std::span<const std::string_view> args)
{
	arguments a;
	while (!args.empty() && args.front().starts_with("--"))
	{
		std::string_view *const value{args.front() == "--previous" ? &a.previous
		                              : args.front() == "--report" ? &a.report
		                                                           : nullptr};
		if (!value || !value->empty() || args.size() < 2 || args[1].empty())
			return std::nullopt;
		*value = args[1];
		args = args.subspan(2);
	}
	if (args.size() < 2)
		return std::nullopt;
	a.matrix = args.front();
	a.traces = args.subspan(1);
	return a;
}

}

status run(const std::span<const std::string_view> args, std::ostream &out, std::ostream &err)
{
	const auto fail{[&err](const std::string_view what, const std::string_view why) {
		err << "rtrace-coverage: " << what << ": " << why << '\n';
		return status::error;
	}};
	const auto a{parse_arguments(args)};
	if (!a)
	{
		err << "usage: rtrace-coverage [--previous REPORT] [--report REPORT] MATRIX TRACE...\n";
		return status::error;
	}
	std::ifstream matrix{std::string{a->matrix}};
	if (!matrix)
		return fail(a->matrix, "cannot read");
	const auto rules{parse_matrix(matrix)};
	if (!rules)
		return fail(a->matrix, rules.error());
	/* Read whole before the new report, which may replace it, is written. */
	std::optional<std::set<std::string>> before;
	if (std::error_code e; !a->previous.empty() && (std::filesystem::exists(a->previous, e) || e))
	{
		std::ifstream in{std::string{a->previous}};
		if (in)
			before = hits_of(in);
		if (!before)
			return fail(a->previous, "not a whole report");
	}
	drawn d;
	for (const auto path : a->traces)
	{
		const auto bytes{read_file(path)};
		if (!bytes)
			return fail(path, "cannot read");
		if (const auto c{collect(*bytes, d)}; !c)
			return fail(path, c.error());
	}
	const auto r{write_report(*rules, d)};
	const auto summary{r.summary + delta_of(r.hits, before, a->previous)};
	std::ofstream file;
	if (!a->report.empty())
		file.open(std::string{a->report}, std::ios::binary | std::ios::trunc);
	std::ostream &whole{a->report.empty() ? out : file};
	whole << report_head << '\n' << summary;
	for (std::size_t i{0}; i < rules->size(); ++i)
		whole << "rule " << i + 1 << ' ' << declared_names[std::to_underlying((*rules)[i].status)]
		      << ": " << (*rules)[i].reason << '\n';
	whole << r.tuples << report_end << '\n';
	if (!a->report.empty())
	{
		file.close();
		if (!file)
			return fail(a->report, "cannot write");
		out << summary;
	}
	if (!out.flush())
		return fail("stdout", "cannot write");
	return r.result;
}

}
