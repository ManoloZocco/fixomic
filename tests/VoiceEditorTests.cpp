#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_audio_processors/juce_audio_processors.h>

#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <functional>
#include <set>
#include <vector>

#include "app/AppController.h"
#include "plugins/PluginWindows.h"
#include "support/VoiceSignals.h"
#include "ui/Snapshot.h"
#include "ui/VoiceEditor.h"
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
    CHECK(closedHeight <= 760);   // fits a 13" laptop with its title bar and the Dock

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
    auto* level = findChild<LevelMeter>(editor, [](LevelMeter&) { return true; });
    REQUIRE(level != nullptr);
    CHECK(shownIn(editor, *level));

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
