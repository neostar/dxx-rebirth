/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/sdl/macos_emoji_picker.h"

#import <AppKit/AppKit.h>
#import <objc/runtime.h>

namespace dcx::sdl {

std::optional<int> globe_key_usage()
{
	return globe_key_usage([NSUserDefaults standardUserDefaults]);
}

std::optional<int> globe_key_usage(NSUserDefaults *const defaults)
{
	@autoreleasepool
	{
		const id value{
		    [defaults persistentDomainForName:@"com.apple.HIToolbox"][@"AppleFnUsageType"]};
		if (![value isKindOfClass:[NSNumber class]])
			return std::nullopt;
		return [value intValue];
	}
}

void keep_emoji_picker_closed(std::optional<int> (*const usage)())
{
	if (!NSApp)
		return;
	/* The event monitor below, kept as long as the process: nothing removes it.
	 * AppKit's own reference is one that `leaks` does not see.  SDL_Init can run
	 * again in one process; NSApp and the first call's work stay.
	 */
	static id monitor{nil};
	if (monitor)
		return;
	@autoreleasepool
	{
		/* SDL's application class is private to SDL, so the override is added at run time;
		 * NSApplication keeps its own.
		 */
		const Class application{[NSApp class]};
		const SEL action = @selector(orderFrontCharacterPalette:);
		if (const Method inherited = class_getInstanceMethod(application, action))
			class_replaceMethod(application, action,
			                    imp_implementationWithBlock(^(id, id){
			                    }),
			                    method_getTypeEncoding(inherited));
		monitor =
		    [[NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskFlagsChanged
		                                           handler:^(NSEvent *event) {
			                                         if (shows_emoji_picker([event keyCode], usage))
				                                         return static_cast<NSEvent *>(nil);
			                                         return event;
		                                           }] retain];
	}
}

}
