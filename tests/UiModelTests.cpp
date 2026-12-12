#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "core/ClipWatch.h"
#include "ui/MainPanel.h"
#include "ui/StatusModel.h"
#include "ui/TrayIcon.h"
#include "support/GeometryPrinting.h"

#include <cmath>
#include <limits>

using fixomic::EngineState;
using fixomic::LatencyBreakdown;
using fixomic::PendingPermission;
using fixomic::mac::PrivacyPane;
using fixomic::ClipWatch;
using namespace fixomic::ui;

namespace {

juce::String utf8(const char* text) { return juce::String::fromUTF8(text); }

EngineSnapshot engine(EngineState state) {
    EngineSnapshot s;
    s.state = state;
    s.micSelected = true;
    return s;
}

} // namespace

// ---- presentStatus ----------------------------------------------------------------------------

TEST_CASE("presentStatus uses the decided status texts", "[ui]") {
    REQUIRE(presentStatus(engine(EngineState::Idle)).text == utf8("In attesa \u2014 nessuna app usa fixomic Mic"));
    REQUIRE(presentStatus(engine(EngineState::Running)).text == "Attivo");
    REQUIRE(presentStatus(engine(EngineState::MicMissing)).text
            == utf8("Microfono non collegato \u2014 fixomic Mic \u00e8 in silenzio"));
    REQUIRE(presentStatus(engine(EngineState::DriverMissing)).text == "Driver non installato");
    REQUIRE(presentStatus(engine(EngineState::UnsupportedSampleRate)).text == "Questo microfono non supporta 48 kHz");

    auto bypassed = engine(EngineState::Running);
    bypassed.globalBypass = true;
    REQUIRE(presentStatus(bypassed).text == utf8("Bypass \u2014 audio non elaborato"));
}

TEST_CASE("presentStatus covers the states the plan leaves open", "[ui]") {
    REQUIRE(presentStatus(engine(EngineState::Starting)).text == utf8("Avvio\u2026"));

    auto failed = engine(EngineState::Error);
    failed.lastError = "aggregate device not found";
    REQUIRE(presentStatus(failed).text == utf8("Errore \u2014 aggregate device not found"));
    failed.lastError = {};
    REQUIRE(presentStatus(failed).text == "Errore");

    auto noMic = engine(EngineState::MicMissing);
    noMic.micSelected = false;
    REQUIRE(presentStatus(noMic).text == utf8("Nessun microfono scelto \u2014 fixomic Mic \u00e8 in silenzio"));
}

TEST_CASE("presentStatus maps every state to one of the four icons", "[ui]") {
    REQUIRE(presentStatus(engine(EngineState::Running)).kind == StatusKind::Active);
    REQUIRE(presentStatus(engine(EngineState::Idle)).kind == StatusKind::Waiting);
    REQUIRE(presentStatus(engine(EngineState::Starting)).kind == StatusKind::Waiting);
    for (auto state : {EngineState::MicMissing, EngineState::DriverMissing, EngineState::UnsupportedSampleRate,
                       EngineState::Error})
        REQUIRE(presentStatus(engine(state)).kind == StatusKind::Problem);
    REQUIRE(presentStatus(engine(EngineState::Running)).state == EngineState::Running);
}

TEST_CASE("a pending permission prompt is a waiting state, not an error", "[ui]") {
    auto waiting = engine(EngineState::Error);
    waiting.lastError = "whatever the backend wrote";

    waiting.pendingPermission = PendingPermission::Microphone;
    auto shown = presentStatus(waiting);
    REQUIRE(shown.kind == StatusKind::Waiting);
    REQUIRE(shown.text == "In attesa del permesso per il microfono");

    waiting.pendingPermission = PendingPermission::SystemAudio;
    shown = presentStatus(waiting);
    REQUIRE(shown.kind == StatusKind::Waiting);
    REQUIRE(shown.text == "In attesa del permesso per l'audio di sistema");

    // Only Error carries the meaning: a stale value never hides another state.
    auto idle = engine(EngineState::Idle);
    idle.pendingPermission = PendingPermission::Microphone;
    REQUIRE(presentStatus(idle).text == utf8("In attesa \u2014 nessuna app usa fixomic Mic"));
}

TEST_CASE("global bypass shows unless a problem or a permission prompt matters more", "[ui]") {
    auto s = engine(EngineState::Running);
    s.globalBypass = true;
    REQUIRE(presentStatus(s).kind == StatusKind::Bypass);

    s.state = EngineState::Idle;   // the next call goes out raw too
    REQUIRE(presentStatus(s).kind == StatusKind::Bypass);
    REQUIRE(presentStatus(s).text == utf8("Bypass \u2014 audio non elaborato"));

    s.state = EngineState::MicMissing;
    REQUIRE(presentStatus(s).kind == StatusKind::Problem);

    s.state = EngineState::Error;
    s.pendingPermission = PendingPermission::SystemAudio;
    REQUIRE(presentStatus(s).kind == StatusKind::Waiting);
}

// AppController hands this to every fixomic Voce that learns, on each tick: when «Impara» gives up
// waiting for audio, it says why (spec section 4, «lo stato del motore»), in the panel's own words.
TEST_CASE("voiceNoAudioReason says why no audio reaches fixomic Voce, in the status line's words", "[ui][voice]") {
    auto noMic = engine(EngineState::MicMissing);
    noMic.micSelected = false;
    REQUIRE(voiceNoAudioReason(noMic) == utf8("Nessun microfono scelto — fixomic Mic è in silenzio"));
    REQUIRE(voiceNoAudioReason(engine(EngineState::MicMissing))
            == utf8("Microfono non collegato — fixomic Mic è in silenzio"));
    REQUIRE(voiceNoAudioReason(engine(EngineState::UnsupportedSampleRate)) == "Questo microfono non supporta 48 kHz");
    REQUIRE(voiceNoAudioReason(engine(EngineState::DriverMissing)) == "Driver non installato");

    auto denied = engine(EngineState::Error);
    denied.lastError = utf8("Permesso microfono negato: abilitalo in Impostazioni di Sistema → Privacy e "
                            "sicurezza → Microfono");
    REQUIRE(voiceNoAudioReason(denied) == presentStatus(denied).text);
    REQUIRE(voiceNoAudioReason(denied).startsWith(utf8("Errore — Permesso microfono negato")));
    REQUIRE(voiceNoAudioReason(engine(EngineState::Error)) == "Errore");

    auto prompt = engine(EngineState::Error);
    prompt.pendingPermission = PendingPermission::Microphone;
    REQUIRE(voiceNoAudioReason(prompt) == "In attesa del permesso per il microfono");

    auto bypassed = engine(EngineState::Running);
    bypassed.globalBypass = true;
    REQUIRE(voiceNoAudioReason(bypassed) == utf8("Bypass — audio non elaborato"));

    // Opening, idle or running: nothing in the engine stops the audio (the cause is elsewhere, for
    // example the Voce slot in bypass), so no reason.
    for (auto state : {EngineState::Starting, EngineState::Idle, EngineState::Running})
        REQUIRE(voiceNoAudioReason(engine(state)).isEmpty());
}

// The window of fixomic Voce says why it cannot record; the app computes it from the slot and the
// panel's Bypass on every tick (spec: the global Bypass is named first, it is what the user sees first).
TEST_CASE("voiceInactiveReason names the global bypass first", "[ui][voice]") {
    REQUIRE(voiceInactiveReason(false, false).isEmpty());
    REQUIRE(voiceInactiveReason(true, false) == "Attiva fixomic Voce nella catena per registrare");
    REQUIRE(voiceInactiveReason(true, true) == "Spegni Bypass nel pannello per registrare");
    REQUIRE(voiceInactiveReason(false, true) == "Spegni Bypass nel pannello per registrare");
}

// While the voice plays on the Mac's output fixomic Mic is silent, and the panel says so.
TEST_CASE("The panel says fixomic Mic is silent while the voice plays", "[ui][voice]") {
    const auto text = utf8("fixomic Mic in silenzio: stai riascoltando la tua voce");
    for (auto state : {EngineState::Idle, EngineState::Starting, EngineState::Running}) {
        auto s = engine(state);
        s.previewing = true;
        const auto shown = presentStatus(s);
        REQUIRE(shown.kind == StatusKind::Bypass);
        REQUIRE(shown.text == text);
        REQUIRE(shown.state == state);
        s.previewing = false;
        REQUIRE(presentStatus(s).text != text);
    }

    SECTION("a problem still wins") {
        for (auto state : {EngineState::MicMissing, EngineState::DriverMissing, EngineState::UnsupportedSampleRate,
                           EngineState::Error}) {
            auto s = engine(state);
            s.previewing = true;
            auto quiet = s;
            quiet.previewing = false;
            REQUIRE(presentStatus(s) == presentStatus(quiet));
            REQUIRE(presentStatus(s).kind == StatusKind::Problem);
        }
    }
    SECTION("a pending permission prompt still wins") {
        auto s = engine(EngineState::Error);
        s.pendingPermission = PendingPermission::Microphone;
        s.previewing = true;
        REQUIRE(presentStatus(s).kind == StatusKind::Waiting);
        REQUIRE(presentStatus(s).text == "In attesa del permesso per il microfono");
    }
    SECTION("it beats the global bypass") {
        auto s = engine(EngineState::Running);
        s.globalBypass = true;
        s.previewing = true;
        REQUIRE(presentStatus(s).text == text);
        s.previewing = false;
        REQUIRE(presentStatus(s).text == utf8("Bypass — audio non elaborato"));
    }
    SECTION("it is not a reason for a Voce that cannot get audio: Learn and recording are not told it") {
        auto s = engine(EngineState::Running);
        s.previewing = true;
        REQUIRE(voiceNoAudioReason(s).isEmpty());
        s.globalBypass = true;
        REQUIRE(voiceNoAudioReason(s) == utf8("Bypass — audio non elaborato"));
        s.state = EngineState::MicMissing;
        REQUIRE(voiceNoAudioReason(s) == presentStatus(engine(EngineState::MicMissing)).text);
    }
}

// ---- StatusModel: DriverMissing hold ----------------------------------------------------------

TEST_CASE("StatusModel shows DriverMissing only after it lasted the hold time", "[ui]") {
    StatusModel model;   // 1.5 s
    REQUIRE(StatusModel::kDriverMissingHoldSeconds == 1.5);
    REQUIRE(model.update(engine(EngineState::Running), 10.0).text == "Attivo");

    SECTION("a Core Audio restart: DriverMissing for 0.34 s never shows") {
        REQUIRE(model.update(engine(EngineState::DriverMissing), 20.0).text == "Attivo");
        REQUIRE(model.current().kind == StatusKind::Active);
        REQUIRE(model.recheckAt() == 21.5);
        REQUIRE(model.update(engine(EngineState::Starting), 20.34).text == utf8("Avvio\u2026"));
        REQUIRE_FALSE(model.recheckAt().has_value());
        REQUIRE(model.update(engine(EngineState::Running), 20.5).text == "Attivo");
        REQUIRE(model.update(engine(EngineState::Running), 22.0).text == "Attivo");
    }
    SECTION("a driver that is really gone shows once the hold elapsed") {
        model.update(engine(EngineState::DriverMissing), 20.0);
        REQUIRE(model.update(engine(EngineState::DriverMissing), 21.49).kind == StatusKind::Active);
        const auto& shown = model.update(engine(EngineState::DriverMissing), 21.5);
        REQUIRE(shown.text == "Driver non installato");
        REQUIRE(shown.kind == StatusKind::Problem);
        REQUIRE(shown.state == EngineState::DriverMissing);
        REQUIRE_FALSE(model.recheckAt().has_value());
        REQUIRE(model.update(engine(EngineState::DriverMissing), 30.0).kind == StatusKind::Problem);
        // Back: shown at once.
        REQUIRE(model.update(engine(EngineState::Idle), 31.0).kind == StatusKind::Waiting);
    }
    SECTION("an interrupted DriverMissing restarts the hold") {
        model.update(engine(EngineState::DriverMissing), 20.0);
        model.update(engine(EngineState::Running), 21.0);
        model.update(engine(EngineState::DriverMissing), 21.2);
        REQUIRE(model.recheckAt() == Catch::Approx(22.7));
        REQUIRE(model.update(engine(EngineState::DriverMissing), 22.0).kind == StatusKind::Active);
        REQUIRE(model.update(engine(EngineState::DriverMissing), 22.7).kind == StatusKind::Problem);
    }
}

TEST_CASE("StatusModel starts on the Starting presentation and holds DriverMissing at launch too", "[ui]") {
    StatusModel model;
    REQUIRE(model.current().text == utf8("Avvio\u2026"));
    REQUIRE(model.current().kind == StatusKind::Waiting);
    REQUIRE(model.update(engine(EngineState::DriverMissing), 0.0).text == utf8("Avvio\u2026"));
    REQUIRE(model.update(engine(EngineState::DriverMissing), 1.5).text == "Driver non installato");
}

TEST_CASE("StatusModel hold time is injectable", "[ui]") {
    StatusModel immediate(0.0);
    REQUIRE(immediate.update(engine(EngineState::DriverMissing), 5.0).kind == StatusKind::Problem);

    StatusModel slow(3.0);
    slow.update(engine(EngineState::DriverMissing), 5.0);
    REQUIRE(slow.recheckAt() == 8.0);
    REQUIRE(slow.update(engine(EngineState::DriverMissing), 7.9).kind == StatusKind::Waiting);
    REQUIRE(slow.update(engine(EngineState::DriverMissing), 8.0).kind == StatusKind::Problem);
}

TEST_CASE("StatusModel passes other states through at once", "[ui]") {
    StatusModel model;
    auto bypassed = engine(EngineState::Running);
    bypassed.globalBypass = true;
    REQUIRE(model.update(bypassed, 1.0).kind == StatusKind::Bypass);
    REQUIRE(model.update(engine(EngineState::MicMissing), 1.1).kind == StatusKind::Problem);
    REQUIRE_FALSE(model.recheckAt().has_value());
}

// ---- route strip ------------------------------------------------------------------------------

TEST_CASE("routeFor marks the stations the voice passes through", "[ui]") {
    const RouteInputs all{true, false, true};

    SECTION("running: every stage in service, in the active ink") {
        const auto route = routeFor(presentStatus(engine(EngineState::Running)), all);
        REQUIRE(route == RouteStrip{StatusKind::Active, StationState::InService, StationState::InService,
                                    StationState::InService, StationState::InService});
    }
    SECTION("running without AEC, without a working reference, or with an empty chain") {
        const auto running = presentStatus(engine(EngineState::Running));
        REQUIRE(routeFor(running, {false, false, true}).echo == StationState::Skipped);
        REQUIRE(routeFor(running, {true, true, true}).echo == StationState::Skipped);
        REQUIRE(routeFor(running, {true, false, false}).chain == StationState::Skipped);
        REQUIRE(routeFor(running, {true, false, false}).output == StationState::InService);
    }
    SECTION("bypass while running: AEC and chain are skipped, the voice still goes out") {
        auto s = engine(EngineState::Running);
        s.globalBypass = true;
        const auto route = routeFor(presentStatus(s), all);
        REQUIRE(route == RouteStrip{StatusKind::Bypass, StationState::InService, StationState::Skipped,
                                    StationState::Skipped, StationState::InService});
    }
    SECTION("idle, starting or waiting for a permission: nothing in service") {
        const RouteStrip nothing{StatusKind::Waiting, StationState::Skipped, StationState::Skipped,
                                 StationState::Skipped, StationState::Skipped};
        REQUIRE(routeFor(presentStatus(engine(EngineState::Idle)), all) == nothing);
        REQUIRE(routeFor(presentStatus(engine(EngineState::Starting)), all) == nothing);

        auto waiting = engine(EngineState::Error);
        waiting.pendingPermission = PendingPermission::Microphone;
        REQUIRE(routeFor(presentStatus(waiting), all) == nothing);
        waiting.pendingPermission = PendingPermission::SystemAudio;
        REQUIRE(routeFor(presentStatus(waiting), all) == nothing);   // no closed station: not a problem
    }
    SECTION("the problem station is closed") {
        REQUIRE(routeFor(presentStatus(engine(EngineState::MicMissing)), all).microphone == StationState::Closed);
        REQUIRE(routeFor(presentStatus(engine(EngineState::UnsupportedSampleRate)), all).microphone
                == StationState::Closed);
        const auto noDriver = routeFor(presentStatus(engine(EngineState::DriverMissing)), all);
        REQUIRE(noDriver.output == StationState::Closed);
        REQUIRE(noDriver.microphone == StationState::Skipped);
        REQUIRE(noDriver.line == StatusKind::Problem);
        const auto error = routeFor(presentStatus(engine(EngineState::Error)), all);
        REQUIRE(error == RouteStrip{StatusKind::Problem, StationState::Skipped, StationState::Skipped,
                                    StationState::Skipped, StationState::Skipped});
    }
}

// ---- notices ----------------------------------------------------------------------------------

TEST_CASE("collectNotices lists the warning with its pane, then the startup warnings", "[ui]") {
    REQUIRE(collectNotices({}, std::nullopt, {}).empty());

    const auto notices = collectNotices("tap silent", PrivacyPane::SystemAudio, {"Nectar missing", "Gate missing"});
    REQUIRE(notices.size() == 3);
    REQUIRE(notices[0] == Notice{"tap silent", PrivacyPane::SystemAudio});
    REQUIRE(notices[1] == Notice{"Nectar missing", std::nullopt});
    REQUIRE(notices[2] == Notice{"Gate missing", std::nullopt});

    REQUIRE(collectNotices({}, PrivacyPane::SystemAudio, {}).empty());   // no text, no row
}

TEST_CASE("collectNotices merges more than two startup warnings into one capped row", "[ui]") {
    REQUIRE(kMaxStartupNotices == 2);
    const std::vector<juce::String> three{utf8("Nectar 4: non \u00e8 stato possibile caricarlo (not installed)"),
                                          utf8("Gate: non \u00e8 stato possibile caricarlo"),
                                          "EQ: descrizione del plugin non valida"};
    const auto notices = collectNotices("tap silent", PrivacyPane::SystemAudio, three);
    REQUIRE(notices.size() == 2);
    REQUIRE(notices[0] == Notice{"tap silent", PrivacyPane::SystemAudio});
    REQUIRE(notices[1].text
            == utf8("3 avvisi all\u2019avvio: Nectar 4: non \u00e8 stato possibile caricarlo (not installed); "
                    "Gate: non \u00e8 stato possibile caricarlo; EQ: descrizione del plugin non valida"));
    REQUIRE_FALSE(notices[1].settingsPane.has_value());
    REQUIRE(notices[1].maxLines == kMergedNoticeMaxLines);
    REQUIRE(kMergedNoticeMaxLines == 3);

    // However many, still one row; empty entries do not count.
    std::vector<juce::String> many(40, utf8("Plugin: non \u00e8 stato possibile caricarlo"));
    many.push_back({});
    const auto merged = collectNotices({}, std::nullopt, many);
    REQUIRE(merged.size() == 1);
    REQUIRE(merged[0].text.startsWith(utf8("40 avvisi all\u2019avvio: ")));

    // Up to two stay separate rows, uncapped.
    const auto two = collectNotices({}, std::nullopt, {"A: x", "", "B: y"});
    REQUIRE(two.size() == 2);
    REQUIRE(two[1] == Notice{"B: y", std::nullopt});
    REQUIRE(two[1].maxLines == 0);
}

// ---- formatting -------------------------------------------------------------------------------

TEST_CASE("latency is formatted in milliseconds with a decimal comma", "[ui]") {
    REQUIRE(formatMs(12.66) == "12,7 ms");
    REQUIRE(formatMs(0.0) == "0,0 ms");
    REQUIRE(formatMs(5.333) == "5,3 ms");

    const LatencyBreakdown b{48000.0, 24, 32, 256, 912, 0};
    REQUIRE(formatLatencyTotal(b) == formatMs(b.totalMs()));
    REQUIRE(formatLatencyTotal(b) == "25,5 ms");
    REQUIRE(formatLatencyDetail(b) == utf8("Buffer 5,3 \u00b7 eco 19,0 \u00b7 plugin 0,0 \u00b7 dispositivi 1,2 ms"));

    REQUIRE(formatLatencyTotal(LatencyBreakdown{0.0, 0, 0, 0, 0, 0}) == "0,0 ms");
}

TEST_CASE("formatErle shows a neutral placeholder until the AEC measured something", "[ui]") {
    REQUIRE(formatErle(std::numeric_limits<float>::quiet_NaN()) == utf8("\u2014"));
    REQUIRE(formatErle(std::numeric_limits<float>::infinity()) == utf8("\u2014"));
    REQUIRE(formatErle(23.6f) == "24 dB");
    REQUIRE(formatErle(0.2f) == "0 dB");
    REQUIRE(formatErle(-3.0f) == "0 dB");   // the output louder than the mic is "nothing removed"
}

TEST_CASE("meterFraction maps -60..0 dBFS to the bar", "[ui]") {
    REQUIRE(kMeterFloorDb == -60.0f);
    REQUIRE(meterFraction(-60.0f) == 0.0f);
    REQUIRE(meterFraction(-100.0f) == 0.0f);
    REQUIRE(meterFraction(0.0f) == 1.0f);
    REQUIRE(meterFraction(6.0f) == 1.0f);
    REQUIRE(meterFraction(-30.0f) == Catch::Approx(0.5f));
    REQUIRE(meterFraction(std::numeric_limits<float>::quiet_NaN()) == 0.0f);
}

// ---- panel window geometry --------------------------------------------------------------------

TEST_CASE("the panel window sits under the icon and never runs off the display", "[ui]") {
    const juce::Rectangle<int> userArea{0, 30, 1710, 1070};   // under a 30 pt menu bar
    const juce::Rectangle<int> icon{1366, 0, 38, 30};
    const juce::Point<int> mouse{700, 400};

    SECTION("centred under the icon, 6 pt below the menu bar, at its preferred height") {
        const auto bounds = panelWindowBounds(icon, mouse, userArea, 360, 418);
        REQUIRE(bounds == juce::Rectangle<int>(1205, 36, 360, 418));
    }
    SECTION("kept inside the display horizontally") {
        REQUIRE(panelWindowBounds(juce::Rectangle<int>{1690, 0, 20, 30}, mouse, userArea, 360, 418).getRight()
                == 1710 - 8);
        REQUIRE(panelWindowBounds(juce::Rectangle<int>{0, 0, 20, 30}, mouse, userArea, 360, 418).getX() == 8);
    }
    SECTION("taller than the display: clamped to the user area, 8 pt above its bottom") {
        const auto bounds = panelWindowBounds(icon, mouse, userArea, 360, 3000);
        REQUIRE(bounds.getY() == 36);
        REQUIRE(bounds.getBottom() == 1100 - 8);
        REQUIRE(bounds.getHeight() == 1056);
    }
    SECTION("on a display too short even for the minimum, 160 pt still show") {
        REQUIRE(panelWindowBounds(icon, mouse, {0, 30, 1710, 100}, 360, 418).getHeight() == 160);
    }
    SECTION("no icon position: under the mouse, at the top of the user area") {
        const auto bounds = panelWindowBounds(std::nullopt, mouse, userArea, 360, 418);
        REQUIRE(bounds == juce::Rectangle<int>(520, 36, 360, 418));
    }
}

// ---- plugin editors beside the panel ----------------------------------------------------------

TEST_CASE("a plugin editor opens beside the panel, inside the panel's display", "[ui]") {
    const juce::Rectangle<int> userArea{0, 30, 1710, 1070};   // under a 30 pt menu bar
    const std::vector<juce::Rectangle<int>> display{userArea};
    const juce::Rectangle<int> panel{1205, 36, 360, 418};     // under the icon (panelWindowBounds)
    const juce::Point<int> editor{500, 300};                  // its frame, title bar included

    SECTION("to the panel's left, 8 pt apart, the tops aligned") {
        REQUIRE(editorBesidePanel(panel, display, editor, std::nullopt) == juce::Point<int>(697, 36));
        // Exactly as wide as the room on the left: still there.
        REQUIRE(editorBesidePanel({508, 36, 360, 418}, display, editor, std::nullopt) == juce::Point<int>(0, 36));
    }
    SECTION("no room on the left: to the panel's right") {
        REQUIRE(editorBesidePanel({507, 36, 360, 418}, display, editor, std::nullopt) == juce::Point<int>(875, 36));
        REQUIRE(editorBesidePanel({100, 36, 360, 418}, display, editor, std::nullopt) == juce::Point<int>(468, 36));
    }
    SECTION("room on neither side: at the user area's left edge, over the panel") {
        const std::vector<juce::Rectangle<int>> narrow{{0, 30, 1000, 870}};
        REQUIRE(editorBesidePanel({320, 36, 360, 418}, narrow, editor, std::nullopt) == juce::Point<int>(0, 36));
        // Wider than the whole user area: the same.
        REQUIRE(editorBesidePanel(panel, display, {1800, 300}, std::nullopt) == juce::Point<int>(0, 36));
    }
    SECTION("further editors cascade 24 pt down from the previous one, still beside the panel") {
        REQUIRE(editorBesidePanel(panel, display, editor, 36) == juce::Point<int>(697, 60));
        REQUIRE(editorBesidePanel(panel, display, {300, 200}, 60) == juce::Point<int>(897, 84));
    }
    SECTION("always clamped vertically inside the user area") {
        // Cascaded past the bottom: its bottom on the user area's.
        REQUIRE(editorBesidePanel(panel, display, editor, 900) == juce::Point<int>(697, 1100 - 300));
        // Taller than the user area: its title bar stays reachable, at the top.
        REQUIRE(editorBesidePanel(panel, display, {500, 2000}, std::nullopt) == juce::Point<int>(697, 30));
        // Above the user area (a previous editor dragged up there): moved down into it.
        REQUIRE(editorBesidePanel(panel, display, editor, -100) == juce::Point<int>(697, 30));
    }
    SECTION("multiple displays: the panel's display, never the one next to it") {
        // The main display, then a taller one at its right, with a 25 pt menu bar.
        const std::vector<juce::Rectangle<int>> two{{0, 30, 1440, 870}, {1440, 25, 1920, 1055}};
        // The panel on the second display, near its left edge: the left side would cross onto the
        // main display, so the editor goes right; clamped against the second display (on the main
        // one this 1000 pt editor would be pushed up to y = 30).
        REQUIRE(editorBesidePanel({1460, 31, 360, 600}, two, {500, 1000}, std::nullopt) == juce::Point<int>(1828, 31));
        // A panel across both: the display holding most of it.
        REQUIRE(editorBesidePanel({1400, 31, 360, 600}, two, editor, std::nullopt) == juce::Point<int>(1768, 31));
        // On the main display: its left side, as with one display.
        REQUIRE(editorBesidePanel({1000, 36, 360, 418}, two, editor, std::nullopt) == juce::Point<int>(492, 36));
    }
}

TEST_CASE("the panel stays open while fixomic is the foreground app, or while it holds itself open", "[ui]") {
    // The focus went from the panel to one of fixomic's plugin editors (or came back from one).
    REQUIRE(panelStaysOpen(true, false));
    // Another app or the desktop was clicked, even with an editor focused at the time.
    REQUIRE_FALSE(panelStaysOpen(false, false));
    // The administrator dialog or the microphone prompt: another process's, the panel holds itself open.
    REQUIRE(panelStaysOpen(false, true));
    REQUIRE(panelStaysOpen(true, true));
}

// ---- ClipWatch --------------------------------------------------------------------------------

TEST_CASE("ClipWatch warns about a microphone that clips again and again, not about one peak", "[ui][clip]") {
    ClipWatch watch;
    int ticks = 0;   // one reading every 0.2 s, as AppController's timer
    std::uint32_t count = 0;
    const auto tick = [&](std::uint32_t clippedBlocks, bool running = true) {
        count += clippedBlocks;
        return watch.update(count, running, 0.2 * ++ticks);
    };

    REQUIRE_FALSE(watch.clipping());
    REQUIRE_FALSE(tick(0));   // the first reading is the baseline

    SECTION("one peak (a plosive, a cough) is not a warning") {
        REQUIRE_FALSE(tick(4));
        for (int i = 0; i < 100; ++i) REQUIRE_FALSE(tick(0));
        REQUIRE_FALSE(watch.clipping());
    }
    SECTION("clipping in kTicksToWarn readings within the window is") {
        REQUIRE_FALSE(tick(1));
        for (int i = 0; i < 20; ++i) tick(0);   // 4 s apart: still within the 10 s window
        REQUIRE_FALSE(tick(2));
        REQUIRE(tick(1));                       // changed
        REQUIRE(watch.clipping());
        REQUIRE_FALSE(tick(3));                 // still on: no change
    }
    SECTION("readings too far apart are not") {
        tick(1);
        for (int i = 0; i < 30; ++i) tick(0);
        tick(1);
        for (int i = 0; i < 30; ++i) tick(0);
        tick(1);
        REQUIRE_FALSE(watch.clipping());
    }
    SECTION("it stays on until kQuietSeconds pass with no clipping") {
        tick(1);
        tick(1);
        tick(1);
        REQUIRE(watch.clipping());
        const int quietTicks = static_cast<int>(ClipWatch::kQuietSeconds / 0.2);
        for (int i = 0; i < quietTicks - 2; ++i) REQUIRE_FALSE(tick(0));
        REQUIRE(watch.clipping());
        tick(0);
        tick(0);
        REQUIRE_FALSE(watch.clipping());
    }
    SECTION("it stays on across the pauses of a conversation") {
        tick(1);
        tick(1);
        tick(1);
        for (int i = 0; i < 75; ++i) tick(0);   // 15 s of silence: past the window, within kQuietSeconds
        REQUIRE(watch.clipping());
        REQUIRE_FALSE(tick(1));                  // one clipped reading: on still, and kept on 30 s more
        for (int i = 0; i < 100; ++i) tick(0);
        REQUIRE(watch.clipping());
    }
    SECTION("it goes off at once when the mic stops running, and the count starts over") {
        tick(1);
        tick(1);
        tick(1);
        REQUIRE(tick(0, false));
        REQUIRE_FALSE(watch.clipping());
        // Blocks counted while it was not running, or across the restart, are not readings.
        count += 50;
        REQUIRE_FALSE(tick(0));
        REQUIRE_FALSE(tick(1));
        REQUIRE_FALSE(watch.clipping());
    }
    SECTION("reset() forgets the readings: the volume was just changed") {
        tick(1);
        tick(1);
        tick(1);
        REQUIRE(watch.clipping());
        watch.reset();
        REQUIRE_FALSE(watch.clipping());
        REQUIRE_FALSE(tick(1));   // a new baseline first
        REQUIRE_FALSE(tick(1));
        REQUIRE_FALSE(tick(1));
        REQUIRE(tick(1));
    }
    SECTION("a count that wraps around is still a reading") {
        ClipWatch wrapping;
        REQUIRE_FALSE(wrapping.update(0xFFFFFFFFu, true, 1.0));
        wrapping.update(1u, true, 1.2);
        wrapping.update(2u, true, 1.4);
        REQUIRE(wrapping.update(3u, true, 1.6));
    }
}

// ---- input volume text --------------------------------------------------------------------------

TEST_CASE("formatVolume shows decibels with a sign, or a percentage without them", "[ui]") {
    REQUIRE(formatVolume(1.0f, 12.0f) == "+12 dB");
    REQUIRE(formatVolume(0.66f, 0.0f) == "0 dB");
    REQUIRE(formatVolume(0.3f, -7.6f) == utf8("−8 dB"));
    REQUIRE(formatVolume(0.3f, -0.4f) == "0 dB");   // never "-0 dB"
    REQUIRE(formatVolume(0.456f, std::nullopt) == "46%");
}

TEST_CASE("the clipping notice offers the volume only when macOS can change it", "[ui][clip]") {
    REQUIRE(clippingNoticeText(true) == utf8("Il microfono satura: chi ti ascolta sente la voce distorta."));
    REQUIRE(clippingNoticeText(false)
            == utf8("Il microfono satura: chi ti ascolta sente la voce distorta. Abbassa il volume dal microfono "
                    "o dalla sua app."));
}

// ---- menu-bar icon --------------------------------------------------------------------------------

namespace {

bool samePixels(const juce::Image& a, const juce::Image& b) {
    if (a.getBounds() != b.getBounds()) return false;
    for (int y = 0; y < a.getHeight(); ++y)
        for (int x = 0; x < a.getWidth(); ++x)
            if (a.getPixelAt(x, y) != b.getPixelAt(x, y)) return false;
    return true;
}

} // namespace

TEST_CASE("the menu-bar icon of a microphone that clips: the active one with the problem badge", "[ui][clip]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto active = TrayIcon::iconImage(StatusKind::Active);
    const auto clipping = TrayIcon::iconImage(StatusKind::Active, true);
    REQUIRE_FALSE(samePixels(active, clipping));
    REQUIRE_FALSE(samePixels(clipping, TrayIcon::iconImage(StatusKind::Problem)));
    // The badge sits where the problem one does: the capsule stays filled, the corner changes.
    REQUIRE(clipping.getPixelAt(20, 10).getAlpha() == active.getPixelAt(20, 10).getAlpha());
    REQUIRE_FALSE(samePixels(TrayIcon::iconImage(StatusKind::Bypass), TrayIcon::iconImage(StatusKind::Bypass, true)));
    // Nothing runs while waiting or in a problem state: no badge to add.
    REQUIRE(samePixels(TrayIcon::iconImage(StatusKind::Waiting), TrayIcon::iconImage(StatusKind::Waiting, true)));
    REQUIRE(samePixels(TrayIcon::iconImage(StatusKind::Problem), TrayIcon::iconImage(StatusKind::Problem, true)));
}

TEST_CASE("the icon's tooltip names the clipping", "[ui][clip]") {
    REQUIRE(trayTooltip(false) == "fixomic");
    REQUIRE(trayTooltip(true) == utf8("fixomic \u2014 il microfono satura"));
}
