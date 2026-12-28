/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#pragma once

#ifdef __OBJC__
#import <Foundation/Foundation.h>
#endif

#include <cstdint>
#include <optional>

namespace dcx::sdl {

#ifdef __APPLE__
/* The player's setting "Press Globe key to", as macOS stores it
 * (AppleFnUsageType of com.apple.HIToolbox): 0 does nothing, 1 changes the
 * input source, 2 shows the emoji picker, 3 starts dictation.  Nothing when it
 * was never set.
 */
[[nodiscard]]
std::optional<int> globe_key_usage();

#ifdef __OBJC__
/* The same from `defaults`, for the unit test. */
[[nodiscard]]
std::optional<int> globe_key_usage(NSUserDefaults *defaults);
#endif

/* Whether a change of the modifier key `key_code` (NSEvent's keyCode) makes
 * macOS show the emoji picker under the setting `usage` reads, which happens
 * only for the Globe key.  Unset, the action depends on the keyboard, so it
 * counts as the picker.
 */
[[nodiscard]]
constexpr bool shows_emoji_picker(const std::uint16_t key_code, std::optional<int> (*const usage)())
{
	/* kVK_Function (HIToolbox/Events.h). */
	constexpr std::uint16_t globe_key{0x3f};
	return key_code == globe_key && usage().value_or(2) == 2;
}

/* Keep macOS's emoji picker closed over the game, text fields included
 * (#48; docs/agents/sdl-input.md, "The Globe key").  Call it once NSApp
 * exists, after SDL_Init; without one, as on SDL's dummy driver, it does
 * nothing.  It changes this process only, in two places:
 *
 * - AppKit's action for the picker, -orderFrontCharacterPalette:, does nothing
 *   on NSApp's class.
 * - A Globe key press that would show the picker never reaches AppKit, which
 *   passes modifier keys on to HIToolbox, and HIToolbox can open the picker
 *   without that action.  SDL reads each event first and generates none for
 *   this key.
 *
 * Defined in common/sdl/macos_emoji_picker.mm.
 */
void keep_emoji_picker_closed(std::optional<int> (*usage)() = globe_key_usage);
#else
inline void keep_emoji_picker_closed()
{}
#endif

}
