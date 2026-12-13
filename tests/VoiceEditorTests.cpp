#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_audio_processors/juce_audio_processors.h>

#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <functional>
#include <ostream>
#include <set>
#include <vector>

#include "app/AppController.h"
#include "plugins/PluginWindows.h"
#include "support/PostAppActivation.h"
#include "support/VoiceSignals.h"
#include "ui/Snapshot.h"
#include "ui/StatusModel.h"
#include "ui/VoiceEditor.h"
#include "ui/VoiceListen.h"
#include "voice/Preview.h"
#include "voice/PreviewSink.h"
#include "voice/VoiceProcessor.h"

using fixomic::AppController;
using namespace fixomic::ui;
using namespace fixomic::voice;

// fixomic Voce's editor, built on a real VoiceProcessor and looked at the way a user would: what is
// visible, what the buttons say, what a click changes. It is rendered offscreen (no window) except
// where a test says so; refresh() stands in for the 30 Hz timer, which runs only on screen.

namespace {

juce::String utf8(const char* text) { return juce::String::fromUTF8(text); }

std::unique_ptr<VoiceProcessor> makeProcessor() {
    auto p = std::make_unique<VoiceProcessor>();
    p->setPlayConfigDetails(1, 1, 48000.0, 480);
    p->prepareToPlay(48000.0, 480);
    return p;
}

// Services the main run loop (JUCE's message queue on macOS) until `done` or `ms` passed.
bool pumpUntil(const std::function<bool()>& done, int ms = 2000) {
    const auto end = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(ms);
    while (!done() && juce::Time::getMillisecondCounter() < end) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
    return done();
}

template <typename T>
T* findChild(juce::Component& root, const std::function<bool(T&)>& matches) {
    for (auto* child : root.getChildren()) {
        if (auto* typed = dynamic_cast<T*>(child); typed != nullptr && matches(*typed)) return typed;
        if (auto* found = findChild<T>(*child, matches)) return found;
    }
    return nullptr;
}

template <typename T>
void collect(juce::Component& root, std::vector<T*>& out) {
    for (auto* child : root.getChildren()) {
        if (auto* typed = dynamic_cast<T*>(child)) out.push_back(typed);
        collect<T>(*child, out);
    }
}

// Visible in the editor: the component and each of its parents below the editor are visible (the
// editor itself is offscreen here, never made visible).
bool shownIn(const juce::Component& editor, const juce::Component& component) {
    for (const auto* c = &component; c != nullptr; c = c->getParentComponent()) {
        if (c == &editor) return true;
        if (!c->isVisible()) return false;
    }
    return false;
}

// The control (slider or switch) of a parameter.
juce::Component* control(juce::Component& editor, const juce::String& id) {
    return findChild<juce::Component>(editor, [&](juce::Component& c) { return c.getComponentID() == id; });
}

// The value shown at the right of a parameter's slider.
juce::String valueText(juce::Component& editor, const juce::String& id) {
    auto* value = findChild<TextBlock>(editor, [&](TextBlock& t) { return t.getComponentID() == id + ".value"; });
    return value != nullptr ? value->text() : juce::String("<none>");
}

// The label at the left of a parameter's row.
juce::String labelText(juce::Component& editor, const juce::String& id) {
    auto* label = findChild<TextBlock>(editor, [&](TextBlock& t) { return t.getComponentID() == id + ".label"; });
    return label != nullptr ? label->text() : juce::String("<none>");
}

// A mouse drag across a slider, from one x to another (slider coordinates, middle of its height).
void drag(juce::Slider& slider, float fromX, float toX) {
    const auto source = juce::Desktop::getInstance().getMainMouseSource();
    const float y = static_cast<float>(slider.getHeight()) / 2.0f;
    const auto now = juce::Time::getCurrentTime();
    const auto event = [&](float x, bool dragged) {
        return juce::MouseEvent(source, {x, y}, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1.0f, 0.0f,
                                0.0f, 0.0f, 0.0f, &slider, &slider, now, {fromX, y}, now, 1, dragged);
    };
    slider.mouseDown(event(fromX, false));
    slider.mouseDrag(event((fromX + toX) / 2.0f, true));
    slider.mouseDrag(event(toX, true));
    slider.mouseUp(event(toX, true));
}

// Counts the gestures the host would see for one parameter.
struct GestureCounter final : juce::AudioProcessorListener {
    explicit GestureCounter(int index) : index_(index) {}
    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
    void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails&) override {}
    void audioProcessorParameterChangeGestureBegin(juce::AudioProcessor*, int index) override {
        if (index == index_) ++begins;
    }
    void audioProcessorParameterChangeGestureEnd(juce::AudioProcessor*, int index) override {
        if (index == index_) ++ends;
    }
    int begins = 0, ends = 0;

private:
    int index_;
};

juce::Viewport& viewportOf(juce::Component& editor) {
    auto* viewport = findChild<juce::Viewport>(editor, [](juce::Viewport&) { return true; });
    REQUIRE(viewport != nullptr);
    return *viewport;
}

// A button the user can see, by its text.
juce::Button* visibleButton(juce::Component& editor, const juce::String& text) {
    return findChild<juce::Button>(
        editor, [&](juce::Button& b) { return b.getButtonText() == text && shownIn(editor, b); });
}

// Some visible text in the editor contains `text`.
bool shows(juce::Component& editor, const juce::String& text) {
    return findChild<TextBlock>(editor, [&](TextBlock& t) { return t.text().contains(text) && shownIn(editor, t); }) !=
           nullptr;
}

// What the editor does: a gesture around a value change.
void userSet(VoiceProcessor& p, const char* id, float value) {
    auto* parameter = p.parameters().getParameter(id);
    REQUIRE(parameter != nullptr);
    parameter->beginChangeGesture();
    parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
    parameter->endChangeGesture();
}

void load(VoiceProcessor& p, const juce::String& xml) {
    const auto utf8Text = xml.toStdString();
    p.setStateInformation(utf8Text.data(), static_cast<int>(utf8Text.size()));
}

// A saved state with measures for one microphone, learned at `when`.
juce::String stateWithMeasures(const juce::String& uid, const juce::String& name, juce::Time when) {
    return "<FixomicVoce version=\"1\" preset=\"clear-call\"><Measures><Mic uid=\"" + uid +
           "\" channel=\"0\" name=\"" + name + "\" time=\"" + juce::String(when.toMilliseconds()) +
           "\" noise=\"-62\" speech=\"-30\" peak=\"-9\" sib=\"-10\" sibFrac=\"0.1\" body=\"0\" mud=\"0\" "
           "presence=\"0\" air=\"0\" speechSeconds=\"8\"/></Measures></FixomicVoce>";
}

// What Learn hears: 3 s of room noise, 10 s of reading, then half a second more of noise.
std::vector<float> learnInput() {
    constexpr double fs = 48000.0;
    const auto samplesFor = [](double seconds) { return static_cast<int>(std::lround(seconds * fs)); };
    auto input = fixomic::test::pinkNoise(samplesFor(3.0), -60.0f, 11, fs);
    fixomic::test::Reading options;
    const auto speech = fixomic::test::reading(samplesFor(10.0), options);
    const auto tail = fixomic::test::pinkNoise(samplesFor(0.5), -60.0f, 12, fs);
    input.insert(input.end(), speech.begin(), speech.end());
    input.insert(input.end(), tail.begin(), tail.end());
    return input;
}

// Plays input[from, to) through the processor in blocks, as the audio thread would.
void feed(VoiceProcessor& p, const std::vector<float>& input, size_t from, size_t to) {
    constexpr int block = 480;
    juce::AudioBuffer<float> buffer(1, block);
    juce::MidiBuffer midi;
    for (size_t position = from; position < to; position += block) {
        const int n = static_cast<int>(std::min<size_t>(block, to - position));
        std::copy_n(input.begin() + static_cast<std::ptrdiff_t>(position), n, buffer.getWritePointer(0));
        juce::AudioBuffer<float> view(buffer.getArrayOfWritePointers(), 1, n);
        p.processBlock(view, midi);
    }
}

const juce::String kLearnTooltip =
    utf8("Ripetilo se cambi microfono o se metti altri plugin prima di fixomic Voce.");
const juce::String kSentence =
    utf8("Sei sassi sul sentiero, sotto il sole di settembre: Paolo prende il treno per Pisa, Chiara canta "
         "piano e tutti aspettano la sera.");

// The controls in view before "Avanzate" opens (spec section 5), each module's switch included.
const std::set<juce::String> kMainIds = {
    "gate_on",           "gate_open_db", "gate_range_db",  "eq_on",        "eq_hp_on",
    "eq_hp_hz",          "eq_body_db",   "eq_mud_db",      "eq_presence_db", "eq_air_db",
    "comp_on",           "comp_threshold_db", "comp_ratio", "comp_makeup_db", "ess_on",
    "ess_threshold_db",  "ess_hz",       "ess_max_reduction_db", "lim_on", "lim_ceiling_db"};

} // namespace

// ---- text -------------------------------------------------------------------------------------------

TEST_CASE("Parameter values read in Italian units", "[gui][voice]") {
    const auto value = [](const char* id, float v) {
        const auto* spec = findParamSpec(id);
        REQUIRE(spec != nullptr);
        return formatVoiceValue(*spec, v);
    };
    CHECK(value("gate_open_db", -45.0f) == utf8("−45 dB"));
    CHECK(value("gate_open_db", -44.96f) == utf8("−45 dB"));   // rounded to the step
    CHECK(value("gate_range_db", -15.0f) == utf8("−15 dB"));
    CHECK(value("eq_presence_db", 2.5f) == "+2,5 dB");             // both signs in the range: a plus
    CHECK(value("eq_mud_db", -2.0f) == utf8("−2 dB"));
    CHECK(value("eq_body_db", 0.0f) == "0 dB");
    CHECK(value("eq_body_db", -0.01f) == "0 dB");                  // no "−0"
    CHECK(value("comp_makeup_db", 6.0f) == "+6 dB");
    CHECK(value("ess_max_reduction_db", 8.0f) == "8 dB");          // a range of amounts: no plus
    CHECK(value("comp_knee_db", 6.5f) == "6,5 dB");
    CHECK(value("comp_ratio", 3.0f) == "3:1");
    CHECK(value("comp_ratio", 2.5f) == "2,5:1");
    CHECK(value("eq_hp_hz", 90.0f) == "90 Hz");
    CHECK(value("ess_hz", 5500.0f) == "5,5 kHz");
    CHECK(value("eq_air_hz", 10000.0f) == "10 kHz");
    CHECK(value("eq_presence_hz", 1510.0f) == "1,51 kHz");
    CHECK(value("comp_release_ms", 120.0f) == "120 ms");
    CHECK(value("gate_attack_ms", 0.5f) == "0,5 ms");
    CHECK(value("comp_attack_ms", 8.0f) == "8 ms");
    CHECK(value("eq_presence_q", 0.9f) == "0,9");
    CHECK(value("eq_mud_q", 1.25f) == "1,25");
    CHECK(value("lim_ceiling_db", -1.0f) == utf8("−1 dB"));
    CHECK(value("gate_on", 1.0f) == "Attivo");
    CHECK(value("eq_hp_on", 0.0f) == "Spento");
}

TEST_CASE("The status row says whether Learn has tuned this microphone, and when", "[gui][voice]") {
    const juce::Time now(2026, 11, 20, 12, 0);   // 20 December 2026 (months count from 0)
    CHECK(formatLearnDate(juce::Time(2026, 11, 7, 18, 30), now) == "7 dic");
    CHECK(formatLearnDate(juce::Time(2026, 0, 31, 9, 0), now) == "31 gen");
    CHECK(formatLearnDate(juce::Time(2025, 7, 15, 9, 0), now) == "15 ago 2025");

    CHECK(voiceStatusText(std::nullopt, "Microfono esterno", now) == "Non ancora regolato su questo microfono");
    Measures m;
    m.when = juce::Time(2026, 11, 7, 18, 30);
    CHECK(voiceStatusText(m, "Microfono esterno", now) ==
          utf8("Regolato sulla tua voce · Microfono esterno · 7 dic"));
    CHECK(voiceStatusText(m, "", now) == utf8("Regolato sulla tua voce · 7 dic"));
}

// ---- editor -----------------------------------------------------------------------------------------

TEST_CASE("VoiceEditor shows the preset and switches it", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    VoiceEditor editor(*p);
    editor.refresh();
    CHECK(editor.getWidth() == VoiceEditor::kWidth);

    auto* presets = findChild<SegmentedControl>(editor, [](SegmentedControl&) { return true; });
    REQUIRE(presets != nullptr);
    REQUIRE(shownIn(editor, *presets));
    const PresetId ids[] = {PresetId::clearCall, PresetId::warmFull, PresetId::noisyRoom, PresetId::natural};
    REQUIRE(presets->options().size() == 4);
    for (int i = 0; i < 4; ++i) CHECK(presets->options()[i] == presetName(ids[i]));
    CHECK(presets->selected() == 0);
    // The four names on one line, each segment wide enough for its name.
    CHECK(presets->getHeight() == SegmentedControl::kSegmentHeight);
    for (int i = 0; i < 4; ++i) {
        auto* segment = presets->segment(i);
        INFO(presets->options()[i]);
        CHECK(segment->getWidth() >= juce::GlyphArrangement::getStringWidthInt(Theme::font(TextStyle::Caption),
                                                                                presets->options()[i]) + 8);
    }
    CHECK_FALSE(shows(editor, "(modificato)"));
    CHECK(visibleButton(editor, "Ripristina") == nullptr);

    // A click on "Stanza rumorosa" chooses it.
    presets->segment(2)->triggerClick();
    REQUIRE(pumpUntil([&] { return p->preset() == PresetId::noisyRoom; }));
    editor.refresh();
    CHECK(presets->selected() == 2);

    // A control moved by the user goes through the parameters: the preset shows it was modified...
    auto* presence = dynamic_cast<juce::Slider*>(control(editor, "eq_presence_db"));
    REQUIRE(presence != nullptr);
    presence->setValue(-3.0, juce::sendNotificationSync);
    CHECK(p->isModified());
    CHECK(p->parameters().getRawParameterValue("eq_presence_db")->load() == Catch::Approx(-3.0f).margin(1e-4));
    CHECK(valueText(editor, "eq_presence_db") == utf8("\u22123 dB"));
    editor.refresh();
    CHECK(shows(editor, "(modificato)"));
    auto* reset = visibleButton(editor, "Ripristina");
    REQUIRE(reset != nullptr);

    SECTION("Ripristina puts the preset's values back") {
        reset->onClick();
        CHECK_FALSE(p->isModified());
        CHECK(p->preset() == PresetId::noisyRoom);
        editor.refresh();
        CHECK_FALSE(shows(editor, "(modificato)"));
        CHECK(visibleButton(editor, "Ripristina") == nullptr);
        CHECK(valueText(editor, "eq_presence_db") == "+2 dB");
    }
    SECTION("so does choosing the same preset again") {
        presets->segment(2)->triggerClick();
        REQUIRE(pumpUntil([&] { return !p->isModified(); }));
        editor.refresh();
        CHECK_FALSE(shows(editor, "(modificato)"));
    }
    SECTION("a preset set elsewhere (a state load, the host) shows at the next refresh") {
        p->setPreset(PresetId::natural);
        editor.refresh();
        CHECK(presets->selected() == 3);
        CHECK_FALSE(shows(editor, "(modificato)"));
    }
}

TEST_CASE("VoiceEditor shows the main controls only until Avanzate is open", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    VoiceEditor editor(*p);
    editor.setMaximumHeight(10000);
    editor.refresh();
    REQUIRE_FALSE(editor.isAdvancedOpen());

    for (const auto& spec : paramSpecs()) {
        INFO(spec.id);
        auto* c = control(editor, spec.id);
        REQUIRE(c != nullptr);
        if (spec.isBool)
            CHECK(dynamic_cast<juce::ToggleButton*>(c) != nullptr);
        else
            CHECK(dynamic_cast<juce::Slider*>(c) != nullptr);
        CHECK(shownIn(editor, *c) == (kMainIds.count(spec.id) == 1));
    }
    // Values in units, as the preset (no measures yet) sets them.
    CHECK(valueText(editor, "gate_open_db") == utf8("−45 dB"));
    CHECK(valueText(editor, "comp_ratio") == "3:1");
    CHECK(valueText(editor, "ess_hz") == "5,5 kHz");
    CHECK(valueText(editor, "eq_presence_db") == "+2,5 dB");
    CHECK(valueText(editor, "lim_ceiling_db") == utf8("−1 dB"));
    // The labels are the parameters' names.
    CHECK(shows(editor, "Soglia"));
    CHECK(shows(editor, "Frequenza taglio"));
    CHECK_FALSE(shows(editor, "Isteresi"));
    // A double click does not jump to the parameter's default (which is not the preset's value).
    std::vector<juce::Slider*> sliders;
    collect(editor, sliders);
    const auto floats = std::count_if(paramSpecs().begin(), paramSpecs().end(), [](const ParamSpec& spec) { return !spec.isBool; });
    REQUIRE(sliders.size() == static_cast<size_t>(floats));
    for (auto* slider : sliders) {
        INFO(slider->getComponentID());
        CHECK_FALSE(slider->isDoubleClickReturnEnabled());
    }
    const int closedHeight = editor.getHeight();
    CHECK(closedHeight == editor.contentHeight());
    CHECK(closedHeight <= 860);   // taller than a 13" laptop's screen: the content scrolls then (see fitSize)

    auto* advanced = visibleButton(editor, "Avanzate");
    REQUIRE(advanced != nullptr);
    advanced->triggerClick();
    REQUIRE(pumpUntil([&] { return editor.isAdvancedOpen(); }));
    for (const auto& spec : paramSpecs()) {
        INFO(spec.id);
        CHECK(shownIn(editor, *control(editor, spec.id)));
    }
    CHECK(shows(editor, "Isteresi"));
    CHECK(valueText(editor, "eq_presence_q") == "0,9");
    CHECK(valueText(editor, "comp_release_ms") == "120 ms");
    CHECK(editor.getHeight() > closedHeight);   // the window grows with it

    editor.setAdvancedOpen(false);
    CHECK(editor.getHeight() == closedHeight);
    CHECK_FALSE(shownIn(editor, *control(editor, "gate_hysteresis_db")));
}

TEST_CASE("VoiceEditor reads every reduction as an amount that grows to the right", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    VoiceEditor editor(*p);
    editor.setMaximumHeight(10000);
    editor.refresh();
    auto& range = *p->parameters().getRawParameterValue("gate_range_db");
    REQUIRE(range.load() == Catch::Approx(-15.0f));

    // The gate's range is a gain (-80..-3 dB); the editor shows what it takes off, 3..80 dB.
    auto* gate = dynamic_cast<juce::Slider*>(control(editor, "gate_range_db"));
    REQUIRE(gate != nullptr);
    CHECK(labelText(editor, "gate_range_db") == "Riduzione");
    CHECK(valueText(editor, "gate_range_db") == "15 dB");
    CHECK(gate->getMinimum() == Catch::Approx(3.0));
    CHECK(gate->getMaximum() == Catch::Approx(80.0));
    CHECK(gate->getValue() == Catch::Approx(15.0));
    CHECK(gate->getTextFromValue(gate->getValue()) == "15 dB");   // what VoiceOver reads
    // The de-esser's is an amount already, named as the spec names it.
    CHECK(labelText(editor, "ess_max_reduction_db") == "Riduzione massima");
    CHECK(valueText(editor, "ess_max_reduction_db") == "8 dB");

    SECTION("to the right takes more off") {
        gate->setValue(20.0, juce::sendNotificationSync);
        CHECK(range.load() == Catch::Approx(-20.0f));
        CHECK(valueText(editor, "gate_range_db") == "20 dB");
        CHECK(p->isModified());
    }
    SECTION("a drag is the user's gesture: an offset on the preset") {
        GestureCounter gestures(p->parameters().getParameter("gate_range_db")->getParameterIndex());
        p->addListener(&gestures);
        const float from = static_cast<float>(gate->getPositionOfValue(15.0));
        drag(*gate, from, from + 40.0f);
        p->removeListener(&gestures);
        CHECK(range.load() < -15.5f);
        CHECK(gestures.begins == 1);
        CHECK(gestures.ends == 1);
        CHECK(p->isModified());
    }
    SECTION("a value set elsewhere (a preset) moves the slider") {
        userSet(*p, "gate_range_db", -30.0f);
        CHECK(gate->getValue() == Catch::Approx(30.0));
        CHECK(valueText(editor, "gate_range_db") == "30 dB");
    }
}

TEST_CASE("VoiceEditor stops growing at its maximum height and scrolls instead", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    VoiceEditor editor(*p);
    editor.setMaximumHeight(400);
    editor.refresh();
    CHECK(editor.getHeight() == 400);
    CHECK(editor.contentHeight() > 400);
    auto& viewport = viewportOf(editor);
    CHECK(viewport.getViewedComponent()->getHeight() == editor.contentHeight());
    CHECK(viewport.canScrollVertically());
    // A scrollbar says there is more, and the content makes room for it (nothing hides under it).
    CHECK(viewport.getVerticalScrollBar().isVisible());
    CHECK_FALSE(viewport.getHorizontalScrollBar().isVisible());
    CHECK(viewport.getViewedComponent()->getWidth() <= viewport.getMaximumVisibleWidth());

    editor.setMaximumHeight(10000);
    CHECK(editor.getHeight() == editor.contentHeight());
    CHECK_FALSE(viewport.getVerticalScrollBar().isVisible());
    CHECK(viewport.getViewedComponent()->getWidth() == VoiceEditor::kWidth);
}

TEST_CASE("VoiceEditor scrolls Avanzate and the focused control into view", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    VoiceEditor editor(*p);
    editor.setMaximumHeight(420);
    editor.refresh();
    auto& viewport = viewportOf(editor);
    REQUIRE(viewport.getViewPositionY() == 0);

    SECTION("Avanzate: its first heading comes into view") {
        auto* advanced = findChild<juce::Button>(editor, [](juce::Button& b) { return b.getButtonText() == "Avanzate"; });
        REQUIRE(advanced != nullptr);
        advanced->triggerClick();
        REQUIRE(pumpUntil([&] { return editor.isAdvancedOpen(); }));
        // The first heading under it is the gate's (Caption, the module's name).
        auto* heading = findChild<TextBlock>(editor, [&](TextBlock& t) { return t.text() == "Gate" && shownIn(editor, t); });
        REQUIRE(heading != nullptr);
        CHECK(viewport.getViewPositionY() > 0);
        CHECK(viewport.getViewArea().contains(heading->getBounds()));
        CHECK(viewport.getViewArea().contains(advanced->getBounds()));
    }
    SECTION("keyboard focus on a control below the fold") {
        auto* ceiling = control(editor, "lim_ceiling_db");
        REQUIRE(ceiling != nullptr);
        REQUIRE_FALSE(viewport.getViewArea().contains(ceiling->getBounds()));
        juce::FocusChangeListener& focus = editor;
        focus.globalFocusChanged(ceiling);
        CHECK(viewport.getViewArea().contains(ceiling->getBounds()));
        // Focus elsewhere (another window) leaves the editor where it is.
        const int position = viewport.getViewPositionY();
        juce::Component elsewhere;
        focus.globalFocusChanged(&elsewhere);
        focus.globalFocusChanged(nullptr);
        CHECK(viewport.getViewPositionY() == position);
    }
}

TEST_CASE("VoiceEditor stops at the bottom of the display its window is on", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    VoiceEditor editor(*p);
    editor.setAdvancedOpen(true);   // taller than any display
    const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
    REQUIRE(display != nullptr);
    const auto user = display->userBounds.getSmallestIntegerContainer();
    REQUIRE(user.getHeight() > 600);

    // A stand-in for the plugin window: the editor under a 28 pt title bar, near the top of the display.
    juce::Component window;
    window.setBounds(user.getX() + 40, user.getY() + 100, VoiceEditor::kWidth, 200);
    window.addChildComponent(editor);
    editor.setTopLeftPosition(0, 28);
    const auto expected = [&] { return user.getBottom() - 8 - editor.getScreenY(); };
    CHECK(editor.getHeight() == expected());
    CHECK(editor.getHeight() < editor.contentHeight());

    // The window moves down: the editor gets shorter, so its bottom stays on the display.
    window.setTopLeftPosition(user.getX() + 40, user.getY() + 300);
    CHECK(editor.getHeight() == expected());
    window.setTopLeftPosition(user.getX() + 40, user.getY() + 50);
    CHECK(editor.getHeight() == expected());

    // Closing Avanzate: as tall as the content, if it fits.
    editor.setAdvancedOpen(false);
    CHECK(editor.getHeight() == std::min(editor.contentHeight(), expected()));
    window.removeChildComponent(&editor);
}

TEST_CASE("VoiceEditor reflects Learn", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 100.0;
    p->setClockForTesting([&now] { return now; });
    p->setMicrophone(MicKey{"mic-a", 0}, "Microfono esterno", std::nullopt);
    VoiceEditor editor(*p);
    editor.setMaximumHeight(10000);
    editor.refresh();

    auto* learn = visibleButton(editor, "Impara la mia voce");
    REQUIRE(learn != nullptr);
    CHECK(learn->getTooltip() == kLearnTooltip);
    CHECK(shows(editor, "Non ancora regolato su questo microfono"));
    const int idleHeight = editor.getHeight();

    p->startLearn();
    editor.refresh();
    CHECK(learn->getButtonText() == "Annulla");
    CHECK(shownIn(editor, *learn));
    CHECK(shows(editor, utf8("Resta in silenzio…")));
    CHECK(editor.getHeight() > idleHeight);

    const auto input = learnInput();
    constexpr size_t second = 48000;
    feed(*p, input, 0, second * 3 / 2);
    now += 1.5;
    p->pumpLearnForTesting();
    REQUIRE(p->learnStatus().phase == LearnPhase::silence);
    editor.refresh();
    CHECK(shows(editor, utf8("Resta in silenzio…")));
    CHECK_FALSE(shows(editor, kSentence));

    feed(*p, input, second * 3 / 2, second * 8);
    now += 6.5;
    p->pumpLearnForTesting();
    REQUIRE(p->learnStatus().phase == LearnPhase::speech);
    editor.refresh();
    CHECK(shows(editor, "Leggi ad alta voce, con la voce di sempre:"));
    CHECK(shows(editor, kSentence));
    CHECK_FALSE(shows(editor, utf8("Resta in silenzio…")));
    // Learn's: the one of "Prova la tua voce" is shown only while that records.
    auto* level = findChild<LevelMeter>(editor, [&](LevelMeter& m) { return shownIn(editor, m); });
    REQUIRE(level != nullptr);

    SECTION("Annulla stops listening") {
        learn->onClick();
        CHECK_FALSE(p->isLearning());
        editor.refresh();
        CHECK(learn->getButtonText() == "Impara la mia voce");
        CHECK_FALSE(shows(editor, kSentence));
        CHECK(shows(editor, "Non ancora regolato su questo microfono"));
        CHECK(editor.getHeight() == idleHeight);
    }
    SECTION("done: the notes, then Fatto or Annulla") {
        feed(*p, input, second * 8, input.size());
        now += 5.5;
        p->pumpLearnForTesting();
        const auto status = p->learnStatus();
        INFO(status.message);
        REQUIRE(status.phase == LearnPhase::done);
        editor.refresh();
        REQUIRE_FALSE(status.notes.empty());
        for (const auto& note : status.notes) {
            INFO(note);
            CHECK(shows(editor, note));
        }
        CHECK(shows(editor, utf8("Regolato sulla tua voce · Microfono esterno")));
        CHECK_FALSE(shownIn(editor, *learn));
        auto* done = visibleButton(editor, "Fatto");
        auto* undo = visibleButton(editor, "Annulla");
        REQUIRE(done != nullptr);
        REQUIRE(undo != nullptr);

        SECTION("Fatto keeps the result") {
            done->onClick();
            CHECK(p->learnStatus().phase == LearnPhase::idle);
            CHECK(p->currentMeasures().has_value());
            editor.refresh();
            CHECK(shownIn(editor, *learn));
            CHECK(learn->getButtonText() == "Impara la mia voce");
            CHECK(shows(editor, "Regolato sulla tua voce"));
            CHECK_FALSE(shows(editor, status.notes.front()));
        }
        SECTION("Annulla puts back what was there before") {
            undo->onClick();
            CHECK(p->learnStatus().phase == LearnPhase::idle);
            CHECK_FALSE(p->currentMeasures().has_value());
            editor.refresh();
            CHECK(shows(editor, "Non ancora regolato su questo microfono"));
        }
    }
}

TEST_CASE("VoiceEditor says why Learn failed and offers to retry", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 0.0;
    p->setClockForTesting([&now] { return now; });
    VoiceEditor editor(*p);
    editor.setMaximumHeight(10000);
    p->startLearn();
    now += kLearnAudioTimeoutSeconds + 0.1;   // no audio arrives
    p->pumpLearnForTesting();
    const auto status = p->learnStatus();
    REQUIRE(status.phase == LearnPhase::failed);
    editor.refresh();
    CHECK(shows(editor, status.message));
    CHECK(visibleButton(editor, "Impara la mia voce") == nullptr);
    auto* retry = visibleButton(editor, "Riprova");
    auto* close = visibleButton(editor, "Chiudi");
    REQUIRE(retry != nullptr);
    REQUIRE(close != nullptr);

    SECTION("Riprova starts again") {
        retry->onClick();
        CHECK(p->isLearning());
        editor.refresh();
        CHECK(shows(editor, utf8("Resta in silenzio…")));
        CHECK_FALSE(shows(editor, status.message));
    }
    SECTION("Chiudi dismisses the reason") {
        close->onClick();
        CHECK(p->learnStatus().phase == LearnPhase::idle);
        editor.refresh();
        CHECK_FALSE(shows(editor, status.message));
        CHECK(visibleButton(editor, "Impara la mia voce") != nullptr);
    }
}

TEST_CASE("VoiceEditor shows the status row for the microphone in use", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    const juce::Time learned(2026, 11, 7, 18, 30);
    load(*p, stateWithMeasures("mic-a", "Microfono esterno", learned));
    VoiceEditor editor(*p);
    p->setMicrophone(MicKey{"mic-a", 0}, "Microfono esterno", std::nullopt);
    editor.refresh();
    CHECK(shows(editor, voiceStatusText(p->currentMeasures(), "Microfono esterno", juce::Time::getCurrentTime())));
    CHECK(shows(editor, utf8("Regolato sulla tua voce · Microfono esterno · 7 dic")));
    p->setMicrophone(MicKey{"mic-b", 0}, "Microfono MacBook Air", std::nullopt);
    editor.refresh();
    CHECK(shows(editor, "Non ancora regolato su questo microfono"));
}

TEST_CASE("VoiceEditor explains each module in a one-line tooltip", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    VoiceEditor editor(*p);
    editor.refresh();
    // The plugin window has no TooltipWindow of its own: the editor brings one.
    CHECK(findChild<juce::TooltipWindow>(editor, [](juce::TooltipWindow&) { return true; }) != nullptr);
    for (const char* module : {"gate_on", "eq_on", "comp_on", "ess_on", "lim_on"}) {
        INFO(module);
        auto* toggle = dynamic_cast<juce::ToggleButton*>(control(editor, module));
        REQUIRE(toggle != nullptr);
        const auto tip = toggle->getTooltip();
        CHECK(tip.isNotEmpty());
        CHECK_FALSE(tip.containsChar('\n'));
        // The module's header (its name and indicator) says the same.
        auto* header = findChild<juce::Component>(editor, [&](juce::Component& c) {
            auto* client = dynamic_cast<juce::TooltipClient*>(&c);
            return client != nullptr && &c != toggle && client->getTooltip() == tip && shownIn(editor, c);
        });
        CHECK(header != nullptr);
    }
}

TEST_CASE("fixomic Voce's window shows its own editor every time it opens", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    // The factory is process-wide: put it back even when a REQUIRE ends the test early.
    struct FactoryScope {
        FactoryScope() { VoiceProcessor::setEditorFactory(&createVoiceEditor); }
        ~FactoryScope() { VoiceProcessor::setEditorFactory(nullptr); }
    } factory;
    auto p = makeProcessor();
    fixomic::PluginWindows windows;
    int closedByUser = 0;
    windows.onClosed = [&](juce::AudioPluginInstance&) { ++closedByUser; };
    const auto shownWindow = []() -> juce::DocumentWindow* {
        for (int i = 0; i < juce::Desktop::getInstance().getNumComponents(); ++i)
            if (auto* w = dynamic_cast<juce::DocumentWindow*>(juce::Desktop::getInstance().getComponent(i));
                w != nullptr && w->isVisible())
                return w;
        return nullptr;
    };
    for (int opening = 1; opening <= 3; ++opening) {
        INFO("opening " << opening);
        windows.open(*p);
        auto* window = shownWindow();
        REQUIRE(window != nullptr);
        // Not JUCE's generic editor, which has no Learn and no presets.
        CHECK(dynamic_cast<VoiceEditor*>(window->getContentComponent()) != nullptr);
        if (opening == 2) {
            windows.close(*p);
        } else {   // as the user does: the title-bar button; the window goes once onClosed is called
            const int before = closedByUser;
            window->getPeer()->handleUserClosingWindow();
            REQUIRE(pumpUntil([&] { return closedByUser == before + 1; }));
        }
        CHECK(p->getActiveEditor() == nullptr);   // closing gives the processor its editor back
    }
}

TEST_CASE("VoiceEditor refreshes only while it is on screen", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    VoiceEditor editor(*p);
    CHECK_FALSE(editor.isRefreshing());
    {
        juce::Component window;
        window.setBounds(-2000, -2000, VoiceEditor::kWidth, editor.getHeight());   // off the visible screen
        window.addAndMakeVisible(editor);
        window.addToDesktop(0);
        window.setVisible(true);
        CHECK(editor.isRefreshing());
        window.setVisible(false);
        CHECK_FALSE(editor.isRefreshing());
        window.setVisible(true);
        CHECK(editor.isRefreshing());
        window.removeChildComponent(&editor);
        CHECK_FALSE(editor.isRefreshing());
        window.removeFromDesktop();
    }
}

TEST_CASE("VoiceEditor renders in light and dark", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    load(*p, stateWithMeasures("scarlett", "Scarlett 2i2 USB", juce::Time(2026, 11, 7, 18, 30)));
    p->setMicrophone(MicKey{"scarlett", 0}, "Scarlett 2i2 USB", std::nullopt);
    userSet(*p, "eq_presence_db", 3.5f);   // "(modificato)"
    // A voice going through, so the indicators show the modules at work.
    fixomic::test::Reading options;
    options.levelDb = -26.0f;
    const auto voice = fixomic::test::reading(48000, options);
    feed(*p, voice, 0, 48000 / 2);

    VoiceEditor editor(*p);
    editor.setMaximumHeight(10000);
    editor.refresh();
    feed(*p, voice, 48000 / 2, 48000 * 6 / 10);   // the meters move: the indicators are live
    editor.refresh();

    const auto directory = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getNonexistentChildFile("fixomic-voice-editor", "", false);
    juce::String error;
    const auto files = writeSnapshots(directory, {{"voice-editor", &editor}}, error);
    INFO(error);
    REQUIRE(files.size() == 2);
    for (const auto& file : files) {
        INFO(file.getFullPathName());
        CHECK(file.getSize() > 0);
        const auto image = juce::ImageFileFormat::loadFrom(file);
        CHECK(image.getWidth() == 2 * VoiceEditor::kWidth);
        CHECK(image.getHeight() == 2 * editor.getHeight());
    }
    // FIXOMIC_VOICE_SNAPSHOTS=<folder> keeps a copy there (docs/screenshots is made this way).
    if (const auto keep = juce::SystemStats::getEnvironmentVariable("FIXOMIC_VOICE_SNAPSHOTS", {}); keep.isNotEmpty())
        for (const auto& file : files) CHECK(file.copyFileTo(juce::File(keep).getChildFile(file.getFileName())));
    directory.deleteRecursively();
}

// AppController registers the editor for every fixomic Voce, and takes it away when it goes.
TEST_CASE("The app gives fixomic Voce its editor", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getNonexistentChildFile("fixomic-voice-editor-app", "", false);
    REQUIRE(dir.createDirectory());
    {
        AppController::Options o;
        o.configFile = dir.getChildFile("config.xml");
        o.pluginCacheFile = dir.getChildFile("plugins.xml");
        o.catalog.workerExecutable = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                                         .getSiblingFile("fixomic_test_scan_worker");
        o.catalog.scanAudioUnits = false;
        const auto noPlugins = dir.getChildFile("vst3");
        REQUIRE(noPlugins.createDirectory());
        o.catalog.vst3SearchPath = juce::FileSearchPath(noPlugins.getFullPathName());
        AppController app(o);
        VoiceProcessor p;
        std::unique_ptr<juce::AudioProcessorEditor> editor(p.createEditor());
        CHECK(dynamic_cast<VoiceEditor*>(editor.get()) != nullptr);
    }
    VoiceProcessor p;
    std::unique_ptr<juce::AudioProcessorEditor> editor(p.createEditor());
    CHECK(dynamic_cast<juce::GenericAudioProcessorEditor*>(editor.get()) != nullptr);
    dir.deleteRecursively();
}

// ---- the app's wiring of "Prova la tua voce" ------------------------------------------------------
//
// A real AppController over temp files, with a Voce in its chain and a sink that plays nothing in place
// of the Mac's output: these tests make no sound. No microphone is configured (or a made-up one), so
// the engine never opens an IO either.

namespace {

// What the app asked of the sink it was given.
struct SinkLog {
    int starts = 0;
    int stops = 0;     // stops of a sink that was running
    bool running = false;
};

class SilentSink final : public PreviewSink {
public:
    explicit SilentSink(SinkLog& l) : log(l) {}
    bool start(double, Render) override {
        ++log.starts;
        log.running = true;
        return true;
    }
    void stop() override {
        if (log.running) ++log.stops;
        log.running = false;
    }
    bool isRunning() const override { return log.running; }

    SinkLog& log;
};

// One change of the preview's silence on fixomic Mic, with what the graph and the backend held right
// after the app's hook had told them (read from the graph and the backend themselves, not from the preview
// controller's own idea of it): the silence must really reach them, in both directions.
struct Silence {
    bool muted;          // the change: the silence put on (true) or lifted (false)
    bool graphRequest;   // ProcessingGraph: fixomic Mic is asked to be silent
    bool ownPlayback;    // MacEngineBackend: fixomic itself plays on the output
    bool operator==(const Silence&) const = default;
};
std::ostream& operator<<(std::ostream& out, const Silence& s) {
    return out << "{muted " << s.muted << ", graph " << s.graphRequest << ", own playback " << s.ownPlayback << "}";
}
constexpr Silence kSilenceOn{true, true, true};
constexpr Silence kSilenceOff{false, false, false};

struct AppDir {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getNonexistentChildFile("fixomic-voice-app", "", false);
    // Every change of the silence, in order. Outlives the app it is given to (declare the AppDir first):
    // the last change is made while the app is destroyed.
    std::vector<Silence> silence;
    AppDir() { REQUIRE(dir.createDirectory()); }
    ~AppDir() { dir.deleteRecursively(); }

    AppController::Options options(SinkLog& sink) {
        AppController::Options o;
        o.configFile = dir.getChildFile("config.xml");
        o.pluginCacheFile = dir.getChildFile("plugins.xml");
        o.catalog.workerExecutable = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                                         .getSiblingFile("fixomic_test_scan_worker");
        o.catalog.scanAudioUnits = false;
        const auto noPlugins = dir.getChildFile("vst3");
        REQUIRE(noPlugins.createDirectory());
        o.catalog.vst3SearchPath = juce::FileSearchPath(noPlugins.getFullPathName());
        o.previewSink = [&sink] { return std::make_unique<SilentSink>(sink); };
        o.previewSilenceProbe = [this](bool muted, bool graphRequest, bool ownPlayback) {
            silence.push_back({muted, graphRequest, ownPlayback});
        };
        return o;
    }
};

VoiceProcessor* voiceAt(AppController& app, int index) {
    return dynamic_cast<VoiceProcessor*>(app.plugin(index));
}

// A recording of `seconds` of a tone on a Voce of the chain, as the audio thread would make it (the IO
// is closed: nothing else processes).
void recordTone(VoiceProcessor& v, double seconds = 1.5) {
    constexpr int block = 128;   // Config::bufferSize
    v.startRecording();
    juce::AudioBuffer<float> buffer(std::max(1, v.getTotalNumInputChannels()), block);
    juce::MidiBuffer midi;
    const auto blocks = static_cast<int>(std::lround(seconds * 48000.0 / block));
    for (int b = 0; b < blocks; ++b) {
        for (int i = 0; i < block; ++i) {
            const double t = static_cast<double>(b * block + i) / 48000.0;
            for (int c = 0; c < buffer.getNumChannels(); ++c)
                buffer.setSample(c, i, static_cast<float>(0.3 * std::sin(2.0 * 3.14159265358979 * 440.0 * t)));
        }
        v.processBlock(buffer, midi);
    }
    v.stopRecording();
    REQUIRE(v.recording() != nullptr);
}

juce::DocumentWindow* shownWindow() {
    for (int i = 0; i < juce::Desktop::getInstance().getNumComponents(); ++i)
        if (auto* w = dynamic_cast<juce::DocumentWindow*>(juce::Desktop::getInstance().getComponent(i));
            w != nullptr && w->isVisible())
            return w;
    return nullptr;
}

// The user closes the window on screen with the title-bar button.
void closeShownWindow() {
    auto* window = shownWindow();
    REQUIRE(window != nullptr);
    window->getPeer()->handleUserClosingWindow();
}

constexpr int kReleaseWaitMs = 4000;   // a stop the fake sink never renders is forced after 0.5 s, then 0.1 s

} // namespace

TEST_CASE("The app registers its preview while it lives and never leaves one behind", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    AppDir tmp;
    SinkLog sink;
    REQUIRE(preview() == nullptr);
    {
        AppController app(tmp.options(sink));
        CHECK(preview() != nullptr);
    }
    CHECK(preview() == nullptr);

    SECTION("a second controller takes it, and the first one going does not remove the second's") {
        AppDir other;
        SinkLog otherSink;
        auto first = std::make_unique<AppController>(tmp.options(sink));
        auto second = std::make_unique<AppController>(other.options(otherSink));
        auto* registered = preview();
        REQUIRE(registered != nullptr);
        first.reset();
        CHECK(preview() == registered);
        second.reset();
        CHECK(preview() == nullptr);
    }
}

TEST_CASE("The app keeps the microphone open while Voce records and tells it why it may not", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    AppDir tmp;
    SinkLog sink;
    AppController app(tmp.options(sink));
    app.updateConfig([](fixomic::Config& c) {
        c.inputDeviceUid = "no-such-mic";   // not a real device: the engine stays blocked and opens nothing
        c.inputDeviceName = "Microfono finto";
    });
    REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());
    auto* v = voiceAt(app, 0);
    REQUIRE(v != nullptr);
    pumpUntil([] { return false; }, 300);   // whatever the additions queued
    // An app that reads fixomic Mic during the run (a call, a recorder) is a demand of its own: these
    // cases measure the demand a Voce makes, which they cannot tell from that.
    if (app.engineDemand()) SKIP("an app is reading fixomic Mic");

    SECTION("a recording is demand, like Learn, until it ends") {
        v->startRecording();
        CHECK(pumpUntil([&] { return app.engineDemand(); }));
        v->stopRecording();
        CHECK(pumpUntil([&] { return !app.engineDemand(); }));
    }
    SECTION("a Learn is demand too") {
        v->startLearn();
        CHECK(pumpUntil([&] { return app.engineDemand(); }));
        v->cancelLearn();
        CHECK(pumpUntil([&] { return !app.engineDemand(); }));
    }
    SECTION("a recording that gets no audio says why: the engine's state") {
        double now = 100.0;
        v->setClockForTesting([&now] { return now; });
        v->startRecording();
        const auto reason = fixomic::ui::voiceNoAudioReason(app.engineSnapshot());
        REQUIRE(reason.isNotEmpty());   // the made-up microphone is a problem the status line words
        // The reason reaches it on a tick (200 ms); then, no audio for 5 s: it gives up and says why.
        pumpUntil([] { return false; }, 500);
        now += 5.0;
        v->pumpLearnForTesting();
        REQUIRE(v->recordStatus().phase == RecordPhase::failed);
        CHECK(v->recordStatus().message == learnNoAudioMessage(reason));
    }
    SECTION("a Voce out of the chain's way says why it cannot record") {
        CHECK(v->inactiveReason().isEmpty());
        app.setPluginBypassed(0, true);
        CHECK(pumpUntil([&] { return v->inactiveReason() == "Attiva fixomic Voce nella catena per registrare"; }));
        app.updateConfig([](fixomic::Config& c) { c.globalBypass = true; });
        CHECK(pumpUntil([&] { return v->inactiveReason() == "Spegni Bypass nel pannello per registrare"; }));
        app.setPluginBypassed(0, false);
        pumpUntil([&] { return v->inactiveReason() == "Spegni Bypass nel pannello per registrare"; }, 300);
        CHECK(v->inactiveReason() == "Spegni Bypass nel pannello per registrare");   // the panel's Bypass still on
        app.updateConfig([](fixomic::Config& c) { c.globalBypass = false; });
        CHECK(pumpUntil([&] { return v->inactiveReason().isEmpty(); }));
    }
    SECTION("every Voce is told, the bypassed one and the active one") {
        REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());
        auto* other = voiceAt(app, 0);   // a new Voce goes first
        REQUIRE(other != nullptr);
        REQUIRE(other != v);
        app.setPluginBypassed(1, true);   // the first one, now second
        CHECK(pumpUntil([&] { return v->inactiveReason() == "Attiva fixomic Voce nella catena per registrare"; }));
        CHECK(other->inactiveReason().isEmpty());
    }
}

TEST_CASE("The app plays the recording, silences fixomic Mic and tells the panel", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    AppDir tmp;
    SinkLog sink;
    AppController app(tmp.options(sink));
    REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());
    auto* v = voiceAt(app, 0);
    REQUIRE(v != nullptr);
    recordTone(*v);

    int notified = 0;
    app.onModelChanged = [&] { ++notified; };
    REQUIRE_FALSE(app.engineSnapshot().previewing);
    REQUIRE(preview() != nullptr);

    preview()->toggle(*v, PreviewVersion::original);
    CHECK(sink.running);
    CHECK(preview()->state(*v).playing);
    CHECK(app.engineSnapshot().previewing);   // the silence is on: the panel says it
    CHECK(notified > 0);                      // ...and was told at once
    // ...and it reached the graph (fixomic Mic is asked to be silent) and the backend (fixomic plays),
    // once, before the sink had anything to play.
    CHECK(tmp.silence == std::vector<Silence>{kSilenceOn});

    SECTION("a stop lifts the silence once the output has stopped, and tells the panel again") {
        notified = 0;
        preview()->stop();
        CHECK_FALSE(preview()->state(*v).playing);
        CHECK(pumpUntil([&] { return !app.engineSnapshot().previewing; }, kReleaseWaitMs));
        CHECK_FALSE(sink.running);
        CHECK(notified > 0);
        CHECK(tmp.silence == std::vector<Silence>{kSilenceOn, kSilenceOff});   // lifted in the graph and the backend
    }
    SECTION("a Voce that starts recording ends the playback") {
        v->startRecording();
        CHECK(pumpUntil([&] { return !preview()->state(*v).playing; }));
        CHECK(pumpUntil([&] { return !app.engineSnapshot().previewing; }, kReleaseWaitMs));
        CHECK_FALSE(sink.running);
        CHECK(tmp.silence == std::vector<Silence>{kSilenceOn, kSilenceOff});
        v->stopRecording();
    }
    SECTION("fixomic leaving the foreground ends it, coming back does not start it") {
        fixomic::test::postAppActivation(true);
        CHECK(preview()->state(*v).playing);
        fixomic::test::postAppActivation(false);
        CHECK_FALSE(preview()->state(*v).playing);
        CHECK(pumpUntil([&] { return !app.engineSnapshot().previewing; }, kReleaseWaitMs));
        fixomic::test::postAppActivation(true);
        CHECK_FALSE(preview()->state(*v).playing);
        CHECK(tmp.silence == std::vector<Silence>{kSilenceOn, kSilenceOff});
    }
    app.onModelChanged = nullptr;
}

TEST_CASE("Removing a Voce that is playing stops the preview first", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    AppDir tmp;
    SinkLog sink;
    AppController app(tmp.options(sink));
    REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());
    auto* v = voiceAt(app, 0);
    REQUIRE(v != nullptr);
    recordTone(*v);

    preview()->toggle(*v, PreviewVersion::original);
    REQUIRE(sink.running);
    REQUIRE(app.engineSnapshot().previewing);

    REQUIRE(tmp.silence == std::vector<Silence>{kSilenceOn});

    app.removePlugin(0);   // the output stops at once, before the processor can go
    CHECK_FALSE(sink.running);
    CHECK(app.slots().empty());
    // The silence is lifted a moment after the output stopped, not before: still on in the graph and the
    // backend now (nothing ran the timer yet), off in both once it has.
    CHECK(app.engineSnapshot().previewing);
    CHECK(tmp.silence == std::vector<Silence>{kSilenceOn});
    CHECK(pumpUntil([&] { return !app.engineSnapshot().previewing; }, kReleaseWaitMs));
    CHECK(tmp.silence == std::vector<Silence>{kSilenceOn, kSilenceOff});
    pumpUntil([] { return false; }, 300);   // the retired plugin is destroyed by a tick
}

TEST_CASE("Removing a Voce that is not the one playing leaves the playback alone", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    AppDir tmp;
    SinkLog sink;
    AppController app(tmp.options(sink));
    REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());
    REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());
    auto* playing = voiceAt(app, 1);
    REQUIRE(playing != nullptr);
    recordTone(*playing);
    preview()->toggle(*playing, PreviewVersion::original);
    REQUIRE(sink.running);

    app.removePlugin(0);   // the other Voce
    CHECK(sink.running);
    CHECK(preview()->state(*playing).playing);
}

TEST_CASE("Closing the window of a Voce stops what it plays and ends what it records", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    AppDir tmp;
    SinkLog sink;
    AppController app(tmp.options(sink));
    REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());
    auto* v = voiceAt(app, 0);
    REQUIRE(v != nullptr);
    recordTone(*v);

    SECTION("its playback stops") {
        preview()->toggle(*v, PreviewVersion::original);
        REQUIRE(preview()->state(*v).playing);
        REQUIRE(app.openEditor(0));
        closeShownWindow();
        CHECK(pumpUntil([&] { return !preview()->state(*v).playing; }));
        CHECK(pumpUntil([&] { return !app.engineSnapshot().previewing; }, kReleaseWaitMs));
    }
    SECTION("its recording stops and keeps what it had") {
        const auto earlier = v->recording();
        v->startRecording();
        // Audio arrives: 2 s of a tone, as the chain would hand it.
        juce::AudioBuffer<float> buffer(std::max(1, v->getTotalNumInputChannels()), 128);
        juce::MidiBuffer midi;
        for (int b = 0; b < 750; ++b) {
            for (int c = 0; c < buffer.getNumChannels(); ++c)
                for (int i = 0; i < 128; ++i) buffer.setSample(c, i, 0.2f * ((i & 8) != 0 ? 1.0f : -1.0f));
            v->processBlock(buffer, midi);
        }
        REQUIRE(v->isRecording());
        REQUIRE(app.openEditor(0));
        closeShownWindow();
        CHECK(pumpUntil([&] { return !v->isRecording(); }));
        CHECK(v->recording() != nullptr);
        CHECK(v->recording() != earlier);   // what it recorded is kept, in place of the earlier one
        CHECK(v->recording()->samples.size() > earlier->samples.size());
    }
    SECTION("another Voce's window leaves the playback alone") {
        REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());   // goes first
        auto* other = voiceAt(app, 0);
        REQUIRE(other != v);
        preview()->toggle(*v, PreviewVersion::original);
        REQUIRE(sink.running);
        REQUIRE(app.openEditor(0));   // the other one's
        closeShownWindow();
        pumpUntil([] { return false; }, 300);
        CHECK(sink.running);
        CHECK(preview()->state(*v).playing);
    }
}

TEST_CASE("The app does not play the preview while any Voce captures", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    AppDir tmp;
    SinkLog sink;
    AppController app(tmp.options(sink));
    app.updateConfig([](fixomic::Config& c) {
        c.inputDeviceUid = "no-such-mic";   // not a real device: nothing opens
        c.inputDeviceName = "Microfono finto";
    });
    REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());
    REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());
    auto* first = voiceAt(app, 0);
    auto* second = voiceAt(app, 1);
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    REQUIRE(first != second);
    recordTone(*second);
    REQUIRE(preview() != nullptr);
    CHECK(preview()->canStart());

    // The other Voce learns: the one with the recording may not be played, whatever its own state says.
    first->startLearn();
    REQUIRE(first->isCapturing());
    REQUIRE_FALSE(second->isCapturing());
    CHECK_FALSE(preview()->canStart());
    preview()->toggle(*second, PreviewVersion::original);
    CHECK_FALSE(sink.running);
    CHECK(sink.starts == 0);
    CHECK_FALSE(preview()->state(*second).playing);
    CHECK_FALSE(app.engineSnapshot().previewing);   // fixomic Mic was not silenced for nothing
    CHECK(tmp.silence.empty());

    first->cancelLearn();
    REQUIRE_FALSE(first->isCapturing());
    CHECK(preview()->canStart());
    preview()->toggle(*second, PreviewVersion::original);
    CHECK(sink.running);
    CHECK(preview()->state(*second).playing);
}

TEST_CASE("A Core Audio restart ends the preview: its output died with the old coreaudiod", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    AppDir tmp;
    SinkLog sink;
    AppController app(tmp.options(sink));
    REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());
    auto* v = voiceAt(app, 0);
    REQUIRE(v != nullptr);
    recordTone(*v);
    preview()->toggle(*v, PreviewVersion::original);
    REQUIRE(preview()->state(*v).playing);
    REQUIRE(app.engineSnapshot().previewing);

    app.serviceRestartedForTesting();
    // At once, as for any stop; the output then never renders its fade, and the bounds end the rest.
    CHECK_FALSE(preview()->state(*v).playing);
    CHECK(pumpUntil([&] { return !app.engineSnapshot().previewing; }, kReleaseWaitMs));
    CHECK_FALSE(sink.running);
    CHECK(tmp.silence == std::vector<Silence>{kSilenceOn, kSilenceOff});
}

TEST_CASE("The app going away while the voice plays stops the output before the plugin goes", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    AppDir tmp;
    SinkLog sink;
    int notified = 0;
    int notifiedOnGoing = 0;
    {
        AppController app(tmp.options(sink));
        REQUIRE(app.addPlugin(VoiceProcessor::description()).isEmpty());
        recordTone(*voiceAt(app, 0));
        app.onModelChanged = [&] { ++notified; };
        preview()->toggle(*voiceAt(app, 0), PreviewVersion::original);
        REQUIRE(sink.running);
        REQUIRE(notified > 0);
        notifiedOnGoing = notified;
        // Destroyed while it plays: the sink stops before the plugin goes, the silence is lifted.
    }
    CHECK_FALSE(sink.running);
    CHECK(preview() == nullptr);
    // ...and nobody is told of it: the app's owner may be destroying what its handler reaches.
    CHECK(notified == notifiedOnGoing);
    // The graph and the backend go with the app, so what they held cannot be read after it. What can: the
    // last change the app's hook made to them, read from them as it was made, while they still existed
    // (the preview controller is destroyed before them): the silence was lifted, not left on.
    CHECK(tmp.silence == std::vector<Silence>{kSilenceOn, kSilenceOff});
}

// ---- "Prova la tua voce" and the before and after of Learn -----------------------------------------

namespace {

// A voice::Preview that plays nothing: it logs what the window asks and answers with the state a test
// sets, the way the real one would after a toggle.
class FakePreview final : public Preview {
public:
    void toggle(VoiceProcessor& p, PreviewVersion version) override {
        log.push_back(version == PreviewVersion::original ? "toggle original" : "toggle voice");
        if (state_.playing && state_.version == version) {
            state_.playing = false;
        } else {
            state_.playing = true;
            state_.version = version;
            if (const auto rec = p.recording()) state_.lengthSeconds = static_cast<double>(rec->samples.size()) / rec->sampleRate;
        }
    }
    void stop() override {
        log.push_back("stop");
        state_.playing = false;
    }
    PreviewState state(const VoiceProcessor&) const override { return state_; }
    bool canStart() const override { return canStartNow; }

    std::vector<std::string> log;
    PreviewState& state() { return state_; }
    bool canStartNow = true;   // what the real one says while another Voce captures

private:
    PreviewState state_;
};

// Registers a preview for the test and takes it away at its end, even when a REQUIRE ends it early:
// the registration is process-wide.
struct PreviewScope {
    explicit PreviewScope(Preview* p) { setPreview(p); }
    ~PreviewScope() { setPreview(nullptr); }
};

// A recording of `seconds` of noise, as the window's Registra and Stop would make it.
void recordNoise(VoiceProcessor& p, double seconds) {
    p.startRecording();
    const auto input = fixomic::test::pinkNoise(static_cast<int>(std::lround(seconds * 48000.0)), -30.0f, 7, 48000.0);
    feed(p, input, 0, input.size());
    p.stopRecording();
    REQUIRE(p.recording() != nullptr);
}

// The listen rows the user can see.
std::vector<ListenRow*> shownListenRows(juce::Component& editor) {
    std::vector<ListenRow*> all, shown;
    collect<ListenRow>(editor, all);
    for (auto* row : all)
        if (shownIn(editor, *row)) shown.push_back(row);
    return shown;
}

} // namespace

TEST_CASE("Play times read minutes and two-digit seconds", "[gui][voice]") {
    CHECK(formatPlayTime(4.9, 10.0) == "0:04 / 0:10");
    CHECK(formatPlayTime(0.0, 30.0) == "0:00 / 0:30");
    CHECK(formatPlayTime(7.0, 30.0) == "0:07 / 0:30");
    CHECK(formatPlayTime(61.0, 75.2) == "1:01 / 1:15");
    CHECK(formatPlayTime(-1.0, 10.0) == "0:00 / 0:10");
    CHECK(formatPlayTime(std::nan(""), 10.0) == "0:00 / 0:10");
    CHECK(previewWarning(true) == utf8("Mentre ascolti, chi è in chiamata non ti sente"));
    CHECK(previewWarning(false) == utf8("Mentre ascolti, fixomic Mic è in silenzio"));
}

TEST_CASE("Prova la tua voce goes from Registra to Stop to the listen row", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    FakePreview fake;
    PreviewScope scope(&fake);
    auto p = makeProcessor();
    double now = 10.0;
    p->setClockForTesting([&now] { return now; });
    VoiceEditor editor(*p);
    editor.setMaximumHeight(10000);
    editor.refresh();

    CHECK(shows(editor, "Prova la tua voce"));
    CHECK(shows(editor, "Registra una frase qualsiasi e ascolta la differenza mentre regoli"));
    auto* record = visibleButton(editor, "Registra");
    REQUIRE(record != nullptr);
    CHECK(record->isEnabled());
    CHECK(shownListenRows(editor).empty());
    CHECK(visibleButton(editor, "Stop") == nullptr);
    const int emptyHeight = editor.getHeight();

    record->onClick();
    REQUIRE(p->isRecording());
    editor.refresh();
    auto* stop = visibleButton(editor, "Stop");
    REQUIRE(stop != nullptr);
    CHECK(visibleButton(editor, "Registra") == nullptr);
    CHECK(shows(editor, "0:00 / 0:30"));
    auto* level = findChild<LevelMeter>(editor, [&](LevelMeter& m) { return shownIn(editor, m); });
    CHECK(level != nullptr);
    CHECK(shownListenRows(editor).empty());

    const auto input = fixomic::test::pinkNoise(2 * 48000, -30.0f, 3, 48000.0);
    feed(*p, input, 0, input.size());
    now += 2.0;
    p->pumpLearnForTesting();
    editor.refresh();
    CHECK(shows(editor, "0:02 / 0:30"));

    stop->onClick();
    REQUIRE_FALSE(p->isRecording());
    REQUIRE(p->recording() != nullptr);
    editor.refresh();
    CHECK(visibleButton(editor, "Stop") == nullptr);
    const auto rows = shownListenRows(editor);
    REQUIRE(rows.size() == 1);
    CHECK(visibleButton(editor, "Originale") != nullptr);
    CHECK(visibleButton(editor, "Con fixomic Voce") != nullptr);
    CHECK(shows(editor, "Ascolta:"));
    CHECK(shows(editor, "0:00 / 0:02"));
    auto* again = visibleButton(editor, "Nuova registrazione");
    REQUIRE(again != nullptr);
    CHECK(visibleButton(editor, "Registra") == nullptr);
    CHECK(editor.getHeight() > emptyHeight);

    SECTION("Nuova registrazione stops the preview first and starts over") {
        fake.log.clear();
        again->onClick();
        CHECK(p->isRecording());
        REQUIRE_FALSE(fake.log.empty());
        CHECK(fake.log.front() == "stop");
        editor.refresh();
        CHECK(visibleButton(editor, "Stop") != nullptr);
        CHECK(shownListenRows(editor).empty());
    }
    SECTION("a recording that fails says why, above Registra") {
        // Nothing but silence: not kept.
        p->startRecording();
        std::vector<float> silence(48000 * 2, 0.0f);
        feed(*p, silence, 0, silence.size());
        p->stopRecording();
        const auto status = p->recordStatus();
        REQUIRE(status.phase == RecordPhase::failed);
        editor.refresh();
        CHECK(shows(editor, status.message));
        CHECK(visibleButton(editor, "Nuova registrazione") != nullptr);   // the earlier one stays
        CHECK(shownListenRows(editor).size() == 1);
    }
}

TEST_CASE("A recording that fails with nothing before it offers Registra again", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    FakePreview fake;
    PreviewScope scope(&fake);
    auto p = makeProcessor();
    VoiceEditor editor(*p);
    editor.setMaximumHeight(10000);
    p->startRecording();
    std::vector<float> silence(48000 * 2, 0.0f);
    feed(*p, silence, 0, silence.size());
    p->stopRecording();
    const auto status = p->recordStatus();
    REQUIRE(status.phase == RecordPhase::failed);
    editor.refresh();
    CHECK(shows(editor, status.message));
    CHECK(visibleButton(editor, "Registra") != nullptr);
    CHECK(shownListenRows(editor).empty());
}

TEST_CASE("The Learn result offers the before and after above Fatto", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    FakePreview fake;
    PreviewScope scope(&fake);
    auto p = makeProcessor();
    double now = 100.0;
    p->setClockForTesting([&now] { return now; });
    p->setMicrophone(MicKey{"mic-a", 0}, "Microfono esterno", std::nullopt);
    VoiceEditor editor(*p);
    editor.setMaximumHeight(10000);
    editor.refresh();
    CHECK(shownListenRows(editor).empty());

    SECTION("done: one row, in the Learn area, above Fatto and Annulla") {
        fake.log.clear();
        p->startLearn();
        const auto input = learnInput();
        constexpr size_t second = 48000;
        feed(*p, input, 0, second * 3 / 2);
        now += 1.5;
        p->pumpLearnForTesting();
        feed(*p, input, second * 3 / 2, input.size());
        now += 12.0;
        p->pumpLearnForTesting();
        REQUIRE(p->learnStatus().phase == LearnPhase::done);
        editor.refresh();
        const auto rows = shownListenRows(editor);
        REQUIRE(rows.size() == 1);   // the section does not repeat it
        auto* done = visibleButton(editor, "Fatto");
        auto* undo = visibleButton(editor, "Annulla");
        REQUIRE(done != nullptr);
        REQUIRE(undo != nullptr);
        CHECK(rows.front()->getParentComponent() == done->getParentComponent());
        CHECK(rows.front()->getBottom() <= done->getY());
        CHECK(rows.front()->getBottom() <= undo->getY());
        CHECK(shows(editor, "0:00 / 0:10"));
        CHECK(rows.front()->originalButton().getButtonText() == "Originale");
        CHECK(rows.front()->voiceButton().getButtonText() == "Con fixomic Voce");

        rows.front()->originalButton().onClick();
        CHECK(fake.log.back() == "toggle original");

        // Fatto keeps the result; the row moves to "Prova la tua voce".
        done->onClick();
        editor.refresh();
        CHECK(shownListenRows(editor).size() == 1);
        CHECK(visibleButton(editor, "Nuova registrazione") != nullptr);
    }
    SECTION("a take recorded meanwhile is not the before and after of Learn") {
        p->startLearn();
        const auto input = learnInput();
        constexpr size_t second = 48000;
        feed(*p, input, 0, second * 3 / 2);
        now += 1.5;
        p->pumpLearnForTesting();
        feed(*p, input, second * 3 / 2, input.size());
        now += 12.0;
        p->pumpLearnForTesting();
        REQUIRE(p->learnStatus().phase == LearnPhase::done);
        editor.refresh();
        auto* done = visibleButton(editor, "Fatto");
        REQUIRE(done != nullptr);
        auto rows = shownListenRows(editor);
        REQUIRE(rows.size() == 1);
        CHECK(rows.front()->getParentComponent() == done->getParentComponent());   // Learn's, above Fatto
        CHECK(shows(editor, "0:00 / 0:10"));

        auto* again = visibleButton(editor, "Nuova registrazione");
        REQUIRE(again != nullptr);
        CHECK(again->isEnabled());
        again->onClick();
        REQUIRE(p->isRecording());
        recordNoise(*p, 2.0);   // starts over and keeps a 2 s take
        editor.refresh();
        rows = shownListenRows(editor);
        REQUIRE(rows.size() == 1);
        CHECK(rows.front()->getParentComponent() != done->getParentComponent());   // the section's, not Learn's
        CHECK(shows(editor, "0:00 / 0:02"));
        CHECK_FALSE(shows(editor, "0:00 / 0:10"));
        CHECK(visibleButton(editor, "Fatto") != nullptr);   // Learn's own buttons stay
    }
    SECTION("failed: none") {
        p->startLearn();
        now += kLearnAudioTimeoutSeconds + 0.1;
        p->pumpLearnForTesting();
        REQUIRE(p->learnStatus().phase == LearnPhase::failed);
        editor.refresh();
        CHECK(shownListenRows(editor).empty());
    }
}

TEST_CASE("Registra and Impara are off with the reason while Voce is bypassed", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    FakePreview fake;
    PreviewScope scope(&fake);
    auto p = makeProcessor();
    VoiceEditor editor(*p);
    editor.setMaximumHeight(10000);
    const auto reason = utf8("Attiva fixomic Voce nella catena per registrare");
    p->setInactiveReason(reason);
    editor.refresh();
    auto* record = visibleButton(editor, "Registra");
    auto* learn = visibleButton(editor, "Impara la mia voce");
    REQUIRE(record != nullptr);
    REQUIRE(learn != nullptr);
    CHECK_FALSE(record->isEnabled());
    CHECK_FALSE(learn->isEnabled());
    CHECK(shows(editor, reason));
    CHECK(record->getTooltip() == reason);
    CHECK(learn->getTooltip() == reason);

    SECTION("the reason going away enables them") {
        p->setInactiveReason({});
        editor.refresh();
        CHECK(record->isEnabled());
        CHECK(learn->isEnabled());
        CHECK_FALSE(shows(editor, reason));
        CHECK(learn->getTooltip() == kLearnTooltip);
    }
    SECTION("with a recording the listen row stays on and says Voce is off") {
        p->setInactiveReason({});
        recordNoise(*p, 2.0);
        p->setInactiveReason(reason);
        editor.refresh();
        const auto rows = shownListenRows(editor);
        REQUIRE(rows.size() == 1);
        CHECK(rows.front()->originalButton().isEnabled());
        CHECK(rows.front()->voiceButton().isEnabled());
        CHECK(shows(editor, utf8("fixomic Voce è disattivato: in chiamata non si sente")));
        CHECK(shows(editor, reason));   // and how to fix it, under "Nuova registrazione"
        auto* again = visibleButton(editor, "Nuova registrazione");
        REQUIRE(again != nullptr);
        CHECK_FALSE(again->isEnabled());
        CHECK_FALSE(learn->isEnabled());
        p->setInactiveReason({});
        editor.refresh();
        CHECK_FALSE(shows(editor, utf8("fixomic Voce è disattivato")));
        CHECK_FALSE(shows(editor, reason));
        CHECK(again->isEnabled());
    }
}

TEST_CASE("Registra and Impara stop the preview first, and are off while the other captures", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    FakePreview fake;
    PreviewScope scope(&fake);
    auto p = makeProcessor();
    VoiceEditor editor(*p);
    editor.setMaximumHeight(10000);
    editor.refresh();
    auto* learn = visibleButton(editor, "Impara la mia voce");
    auto* record = visibleButton(editor, "Registra");
    REQUIRE(learn != nullptr);
    REQUIRE(record != nullptr);

    SECTION("Registra ends the playback before it records, and Impara waits") {
        fake.state().playing = true;
        record->onClick();
        REQUIRE(p->isRecording());
        REQUIRE_FALSE(fake.log.empty());
        CHECK(fake.log.front() == "stop");
        CHECK_FALSE(fake.state().playing);
        editor.refresh();
        CHECK_FALSE(learn->isEnabled());
        CHECK_FALSE(learn->getTooltip().isEmpty());
        p->stopRecording();
        editor.refresh();
        CHECK(learn->isEnabled());
    }
    SECTION("Impara ends the playback before it listens, and Registra waits") {
        fake.state().playing = true;
        learn->onClick();
        REQUIRE(p->isLearning());
        REQUIRE_FALSE(fake.log.empty());
        CHECK(fake.log.front() == "stop");
        editor.refresh();
        auto* again = visibleButton(editor, "Registra");
        REQUIRE(again != nullptr);
        CHECK_FALSE(again->isEnabled());
        CHECK_FALSE(again->getTooltip().isEmpty());
        // Annulla is the Learn button itself, and works.
        CHECK(learn->isEnabled());
        learn->onClick();
        editor.refresh();
        CHECK(again->isEnabled());
    }
    SECTION("Riprova stops the playback too") {
        double now = 0.0;
        p->setClockForTesting([&now] { return now; });
        p->startLearn();
        now += kLearnAudioTimeoutSeconds + 0.1;
        p->pumpLearnForTesting();
        REQUIRE(p->learnStatus().phase == LearnPhase::failed);
        editor.refresh();
        auto* retry = visibleButton(editor, "Riprova");
        REQUIRE(retry != nullptr);
        fake.log.clear();
        retry->onClick();
        REQUIRE_FALSE(fake.log.empty());
        CHECK(fake.log.front() == "stop");
        CHECK(p->isLearning());
    }
}

TEST_CASE("The listen buttons drive the preview and show its warning", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    recordNoise(*p, 2.0);

    SECTION("with a preview") {
        FakePreview fake;
        PreviewScope scope(&fake);
        VoiceEditor editor(*p);
        editor.setMaximumHeight(10000);
        editor.refresh();
        auto* original = visibleButton(editor, "Originale");
        auto* voice = visibleButton(editor, "Con fixomic Voce");
        REQUIRE(original != nullptr);
        REQUIRE(voice != nullptr);
        CHECK(original->isEnabled());
        CHECK(voice->isEnabled());
        CHECK_FALSE(original->getToggleState());
        CHECK_FALSE(voice->getToggleState());
        const auto callText = utf8("Mentre ascolti, chi è in chiamata non ti sente");
        const auto muteText = utf8("Mentre ascolti, fixomic Mic è in silenzio");
        CHECK_FALSE(shows(editor, callText));
        CHECK_FALSE(shows(editor, muteText));
        const int idleHeight = editor.getHeight();

        original->onClick();
        REQUIRE(fake.log.size() == 1);
        CHECK(fake.log.back() == "toggle original");
        fake.state().callListening = true;
        fake.state().positionSeconds = 1.0;
        editor.refresh();
        CHECK(original->getToggleState());   // the pressed look and the stop square
        CHECK_FALSE(voice->getToggleState());
        CHECK(shows(editor, callText));
        CHECK_FALSE(shows(editor, muteText));
        CHECK(shows(editor, "0:01 / 0:02"));
        CHECK(editor.getHeight() > idleHeight);

        fake.state().callListening = false;
        editor.refresh();
        CHECK(shows(editor, muteText));
        CHECK_FALSE(shows(editor, callText));

        voice->onClick();   // switches at the same point
        CHECK(fake.log.back() == "toggle voice");
        editor.refresh();
        CHECK(voice->getToggleState());
        CHECK_FALSE(original->getToggleState());

        voice->onClick();   // again: stops
        editor.refresh();
        CHECK_FALSE(voice->getToggleState());
        CHECK_FALSE(shows(editor, muteText));
        CHECK(editor.getHeight() == idleHeight);
    }
    SECTION("while the preview cannot start (another Voce captures) both buttons are off") {
        FakePreview fake;
        PreviewScope scope(&fake);
        VoiceEditor editor(*p);
        editor.setMaximumHeight(10000);
        editor.refresh();
        auto* original = visibleButton(editor, "Originale");
        auto* voice = visibleButton(editor, "Con fixomic Voce");
        REQUIRE(original != nullptr);
        REQUIRE(voice != nullptr);
        CHECK(original->isEnabled());
        CHECK_FALSE(p->isCapturing());   // this one does not: the preview is what says no

        fake.canStartNow = false;
        editor.refresh();
        CHECK_FALSE(original->isEnabled());
        CHECK_FALSE(voice->isEnabled());

        fake.canStartNow = true;
        editor.refresh();
        CHECK(original->isEnabled());
        CHECK(voice->isEnabled());
    }
    SECTION("without a preview both buttons are off") {
        VoiceEditor editor(*p);
        editor.setMaximumHeight(10000);
        editor.refresh();
        auto* original = visibleButton(editor, "Originale");
        auto* voice = visibleButton(editor, "Con fixomic Voce");
        REQUIRE(original != nullptr);
        REQUIRE(voice != nullptr);
        CHECK_FALSE(original->isEnabled());
        CHECK_FALSE(voice->isEnabled());
        // Registra still works: it has nothing to stop.
        auto* again = visibleButton(editor, "Nuova registrazione");
        REQUIRE(again != nullptr);
        again->onClick();
        CHECK(p->isRecording());
    }
}

TEST_CASE("The listen row follows a preview that ends by itself and does not relayout at every tick", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    FakePreview fake;
    PreviewScope scope(&fake);
    auto p = makeProcessor();
    recordNoise(*p, 2.0);
    TryVoiceSection section;
    int layouts = 0;
    section.onLayoutChanged = [&] { ++layouts; };
    section.setBounds(0, 0, 388, 10);
    section.setSize(388, section.heightForWidth(388));
    section.refresh(*p);
    layouts = 0;

    fake.state().playing = true;
    fake.state().version = PreviewVersion::voice;
    fake.state().lengthSeconds = 2.0;
    section.refresh(*p);
    CHECK(layouts == 1);   // the warning appears
    for (int tick = 0; tick < 20; ++tick) {
        fake.state().positionSeconds = 0.1 * tick;
        section.refresh(*p);
    }
    CHECK(layouts == 1);   // a moving position only repaints

    fake.state().playing = false;   // the app stopped it (the app's tick, a window closing)
    section.refresh(*p);
    CHECK(layouts == 2);
    CHECK_FALSE(section.listenRow().voiceButton().getToggleState());
}

TEST_CASE("Prova la tua voce renders in light and dark with a recording playing", "[gui][voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    FakePreview fake;
    PreviewScope scope(&fake);
    auto p = makeProcessor();
    recordNoise(*p, 4.0);
    fake.state().playing = true;
    fake.state().version = PreviewVersion::voice;
    fake.state().lengthSeconds = 4.0;
    fake.state().positionSeconds = 1.5;
    fake.state().callListening = true;
    VoiceEditor editor(*p);
    editor.setMaximumHeight(10000);
    editor.refresh();
    const auto directory = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getNonexistentChildFile("fixomic-voice-listen", "", false);
    juce::String error;
    const auto files = writeSnapshots(directory, {{"voice-listen", &editor}}, error);
    INFO(error);
    REQUIRE(files.size() == 2);
    for (const auto& file : files) CHECK(file.getSize() > 0);
    if (const auto keep = juce::SystemStats::getEnvironmentVariable("FIXOMIC_VOICE_SNAPSHOTS", {}); keep.isNotEmpty())
        for (const auto& file : files)
            CHECK(file.copyFileTo(juce::File(keep).getChildFile(file.getFileName())));
    directory.deleteRecursively();
}
