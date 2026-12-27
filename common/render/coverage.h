/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * Coverage of the draw-state tuples by a set of traces (rubric R5, #20):
 *
 *   rtrace-coverage [--previous REPORT] [--report REPORT] MATRIX TRACE...
 *
 * A tuple is (topology, blend, depth, alpha_ref, filter, wrap, aniso,
 * texture format).  Each axis's values are those of the render device's
 * types (render_device.h) as a draw record and the texture it samples hold
 * them.  alpha_ref is off (0), default (default_alpha_ref) or wall (0.8,
 * render.cpp's reference for grates); another value belongs to no tuple of
 * the matrix.  An untextured draw has filter, wrap, aniso and format none,
 * since no adapter applies a wrap without a texture.  aniso is what the
 * texture asks for, not what a device grants.  A draw of too few vertices
 * to rasterize anything counts in no tuple.  MSAA is a property of the
 * device, which a trace does not record, so the report says so and covers
 * no sample count.
 *
 * The matrix is lines of `STATUS [AXIS=VALUE[,VALUE]...]... : REASON`, STATUS
 * one of reachable, unreachable and open; `#` starts a comment line.  The
 * first rule that matches a tuple decides it; a rule without an axis matches
 * any of its values.  An unreachable rule's reason cites a file:line.  An
 * open tuple, neither shown reachable nor shown unreachable, counts as
 * reachable.  A tuple no rule matches is undeclared.
 *
 * The report lists every tuple with its status, the rules they refer to and
 * the delta of the tuples hit against --previous, an earlier report; a
 * --previous file that does not exist is no earlier report.  With --report
 * the report goes to that file and its summary to stdout.
 *
 * Exit status: 0 every tuple not unreachable is hit; 1 one is not; 3 the
 * matrix is contradicted, by a hit on an unreachable or undeclared tuple; 2
 * an error (usage, no trace, an unreadable or malformed trace, matrix or
 * earlier report, or a report that cannot be written).
 */

#pragma once

#include <ostream>
#include <span>
#include <string_view>

namespace dcx::render::coverage {

enum class status : int
{
	complete = 0,
	missing = 1,
	error = 2,
	contradicted = 3,
};

/* The program on its arguments, without its name. */
[[nodiscard]]
status run(std::span<const std::string_view> args, std::ostream &out, std::ostream &err);

}
