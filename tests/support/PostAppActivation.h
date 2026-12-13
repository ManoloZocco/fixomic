#pragma once

namespace fixomic::test {

// Posts NSApplicationDidBecomeActiveNotification (true) or NSApplicationDidResignActiveNotification
// (false) on the main thread, as AppKit does when the app comes to the front or another app does. The
// tests cannot move the real focus; this is what mac::AppActivationObserver listens to.
void postAppActivation(bool active);

} // namespace fixomic::test
