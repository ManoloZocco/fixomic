#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>
#include <set>
#include <string>

#include "voice/VoiceSettings.h"

using Catch::Approx;
using namespace fixomic::voice;

namespace {

constexpr PresetId kAllPresets[] = {PresetId::clearCall, PresetId::warmFull, PresetId::noisyRoom,
                                    PresetId::natural};

// A plausible speaking voice: -60 dBFS noise, -30 dBFS speech, flat spectrum, a few sibilants.
Measures baseMeasures() {
    Measures m;
    m.noiseDb = -60.0f;
    m.speechDb = -30.0f;
    m.peakDb = -12.0f;
    m.sibilanceDb = -10.0f;
    m.sibilantFraction = 0.0f;
    m.speechSeconds = 8.0f;
    return m;
}

float makeupFor(float speechDb, float thresholdDb, float ratio, float kneeDb) {
    const float g = Compressor::staticGainDb(speechDb, thresholdDb, ratio, kneeDb);
    return std::clamp(kTargetSpeechDb - (speechDb + g), -6.0f, 20.0f);
}

} // namespace

TEST_CASE("Every preset matches the spec table", "[voice]") {
    SECTION("Chiara in chiamata") {
        const auto& s = presetShape(PresetId::clearCall);
        const auto& v = s.base;
        CHECK(v.gate.hysteresisDb == Approx(6.0f));
        CHECK(v.gate.rangeDb == Approx(-15.0f));
        CHECK(v.gate.holdMs == Approx(100.0f));
        CHECK(v.gate.releaseMs == Approx(150.0f));
        CHECK(s.gateFraction == Approx(0.40f));
        CHECK(v.eq.hpOn);
        CHECK(v.eq.hpHz == Approx(90.0f));
        CHECK(v.eq.bodyDb == Approx(0.0f));
        CHECK(v.eq.bodyHz == Approx(150.0f));
        CHECK(v.eq.mudDb == Approx(-2.0f));
        CHECK(v.eq.mudHz == Approx(300.0f));
        CHECK(v.eq.mudQ == Approx(1.0f));
        CHECK(v.eq.presenceDb == Approx(2.5f));
        CHECK(v.eq.presenceHz == Approx(3500.0f));
        CHECK(v.eq.presenceQ == Approx(0.9f));
        CHECK(v.eq.airDb == Approx(1.5f));
        CHECK(v.eq.airHz == Approx(10000.0f));
        CHECK(v.comp.ratio == Approx(3.0f));
        CHECK(v.comp.kneeDb == Approx(6.0f));
        CHECK(v.comp.attackMs == Approx(8.0f));
        CHECK(v.comp.releaseMs == Approx(120.0f));
        CHECK(s.compDepthDb == Approx(6.0f));
        CHECK(v.ess.hz == Approx(5500.0f));
        CHECK(v.ess.thresholdDb == Approx(-8.0f));
        CHECK(v.ess.maxReductionDb == Approx(8.0f));
        CHECK(v.lim.ceilingDb == Approx(-1.0f));
    }
    SECTION("Calda e piena") {
        const auto& s = presetShape(PresetId::warmFull);
        const auto& v = s.base;
        CHECK(v.gate.hysteresisDb == Approx(6.0f));
        CHECK(v.gate.rangeDb == Approx(-12.0f));
        CHECK(v.gate.holdMs == Approx(120.0f));
        CHECK(v.gate.releaseMs == Approx(200.0f));
        CHECK(s.gateFraction == Approx(0.35f));
        CHECK(v.eq.hpHz == Approx(70.0f));
        CHECK(v.eq.bodyDb == Approx(2.5f));
        CHECK(v.eq.bodyHz == Approx(150.0f));
        CHECK(v.eq.mudDb == Approx(-1.5f));
        CHECK(v.eq.mudHz == Approx(400.0f));
        CHECK(v.eq.mudQ == Approx(1.0f)); // no Q in the table: the default stays
        CHECK(v.eq.presenceDb == Approx(1.0f));
        CHECK(v.eq.presenceHz == Approx(2500.0f));
        CHECK(v.eq.airDb == Approx(-1.0f));
        CHECK(v.eq.airHz == Approx(9000.0f));
        CHECK(v.comp.ratio == Approx(2.5f));
        CHECK(v.comp.kneeDb == Approx(8.0f));
        CHECK(v.comp.attackMs == Approx(20.0f));
        CHECK(v.comp.releaseMs == Approx(200.0f));
        CHECK(s.compDepthDb == Approx(8.0f));
        CHECK(v.ess.hz == Approx(5000.0f));
        CHECK(v.ess.thresholdDb == Approx(-9.0f));
        CHECK(v.ess.maxReductionDb == Approx(6.0f));
        CHECK(v.lim.ceilingDb == Approx(-1.0f));
    }
    SECTION("Stanza rumorosa") {
        const auto& s = presetShape(PresetId::noisyRoom);
        const auto& v = s.base;
        CHECK(v.gate.hysteresisDb == Approx(8.0f));
        CHECK(v.gate.rangeDb == Approx(-30.0f));
        CHECK(v.gate.holdMs == Approx(150.0f));
        CHECK(v.gate.releaseMs == Approx(150.0f));
        CHECK(s.gateFraction == Approx(0.50f));
        CHECK(v.eq.hpHz == Approx(120.0f));
        CHECK(v.eq.bodyDb == Approx(0.0f));
        CHECK(v.eq.mudDb == Approx(-3.0f));
        CHECK(v.eq.mudHz == Approx(250.0f));
        CHECK(v.eq.mudQ == Approx(1.2f));
        CHECK(v.eq.presenceDb == Approx(2.0f));
        CHECK(v.eq.presenceHz == Approx(3000.0f));
        CHECK(v.eq.airDb == Approx(-1.0f));
        CHECK(v.eq.airHz == Approx(8000.0f));
        CHECK(v.comp.ratio == Approx(3.0f));
        CHECK(v.comp.kneeDb == Approx(6.0f));
        CHECK(v.comp.attackMs == Approx(10.0f));
        CHECK(v.comp.releaseMs == Approx(150.0f));
        CHECK(s.compDepthDb == Approx(6.0f));
        CHECK(v.ess.hz == Approx(6000.0f));
        CHECK(v.ess.thresholdDb == Approx(-8.0f));
        CHECK(v.ess.maxReductionDb == Approx(8.0f));
    }
    SECTION("Naturale") {
        const auto& s = presetShape(PresetId::natural);
        const auto& v = s.base;
        CHECK(v.gate.hysteresisDb == Approx(6.0f));
        CHECK(v.gate.rangeDb == Approx(-10.0f));
        CHECK(v.gate.holdMs == Approx(150.0f));
        CHECK(v.gate.releaseMs == Approx(250.0f));
        CHECK(s.gateFraction == Approx(0.30f));
        CHECK(v.eq.hpHz == Approx(80.0f));
        CHECK(v.eq.bodyDb == Approx(0.0f));
        CHECK(v.eq.mudDb == Approx(0.0f));
        CHECK(v.eq.presenceDb == Approx(0.0f));
        CHECK(v.eq.airDb == Approx(0.0f));
        CHECK(v.comp.ratio == Approx(2.0f));
        CHECK(v.comp.kneeDb == Approx(10.0f));
        CHECK(v.comp.attackMs == Approx(15.0f));
        CHECK(v.comp.releaseMs == Approx(180.0f));
        CHECK(s.compDepthDb == Approx(4.0f));
        CHECK(v.ess.hz == Approx(6000.0f));
        CHECK(v.ess.thresholdDb == Approx(-6.0f));
        CHECK(v.ess.maxReductionDb == Approx(6.0f));
    }
    SECTION("what the table does not say stays at the module defaults") {
        const GateParams g;
        const DeEsserParams d;
        const LimiterParams l;
        for (PresetId id : kAllPresets) {
            const auto& v = presetShape(id).base;
            CHECK(v.gate.on);
            CHECK(v.eq.on);
            CHECK(v.comp.on);
            CHECK(v.ess.on);
            CHECK(v.lim.on);
            CHECK(v.eq.hpOn);
            CHECK(v.eq.bodyHz == Approx(150.0f));
            CHECK(v.gate.attackMs == Approx(g.attackMs));
            CHECK(v.ess.ratio == Approx(d.ratio));
            CHECK(v.ess.attackMs == Approx(d.attackMs));
            CHECK(v.ess.releaseMs == Approx(d.releaseMs));
            CHECK(v.lim.ceilingDb == Approx(-1.0f));
            CHECK(v.lim.releaseMs == Approx(l.releaseMs));
        }
    }
}

TEST_CASE("Preset keys and names", "[voice]") {
    CHECK(presetKey(PresetId::clearCall) == "clear-call");
    CHECK(presetKey(PresetId::warmFull) == "warm-full");
    CHECK(presetKey(PresetId::noisyRoom) == "noisy-room");
    CHECK(presetKey(PresetId::natural) == "natural");
    CHECK(presetName(PresetId::clearCall) == juce::String::fromUTF8("Chiara in chiamata"));
    CHECK(presetName(PresetId::warmFull) == juce::String::fromUTF8("Calda e piena"));
    CHECK(presetName(PresetId::noisyRoom) == juce::String::fromUTF8("Stanza rumorosa"));
    CHECK(presetName(PresetId::natural) == juce::String::fromUTF8("Naturale"));

    for (PresetId id : kAllPresets) {
        const auto back = presetFromKey(presetKey(id));
        REQUIRE(back.has_value());
        CHECK(*back == id);
    }
    CHECK_FALSE(presetFromKey("").has_value());
    CHECK_FALSE(presetFromKey("Clear-Call").has_value());
    CHECK_FALSE(presetFromKey("future-preset").has_value());
}

TEST_CASE("Parameter ids are unique, named and round-trip through getValue and setValue", "[voice]") {
    const auto& specs = paramSpecs();
    // gate 7 + eq 13 + compressor 7 + de-esser 7 + limiter 3: one per field of VoiceSettings
    REQUIRE(specs.size() == 37);

    std::set<std::string> ids;
    for (const auto& spec : specs) {
        const std::string id = spec.id;
        INFO(id);
        CHECK(ids.insert(id).second);
        CHECK(id == juce::String(id).toLowerCase().toStdString());
        const bool prefixed = id.rfind("gate_", 0) == 0 || id.rfind("eq_", 0) == 0 || id.rfind("comp_", 0) == 0 ||
                              id.rfind("ess_", 0) == 0 || id.rfind("lim_", 0) == 0;
        CHECK(prefixed);
        CHECK(juce::String(spec.name).isNotEmpty());
        CHECK(spec.min < spec.max);
        CHECK(spec.step > 0.0f);
        if (spec.isBool) {
            CHECK(spec.min == 0.0f);
            CHECK(spec.max == 1.0f);
        }
    }
    // The ids named in the brief
    for (const char* id : {"gate_open_db", "gate_hysteresis_db", "eq_hp_on", "eq_presence_db", "comp_makeup_db",
                           "ess_max_reduction_db", "lim_ceiling_db"}) {
        CHECK(ids.count(id) == 1);
    }

    // Names are unique inside a module (the editor shows one section per module)
    std::set<std::string> moduleNames;
    for (const auto& spec : specs) {
        const std::string id = spec.id;
        CHECK(moduleNames.insert(id.substr(0, id.find('_')) + "/" + spec.name).second);
    }

    SECTION("every id reads and writes its own field") {
        const VoiceSettings reference;
        for (const auto& spec : specs) {
            INFO(spec.id);
            VoiceSettings s;
            const float original = getValue(s, spec.id);
            // a value that differs from the default: the other end of the range, or the flipped switch
            const float value = spec.isBool ? 1.0f - original : (original < spec.max ? spec.max : spec.min);
            setValue(s, spec.id, value);
            CHECK(getValue(s, spec.id) == Approx(value));
            // and nothing else moved
            for (const auto& spec2 : specs) {
                if (std::string(spec2.id) == spec.id) continue;
                CHECK(getValue(s, spec2.id) == getValue(reference, spec2.id));
            }
        }
    }
    SECTION("access by position reads and writes the same field as access by id") {
        for (size_t index = 0; index < specs.size(); ++index) {
            const auto& spec = specs[index];
            INFO(spec.id);
            VoiceSettings byId;
            VoiceSettings byIndex;
            const float value = spec.isBool ? 1.0f - getValue(byId, spec.id) : 0.5f * (spec.min + spec.max) + spec.step;
            setValue(byId, spec.id, value);
            setValueAt(byIndex, index, value);
            CHECK(getValueAt(byIndex, index) == getValue(byId, spec.id));
            for (size_t other = 0; other < specs.size(); ++other) {
                CHECK(getValueAt(byIndex, other) == getValue(byId, specs[other].id));
            }
        }
        // out of range positions and non-finite values do nothing
        VoiceSettings s;
        setValueAt(s, specs.size(), 5.0f);
        setValueAt(s, 1, std::numeric_limits<float>::quiet_NaN());
        CHECK(getValueAt(s, specs.size()) == 0.0f);
        CHECK(getValue(s, specs[1].id) == getValue(VoiceSettings{}, specs[1].id));
    }
    SECTION("the table starts from the struct defaults") {
        const VoiceSettings s;
        CHECK(getValue(s, "gate_open_db") == Approx(-45.0f));
        CHECK(getValue(s, "gate_on") == 1.0f);
        CHECK(getValue(s, "eq_hp_hz") == Approx(90.0f));
        CHECK(getValue(s, "comp_makeup_db") == Approx(6.0f));
        CHECK(getValue(s, "lim_ceiling_db") == Approx(-1.0f));
    }
    SECTION("bools read as 0 or 1 and write from 0 or 1") {
        VoiceSettings s;
        setValue(s, "eq_hp_on", 0.0f);
        CHECK_FALSE(s.eq.hpOn);
        CHECK(getValue(s, "eq_hp_on") == 0.0f);
        setValue(s, "eq_hp_on", 1.0f);
        CHECK(s.eq.hpOn);
        setValue(s, "gate_on", 0.0f);
        CHECK_FALSE(s.gate.on);
    }
    SECTION("unknown ids and non-finite values do nothing") {
        VoiceSettings s;
        CHECK(getValue(s, "nope") == 0.0f);
        CHECK(getValue(s, "") == 0.0f);
        setValue(s, "nope", 5.0f);
        setValue(s, "gate_open_db", std::numeric_limits<float>::quiet_NaN());
        setValue(s, "gate_open_db", std::numeric_limits<float>::infinity());
        CHECK(s.gate.openDb == Approx(-45.0f));
        CHECK(findParamSpec("nope") == nullptr);
        REQUIRE(findParamSpec("eq_presence_db") != nullptr);
        CHECK(findParamSpec("eq_presence_db")->min == Approx(-12.0f));
    }
}

TEST_CASE("Parameter ranges are the spec's", "[voice]") {
    const auto range = [](const char* id) {
        const ParamSpec* spec = findParamSpec(id);
        REQUIRE(spec != nullptr);
        return std::pair{spec->min, spec->max};
    };
    CHECK(range("gate_open_db") == std::pair{-80.0f, 0.0f});
    CHECK(range("gate_hysteresis_db") == std::pair{2.0f, 12.0f});
    CHECK(range("gate_range_db") == std::pair{-80.0f, -3.0f});
    CHECK(range("gate_attack_ms") == std::pair{0.1f, 10.0f});
    CHECK(range("gate_hold_ms") == std::pair{0.0f, 500.0f});
    CHECK(range("gate_release_ms") == std::pair{10.0f, 1000.0f});
    CHECK(range("eq_hp_hz") == std::pair{40.0f, 300.0f});
    CHECK(range("eq_body_hz") == std::pair{60.0f, 400.0f});
    CHECK(range("eq_mud_hz") == std::pair{150.0f, 1000.0f});
    CHECK(range("eq_presence_hz") == std::pair{1500.0f, 8000.0f});
    CHECK(range("eq_air_hz") == std::pair{5000.0f, 16000.0f});
    for (const char* id : {"eq_body_db", "eq_mud_db", "eq_presence_db", "eq_air_db"}) {
        CHECK(range(id) == std::pair{-12.0f, 12.0f});
    }
    CHECK(range("eq_mud_q") == std::pair{0.3f, 4.0f});
    CHECK(range("eq_presence_q") == std::pair{0.3f, 4.0f});
    CHECK(range("comp_threshold_db") == std::pair{-60.0f, 0.0f});
    CHECK(range("comp_ratio") == std::pair{1.0f, 10.0f});
    CHECK(range("comp_knee_db") == std::pair{0.0f, 18.0f});
    CHECK(range("comp_attack_ms") == std::pair{0.5f, 100.0f});
    CHECK(range("comp_release_ms") == std::pair{20.0f, 1000.0f});
    CHECK(range("comp_makeup_db") == std::pair{-12.0f, 24.0f});
    CHECK(range("ess_hz") == std::pair{3000.0f, 10000.0f});
    CHECK(range("ess_threshold_db") == std::pair{-24.0f, 0.0f});
    CHECK(range("ess_ratio") == std::pair{1.0f, 10.0f});
    CHECK(range("ess_max_reduction_db") == std::pair{0.0f, 18.0f});
    CHECK(range("ess_attack_ms") == std::pair{0.1f, 10.0f});
    CHECK(range("ess_release_ms") == std::pair{10.0f, 300.0f});
    CHECK(range("lim_ceiling_db") == std::pair{-12.0f, 0.0f});
}

TEST_CASE("Every default preset value lies inside its range", "[voice]") {
    for (PresetId id : kAllPresets) {
        INFO(presetKey(id).toStdString());
        const auto& shape = presetShape(id);
        for (const auto& spec : paramSpecs()) {
            INFO(spec.id);
            const float value = getValue(shape.base, spec.id);
            CHECK(value >= spec.min);
            CHECK(value <= spec.max);
        }
        CHECK(shape.gateFraction > 0.0f);
        CHECK(shape.gateFraction < 1.0f);
        CHECK(shape.compDepthDb > 0.0f);
    }
}

TEST_CASE("Without measures the absolute defaults apply", "[voice]") {
    for (PresetId id : kAllPresets) {
        INFO(presetKey(id).toStdString());
        for (const VoiceSettings& s : {computeSettings(id, nullptr, std::nullopt),
                                       computeSettings(id, nullptr, -12.0f)}) {
            CHECK(s.gate.openDb == Approx(-45.0f));
            CHECK(s.comp.thresholdDb == Approx(-24.0f));
            CHECK(s.comp.makeupDb == Approx(6.0f));
            // and it is the preset base, field for field
            for (const auto& spec : paramSpecs()) {
                CHECK(getValue(s, spec.id) == getValue(presetShape(id).base, spec.id));
            }
        }
    }
}

TEST_CASE("Measures with a non-finite field count as absent", "[voice]") {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const auto expected = computeSettings(PresetId::clearCall, nullptr, std::nullopt);

    using Field = float Measures::*;
    for (Field field : {&Measures::noiseDb, &Measures::speechDb, &Measures::peakDb, &Measures::sibilanceDb,
                        &Measures::sibilantFraction, &Measures::bodyDevDb, &Measures::mudDevDb,
                        &Measures::presenceDevDb, &Measures::airDevDb, &Measures::speechSeconds}) {
        for (float bad : {nan, inf, -inf}) {
            Measures m = baseMeasures();
            m.*field = bad;
            const auto s = computeSettings(PresetId::clearCall, &m, std::nullopt);
            for (const auto& spec : paramSpecs()) CHECK(getValue(s, spec.id) == getValue(expected, spec.id));
        }
    }
    Measures m = baseMeasures();
    m.inputVolumeDb = nan;
    const auto s = computeSettings(PresetId::clearCall, &m, -10.0f);
    for (const auto& spec : paramSpecs()) CHECK(getValue(s, spec.id) == getValue(expected, spec.id));
}

TEST_CASE("Learned levels set gate and compressor", "[voice]") {
    Measures m = baseMeasures(); // N -60, S -30
    const auto s = computeSettings(PresetId::clearCall, &m, std::nullopt);
    CHECK(s.gate.openDb == Approx(-48.0f)); // -60 + 0.4 * 30
    CHECK(s.gate.openDb >= -52.0f);
    CHECK(s.gate.openDb <= -40.0f);
    CHECK(s.gate.openDb - s.gate.hysteresisDb == Approx(-54.0f));
    CHECK(s.gate.rangeDb == Approx(-15.0f)); // plenty of room: the preset's depth
    CHECK(s.comp.thresholdDb == Approx(-36.0f));
    CHECK(s.comp.makeupDb == Approx(makeupFor(-30.0f, -36.0f, 3.0f, 6.0f)));
    CHECK(s.comp.makeupDb == Approx(14.0f));

    SECTION("the gate position follows the preset") {
        const auto noisy = computeSettings(PresetId::noisyRoom, &m, std::nullopt);
        CHECK(noisy.gate.openDb == Approx(-45.0f)); // 0.5 * 30 above the noise
        const auto natural = computeSettings(PresetId::natural, &m, std::nullopt);
        CHECK(natural.gate.openDb == Approx(-51.0f)); // 0.3 * 30 above the noise
        const auto warm = computeSettings(PresetId::warmFull, &m, std::nullopt);
        CHECK(warm.comp.thresholdDb == Approx(-38.0f)); // 8 dB below the voice
        CHECK(warm.comp.makeupDb == Approx(makeupFor(-30.0f, -38.0f, 2.5f, 8.0f)));
    }
    SECTION("the open threshold stays at least 8 dB over the noise and 10 dB under the voice") {
        Measures wide = baseMeasures();
        wide.noiseDb = -70.0f;
        wide.speechDb = -20.0f;
        // 0.5 * 50 = 25 above the noise: inside [-62, -30]
        CHECK(computeSettings(PresetId::noisyRoom, &wide, std::nullopt).gate.openDb == Approx(-45.0f));
        Measures low = baseMeasures();
        low.noiseDb = -60.0f;
        low.speechDb = -41.0f; // S - N = 19: the window is [-52, -51]
        // 0.3 * 19 = 5.7 would sit too low: lifted to N + 8
        CHECK(computeSettings(PresetId::natural, &low, std::nullopt).gate.openDb == Approx(-52.0f));
        // 0.5 * 19 = 9.5 would sit too high: lowered to S - 10
        CHECK(computeSettings(PresetId::noisyRoom, &low, std::nullopt).gate.openDb == Approx(-51.0f));
    }
    SECTION("the close threshold never goes below the noise + 3 dB") {
        Measures tight = baseMeasures();
        tight.noiseDb = -60.0f;
        tight.speechDb = -42.0f; // S - N = 18: open = -52 (window [-52, -52])
        const auto t = computeSettings(PresetId::noisyRoom, &tight, std::nullopt); // hysteresis 8
        CHECK(t.gate.openDb == Approx(-52.0f));
        // open - 8 = -60 would be at the noise: the close threshold stops at N + 3 = -57
        CHECK(t.gate.openDb - t.gate.hysteresisDb == Approx(-57.0f));
        CHECK(t.gate.hysteresisDb == Approx(5.0f));
    }
    SECTION("with almost no room the 2 dB minimum hysteresis cannot pull the close threshold under N + 3") {
        Measures flat = baseMeasures();
        flat.noiseDb = -60.0f;
        flat.speechDb = -55.0f; // S - N = 5: halfway would be N + 2.5, with 2 dB of hysteresis under N + 3
        for (PresetId id : kAllPresets) {
            const auto s = computeSettings(id, &flat, std::nullopt);
            INFO(presetKey(id).toStdString());
            CHECK(s.gate.openDb >= -60.0f + 5.0f - 1e-4f);
            CHECK(s.gate.hysteresisDb >= 2.0f);
            CHECK(s.gate.openDb - s.gate.hysteresisDb >= -60.0f + 3.0f - 1e-4f);
        }
    }
    SECTION("a spread of exactly 18 dB leaves the window of the open threshold a single point") {
        for (float noise : {-60.1f, -47.3f, -33.7f, -21.9f, -75.3f}) {
            Measures edge = baseMeasures();
            edge.noiseDb = noise;
            edge.speechDb = noise + 18.0f;
            for (PresetId id : kAllPresets) {
                const auto s = computeSettings(id, &edge, std::nullopt);
                INFO(presetKey(id).toStdString() << " N=" << noise);
                CHECK(std::isfinite(s.gate.openDb));
                CHECK(s.gate.openDb == Approx(noise + 8.0f).margin(1e-3));
            }
        }
    }
    SECTION("the makeup is limited to -6..+20 dB") {
        Measures quiet = baseMeasures();
        quiet.noiseDb = -90.0f;
        quiet.speechDb = -60.0f;
        CHECK(computeSettings(PresetId::clearCall, &quiet, std::nullopt).comp.makeupDb == Approx(20.0f));
        Measures loud = baseMeasures();
        loud.noiseDb = -30.0f;
        loud.speechDb = -3.0f;
        CHECK(computeSettings(PresetId::clearCall, &loud, std::nullopt).comp.makeupDb == Approx(-6.0f));
    }
}

TEST_CASE("Low signal to noise keeps the gate shallow", "[voice]") {
    Measures m = baseMeasures();
    m.noiseDb = -40.0f;
    m.speechDb = -30.0f;
    const auto s = computeSettings(PresetId::clearCall, &m, std::nullopt);
    CHECK(s.gate.openDb == Approx(-35.0f)); // N + 0.5 * (S - N)
    CHECK(s.gate.openDb - s.gate.hysteresisDb >= -40.0f + 3.0f - 1e-4f);
    CHECK(s.gate.hysteresisDb >= 2.0f);
    CHECK(s.gate.rangeDb == Approx(-6.0f));

    SECTION("between 15 and 18 dB the open threshold is halfway but the reduction is the preset's") {
        m.speechDb = -23.0f; // S - N = 17
        const auto mid = computeSettings(PresetId::clearCall, &m, std::nullopt);
        CHECK(mid.gate.openDb == Approx(-31.5f));
        CHECK(mid.gate.rangeDb == Approx(-15.0f));
    }
    SECTION("every preset is limited to -6 dB, whatever its own depth") {
        m.speechDb = -35.0f; // S - N = 5
        for (PresetId id : kAllPresets) CHECK(computeSettings(id, &m, std::nullopt).gate.rangeDb == Approx(-6.0f));
    }
    SECTION("a voice level below the noise level does not break the result") {
        m.noiseDb = -30.0f;
        m.speechDb = -45.0f;
        const auto s2 = computeSettings(PresetId::clearCall, &m, std::nullopt);
        for (const auto& spec : paramSpecs()) {
            CHECK(getValue(s2, spec.id) >= spec.min);
            CHECK(getValue(s2, spec.id) <= spec.max);
        }
    }
}

TEST_CASE("The de-esser keeps the preset's threshold whatever the sibilance measures", "[voice]") {
    // Its detection is relative (high band against the whole signal), so its threshold does not
    // depend on the level and Learn leaves it alone: harsher sibilants simply exceed it more.
    for (PresetId id : kAllPresets) {
        const DeEsserParams& preset = presetShape(id).base.ess;
        for (float fraction : {0.0f, 0.005f, 0.01f, 0.05f, 0.5f, 1.0f}) {
            for (float sibilance : {-30.0f, -12.0f, -7.0f, -4.0f, 0.0f, 5.0f}) {
                INFO(presetKey(id).toStdString() << " fraction " << fraction << " sibilance " << sibilance);
                Measures m = baseMeasures();
                m.sibilantFraction = fraction;
                m.sibilanceDb = sibilance;
                const auto s = computeSettings(id, &m, std::nullopt);
                CHECK(s.ess.thresholdDb == preset.thresholdDb);
                CHECK(s.ess.hz == preset.hz);
                CHECK(s.ess.ratio == preset.ratio);
                CHECK(s.ess.maxReductionDb == preset.maxReductionDb);
                CHECK(s.ess.on == preset.on);
            }
        }
    }
}

TEST_CASE("Tone corrections are bounded and one-sided where the spec says", "[voice]") {
    const auto base = presetShape(PresetId::clearCall).base.eq;
    Measures m = baseMeasures();

    SECTION("body: only cuts, at most 3 dB") {
        m.bodyDevDb = 8.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.bodyDb == Approx(base.bodyDb - 3.0f));
        m.bodyDevDb = 2.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.bodyDb == Approx(base.bodyDb - 1.0f));
        m.bodyDevDb = -8.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.bodyDb == Approx(base.bodyDb));
        CHECK(computeSettings(PresetId::warmFull, &m, std::nullopt).eq.bodyDb ==
              Approx(presetShape(PresetId::warmFull).base.eq.bodyDb));
    }
    SECTION("mud: only cuts, at most 3 dB") {
        m.mudDevDb = 8.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.mudDb == Approx(base.mudDb - 3.0f));
        m.mudDevDb = 4.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.mudDb == Approx(base.mudDb - 2.0f));
        m.mudDevDb = -8.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.mudDb == Approx(base.mudDb));
    }
    SECTION("presence: from -3 to +2 dB") {
        m.presenceDevDb = -8.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.presenceDb == Approx(base.presenceDb + 2.0f));
        m.presenceDevDb = -2.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.presenceDb == Approx(base.presenceDb + 1.0f));
        m.presenceDevDb = 8.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.presenceDb == Approx(base.presenceDb - 3.0f));
    }
    SECTION("air: from -3 to +2 dB") {
        m.airDevDb = 8.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.airDb == Approx(base.airDb - 3.0f));
        m.airDevDb = -8.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.airDb == Approx(base.airDb + 2.0f));
        m.airDevDb = 1.0f;
        CHECK(computeSettings(PresetId::clearCall, &m, std::nullopt).eq.airDb == Approx(base.airDb - 0.5f));
    }
    SECTION("frequencies, Q and the highpass are never touched") {
        m.bodyDevDb = 8.0f;
        m.mudDevDb = 8.0f;
        m.presenceDevDb = -8.0f;
        m.airDevDb = 8.0f;
        const auto s = computeSettings(PresetId::clearCall, &m, std::nullopt).eq;
        CHECK(s.hpHz == Approx(base.hpHz));
        CHECK(s.hpOn == base.hpOn);
        CHECK(s.bodyHz == Approx(base.bodyHz));
        CHECK(s.mudHz == Approx(base.mudHz));
        CHECK(s.mudQ == Approx(base.mudQ));
        CHECK(s.presenceHz == Approx(base.presenceHz));
        CHECK(s.presenceQ == Approx(base.presenceQ));
        CHECK(s.airHz == Approx(base.airHz));
    }
    SECTION("the result stays inside the +-12 dB range") {
        m.airDevDb = 100.0f;
        m.mudDevDb = 100.0f;
        const auto s = computeSettings(PresetId::noisyRoom, &m, std::nullopt).eq;
        CHECK(s.airDb >= -12.0f);
        CHECK(s.mudDb >= -12.0f);
    }
}

TEST_CASE("Input volume changes shift the learned levels", "[voice]") {
    Measures at = baseMeasures();
    at.inputVolumeDb = -10.0f;

    // The volume was lowered by 6 dB since the measure: everything measured sounds 6 dB lower.
    Measures lowered = baseMeasures();
    lowered.noiseDb -= 6.0f;
    lowered.speechDb -= 6.0f;
    lowered.peakDb -= 6.0f;

    for (PresetId id : kAllPresets) {
        INFO(presetKey(id).toStdString());
        const auto shifted = computeSettings(id, &at, -16.0f);
        const auto expected = computeSettings(id, &lowered, std::nullopt);
        for (const auto& spec : paramSpecs()) {
            INFO(spec.id);
            CHECK(getValue(shifted, spec.id) == Approx(getValue(expected, spec.id)));
        }
    }
    SECTION("the volume was raised: levels move up") {
        Measures raised = baseMeasures();
        raised.noiseDb += 4.0f;
        raised.speechDb += 4.0f;
        raised.peakDb += 4.0f;
        const auto shifted = computeSettings(PresetId::clearCall, &at, -6.0f);
        const auto expected = computeSettings(PresetId::clearCall, &raised, std::nullopt);
        CHECK(shifted.gate.openDb == Approx(expected.gate.openDb));
        CHECK(shifted.comp.thresholdDb == Approx(expected.comp.thresholdDb));
    }
    SECTION("the same volume or a missing one shifts nothing") {
        const auto plain = computeSettings(PresetId::clearCall, &at, std::nullopt);
        const auto same = computeSettings(PresetId::clearCall, &at, -10.0f);
        Measures none = baseMeasures(); // no volume recorded
        const auto noRecorded = computeSettings(PresetId::clearCall, &none, -16.0f);
        const auto reference = computeSettings(PresetId::clearCall, &none, std::nullopt);
        for (const auto& spec : paramSpecs()) {
            CHECK(getValue(plain, spec.id) == getValue(reference, spec.id));
            CHECK(getValue(same, spec.id) == getValue(reference, spec.id));
            CHECK(getValue(noRecorded, spec.id) == getValue(reference, spec.id));
        }
    }
    SECTION("a non-finite current volume is ignored") {
        const auto s = computeSettings(PresetId::clearCall, &at, std::numeric_limits<float>::quiet_NaN());
        const Measures plain = baseMeasures();
        const auto reference = computeSettings(PresetId::clearCall, &plain, std::nullopt);
        CHECK(s.gate.openDb == Approx(reference.gate.openDb));
    }
    SECTION("the de-esser threshold stays the preset's at any volume") {
        Measures sib = at;
        sib.sibilantFraction = 0.1f;
        sib.sibilanceDb = -4.0f;
        CHECK(computeSettings(PresetId::clearCall, &sib, -16.0f).ess.thresholdDb == Approx(-8.0f));
    }
}

TEST_CASE("Overrides add to the computed values and stay in range", "[voice]") {
    const Measures m = baseMeasures();
    const auto computed = computeSettings(PresetId::clearCall, &m, std::nullopt);

    SECTION("an offset is added") {
        const auto s = applyOverrides(computed, {{"eq_presence_db", 1.5f}});
        CHECK(s.eq.presenceDb == Approx(computed.eq.presenceDb + 1.5f));
        CHECK(s.eq.airDb == Approx(computed.eq.airDb)); // untouched
        CHECK(s.gate.openDb == Approx(computed.gate.openDb));
    }
    SECTION("several at once, across modules") {
        const auto s = applyOverrides(computed, {{"gate_open_db", 3.0f}, {"comp_makeup_db", -2.0f}, {"lim_ceiling_db", -2.0f}});
        CHECK(s.gate.openDb == Approx(computed.gate.openDb + 3.0f));
        CHECK(s.comp.makeupDb == Approx(computed.comp.makeupDb - 2.0f));
        CHECK(s.lim.ceilingDb == Approx(-3.0f));
    }
    SECTION("an offset past the range is limited to it") {
        CHECK(applyOverrides(computed, {{"eq_presence_db", 50.0f}}).eq.presenceDb == Approx(12.0f));
        CHECK(applyOverrides(computed, {{"eq_presence_db", -50.0f}}).eq.presenceDb == Approx(-12.0f));
        CHECK(applyOverrides(computed, {{"lim_ceiling_db", 5.0f}}).lim.ceilingDb == Approx(0.0f));
        CHECK(applyOverrides(computed, {{"comp_ratio", 100.0f}}).comp.ratio == Approx(10.0f));
        CHECK(applyOverrides(computed, {{"gate_hysteresis_db", -100.0f}}).gate.hysteresisDb == Approx(2.0f));
    }
    SECTION("switches take -1, 0 or +1") {
        auto off = computed;
        off.eq.hpOn = false;
        off.comp.on = false;
        CHECK(applyOverrides(computed, {{"eq_hp_on", -1.0f}}).eq.hpOn == false);
        CHECK(applyOverrides(off, {{"eq_hp_on", 1.0f}}).eq.hpOn == true);
        CHECK(applyOverrides(computed, {{"eq_hp_on", 0.0f}}).eq.hpOn == true);
        CHECK(applyOverrides(off, {{"comp_on", 0.0f}}).comp.on == false);
        CHECK(applyOverrides(off, {{"comp_on", 5.0f}}).comp.on == true);
    }
    SECTION("unknown ids and non-finite offsets are ignored") {
        const auto s = applyOverrides(computed, {{"nope", 3.0f}, {"gate_open_db", std::numeric_limits<float>::quiet_NaN()},
                                                 {"eq_air_db", std::numeric_limits<float>::infinity()}});
        for (const auto& spec : paramSpecs()) CHECK(getValue(s, spec.id) == getValue(computed, spec.id));
    }
    SECTION("no overrides change nothing") {
        const auto s = applyOverrides(computed, {});
        for (const auto& spec : paramSpecs()) CHECK(getValue(s, spec.id) == getValue(computed, spec.id));
    }
}

TEST_CASE("Computed settings always lie inside the parameter ranges", "[voice]") {
    const float levels[] = {-120.0f, -90.0f, -60.0f, -30.0f, -10.0f, 0.0f};
    const float devs[] = {-50.0f, 0.0f, 50.0f};
    for (PresetId id : kAllPresets) {
        for (float n : levels) {
            for (float sp : levels) {
                for (float dev : devs) {
                    Measures m = baseMeasures();
                    m.noiseDb = n;
                    m.speechDb = sp;
                    m.sibilantFraction = 0.5f;
                    m.sibilanceDb = dev;
                    m.bodyDevDb = m.mudDevDb = m.presenceDevDb = m.airDevDb = dev;
                    const auto s = computeSettings(id, &m, std::nullopt);
                    for (const auto& spec : paramSpecs()) {
                        INFO(presetKey(id).toStdString() << " N=" << n << " S=" << sp << " " << spec.id);
                        CHECK(std::isfinite(getValue(s, spec.id)));
                        CHECK(getValue(s, spec.id) >= spec.min);
                        CHECK(getValue(s, spec.id) <= spec.max);
                    }
                    // The gate closes at least 3 dB above the noise, as far as the open threshold's own
                    // range (-80..0 dBFS) leaves room for it.
                    if (n + 5.0f <= 0.0f) {
                        INFO(presetKey(id).toStdString() << " N=" << n << " S=" << sp);
                        CHECK(s.gate.openDb - s.gate.hysteresisDb >= n + 3.0f - 1e-4f);
                    }
                }
            }
        }
    }
}

// Spec section 4.3: Learn's result says how much the preset was adapted. One line, from the preset's
// own values to the computed ones: the gate and compressor thresholds, the makeup, then the EQ bands
// the measures moved. Decimal comma, a real minus sign.
TEST_CASE("adaptationNote says how far the measures moved the preset", "[voice]") {
    const auto text = [](const char* utf8) { return juce::String::fromUTF8(utf8); };

    Measures m = baseMeasures(); // noise -60, voice -30: gate -48, compressor -36, makeup +14
    auto adapted = computeSettings(PresetId::clearCall, &m, std::nullopt);
    CHECK(adaptationNote(PresetId::clearCall, adapted) ==
          text("Preset adattato: gate da −45 a −48 dB, compressore da −24 a −36 dB, "
               "guadagno da +6 a +14 dB"));

    // Tenths with a decimal comma; the EQ bands that moved follow, with their change.
    m.noiseDb = -61.0f;
    m.speechDb = -30.5f;
    m.presenceDevDb = -3.0f; // +1.5 dB of presence
    m.airDevDb = 2.0f;       // -1 dB of air
    adapted = computeSettings(PresetId::clearCall, &m, std::nullopt);
    REQUIRE(adapted.gate.openDb == Approx(-48.8f).margin(1e-4));
    REQUIRE(adapted.comp.thresholdDb == Approx(-36.5f).margin(1e-4));
    REQUIRE(adapted.comp.makeupDb == Approx(14.5f).margin(1e-4));
    CHECK(adaptationNote(PresetId::clearCall, adapted) ==
          text("Preset adattato: gate da −45 a −48,8 dB, compressore da −24 a −36,5 dB, "
               "guadagno da +6 a +14,5 dB; EQ presenza +1,5 dB, aria −1 dB"));

    // Against the preset it was computed for.
    adapted = computeSettings(PresetId::warmFull, &m, std::nullopt);
    const auto warm = adaptationNote(PresetId::warmFull, adapted);
    CHECK(warm.startsWith(text("Preset adattato: gate da −45 a ")));
    CHECK(warm.contains(text("compressore da −24 a −38,5 dB"))); // 8 dB under the voice
}
