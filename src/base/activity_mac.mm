// SPDX-License-Identifier: Apache-2.0
// macOS only: NSProcessInfo activity assertion (Apple's public Foundation API). Manual reference
// counting: the token is retained while held and released when the activity ends.
#import <Foundation/Foundation.h>

namespace swa::base::detail {

void* begin_activity(const char* reason) {
    NSString* why = [NSString stringWithUTF8String:reason ? reason : "streaming market data"];
    id token = [[NSProcessInfo processInfo] beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep
                                                              reason:why];
#if !__has_feature(objc_arc)
    [token retain];
#endif
    return (__bridge void*)token;
}

void end_activity(void* token) {
    if (!token) return;
    id t = (__bridge id)token;
    [[NSProcessInfo processInfo] endActivity:t];
#if !__has_feature(objc_arc)
    [t release];
#endif
}

}  // namespace swa::base::detail
