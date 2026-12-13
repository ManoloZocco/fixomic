#pragma once

#include "ui/PanelParts.h"
#include "ui/Theme.h"
#include "voice/VoiceProcessor.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>
#include <optional>
#include <vector>

namespace fixomic::ui {

// ---- Text (pure, message thread or not) -----------------------------------------------------------

// A parameter's value in Italian units, rounded to its step, with a decimal comma and a true minus
// sign: "−45 dB", "+2,5 dB" (a plus only where the range has both signs), "3:1", "90 Hz", "5,5 kHz",
// "120 ms", "0,9" for a Q; "Attivo" / "Spento" for a switch.
juce::String formatVoiceValue(const voice::ParamSpec&, float value);

// When "Impara" measured: "7 dic", with the year when it is not `now`'s ("7 dic 2025"). Local time.
juce::String formatLearnDate(juce::Time when, juce::Time now);

// The status row under "Impara la mia voce": "Regolato sulla tua voce · <microfono> · <data>" when
// there are measures for the microphone in use (an empty name is left out), otherwise "Non ancora
// regolato su questo microfono".
juce::String voiceStatusText(const std::optional<voice::Measures>&, const juce::String& micName, juce::Time now);

// ---- Editor ---------------------------------------------------------------------------------------

// fixomic Voce's editor, in its own window beside the panel (PluginWindows), in the panel's design
// (DESIGN.md: palette, type, switches, push and flat buttons, hairlines between groups):
//   Obiettivo: the four presets as a segmented control on one line; "(modificato)" after the heading
//     and "Ripristina" at its right while the user's offsets are in place (choosing the preset again
//     drops them too);
//   "Impara": one row of buttons, then what Learn says: idle "Impara la mia voce" over the status row;
//     while it listens "Annulla" over the phase, its progress and, while the user reads, the
//     sentence and the input level; once done "Fatto" / "Annulla" over the status row and the notes;
//     failed "Riprova" / "Chiudi" over the reason, in the problem ink;
//   "Prova la tua voce" (VoiceListen.h) under it: Registra / Stop / the listen row and "Nuova
//     registrazione"; once Learn is done, the same listen row above Fatto / Annulla;
//   the five modules in a column, each with its switch, its main controls (spec section 5) and an
//     indicator (gate open or closed, the gain reduction of the compressor, de-esser and peak
//     protection; none for the EQ); every reduction reads as a positive amount growing to the right
//     (the gate's range, a gain of -80..-3 dB, as 3..80 dB);
//   "Avanzate", closed at first: every other parameter, grouped by module; opening it scrolls it in.
// Parameters go through attachments with gestures, so a move is the user's offset (VoiceProcessor's
// listener). The width is fixed; the height follows the content down to the bottom of the display
// the window is on, then the content scrolls with a scrollbar (keyboard focus scrolls into view).
// One 30 Hz timer reads the meters and the Learn state, only while the editor is on screen. It never
// calls into the modules (audio thread only) and holds no lock the audio thread takes. Message
// thread only.
class VoiceEditor final : public juce::AudioProcessorEditor,
                          public juce::FocusChangeListener,   // keyboard focus scrolls into view
                          private juce::ComponentListener,
                          private juce::Timer {
public:
    static constexpr int kWidth = 420;
    static constexpr int kRefreshHz = 30;

    explicit VoiceEditor(voice::VoiceProcessor&);
    ~VoiceEditor() override;

    // What the timer does: preset, status, Learn and meters from the processor; resizes when the Learn
    // area changes. Public for tests and snapshots (the timer runs only on screen).
    void refresh();

    // The tallest the editor makes itself; the content scrolls beyond, with a scrollbar. In its window,
    // down to 8 pt above the bottom of the usable area of the display the window is on (followed as
    // the window moves, never under 240 pt); before it has one, the display under the mouse less a
    // title bar. setMaximumHeight fixes it instead (tests, snapshots; 0 follows the display again).
    void setMaximumHeight(int);
    int maximumHeight() const;
    int contentHeight() const;   // the whole content, scrolled or not

    // Opens or closes "Avanzate" (its button does the same).
    void setAdvancedOpen(bool);
    bool isAdvancedOpen() const;

    bool isRefreshing() const;   // the timer runs (tests)

    void paint(juce::Graphics&) override;
    void resized() override;
    void lookAndFeelChanged() override;
    void parentHierarchyChanged() override;
    void globalFocusChanged(juce::Component*) override;

private:
    class Content;
    class ShowingWatcher;

    void timerCallback() override;
    void componentMovedOrResized(juce::Component&, bool wasMoved, bool wasResized) override;
    void showingChanged();
    void fitSize();
    void scrollIntoView(juce::Rectangle<int> area);   // in the content's coordinates

    voice::VoiceProcessor& processor_;
    std::unique_ptr<Content> content_;
    juce::Viewport viewport_;
    // Tooltips need a TooltipWindow; a plugin window has none. A child of the editor: it shows only
    // this window's tips and stays inside it.
    juce::TooltipWindow tooltips_;
    std::unique_ptr<ShowingWatcher> watcher_;
    juce::Component::SafePointer<juce::Component> window_;   // the top-level it is in, watched for moves
    int fixedMaximumHeight_ = 0;
};

// For VoiceProcessor::setEditorFactory (registered by AppController).
juce::AudioProcessorEditor* createVoiceEditor(voice::VoiceProcessor&);

} // namespace fixomic::ui
