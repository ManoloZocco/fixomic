#include "ui/VoiceEditor.h"

#include "ui/VoiceListen.h"
#include "voice/Preview.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <utility>

namespace fixomic::ui {

namespace {

juce::String utf8(const char* text) { return juce::String::fromUTF8(text); }

const juce::String kMinus = juce::String::fromUTF8("−");

// ---- Text -----------------------------------------------------------------------------------------

// Decimal places a parameter's step needs: 1 -> 0, 0.1 and 0.5 -> 1, 0.05 -> 2.
int decimalsFor(float step) {
    if (step >= 0.999f) return 0;
    if (step >= 0.0999f) return 1;
    return 2;
}

// |value| with at most `decimals` places, the zeros at the end dropped, a decimal comma, and a true
// minus in front of a negative value that does not round to 0. Locale-free.
juce::String number(double value, int decimals) {
    const auto scale = static_cast<juce::int64>(std::llround(std::pow(10.0, decimals)));
    const auto scaled = static_cast<juce::int64>(std::llround(std::abs(value) * static_cast<double>(scale)));
    juce::String text(scaled / scale);
    if (decimals > 0) {
        const auto fraction = juce::String(scaled % scale).paddedLeft('0', decimals).trimCharactersAtEnd("0");
        if (fraction.isNotEmpty()) text << "," << fraction;
    }
    return (value < 0.0 && scaled != 0 ? kMinus : juce::String()) + text;
}

// ---- Layout ---------------------------------------------------------------------------------------

constexpr int kPad = 16;           // window edge to content, as the panel
constexpr int kGroupGap = 10;      // group to hairline, hairline to group: a parameter sheet, denser than the panel
constexpr int kTop = 14;           // the panel's first line starts here too
constexpr int kSwitchWidth = 40;   // as MainPanel's switches
constexpr int kSwitchHeight = 24;
constexpr int kRowHeight = 24;     // a slider or switch row, as the settings' (rows touch: a 24 pt pitch)
constexpr int kButtonHeight = 24;  // push buttons
constexpr int kButtonGap = 8;
constexpr int kValueWidth = 64;    // "−12,5 dB", "5,55 kHz"
constexpr int kLevelLabelWidth = 72;   // as the panel's and the settings' level labels
constexpr int kTextNudge = 3;      // Body text in a 24 pt row
constexpr int kFlatHeight = 28;
// Before the editor has a window: the title bar, the 6 pt under the menu bar the panel keeps, 8 pt from
// the display's bottom.
constexpr int kWindowChrome = 28 + 6 + 8;
constexpr int kBottomMargin = 8;     // the editor's bottom stays this far above the display's usable area
constexpr int kMinimumHeight = 240;  // however low the window is
constexpr int kStaleTicks = VoiceEditor::kRefreshHz / 2;   // meters unchanged this long: nothing flows
constexpr float kReductionFullDb = 12.0f;                   // a reduction bar is full at 12 dB
constexpr float kReductionFallDb = 0.75f;                   // per refresh: ~22 dB/s, a readable fall

const voice::PresetId kPresets[] = {voice::PresetId::clearCall, voice::PresetId::warmFull, voice::PresetId::noisyRoom,
                             voice::PresetId::natural};

enum class Indicator { none, gate, reduction };

struct ModuleInfo {
    const char* prefix;   // of its parameter ids; its switch is <prefix>on
    const char* name;
    const char* tooltip;
    Indicator indicator;
    std::vector<const char*> main;   // spec section 5, in its order
};

const std::vector<ModuleInfo>& modules() {
    static const std::vector<ModuleInfo> list = {
        {"gate_", "Gate",
         "Abbassa il rumore tra una frase e l’altra; il pallino si riempie quando la voce passa.",
         Indicator::gate, {"gate_open_db", "gate_range_db"}},
        {"eq_", "EQ", "Regola il timbro: toglie i bassi che rimbombano e rende la voce più chiara.",
         Indicator::none, {"eq_hp_on", "eq_hp_hz", "eq_body_db", "eq_mud_db", "eq_presence_db", "eq_air_db"}},
        {"comp_", "Compressore", "Tiene la voce a un volume costante; la barra mostra quanto la abbassa.",
         Indicator::reduction, {"comp_threshold_db", "comp_ratio", "comp_makeup_db"}},
        {"ess_", "De-esser", "Attenua le sibilanti troppo forti; la barra mostra quanto le abbassa.",
         Indicator::reduction, {"ess_threshold_db", "ess_hz", "ess_max_reduction_db"}},
        {"lim_", "Protezione picchi",
         "Non lascia superare il tetto ai picchi, così la voce non distorce; la barra mostra quando interviene.",
         Indicator::reduction, {"lim_ceiling_db"}},
    };
    return list;
}

size_t moduleOf(const juce::String& id) {
    const auto& list = modules();
    for (size_t i = 0; i < list.size(); ++i)
        if (id.startsWith(list[i].prefix)) return i;
    return 0;
}

bool isMainControl(const juce::String& id) {
    for (const auto& module : modules())
        for (const char* main : module.main)
            if (id == main) return true;
    return false;
}

// Main controls in the spec's order (not paramSpecs()'s): the positions of `module`'s main ids.
int mainOrder(const ModuleInfo& module, const juce::String& id) {
    for (size_t i = 0; i < module.main.size(); ++i)
        if (id == module.main[i]) return static_cast<int>(i);
    return -1;
}

// ---- Parts ----------------------------------------------------------------------------------------

// A module's name (Body Strong) and, at its right, its indicator: a station for the gate (filled in the
// voice's ink while it lets the voice through, a tertiary ring while it holds the noise down) or a
// 6 pt bar of gain reduction (0..12 dB) in the voice's ink. No indicator while the module is off;
// while nothing flows, the ring or an empty bar. Carries the module's tooltip.
class ModuleHeader final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit ModuleHeader(const ModuleInfo& info) : info_(info) {
        setTitle(utf8(info.name));
        setTooltip(utf8(info.tooltip));
    }

    void setState(bool on, bool gateOpen, float reductionDb) {
        if (on == on_ && gateOpen == gateOpen_ && std::abs(reductionDb - reductionDb_) < 0.05f) return;
        on_ = on;
        gateOpen_ = gateOpen;
        reductionDb_ = reductionDb;
        repaint();
    }

    void paint(juce::Graphics& g) override {
        const auto& p = Theme::palette(*this);
        g.setFont(Theme::font(TextStyle::BodyStrong));
        g.setColour(p.text);
        g.drawText(utf8(info_.name), getLocalBounds().withTrimmedRight(kIndicatorWidth + 8),
                   juce::Justification::centredLeft, true);
        if (!on_ || info_.indicator == Indicator::none) return;

        const auto area = getLocalBounds().toFloat().removeFromRight(static_cast<float>(kIndicatorWidth));
        const float centreY = area.getCentreY();
        if (info_.indicator == Indicator::gate) {
            const auto dot = juce::Rectangle<float>(11.0f, 11.0f).withCentre({area.getRight() - 5.5f, centreY});
            if (gateOpen_) {
                g.setColour(p.active);
                g.fillEllipse(dot);
            } else {
                g.setColour(p.textTertiary);
                g.drawEllipse(dot.reduced(1.0f), 2.0f);
            }
            return;
        }
        const float h = 6.0f;
        const auto bar = area.withSizeKeepingCentre(area.getWidth(), h);
        g.setColour(p.track);
        g.fillRoundedRectangle(bar, h / 2.0f);
        const float fraction = juce::jlimit(0.0f, 1.0f, reductionDb_ / kReductionFullDb);
        if (reductionDb_ >= 0.5f) {   // less is not worth a mark
            g.setColour(p.active);
            g.fillRoundedRectangle(bar.withWidth(std::max(h, bar.getWidth() * fraction)), h / 2.0f);
        }
    }

    static constexpr int kIndicatorWidth = 48;

private:
    const ModuleInfo& info_;
    bool on_ = true;
    bool gateOpen_ = false;
    float reductionDb_ = 0.0f;
};

// "Avanzate": a disclosure chevron at the content edge (pointing right, down when open) and the text
// 20 pt in, as the choice list's check and text; the flat button's hover fill. A toggle button for
// accessibility.
class Disclosure final : public juce::Button {
public:
    Disclosure() : juce::Button("Avanzate") {
        setButtonText("Avanzate");
        setClickingTogglesState(true);
        setMouseClickGrabsKeyboardFocus(false);
    }

    int preferredWidth() const {
        return Theme::kFlatTextInset + ChoiceList::kTextIndent +
               juce::GlyphArrangement::getStringWidthInt(Theme::font(TextStyle::Body), getButtonText()) +
               Theme::kFlatTextInset;
    }

    void paintButton(juce::Graphics& g, bool highlighted, bool down) override {
        const auto& p = Theme::palette(*this);
        const auto bounds = getLocalBounds().toFloat();
        if (isEnabled() && (highlighted || down)) {
            g.setColour(down ? p.separator : p.hover);
            g.fillRoundedRectangle(bounds, 6.0f);
        }
        if (hasKeyboardFocus(false)) {
            g.setColour(p.accent.withAlpha(0.6f));
            g.drawRoundedRectangle(bounds.reduced(1.0f), 6.0f, 2.0f);
        }
        const juce::Point<float> c{static_cast<float>(Theme::kFlatTextInset) + 5.0f, bounds.getCentreY()};
        juce::Path chevron;
        if (getToggleState()) {
            chevron.startNewSubPath(c.x - 4.5f, c.y - 2.0f);
            chevron.lineTo(c.x, c.y + 2.5f);
            chevron.lineTo(c.x + 4.5f, c.y - 2.0f);
        } else {
            chevron.startNewSubPath(c.x - 2.0f, c.y - 4.5f);
            chevron.lineTo(c.x + 2.5f, c.y);
            chevron.lineTo(c.x - 2.0f, c.y + 4.5f);
        }
        g.setColour(p.textSecondary);
        g.strokePath(chevron, juce::PathStrokeType(1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setFont(Theme::font(TextStyle::Body));
        g.setColour(p.text);
        g.drawText(getButtonText(),
                   getLocalBounds().withTrimmedLeft(Theme::kFlatTextInset + ChoiceList::kTextIndent),
                   juce::Justification::centredLeft, true);
    }
};

// A gain under 0 dB that the user reads as the amount it takes off: the gate's range (-80..-3 dB) is
// shown as a reduction of 3..80 dB, growing to the right as every other reduction in the editor.
bool isNegatedReduction(const juce::String& id) { return id == "gate_range_db"; }

// SliderAttachment for a slider showing the parameter's negated value: the same gestures around a
// drag (so a move is the user's offset), the parameter itself unchanged.
class NegatedSliderAttachment final : private juce::Slider::Listener {
public:
    NegatedSliderAttachment(juce::RangedAudioParameter& parameter, juce::Slider& slider)
        : slider_(slider), attachment_(parameter, [this](float value) { setSlider(value); }, nullptr) {
        const auto& range = parameter.getNormalisableRange();   // linear (VoiceProcessor's ranges have no skew)
        slider_.setNormalisableRange({-static_cast<double>(range.end), -static_cast<double>(range.start),
                                      static_cast<double>(range.interval)});
        attachment_.sendInitialUpdate();
        slider_.addListener(this);
    }
    ~NegatedSliderAttachment() override { slider_.removeListener(this); }

private:
    void setSlider(float value) {
        const juce::ScopedValueSetter<bool> ignore(ignoreCallbacks_, true);
        slider_.setValue(-static_cast<double>(value), juce::sendNotificationSync);
    }
    void sliderValueChanged(juce::Slider*) override {
        if (!ignoreCallbacks_) attachment_.setValueAsPartOfGesture(static_cast<float>(-slider_.getValue()));
    }
    void sliderDragStarted(juce::Slider*) override { attachment_.beginGesture(); }
    void sliderDragEnded(juce::Slider*) override { attachment_.endGesture(); }

    juce::Slider& slider_;
    bool ignoreCallbacks_ = false;
    juce::ParameterAttachment attachment_;
};

void setUpPush(juce::TextButton& button, const juce::String& text, const juce::String& accessibleTitle = {}) {
    button.setButtonText(text);
    if (accessibleTitle.isNotEmpty()) button.setTitle(accessibleTitle);
    button.setMouseClickGrabsKeyboardFocus(false);
}

// What the Learn area shows, from LearnStatus::phase.
enum class LearnView { idle, listening, reading, analyzing, done, failed };

LearnView viewOf(voice::LearnPhase phase) {
    switch (phase) {
    case voice::LearnPhase::idle: return LearnView::idle;
    case voice::LearnPhase::waitingForAudio:   // the user is already asked to be silent
    case voice::LearnPhase::silence: return LearnView::listening;
    case voice::LearnPhase::speech: return LearnView::reading;
    case voice::LearnPhase::analyzing: return LearnView::analyzing;
    case voice::LearnPhase::done: return LearnView::done;
    case voice::LearnPhase::failed: return LearnView::failed;
    }
    return LearnView::idle;
}

} // namespace

// ---- Text -------------------------------------------------------------------------------------------

juce::String formatVoiceValue(const voice::ParamSpec& spec, float value) {
    if (spec.isBool) return value >= 0.5f ? "Attivo" : "Spento";
    if (!std::isfinite(value)) return utf8("—");   // never "nan"
    double v = value;
    if (spec.step > 0.0f) v = std::round(v / spec.step) * spec.step;
    const juce::String id(spec.id);
    const int decimals = decimalsFor(spec.step);
    if (id.endsWith("_hz")) return std::abs(v) >= 1000.0 ? number(v / 1000.0, 2) + " kHz" : number(v, 0) + " Hz";
    if (id.endsWith("_ms")) return number(v, decimals) + " ms";
    if (id.endsWith("_ratio")) return number(v, decimals) + ":1";
    if (id.endsWith("_db")) {
        const auto text = number(v, decimals);
        const bool plus = spec.min < 0.0f && spec.max > 0.0f && v > 0.0 && text != "0";
        return (plus ? "+" : "") + text + " dB";
    }
    return number(v, decimals);   // a Q
}

juce::String formatLearnDate(juce::Time when, juce::Time now) {
    static const char* const months[] = {"gen", "feb", "mar", "apr", "mag", "giu",
                                         "lug", "ago", "set", "ott", "nov", "dic"};
    auto text = juce::String(when.getDayOfMonth()) + " " + months[juce::jlimit(0, 11, when.getMonth())];
    if (when.getYear() != now.getYear()) text << " " << when.getYear();
    return text;
}

juce::String voiceStatusText(const std::optional<voice::Measures>& measures, const juce::String& micName,
                             juce::Time now) {
    if (!measures.has_value()) return "Non ancora regolato su questo microfono";
    juce::StringArray parts{"Regolato sulla tua voce"};
    if (micName.isNotEmpty()) parts.add(micName);
    if (measures->when.toMilliseconds() > 0) parts.add(formatLearnDate(measures->when, now));
    return parts.joinIntoString(utf8(" · "));
}

// ---- Content ----------------------------------------------------------------------------------------

// Everything the editor shows, at its full height; the editor scrolls it when the display is shorter.
class VoiceEditor::Content final : public juce::Component {
public:
    explicit Content(voice::VoiceProcessor&);
    ~Content() override = default;

    void refresh();
    int heightForWidth(int width) const;
    void setAdvancedOpen(bool);
    bool advancedOpen() const { return advancedOpen_; }

    std::function<void()> onLayoutChanged;                       // the height may have changed
    std::function<void(juce::Rectangle<int>)> onReveal;          // bring this area into view

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    // One parameter's control: a slider with its label and value, or a switch (a module's own sits
    // in its header, without a label).
    struct Control {
        const voice::ParamSpec* spec = nullptr;
        size_t module = 0;
        bool main = false;
        bool moduleSwitch = false;
        std::unique_ptr<TextBlock> label;
        std::unique_ptr<TextBlock> value;
        std::unique_ptr<juce::Slider> slider;
        std::unique_ptr<juce::ToggleButton> toggle;
        // Declared last: destroyed before the controls they attach to.
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> sliderAttachment;
        std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> buttonAttachment;
        std::unique_ptr<NegatedSliderAttachment> negatedAttachment;
    };

    struct Layout {
        std::vector<std::pair<juce::Component*, juce::Rectangle<int>>> bounds;
        std::vector<int> separators;
        int height = 0;
    };

    Layout layOut(int width) const;
    void buildControls();
    void updateVisibility();
    bool updateLearn();      // true when the area's layout changed
    void updateMeters();
    void updateDimming();
    void layoutChanged();
    void stopPreview();
    Control* find(const juce::String& id);
    const Control* find(const juce::String& id) const;
    bool moduleOn(size_t module) const;

    voice::VoiceProcessor& processor_;
    std::vector<Control> controls_;
    std::vector<std::unique_ptr<ModuleHeader>> headers_;
    std::vector<std::unique_ptr<TextBlock>> advancedTitles_;
    std::vector<float> shownReductionDb_;
    int labelWidth_ = 0;
    bool advancedOpen_ = false;
    std::vector<int> separators_;

    TextBlock presetTitle_{TextStyle::BodyStrong, TextBlock::Ink::Primary};
    TextBlock modified_{TextStyle::Body, TextBlock::Ink::Secondary};
    juce::TextButton reset_;
    SegmentedControl presets_{"Obiettivo"};

    juce::TextButton learn_, done_, undo_, retry_, dismiss_;
    TextBlock failure_{TextStyle::Caption, TextBlock::Ink::Problem};
    TextBlock phase_{TextStyle::Body, TextBlock::Ink::Primary};
    TextBlock sentence_{TextStyle::Title, TextBlock::Ink::Primary};
    ProgressBar progress_;
    TextBlock levelLabel_{TextStyle::Body, TextBlock::Ink::Primary};
    LevelMeter level_;
    TextBlock status_{TextStyle::Caption, TextBlock::Ink::Secondary};
    TextBlock notes_{TextStyle::Caption, TextBlock::Ink::Primary};
    std::shared_ptr<const voice::Recording> learnReading_;   // what Learn read, from when its view became done
    ListenRow learnListen_;   // the before and after of what Learn read, above Fatto / Annulla
    TryVoiceSection tryVoice_;
    LearnView view_ = LearnView::idle;
    bool learnShown_ = false;   // updateLearn() ran once

    Disclosure advanced_;

    voice::VoiceProcessor::Meters lastMeters_{};
    int unchangedTicks_ = kStaleTicks;   // nothing seen flowing yet
};

VoiceEditor::Content::Content(voice::VoiceProcessor& processor) : processor_(processor) {
    setOpaque(false);
    presetTitle_.setText("Obiettivo");
    modified_.setText("(modificato)");
    juce::StringArray names;
    for (const auto id : kPresets) names.add(voice::presetName(id));
    presets_.setFitsText(true);
    presets_.setOptions(names, 0);
    presets_.onChoose = [this](int index) {
        if (index < 0 || index >= static_cast<int>(std::size(kPresets))) return;
        const auto id = kPresets[index];
        // The chosen preset again drops the user's changes; an untouched one stays as it is.
        if (id != processor_.preset() || processor_.isModified()) processor_.setPreset(id);
        refresh();
    };
    setUpPush(reset_, "Ripristina", "Ripristina i valori del preset");
    reset_.getProperties().set(Theme::kStyleProperty, Theme::kFlatCaptionStyle);
    reset_.onClick = [this] {
        processor_.setPreset(processor_.preset());   // drops the user's offsets
        refresh();
    };

    setUpPush(learn_, "Impara la mia voce");
    learn_.onClick = [this] {
        if (processor_.isLearning()) {
            processor_.cancelLearn();
        } else {
            stopPreview();
            processor_.startLearn();
        }
        refresh();
    };
    setUpPush(done_, "Fatto", utf8("Fatto: tieni le regolazioni di «Impara»"));
    done_.onClick = [this] {
        processor_.cancelLearn();   // dismisses the result, which stays
        refresh();
    };
    setUpPush(undo_, "Annulla", utf8("Annulla: torna alle regolazioni di prima di «Impara»"));
    undo_.onClick = [this] {
        processor_.undoLearn();
        refresh();
    };
    setUpPush(retry_, "Riprova", utf8("Riprova «Impara»"));
    retry_.onClick = [this] {
        stopPreview();
        processor_.startLearn();
        refresh();
    };
    setUpPush(dismiss_, "Chiudi", "Chiudi il messaggio");
    dismiss_.onClick = [this] {
        processor_.cancelLearn();
        refresh();
    };
    sentence_.setText(utf8("«Sei sassi sul sentiero, sotto il sole di settembre: Paolo prende il treno per "
                           "Pisa, Chiara canta piano e tutti aspettano la sera.»"));
    levelLabel_.setText("Livello");
    level_.setTitle("Livello ingresso");

    advanced_.onClick = [this] { setAdvancedOpen(advanced_.getToggleState()); };

    learnListen_.onLayoutChanged = [this] { layoutChanged(); };
    tryVoice_.onLayoutChanged = [this] { layoutChanged(); };

    for (juce::Component* c : std::initializer_list<juce::Component*>{&presetTitle_, &presets_, &advanced_, &tryVoice_})
        addAndMakeVisible(c);
    for (juce::Component* c : std::initializer_list<juce::Component*>{
             &modified_, &reset_, &learn_, &done_, &undo_, &retry_, &dismiss_, &failure_, &phase_, &sentence_,
             &progress_, &levelLabel_, &level_, &status_, &notes_, &learnListen_})
        addChildComponent(c);

    buildControls();
    updateVisibility();
    refresh();
}

void VoiceEditor::Content::buildControls() {
    auto& state = processor_.parameters();
    for (const auto& module : modules()) {
        headers_.push_back(std::make_unique<ModuleHeader>(module));
        addAndMakeVisible(*headers_.back());
        advancedTitles_.push_back(std::make_unique<TextBlock>(TextStyle::Caption, TextBlock::Ink::Secondary));
        advancedTitles_.back()->setText(utf8(module.name));
        addChildComponent(*advancedTitles_.back());
    }
    shownReductionDb_.assign(modules().size(), 0.0f);

    const auto labelFont = Theme::font(TextStyle::Body);
    for (const auto& spec : voice::paramSpecs()) {
        Control c;
        c.spec = &spec;
        const juce::String id(spec.id);
        c.module = moduleOf(id);
        const auto& module = modules()[c.module];
        c.moduleSwitch = id == juce::String(module.prefix) + "on";
        c.main = c.moduleSwitch || isMainControl(id);
        const auto name = utf8(spec.name);
        if (!c.moduleSwitch) {
            c.label = std::make_unique<TextBlock>(TextStyle::Body, TextBlock::Ink::Primary);
            c.label->setComponentID(id + ".label");
            c.label->setText(name);
            addChildComponent(*c.label);
        }
        if (spec.isBool) {
            c.toggle = std::make_unique<juce::ToggleButton>();
            c.toggle->setComponentID(id);
            c.toggle->setButtonText(c.moduleSwitch ? utf8(module.name) : utf8(module.name) + ": " + name);
            c.toggle->setMouseClickGrabsKeyboardFocus(false);
            if (c.moduleSwitch) c.toggle->setTooltip(utf8(module.tooltip));
            addChildComponent(*c.toggle);
            c.buttonAttachment =
                std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(state, id, *c.toggle);
        } else {
            c.slider = std::make_unique<juce::Slider>(juce::Slider::LinearHorizontal, juce::Slider::NoTextBox);
            auto& slider = *c.slider;
            slider.setComponentID(id);
            slider.setTitle(utf8(module.name) + ": " + name);
            slider.setScrollWheelEnabled(false);   // the editor scrolls with the trackpad: never a value by mistake
            slider.setMouseClickGrabsKeyboardFocus(false);
            auto shown = spec;   // as the slider shows it: the gate's range negated
            const bool negated = isNegatedReduction(id);
            if (negated) {
                shown.min = -spec.max;
                shown.max = -spec.min;
            }
            if (shown.min < 0.0f && shown.max > 0.0f) slider.getProperties().set(Theme::kFillFromProperty, 0.0);
            c.value = std::make_unique<TextBlock>(TextStyle::Body, TextBlock::Ink::Secondary,
                                                  juce::Justification::topRight);
            c.value->setComponentID(id + ".value");
            addChildComponent(slider);
            addChildComponent(*c.value);
            if (negated) {
                auto* parameter = state.getParameter(id);
                jassert(parameter != nullptr);
                c.negatedAttachment = std::make_unique<NegatedSliderAttachment>(*parameter, slider);
            } else {
                c.sliderAttachment =
                    std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(state, id, slider);
            }
            // After the attachment, which sets its own: the value in Italian units, for VoiceOver too, and no
            // double click to the parameter's default (it is not the preset's value).
            slider.textFromValueFunction = [shown](double v) { return formatVoiceValue(shown, static_cast<float>(v)); };
            slider.setDoubleClickReturnValue(false, 0.0);
            slider.onValueChange = [value = c.value.get(), sliderPtr = c.slider.get(), shown] {
                value->setText(formatVoiceValue(shown, static_cast<float>(sliderPtr->getValue())));
            };
            slider.onValueChange();
            labelWidth_ = std::max(labelWidth_, juce::GlyphArrangement::getStringWidthInt(labelFont, name));
        }
        controls_.push_back(std::move(c));
    }
    labelWidth_ = juce::jlimit(80, 150, labelWidth_ + 14);

    // Main controls in the spec's order, each module's switch first; then the rest (Avanzate) in
    // paramSpecs()'s order.
    std::stable_sort(controls_.begin(), controls_.end(), [](const Control& a, const Control& b) {
        if (a.module != b.module) return a.module < b.module;
        const auto rank = [](const Control& c) {
            if (c.moduleSwitch) return -1;
            const int order = mainOrder(modules()[c.module], c.spec->id);
            return order >= 0 ? order : 1000;
        };
        return rank(a) < rank(b);
    });
}

VoiceEditor::Content::Control* VoiceEditor::Content::find(const juce::String& id) {
    for (auto& c : controls_)
        if (id == c.spec->id) return &c;
    return nullptr;
}

const VoiceEditor::Content::Control* VoiceEditor::Content::find(const juce::String& id) const {
    for (const auto& c : controls_)
        if (id == c.spec->id) return &c;
    return nullptr;
}

bool VoiceEditor::Content::moduleOn(size_t module) const {
    const auto* c = find(juce::String(modules()[module].prefix) + "on");
    return c == nullptr || c->toggle == nullptr || c->toggle->getToggleState();
}

void VoiceEditor::Content::updateVisibility() {
    for (auto& c : controls_) {
        const bool shown = c.main || advancedOpen_;
        for (juce::Component* part : std::initializer_list<juce::Component*>{c.label.get(), c.value.get(), c.slider.get(),
                                                                              c.toggle.get()})
            if (part != nullptr) part->setVisible(shown);
    }
    for (auto& title : advancedTitles_) title->setVisible(advancedOpen_);
    advanced_.setToggleState(advancedOpen_, juce::dontSendNotification);
}

void VoiceEditor::Content::setAdvancedOpen(bool open) {
    if (open == advancedOpen_) {
        advanced_.setToggleState(open, juce::dontSendNotification);
        return;
    }
    advancedOpen_ = open;
    updateVisibility();
    updateDimming();
    layoutChanged();
    if (open && onReveal) {
        // The row, the first module's heading and its parameters, as much as the view holds.
        auto area = advanced_.getBounds().getUnion(advancedTitles_.front()->getBounds());
        for (const auto& c : controls_)
            if (c.module == 0 && !c.main && c.slider != nullptr) area = area.getUnion(c.slider->getBounds());
        onReveal(area);
    }
}

void VoiceEditor::Content::refresh() {
    // Obiettivo: the chosen preset; "(modificato)" and "Ripristina" while the user's offsets are in place.
    const auto preset = processor_.preset();
    const int selected = static_cast<int>(std::find(std::begin(kPresets), std::end(kPresets), preset) - std::begin(kPresets));
    if (selected != presets_.selected()) presets_.setOptions(presets_.options(), selected);
    const bool modified = processor_.isModified();
    const bool modifiedChanged = modified != modified_.isVisible();
    modified_.setVisible(modified);
    reset_.setVisible(modified);

    const bool learnChanged = updateLearn();
    tryVoice_.setListenShownElsewhere(learnListen_.isVisible());
    tryVoice_.refresh(processor_);
    updateMeters();
    updateDimming();
    if (learnChanged || modifiedChanged) layoutChanged();
}

bool VoiceEditor::Content::updateLearn() {
    const auto status = processor_.learnStatus();
    const auto view = viewOf(status.phase);
    const auto statusText =
        voiceStatusText(processor_.currentMeasures(), processor_.currentMicName(), juce::Time::getCurrentTime());

    juce::String phaseText;
    switch (view) {
    case LearnView::listening: phaseText = utf8("Resta in silenzio…"); break;
    case LearnView::reading: phaseText = "Leggi ad alta voce, con la voce di sempre:"; break;
    case LearnView::analyzing: phaseText = utf8("Analizzo la tua voce…"); break;
    case LearnView::idle:
    case LearnView::done:
    case LearnView::failed: break;
    }
    const auto notes = view == LearnView::done ? juce::StringArray(status.notes.data(), static_cast<int>(status.notes.size()))
                                                     .joinIntoString("\n")
                                               : juce::String();
    const auto failure = view == LearnView::failed ? status.message : juce::String();

    // Only a change of view or of a text moves the rows below; progress and level only repaint.
    // The before and after of the reading, once Learn is done.
    // Only that reading: a free take made from "Prova la tua voce" meanwhile is not Learn's before and after.
    if (view != view_) learnReading_ = view == LearnView::done ? processor_.recording() : nullptr;
    const bool listen = view == LearnView::done && learnReading_ != nullptr && processor_.recording() == learnReading_;
    const bool changed = !learnShown_ || view != view_ || phaseText != phase_.text() || statusText != status_.text() ||
                         notes != notes_.text() || failure != failure_.text() || listen != learnListen_.isVisible();
    learnShown_ = true;
    view_ = view;

    const bool listening = view == LearnView::listening || view == LearnView::reading || view == LearnView::analyzing;
    learn_.setButtonText(listening ? "Annulla" : "Impara la mia voce");
    // One capture at a time, and none while Voce gets no audio (the reason is said under Registra).
    const auto inactiveReason = processor_.inactiveReason();
    const bool recording = processor_.isRecording();
    const bool canLearn = inactiveReason.isEmpty() && !recording;
    learn_.setEnabled(listening || canLearn);
    retry_.setEnabled(canLearn);
    const auto blocked = !inactiveReason.isEmpty() ? inactiveReason
                         : recording               ? utf8("Prima ferma la registrazione")
                                                   : juce::String();
    learn_.setTooltip(listening ? juce::String()
                      : !blocked.isEmpty()
                          ? blocked
                          : utf8("Ripetilo se cambi microfono o se metti altri plugin prima di fixomic Voce."));
    retry_.setTooltip(blocked);
    learn_.setTitle(listening ? utf8("Annulla «Impara»") : juce::String("Impara la mia voce"));
    learn_.setVisible(view == LearnView::idle || listening);
    done_.setVisible(view == LearnView::done);
    undo_.setVisible(view == LearnView::done);
    retry_.setVisible(view == LearnView::failed);
    dismiss_.setVisible(view == LearnView::failed);

    failure_.setText(failure);
    failure_.setVisible(failure.isNotEmpty());
    phase_.setText(phaseText);
    phase_.setVisible(phaseText.isNotEmpty());
    sentence_.setVisible(view == LearnView::reading);
    progress_.setVisible(view == LearnView::listening || view == LearnView::reading);
    progress_.setFraction(status.progress);
    levelLabel_.setVisible(view == LearnView::reading);
    level_.setVisible(view == LearnView::reading);
    level_.setInk(StatusKind::Active, view == LearnView::reading);
    level_.setLevel(status.levelDb);
    status_.setText(statusText);
    status_.setVisible(view == LearnView::idle || view == LearnView::done || view == LearnView::failed);
    notes_.setText(notes);
    notes_.setVisible(notes.isNotEmpty());
    learnListen_.setVisible(listen);
    if (listen) learnListen_.refresh(processor_);
    return changed;
}

void VoiceEditor::Content::updateMeters() {
    const auto m = processor_.meters();
    // The meters keep the last block's values when the audio stops: unchanged for half a second means
    // nothing flows, and the indicators go quiet.
    const auto bits = [](float v) { return std::bit_cast<std::uint32_t>(v); };   // exactly the same reading
    const auto& was = lastMeters_;
    const bool same = bits(m.gateDb) == bits(was.gateDb) && m.gateOpen == was.gateOpen &&
                      bits(m.compDb) == bits(was.compDb) && bits(m.essDb) == bits(was.essDb) &&
                      bits(m.limDb) == bits(was.limDb) && bits(m.inputDb) == bits(was.inputDb) &&
                      bits(m.outputDb) == bits(was.outputDb);
    unchangedTicks_ = same ? std::min(unchangedTicks_ + 1, kStaleTicks) : 0;
    lastMeters_ = m;
    const bool live = unchangedTicks_ < kStaleTicks;

    const float reductions[] = {0.0f, 0.0f, -m.compDb, -m.essDb, -m.limDb};
    for (size_t i = 0; i < headers_.size(); ++i) {
        const float now = live && std::isfinite(reductions[i]) ? std::max(0.0f, reductions[i]) : 0.0f;
        shownReductionDb_[i] = std::max(now, shownReductionDb_[i] - kReductionFallDb);
        headers_[i]->setState(moduleOn(i), live && m.gateOpen, shownReductionDb_[i]);
    }
}

void VoiceEditor::Content::updateDimming() {
    // What a switched-off module (or the low cut) skips recedes as the panel's bypassed rows do, and
    // stays operable.
    const auto* lowCut = find("eq_hp_on");
    const bool lowCutOn = lowCut == nullptr || lowCut->toggle->getToggleState();
    for (auto& c : controls_) {
        if (c.moduleSwitch) continue;
        const bool dimmed = !moduleOn(c.module) || (juce::String(c.spec->id) == "eq_hp_hz" && !lowCutOn);
        for (juce::Component* part : std::initializer_list<juce::Component*>{c.label.get(), c.value.get(), c.slider.get(),
                                                                              c.toggle.get()})
            if (part != nullptr) part->setAlpha(dimmed ? 0.45f : 1.0f);
    }
}

void VoiceEditor::Content::stopPreview() {
    // The app's tick ends the playback too, up to 200 ms later: the first part of a take would pick it up.
    if (auto* preview = voice::preview()) preview->stop();
}

void VoiceEditor::Content::layoutChanged() {
    resized();
    repaint();
    if (onLayoutChanged) onLayoutChanged();
}

VoiceEditor::Content::Layout VoiceEditor::Content::layOut(int width) const {
    Layout l;
    const int x = kPad;
    const int content = width - 2 * kPad;
    int y = kTop;
    // Bounds for resized() to apply (layOut() itself changes nothing).
    const auto place = [&l](const juce::Component& c, juce::Rectangle<int> r) {
        l.bounds.emplace_back(const_cast<juce::Component*>(&c), r);
    };
    const auto separator = [&] {
        y += kGroupGap;
        l.separators.push_back(y);
        y += 1 + kGroupGap;
    };
    const auto text = [&](const TextBlock& block, int gapBefore) {
        y += gapBefore;
        const int h = block.heightForWidth(content);
        place(block, {x, y, content, h});
        y += h;
    };
    const auto row = [&](const Control& c) {
        if (c.slider != nullptr) {
            const int trackX = x + labelWidth_;
            const int trackWidth = content - labelWidth_ - 8 - kValueWidth;
            place(*c.label, {x, y + kTextNudge, labelWidth_ - 8, kRowHeight - kTextNudge});
            place(*c.slider, {trackX - Theme::kSliderThumbRadius, y, trackWidth + 2 * Theme::kSliderThumbRadius, kRowHeight});
            place(*c.value, {x + content - kValueWidth, y + kTextNudge, kValueWidth, kRowHeight - kTextNudge});
        } else {
            place(*c.label, {x, y + kTextNudge, content - kSwitchWidth - 8, kRowHeight - kTextNudge});
            place(*c.toggle, {x + content - kSwitchWidth, y, kSwitchWidth, kSwitchHeight});
        }
        y += kRowHeight;
    };

    // Obiettivo, with "(modificato)" after it and "Ripristina" at the right while modified.
    const int titleWidth = juce::GlyphArrangement::getStringWidthInt(Theme::font(TextStyle::BodyStrong), presetTitle_.text()) + 2;
    place(presetTitle_, {x, y, titleWidth, 18});
    if (modified_.isVisible()) {
        const int resetWidth = Theme::flatButtonWidth(reset_);
        place(reset_, {x + content + Theme::kFlatTextInset - resetWidth, y - 3, resetWidth, kButtonHeight});
        place(modified_, {x + titleWidth + 4, y, content - titleWidth - 4 - resetWidth, 18});
    }
    y += 18 + 4;
    const int presetsHeight = presets_.heightForWidth(content);
    place(presets_, {x, y, content, presetsHeight});
    y += presetsHeight;
    separator();

    // "Impara": the before and after of a result, one row of buttons, then what it says.
    if (learnListen_.isVisible()) {
        const int h = learnListen_.heightForWidth(content);
        place(learnListen_, {x, y, content, h});
        y += h + 10;
    }
    int left = x;
    for (const auto* button : {&learn_, &done_, &undo_, &retry_, &dismiss_}) {
        if (!button->isVisible()) continue;
        const int w = Theme::pushButtonWidth(button->getButtonText());
        place(*button, {left, y, w, kButtonHeight});
        left += w + kButtonGap;
    }
    y += kButtonHeight;
    if (failure_.isVisible()) text(failure_, 8);
    if (phase_.isVisible()) text(phase_, 10);
    if (sentence_.isVisible()) text(sentence_, 4);
    if (progress_.isVisible()) {
        y += 10;
        place(progress_, {x, y, content, 8});
        y += 8;
    }
    if (level_.isVisible()) {
        y += 8;
        place(levelLabel_, {x, y + 2, kLevelLabelWidth, 18});
        place(level_, {x + kLevelLabelWidth, y, content - kLevelLabelWidth, 20});
        y += 20;
    }
    if (status_.isVisible()) text(status_, 6);
    if (notes_.isVisible()) text(notes_, 6);

    // "Prova la tua voce".
    separator();
    const int tryHeight = tryVoice_.heightForWidth(content);
    place(tryVoice_, {x, y, content, tryHeight});
    y += tryHeight;

    // The five modules.
    for (size_t m = 0; m < modules().size(); ++m) {
        separator();
        place(*headers_[m], {x, y, content - kSwitchWidth - 8, kSwitchHeight});
        for (const auto& c : controls_) {
            if (c.module != m) continue;
            if (c.moduleSwitch) {
                place(*c.toggle, {x + content - kSwitchWidth, y, kSwitchWidth, kSwitchHeight});
                y += kSwitchHeight;
                continue;
            }
            if (c.main) row(c);
        }
    }
    separator();
    y -= kGroupGap - 4;   // the flat button carries its own padding

    // Avanzate: every other parameter, under its module's name.
    place(advanced_, {x - Theme::kFlatTextInset, y, advanced_.preferredWidth(), kFlatHeight});
    y += kFlatHeight;
    if (advancedOpen_) {
        for (size_t m = 0; m < modules().size(); ++m) {
            y += m == 0 ? 6 : 14;
            place(*advancedTitles_[m], {x, y, content, 16});
            y += 16 + 2;
            for (const auto& c : controls_)
                if (c.module == m && !c.main) row(c);
        }
        y += 6;
    }
    y += 6;   // under the flat row's own padding: as far from the text as the first line is from the top
    l.height = y;
    return l;
}

int VoiceEditor::Content::heightForWidth(int width) const { return layOut(width).height; }

void VoiceEditor::Content::resized() {
    const auto l = layOut(getWidth());
    for (const auto& [component, bounds] : l.bounds) component->setBounds(bounds);
    separators_ = l.separators;
}

void VoiceEditor::Content::paint(juce::Graphics& g) {
    const auto& p = Theme::palette(*this);
    g.setColour(p.separator);
    for (const int y : separators_)
        g.fillRect(juce::Rectangle<float>(static_cast<float>(kPad), static_cast<float>(y),
                                          static_cast<float>(getWidth() - 2 * kPad), 1.0f));
}

// ---- VoiceEditor ------------------------------------------------------------------------------------

// Tells the editor when it starts or stops being on screen (its own visibility, a parent's: the plugin
// window shown or hidden, or its place in the hierarchy) and when it moves inside its window.
class VoiceEditor::ShowingWatcher final : public juce::ComponentMovementWatcher {
public:
    explicit ShowingWatcher(VoiceEditor& editor) : juce::ComponentMovementWatcher(&editor), editor_(editor) {}
    void componentMovedOrResized(bool wasMoved, bool) override {
        if (wasMoved) editor_.fitSize();   // its top on the display moved
    }
    void componentPeerChanged() override { editor_.showingChanged(); }
    void componentVisibilityChanged() override { editor_.showingChanged(); }

private:
    VoiceEditor& editor_;
};

namespace {

// Before the editor has a window: the tallest it should be on the display under the mouse (the one
// whose menu bar the panel hangs from); 0 when there is no display.
int displayMaximumHeight() {
    const auto& displays = juce::Desktop::getInstance().getDisplays();
    const auto* display = displays.getDisplayForPoint(juce::Desktop::getInstance().getMainMouseSource().getScreenPosition());
    if (display == nullptr) display = displays.getPrimaryDisplay();
    return display != nullptr
               ? std::max(0, display->userBounds.getSmallestIntegerContainer().getHeight() - kWindowChrome)
               : 0;
}

} // namespace

VoiceEditor::VoiceEditor(voice::VoiceProcessor& voice)
    : juce::AudioProcessorEditor(voice), processor_(voice), tooltips_(this, 600) {
    setTitle("fixomic Voce");
    setOpaque(true);
    content_ = std::make_unique<Content>(processor_);
    content_->onLayoutChanged = [this] { fitSize(); };
    content_->onReveal = [this](juce::Rectangle<int> area) { scrollIntoView(area); };
    viewport_.setViewedComponent(content_.get(), false);
    // A longer editor scrolls with the trackpad, its scrollbar saying there is more (fitSize() narrows
    // the content to make room for it).
    viewport_.setScrollBarsShown(true, false, true, false);
    viewport_.setWantsKeyboardFocus(false);
    addAndMakeVisible(viewport_);
    fitSize();
    watcher_ = std::make_unique<ShowingWatcher>(*this);
    juce::Desktop::getInstance().addFocusChangeListener(this);
}

VoiceEditor::~VoiceEditor() {
    juce::Desktop::getInstance().removeFocusChangeListener(this);
    if (auto* window = window_.getComponent()) window->removeComponentListener(this);
    stopTimer();
    watcher_.reset();
}

void VoiceEditor::refresh() { content_->refresh(); }

void VoiceEditor::setMaximumHeight(int height) {
    fixedMaximumHeight_ = std::max(0, height);
    fitSize();
}

int VoiceEditor::maximumHeight() const {
    if (fixedMaximumHeight_ > 0) return fixedMaximumHeight_;
    // In its window: down to the bottom of the usable area of the display the window is on, from where
    // the editor's top is (under the title bar).
    if (auto* window = window_.getComponent()) {
        if (const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect(window->getScreenBounds())) {
            const auto user = display->userBounds.getSmallestIntegerContainer();
            return std::max(kMinimumHeight, user.getBottom() - kBottomMargin - std::max(getScreenY(), user.getY()));
        }
    }
    return displayMaximumHeight();
}

int VoiceEditor::contentHeight() const { return content_->getHeight(); }

void VoiceEditor::setAdvancedOpen(bool open) { content_->setAdvancedOpen(open); }
bool VoiceEditor::isAdvancedOpen() const { return content_->advancedOpen(); }
bool VoiceEditor::isRefreshing() const { return isTimerRunning(); }

void VoiceEditor::fitSize() {
    const int maximum = maximumHeight();
    int full = content_->heightForWidth(kWidth);
    int width = kWidth;
    if (maximum > 0 && full > maximum) {   // it scrolls: room for the scrollbar
        width = kWidth - viewport_.getScrollBarThickness();
        full = content_->heightForWidth(width);
    }
    content_->setSize(width, full);
    const int height = maximum > 0 ? std::min(full, maximum) : full;
    if (getWidth() != kWidth || getHeight() != height) setSize(kWidth, height);   // the window follows
}

void VoiceEditor::scrollIntoView(juce::Rectangle<int> area) {
    // As the panel: the least scroll that shows the area, its top first when it is taller than the view.
    const auto view = viewport_.getViewArea();
    if (view.contains(area)) return;
    viewport_.setViewPosition(0, std::min(area.getY(), std::max(view.getY(), area.getBottom() - view.getHeight())));
}

void VoiceEditor::resized() { viewport_.setBounds(getLocalBounds()); }

void VoiceEditor::paint(juce::Graphics& g) { g.fillAll(Theme::palette(*this).background); }

void VoiceEditor::lookAndFeelChanged() { repaint(); }

void VoiceEditor::parentHierarchyChanged() {
    juce::AudioProcessorEditor::parentHierarchyChanged();
    // The window it is in: its moves change how tall the editor can be.
    auto* window = getTopLevelComponent();
    if (window == this) window = nullptr;
    if (window != window_.getComponent()) {
        if (auto* previous = window_.getComponent()) previous->removeComponentListener(this);
        window_ = window;
        if (window != nullptr) window->addComponentListener(this);
    }
    fitSize();
}

void VoiceEditor::componentMovedOrResized(juce::Component& component, bool wasMoved, bool) {
    if (wasMoved && &component == window_.getComponent()) fitSize();
}

void VoiceEditor::globalFocusChanged(juce::Component* focused) {
    // Keyboard focus (Tab) on a control below the fold brings it into view.
    if (focused == nullptr || !content_->isParentOf(focused)) return;
    scrollIntoView(content_->getLocalArea(focused->getParentComponent(), focused->getBounds()).expanded(0, 8));
}

void VoiceEditor::showingChanged() {
    if (isShowing()) {
        refresh();
        if (!isTimerRunning()) startTimerHz(kRefreshHz);
    } else {
        stopTimer();
    }
}

void VoiceEditor::timerCallback() { refresh(); }

juce::AudioProcessorEditor* createVoiceEditor(voice::VoiceProcessor& voice) { return new VoiceEditor(voice); }

} // namespace fixomic::ui
