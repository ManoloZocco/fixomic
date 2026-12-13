#pragma once

#include "voice/PreviewPlayer.h"
#include "voice/VoiceProcessor.h"

namespace fixomic::voice {

// What the window of one fixomic Voce needs to know of "Prova la tua voce"'s playback.
struct PreviewState {
    bool playing = false;       // this plugin's recording plays, or is about to (see PreviewController)
    PreviewVersion version = PreviewVersion::original; // the one asked for last, while playing
    double positionSeconds = 0.0;                      // 0 unless playing
    double lengthSeconds = 0.0;                        // of the recording, 0 unless playing
    bool callListening = false; // an app is reading fixomic Mic: it hears the silence the preview makes
};

// The playback of the user's recording, as the editor of fixomic Voce (src/ui, in the app) asks for it:
// the app provides the implementation (PreviewController), the way it provides the editor itself.
// One recording plays at a time, in a loop, whichever plugin it belongs to. Message thread only.
class Preview {
public:
    virtual ~Preview() = default;

    // Plays the processor's recording() as `version`. If this processor already plays the other
    // version, it switches to it; if it plays this one, it stops. A processor that has no recording
    // does nothing. Another processor that plays is stopped first.
    virtual void toggle(VoiceProcessor&, PreviewVersion) = 0;
    // Ends the playback, whoever's it is. Nothing when none plays.
    virtual void stop() = 0;
    virtual PreviewState state(const VoiceProcessor&) const = 0;
    // Whether toggle() would start something now: false while any fixomic Voce learns or records, since
    // the preview would silence fixomic Mic under it. The editor greys out its listen buttons then; the
    // decision is the implementation's, not the editor's.
    virtual bool canStart() const { return true; }
};

// The one the app has registered, or nullptr: the editor's preview buttons are disabled then. Message
// thread only. The registered object must outlive its registration; pass nullptr to remove it.
void setPreview(Preview*) noexcept;
Preview* preview() noexcept;

} // namespace fixomic::voice
