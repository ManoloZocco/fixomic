#include "support/PostAppActivation.h"

#import <AppKit/AppKit.h>

namespace fixomic::test {

void postAppActivation(bool active)
{
    NSNotificationName name = active ? NSApplicationDidBecomeActiveNotification : NSApplicationDidResignActiveNotification;
    [NSNotificationCenter.defaultCenter postNotificationName:name object:NSApp];
}

} // namespace fixomic::test
