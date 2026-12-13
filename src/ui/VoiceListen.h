#pragma once

#include "ui/PanelParts.h"
#include "ui/Theme.h"
#include "voice/Preview.h"
#include "voice/VoiceProcessor.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

namespace fixomic::ui {

// ---- Text (pure) ----------------------------------------------------------------------------------

// A position and a length as the player shows them: minutes without a leading zero, seconds with two
// digits, both truncated: "0:04 / 0:10", "1:01 / 1:15". A negative or non-finite value reads as 0.
juce::String formatPlayTime(double positionSeconds, double lengthSeconds);

// What the user is told while the preview plays: "Mentre ascolti, chi è in chiamata non ti sente" when an
// app is reading fixomic Mic, "Mentre ascolti, fixomic Mic è in silenzio" when none is.
juce::String previewWarning(bool callListening);

// ---- Parts ----------------------------------------------------------------------------------------

// "Ascolta:" [Originale] [Con fixomic Voce], the position of the playback as a bar with "0:04 / 0:10"
// at its right, and under them what the user must know: the warning while it plays, and that Voce is
// off when it is. The two buttons are the push button's, with a play triangle that becomes a stop
// square (and the pressed look) on the version that plays; the one that plays stops when clicked
// again, the other switches to its version at the same point. They are disabled while no preview is
// registered (voice::preview() is nullptr) and while the preview cannot start (Preview::canStart(): a
// Learn or a recording captures, in this fixomic Voce or another), or this one captures. Used in the
// window of fixomic Voce: after Learn (the before and after of the reading) and in "Prova la tua
// voce". Message thread only.
class ListenRow final : public juce::Component {
public:
    ListenRow();
    ~ListenRow() override;

    // Reads the processor's recording, its state and voice::preview() and shows them. Cheap: the owner
    // calls it at every refresh of the window. Remembers `processor` for the buttons.
    void refresh(voice::VoiceProcessor& processor);

    int heightForWidth(int width) const;

    // Called, after the row has laid itself out again, when a refresh changed its height (the warning
    // appeared or went), so that the owner makes room.
    std::function<void()> onLayoutChanged;

    // For tests.
    juce::Button& originalButton();
    juce::Button& voiceButton();

    void resized() override;

private:
    class PlayButton;
    struct Layout;
    Layout layOut(int width) const;
    void toggle(voice::PreviewVersion);

    voice::VoiceProcessor* processor_ = nullptr;
    TextBlock label_{TextStyle::Body, TextBlock::Ink::Primary};
    std::unique_ptr<PlayButton> original_;
    std::unique_ptr<PlayButton> voice_;
    ProgressBar position_;
    TextBlock time_{TextStyle::Caption, TextBlock::Ink::Secondary, juce::Justification::topRight};
    TextBlock warning_{TextStyle::Caption, TextBlock::Ink::Problem};
    TextBlock inactive_{TextStyle::Caption, TextBlock::Ink::Secondary};
};

// "Prova la tua voce": the title and its one-line explanation over the state of the free recording.
//   empty:      "Registra" (and why it is disabled, when it is);
//   recording:  "Stop", the time "0:07 / 0:30" and the input level; the processor stops by itself at 30 s;
//   ready:      a ListenRow and "Nuova registrazione";
// a recording that failed says why above the button, in the problem ink (the earlier recording, if
// any, stays and so does its row). One recording at a time: Registra and Nuova registrazione are
// disabled while Learn captures, Voce being off (the app's inactiveReason()) or, for Registra, nothing
// else. Registra and Nuova registrazione end the preview synchronously before the recording starts, so
// the first moments of the take do not pick up the playback. Message thread only.
class TryVoiceSection final : public juce::Component {
public:
    TryVoiceSection();
    ~TryVoiceSection() override;

    void refresh(voice::VoiceProcessor& processor);

    int heightForWidth(int width) const;

    // Tells the section that the recording's listen row is already on screen elsewhere (Learn's
    // result), so that it is not shown twice. Applies at the next refresh().
    void setListenShownElsewhere(bool);

    // Called, after the section has laid itself out again, when a refresh changed its height.
    std::function<void()> onLayoutChanged;

    // For tests.
    ListenRow& listenRow() { return listen_; }

    void resized() override;

private:
    struct Layout;
    Layout layOut(int width) const;
    void startRecording();
    void layoutChanged();

    voice::VoiceProcessor* processor_ = nullptr;
    TextBlock title_{TextStyle::BodyStrong, TextBlock::Ink::Primary};
    TextBlock explanation_{TextStyle::Caption, TextBlock::Ink::Secondary};
    TextBlock failure_{TextStyle::Caption, TextBlock::Ink::Problem};
    juce::TextButton record_;   // "Registra", or "Nuova registrazione" once there is a recording
    juce::TextButton stop_;
    TextBlock time_{TextStyle::Body, TextBlock::Ink::Secondary};
    TextBlock levelLabel_{TextStyle::Body, TextBlock::Ink::Primary};
    LevelMeter level_;
    TextBlock reason_{TextStyle::Caption, TextBlock::Ink::Secondary};
    ListenRow listen_;
    bool listenElsewhere_ = false;
    bool recording_ = false;      // what the layout was last made for
    bool ready_ = false;
    bool shown_ = false;          // refresh() ran once
};

} // namespace fixomic::ui
