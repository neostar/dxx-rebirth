/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/* macOS's emoji picker stays closed (#48).  The seam is this process's NSApp: the test sends it
 * the picker's action and key events, as SDL does, and reads what arrives.  NSApp is a class
 * derived from one that counts the action instead of performing it, as SDL's is derived from
 * NSApplication, so no picker opens even when the code under test does nothing.
 */

#include "common/sdl/macos_emoji_picker.h"

#import <AppKit/AppKit.h>

#define BOOST_TEST_DYN_LINK
#define BOOST_TEST_MODULE Rebirth macos emoji picker
#include <boost/test/unit_test.hpp>

namespace {

/* How often the picker would have opened. */
int pickers_opened;

/* The key of the last modifier event AppKit passed on to a window, or nothing. */
std::optional<unsigned short> handled;

}

/* A window that is never shown and records the modifier events AppKit hands it. */
@interface recording_window : NSWindow
@end

@implementation recording_window
- (void)sendEvent:(NSEvent *)event
{
	if ([event type] == NSEventTypeFlagsChanged)
		handled = [event keyCode];
}
@end

/* User defaults that hold only the dictionary the test gives, by domain. */
@interface fixed_defaults : NSUserDefaults
@property(nonatomic, assign) NSDictionary *domains;
@end

@implementation fixed_defaults
- (NSDictionary *)persistentDomainForName:(NSString *)name
{
	return self.domains[name];
}
@end

@interface picker_counting_application : NSApplication
@end

@implementation picker_counting_application
- (void)orderFrontCharacterPalette:(id)__unused sender
{
	++pickers_opened;
}
@end

namespace {

/* The window the test's application calls its key window. */
recording_window *key_window;

}

/* AppKit hands modifier events to its key window, which it reads through -_keyWindow and which a
 * window never shown cannot become.  Should AppKit stop doing so, no event arrives and the tests
 * of the keys that pass fail.
 */
@interface test_application : picker_counting_application
@end

@implementation test_application
- (NSWindow *)_keyWindow
{
	return key_window;
}
@end

namespace {

using dcx::sdl::shows_emoji_picker;

/* Carbon's key codes (HIToolbox/Events.h). */
constexpr unsigned short key_function{0x3f}, key_shift{0x38}, key_command{0x37};

/* The player's Globe key setting, as the code under test reads it. */
std::optional<int> usage;

/* The process's one application, kept free of the picker as the game's is after SDL_Init. */
struct application
{
	application()
	{
		@autoreleasepool
		{
			[test_application sharedApplication];
			key_window = [[recording_window alloc] initWithContentRect:NSMakeRect(0, 0, 64, 64)
			                                                 styleMask:NSWindowStyleMaskBorderless
			                                                   backing:NSBackingStoreBuffered
			                                                     defer:YES];
			dcx::sdl::keep_emoji_picker_closed([] { return usage; });
		}
	}
};
BOOST_TEST_GLOBAL_FIXTURE(application);

/* Send NSApp a press of a modifier key, and return the key of the event the key window got. */
std::optional<unsigned short> press(const unsigned short key_code)
{
	handled.reset();
	@autoreleasepool
	{
		NSEvent *const event{[NSEvent keyEventWithType:NSEventTypeFlagsChanged
		                                      location:NSZeroPoint
		                                 modifierFlags:0
		                                     timestamp:0
		                                  windowNumber:0
		                                       context:nil
		                                    characters:@""
		                   charactersIgnoringModifiers:@""
		                                     isARepeat:NO
		                                       keyCode:key_code]};
		if (event)
			[NSApp sendEvent:event];
	}
	return handled;
}

}

/* Test that the application's picker action opens nothing. */
BOOST_AUTO_TEST_CASE(the_picker_action_opens_nothing)
{
	pickers_opened = 0;
	[NSApp orderFrontCharacterPalette:nil];
	BOOST_TEST(pickers_opened == 0);
}

/* Test that a Globe key press set to show the picker does not reach AppKit, while the other
 * modifier keys do.
 */
BOOST_AUTO_TEST_CASE(a_globe_press_for_the_picker_stops_before_appkit)
{
	usage = 2;
	BOOST_TEST(!press(key_function).has_value());
	BOOST_TEST((press(key_shift) == std::optional{key_shift}));
	BOOST_TEST((press(key_command) == std::optional{key_command}));
}

/* Test that a Globe key the player gave another job, here the input source, keeps it in the
 * game, a setting changed while the game runs included.
 */
BOOST_AUTO_TEST_CASE(a_globe_press_for_another_action_passes)
{
	usage = 1;
	BOOST_TEST((press(key_function) == std::optional{key_function}));
}

/* Test the filter: only the Globe key, and only under the picker's setting or none. */
BOOST_AUTO_TEST_CASE(only_the_globe_key_shows_the_picker)
{
	const auto shows{[](const unsigned short key_code, const std::optional<int> setting) {
		usage = setting;
		return shows_emoji_picker(key_code, [] { return usage; });
	}};
	BOOST_TEST(shows(key_function, 2));
	BOOST_TEST(shows(key_function, std::nullopt));
	BOOST_TEST(!shows(key_function, 0));
	BOOST_TEST(!shows(key_function, 1));
	BOOST_TEST(!shows(key_function, 3));
	BOOST_TEST(!shows(key_shift, 2));
}

/* Test that another modifier key, pressed all through play, does not look the
 * setting up.
 */
BOOST_AUTO_TEST_CASE(other_keys_do_not_read_the_setting)
{
	static int reads;
	const auto count{[]() -> std::optional<int> {
		++reads;
		return 2;
	}};
	(void)shows_emoji_picker(key_shift, count);
	BOOST_TEST(reads == 0);
	(void)shows_emoji_picker(key_function, count);
	BOOST_TEST(reads == 1);
}

/* Test that the setting is read under the names macOS keeps it, which
 * `defaults read com.apple.HIToolbox AppleFnUsageType` shows, and that
 * anything but a number there counts as never set.
 */
BOOST_AUTO_TEST_CASE(the_setting_is_read_where_macos_keeps_it)
{
	@autoreleasepool
	{
		fixed_defaults *const defaults{[[[fixed_defaults alloc] init] autorelease]};
		const auto read{[defaults](NSDictionary *const domains) {
			defaults.domains = domains;
			return dcx::sdl::globe_key_usage(defaults);
		}};
		BOOST_TEST(
		    (read(
		         @{@"com.apple.HIToolbox" : @{@"AppleFnUsageType" : @3}}) == std::optional{3}));
		BOOST_TEST(!read(@{@"com.apple.HIToolbox" : @{@"AppleFnUsageType" : @"3"}}).has_value());
		BOOST_TEST(!read(@{@"com.apple.HIToolbox" : @{}}).has_value());
		BOOST_TEST(!read(@{}).has_value());
	}
}
