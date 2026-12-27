/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * rtrace-coverage: which draw-state tuples a set of traces hits
 * (common/render/coverage.h).  It reads files alone: no window, no GL.
 */

#include <cstddef>
#include <exception>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

#include "common/render/coverage.h"

int main(const int argc, char **const argv)
{
	namespace coverage = dcx::render::coverage;
	try
	{
		// NOLINTNEXTLINE(clang-diagnostic-unsafe-buffer-usage-in-container): argc pointers
		const std::span<char *const> args{argv, static_cast<std::size_t>(argc)};
		const std::vector<std::string_view> views{args.begin() + (args.empty() ? 0 : 1),
		                                          args.end()};
		return static_cast<int>(coverage::run(views, std::cout, std::cerr));
	}
	catch (const std::exception &e)
	{
		std::cerr << "rtrace-coverage: " << e.what() << '\n';
		return static_cast<int>(coverage::status::error);
	}
}
