/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * The device the front end (similar/arch/ogl/ogl.cpp) draws through.  A
 * dbg_harness build may record a trace (#18): its front is harness_front
 * (common/debug/trace_harness.h), a recorder around the renderer when
 * DXX_DBG_TRACE asks for one.  Any other build has no recorder code at all
 * (direct_front.h).  An SDL3 build chooses its renderer at startup, so its
 * front holds a render::device; SDL1.2 and SDL2 have only GL, whose final
 * type keeps a texture's upload and release direct.  Draws go through
 * render::device in every build.
 */

#pragma once

#if DXX_USE_DBG_HARNESS
#include <cstdio>

#include "common/debug/trace_harness.h"

// clang-format off
#include "tools/dev/upstream_begin.h"
#include "console.h"
#include "dxxerror.h"
#include "tools/dev/upstream_end.h"
// clang-format on
#else
#include "common/render/direct_front.h"
#include "common/sdl/dxx-sdl.h"
#if SDL_MAJOR_VERSION == 3
#include "common/render/device.h"
#else
#include "common/render/gl_device.h"
#endif
#endif

namespace dcx::render {

#if DXX_USE_DBG_HARNESS
/* harness_front, reporting through the game: UserError, the console, and
 * at exit stderr.
 */
class device_front : public harness_front
{
  public:
	device_front()
	    : harness_front{
	          {.fail = [](const char *const m) { UserError("%s", m); },
			   .note = [](const char *const m) { con_printf(CON_NORMAL, "%s", m); },
			   .exit_note = [](const char *const m) { (void)std::fprintf(stderr, "%s\n", m); }},
	          read_harness_trace(),
	          read_harness_record_hashes()}
	{}
};
#elif SDL_MAJOR_VERSION == 3
using device_front = direct_front<device>;
#else
using device_front = direct_front<gl_device>;
#endif

}
