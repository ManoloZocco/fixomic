#include "ui/VoiceListen.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace fixomic::ui {

namespace {

juce::String utf8(const char* text) { return juce::String::fromUTF8(text); }

constexpr int kButtonHeight = 24;   // push buttons, as VoiceEditor's
constexpr int kButtonGap = 8;
constexpr int kTextNudge = 3;       // Body text in a 24 pt row
constexpr int kBarRowHeight = 16;   // the position bar's row: a Caption line, the bar centred in it
constexpr int kLevelLabelWidth = 72;   // as Learn's level label

using Bounds = std::vector<std::pair<juce::Component*, juce::Rectangle<int>>>;

// The widest "m:ss / m:ss" the position row has to hold (a recording of up to 30 s, or longer minutes).
int timeWidth() {
    return juce::GlyphArrangement::getStringWidthInt(Theme::font(TextStyle::Caption), "88:88 / 88:88") + 2;
}

} // namespace

// ---- Text -------------------------------------------------------------------------------------------

juce::String formatPlayTime(double positionSeconds, double lengthSeconds) {
    const auto clock = [](double seconds) {
        const auto whole = std::isfinite(seconds) && seconds > 0.0 ? static_cast<juce::int64>(seconds) : juce::int64{0};
        return juce::String(whole / 60) + ":" + juce::String(whole % 60).paddedLeft('0', 2);
    };
    return clock(positionSeconds) + " / " + clock(lengthSeconds);
}

juce::String previewWarning(bool callListening) {
    return callListening ? utf8("Mentre ascolti, chi è in chiamata non ti sente")
                         : utf8("Mentre ascolti, fixomic Mic è in silenzio");
}

// ---- ListenRow --------------------------------------------------------------------------------------

// A push button with a play triangle before its text; on the version that plays, a stop square instead
// and the pressed look (the push button's own darker fill). Its toggle state is "playing", for
// accessibility; a click does not toggle it (the preview decides).
class ListenRow::PlayButton final : public juce::TextButton {
public:
    explicit PlayButton(const juce::String& text, const juce::String& accessibleName) : name_(accessibleName) {
        setButtonText(text);
        setMouseClickGrabsKeyboardFocus(false);
        setToggleable(true);
        setTitle(utf8("Ascolta: ") + name_);
    }

    void setPlaying(bool playing) {
        if (playing == playing_) return;
        playing_ = playing;
        setToggleState(playing, juce::dontSendNotification);
        setTitle((playing ? utf8("Ferma: ") : utf8("Ascolta: ")) + name_);
        repaint();
    }

    static int preferredWidth(const juce::String& text) { return Theme::pushButtonWidth(text) + kGlyphWidth + kGlyphGap; }

    void paintButton(juce::Graphics& g, bool highlighted, bool down) override {
        const auto& p = Theme::palette(*this);
        getLookAndFeel().drawButtonBackground(g, *this, juce::Colours::transparentBlack, highlighted,
                                              down || playing_);
        const auto font = Theme::font(TextStyle::Caption);
        const int textWidth = juce::GlyphArrangement::getStringWidthInt(font, getButtonText());
        const float groupWidth = static_cast<float>(kGlyphWidth + kGlyphGap + textWidth);
        const float left = (static_cast<float>(getWidth()) - groupWidth) / 2.0f;
        const float centreY = static_cast<float>(getHeight()) / 2.0f;
        g.setColour(isEnabled() ? p.text : p.textTertiary);
        const auto glyph = juce::Rectangle<float>(static_cast<float>(kGlyphWidth), 9.0f).withCentre(
            {left + static_cast<float>(kGlyphWidth) / 2.0f, centreY});
        if (playing_) {
            g.fillRoundedRectangle(glyph.reduced(0.5f), 1.5f);   // ■
        } else {
            juce::Path triangle;   // ▶
            triangle.addTriangle(glyph.getX(), glyph.getY(), glyph.getX(), glyph.getBottom(), glyph.getRight(),
                                 glyph.getCentreY());
            g.fillPath(triangle.createPathWithRoundedCorners(1.0f));
        }
        g.setFont(font);
        g.drawText(getButtonText(),
                   juce::Rectangle<float>(left + static_cast<float>(kGlyphWidth + kGlyphGap), 0.0f,
                                          static_cast<float>(textWidth) + 2.0f, static_cast<float>(getHeight())),
                   juce::Justification::centredLeft, false);
    }

private:
    static constexpr int kGlyphWidth = 8;
    static constexpr int kGlyphGap = 6;
    juce::String name_;
    bool playing_ = false;
};

struct ListenRow::Layout {
    Bounds bounds;
    int height = 0;
};

ListenRow::ListenRow()
    : original_(std::make_unique<PlayButton>("Originale", "Originale")),
      voice_(std::make_unique<PlayButton>("Con fixomic Voce", "Con fixomic Voce")) {
    setOpaque(false);
    label_.setText("Ascolta:");
    original_->onClick = [this] { toggle(voice::PreviewVersion::original); };
    voice_->onClick = [this] { toggle(voice::PreviewVersion::voice); };
    position_.setTitle("Posizione");
    time_.setText(formatPlayTime(0.0, 0.0));
    inactive_.setText(utf8("fixomic Voce è disattivato: in chiamata non si sente"));
    for (juce::Component* c : std::initializer_list<juce::Component*>{&label_, original_.get(), voice_.get(), &position_,
                                                                      &time_})
        addAndMakeVisible(c);
    addChildComponent(warning_);
    addChildComponent(inactive_);
}

ListenRow::~ListenRow() = default;

juce::Button& ListenRow::originalButton() { return *original_; }
juce::Button& ListenRow::voiceButton() { return *voice_; }

void ListenRow::toggle(voice::PreviewVersion version) {
    auto* preview = voice::preview();
    if (preview == nullptr || processor_ == nullptr) return;
    preview->toggle(*processor_, version);
    refresh(*processor_);
}

void ListenRow::refresh(voice::VoiceProcessor& processor) {
    processor_ = &processor;
    auto* preview = voice::preview();
    const auto recording = processor.recording();
    const double recordedSeconds = recording != nullptr && recording->sampleRate > 0.0
                                       ? static_cast<double>(recording->samples.size()) / recording->sampleRate
                                       : 0.0;
    const auto state = preview != nullptr ? preview->state(processor) : voice::PreviewState{};
    const bool playing = state.playing;
    const double length = playing && state.lengthSeconds > 0.0 ? state.lengthSeconds : recordedSeconds;
    const double position = playing ? state.positionSeconds : 0.0;

    original_->setPlaying(playing && state.version == voice::PreviewVersion::original);
    voice_->setPlaying(playing && state.version == voice::PreviewVersion::voice);
    // Never while Learn or a recording captures, in this plugin or another one: the preview would silence
    // fixomic Mic under it. Whether it can start is the preview's to say; this plugin's own capture is
    // known here, before the app's next tick.
    const bool enabled = preview != nullptr && !processor.isCapturing() && preview->canStart();
    original_->setEnabled(enabled);
    voice_->setEnabled(enabled);

    time_.setText(formatPlayTime(position, length));
    position_.setFraction(length > 0.0 ? static_cast<float>(position / length) : 0.0f);

    // Only a change of these moves what is under the buttons; the position only repaints.
    const auto warning = playing ? previewWarning(state.callListening) : juce::String();
    const bool inactive = processor.inactiveReason().isNotEmpty();
    const bool changed = warning != warning_.text() || inactive != inactive_.isVisible();
    warning_.setText(warning);
    warning_.setVisible(warning.isNotEmpty());
    inactive_.setVisible(inactive);
    if (changed) {
        resized();
        if (onLayoutChanged) onLayoutChanged();
    }
}

ListenRow::Layout ListenRow::layOut(int width) const {
    Layout l;
    const auto place = [&l](const juce::Component& c, juce::Rectangle<int> r) {
        l.bounds.emplace_back(const_cast<juce::Component*>(&c), r);
    };
    int y = 0;
    const int labelWidth = juce::GlyphArrangement::getStringWidthInt(Theme::font(TextStyle::Body), label_.text()) + 2;
    int x = 0;
    place(label_, {x, kTextNudge, labelWidth, kButtonHeight - kTextNudge});
    x += labelWidth + kButtonGap;
    const int originalWidth = PlayButton::preferredWidth(original_->getButtonText());
    place(*original_, {x, y, originalWidth, kButtonHeight});
    x += originalWidth + kButtonGap;
    place(*voice_, {x, y, PlayButton::preferredWidth(voice_->getButtonText()), kButtonHeight});
    y += kButtonHeight + 8;

    const int timeW = timeWidth();
    place(position_, {0, y, std::max(0, width - timeW - kButtonGap), kBarRowHeight});
    place(time_, {width - timeW, y, timeW, kBarRowHeight});
    y += kBarRowHeight;

    for (const auto* note : {&warning_, &inactive_}) {
        if (!note->isVisible()) continue;
        y += 6;
        const int h = note->heightForWidth(width);
        place(*note, {0, y, width, h});
        y += h;
    }
    l.height = y;
    return l;
}

int ListenRow::heightForWidth(int width) const { return layOut(width).height; }

void ListenRow::resized() {
    for (const auto& [component, bounds] : layOut(getWidth()).bounds) component->setBounds(bounds);
}

// ---- TryVoiceSection --------------------------------------------------------------------------------

struct TryVoiceSection::Layout {
    Bounds bounds;
    int height = 0;
};

TryVoiceSection::TryVoiceSection() {
    setOpaque(false);
    title_.setText("Prova la tua voce");
    explanation_.setText("Registra una frase qualsiasi e ascolta la differenza mentre regoli");
    levelLabel_.setText("Livello");
    level_.setTitle("Livello ingresso");
    for (auto* button : {&record_, &stop_}) button->setMouseClickGrabsKeyboardFocus(false);
    record_.setButtonText("Registra");
    stop_.setButtonText("Stop");
    stop_.setTitle(utf8("Stop: ferma la registrazione"));
    record_.onClick = [this] { startRecording(); };
    stop_.onClick = [this] {
        if (processor_ == nullptr) return;
        processor_->stopRecording();
        refresh(*processor_);
    };
    time_.setText(formatPlayTime(0.0, voice::kMaxRecordingSeconds));
    for (juce::Component* c : std::initializer_list<juce::Component*>{&title_, &explanation_, &record_})
        addAndMakeVisible(c);
    for (juce::Component* c : std::initializer_list<juce::Component*>{&failure_, &stop_, &time_, &levelLabel_, &level_,
                                                                      &reason_, &listen_})
        addChildComponent(c);
    listen_.onLayoutChanged = [this] { layoutChanged(); };
}

TryVoiceSection::~TryVoiceSection() = default;

void TryVoiceSection::setListenShownElsewhere(bool elsewhere) { listenElsewhere_ = elsewhere; }

void TryVoiceSection::startRecording() {
    if (processor_ == nullptr) return;
    // The app's tick would end the playback too, up to 200 ms later: the first moments of the take
    // would pick it up.
    if (auto* preview = voice::preview()) preview->stop();
    processor_->startRecording();
    refresh(*processor_);
}

void TryVoiceSection::layoutChanged() {
    resized();
    repaint();
    if (onLayoutChanged) onLayoutChanged();
}

void TryVoiceSection::refresh(voice::VoiceProcessor& processor) {
    processor_ = &processor;
    const bool recording = processor.isRecording();
    const auto status = processor.recordStatus();
    const bool hasRecording = processor.recording() != nullptr;
    const bool ready = hasRecording && !recording;
    const bool showListen = ready && !listenElsewhere_;
    const auto inactiveReason = processor.inactiveReason();
    const bool learning = processor.isLearning();

    const auto failure = !recording && status.phase == voice::RecordPhase::failed ? status.message : juce::String();
    // Why Registra is off, said once under its button (Learn's own button says it in its tooltip).
    const auto reason = !recording ? inactiveReason : juce::String();

    const bool changed = !shown_ || recording != recording_ || ready != ready_ || showListen != listen_.isVisible() ||
                         failure != failure_.text() || reason != reason_.text();
    shown_ = true;
    recording_ = recording;
    ready_ = ready;

    const bool canRecord = inactiveReason.isEmpty() && !learning;
    record_.setButtonText(ready ? "Nuova registrazione" : "Registra");
    record_.setEnabled(canRecord);
    record_.setTooltip(!inactiveReason.isEmpty() ? inactiveReason
                       : learning                ? utf8("Aspetta che «Impara» abbia finito")
                                                 : juce::String());
    record_.setVisible(!recording);
    stop_.setVisible(recording);
    time_.setVisible(recording);
    levelLabel_.setVisible(recording);
    level_.setVisible(recording);
    failure_.setText(failure);
    failure_.setVisible(failure.isNotEmpty());
    reason_.setText(reason);
    reason_.setVisible(reason.isNotEmpty());
    listen_.setVisible(showListen);

    if (recording) {
        time_.setText(formatPlayTime(status.seconds, voice::kMaxRecordingSeconds));
        level_.setInk(StatusKind::Active, true);
        level_.setLevel(status.levelDb);
    }
    if (showListen) listen_.refresh(processor);
    if (changed) layoutChanged();
}

TryVoiceSection::Layout TryVoiceSection::layOut(int width) const {
    Layout l;
    const auto place = [&l](const juce::Component& c, juce::Rectangle<int> r) {
        l.bounds.emplace_back(const_cast<juce::Component*>(&c), r);
    };
    int y = 0;
    const auto text = [&](const TextBlock& block, int gapBefore) {
        y += gapBefore;
        const int h = block.heightForWidth(width);
        place(block, {0, y, width, h});
        y += h;
    };
    const int titleWidth = juce::GlyphArrangement::getStringWidthInt(Theme::font(TextStyle::BodyStrong), title_.text()) + 2;
    place(title_, {0, y, titleWidth, 18});
    y += 18;
    text(explanation_, 4);
    if (failure_.isVisible()) text(failure_, 8);
    y += 10;

    if (stop_.isVisible()) {
        const int stopWidth = Theme::pushButtonWidth(stop_.getButtonText());
        place(stop_, {0, y, stopWidth, kButtonHeight});
        place(time_, {stopWidth + kButtonGap + 2, y + kTextNudge, width - stopWidth - kButtonGap - 2,
                      kButtonHeight - kTextNudge});
        y += kButtonHeight + 8;
        place(levelLabel_, {0, y + 2, kLevelLabelWidth, 18});
        place(level_, {kLevelLabelWidth, y, width - kLevelLabelWidth, 20});
        y += 20;
    } else {
        if (listen_.isVisible()) {
            const int h = listen_.heightForWidth(width);
            place(listen_, {0, y, width, h});
            y += h + 10;
        }
        place(record_, {0, y, Theme::pushButtonWidth(record_.getButtonText()), kButtonHeight});
        y += kButtonHeight;
        if (reason_.isVisible()) text(reason_, 6);
    }
    l.height = y;
    return l;
}

int TryVoiceSection::heightForWidth(int width) const { return layOut(width).height; }

void TryVoiceSection::resized() {
    for (const auto& [component, bounds] : layOut(getWidth()).bounds) component->setBounds(bounds);
}

} // namespace fixomic::ui
