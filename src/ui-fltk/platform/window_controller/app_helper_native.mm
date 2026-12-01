// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Baidakou

#include "app_helper_native.h"
#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>

@interface QuitInterceptor : NSObject <NSApplicationDelegate>
@property(nonatomic, assign) quit_callback_t quit_callback;
@property(nonatomic, assign) void* callback_data;
@end

@implementation QuitInterceptor

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender
{
    if (_quit_callback) {
        _quit_callback(_callback_data);
    }
    return NSTerminateNow;
}

@end

static QuitInterceptor *gQuitInterceptor = nil;

bool syncspirit_mac_app_install_quit_handler(quit_callback_t callback, void* data) {
    gQuitInterceptor = [[QuitInterceptor alloc] init];
    gQuitInterceptor.quit_callback = callback;
    gQuitInterceptor.callback_data = data;

    [NSApp setDelegate:gQuitInterceptor];
    return true;
}

void syncspirit_mac_app_helper_hide() {
	[NSApp hide:nil];
}

void syncspirit_mac_app_helper_show() {
	[NSApp unhide:nil];
    [NSApp activateIgnoringOtherApps:YES];
}
