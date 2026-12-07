#include "voice/VoiceSettings.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace fixomic::voice {

namespace {

// ---- Parameter table -----------------------------------------------------------------------------

struct Binding {
    ParamSpec spec;
    float (*get)(const VoiceSettings&);
    void (*set)(VoiceSettings&, float);
};

#define FIXOMIC_FLOAT_PARAM(id, name, lo, hi, step, field)                                                         \
    Binding {                                                                                                      \
        ParamSpec{id, name, lo, hi, step, false}, [](const VoiceSettings& s) -> float { return s.field; },         \
            [](VoiceSettings& s, float v) { s.field = v; }                                                         \
    }

#define FIXOMIC_BOOL_PARAM(id, name, field)                                                                        \
    Binding {                                                                                                      \
        ParamSpec{id, name, 0.0f, 1.0f, 1.0f, true}, [](const VoiceSettings& s) -> float { return s.field ? 1.0f : 0.0f; }, \
            [](VoiceSettings& s, float v) { s.field = v >= 0.5f; }                                                 \
    }

// Ranges are the spec's (section 2 and the Task 4 brief); the limiter release range is the builder's.
const std::vector<Binding>& bindings() {
    static const std::vector<Binding> table = {
        // Gate
        FIXOMIC_BOOL_PARAM("gate_on", "Attivo", gate.on),
        FIXOMIC_FLOAT_PARAM("gate_open_db", "Soglia", -80.0f, 0.0f, 0.1f, gate.openDb),
        FIXOMIC_FLOAT_PARAM("gate_hysteresis_db", "Isteresi", 2.0f, 12.0f, 0.1f, gate.hysteresisDb),
        FIXOMIC_FLOAT_PARAM("gate_range_db", "Riduzione", -80.0f, -3.0f, 0.1f, gate.rangeDb),
        FIXOMIC_FLOAT_PARAM("gate_attack_ms", "Attacco", 0.1f, 10.0f, 0.1f, gate.attackMs),
        FIXOMIC_FLOAT_PARAM("gate_hold_ms", "Tenuta", 0.0f, 500.0f, 1.0f, gate.holdMs),
        FIXOMIC_FLOAT_PARAM("gate_release_ms", "Rilascio", 10.0f, 1000.0f, 1.0f, gate.releaseMs),
        // Equalizer
        FIXOMIC_BOOL_PARAM("eq_on", "Attivo", eq.on),
        FIXOMIC_BOOL_PARAM("eq_hp_on", "Taglio bassi", eq.hpOn),
        FIXOMIC_FLOAT_PARAM("eq_hp_hz", "Frequenza taglio", 40.0f, 300.0f, 1.0f, eq.hpHz),
        FIXOMIC_FLOAT_PARAM("eq_body_db", "Corpo", -12.0f, 12.0f, 0.1f, eq.bodyDb),
        FIXOMIC_FLOAT_PARAM("eq_body_hz", "Frequenza corpo", 60.0f, 400.0f, 1.0f, eq.bodyHz),
        FIXOMIC_FLOAT_PARAM("eq_mud_db", "Fango", -12.0f, 12.0f, 0.1f, eq.mudDb),
        FIXOMIC_FLOAT_PARAM("eq_mud_hz", "Frequenza fango", 150.0f, 1000.0f, 1.0f, eq.mudHz),
        FIXOMIC_FLOAT_PARAM("eq_mud_q", "Q fango", 0.3f, 4.0f, 0.05f, eq.mudQ),
        FIXOMIC_FLOAT_PARAM("eq_presence_db", "Presenza", -12.0f, 12.0f, 0.1f, eq.presenceDb),
        FIXOMIC_FLOAT_PARAM("eq_presence_hz", "Frequenza presenza", 1500.0f, 8000.0f, 10.0f, eq.presenceHz),
        FIXOMIC_FLOAT_PARAM("eq_presence_q", "Q presenza", 0.3f, 4.0f, 0.05f, eq.presenceQ),
        FIXOMIC_FLOAT_PARAM("eq_air_db", "Aria", -12.0f, 12.0f, 0.1f, eq.airDb),
        FIXOMIC_FLOAT_PARAM("eq_air_hz", "Frequenza aria", 5000.0f, 16000.0f, 10.0f, eq.airHz),
        // Compressor
        FIXOMIC_BOOL_PARAM("comp_on", "Attivo", comp.on),
        FIXOMIC_FLOAT_PARAM("comp_threshold_db", "Soglia", -60.0f, 0.0f, 0.1f, comp.thresholdDb),
        FIXOMIC_FLOAT_PARAM("comp_ratio", "Rapporto", 1.0f, 10.0f, 0.1f, comp.ratio),
        FIXOMIC_FLOAT_PARAM("comp_knee_db", "Ginocchio", 0.0f, 18.0f, 0.5f, comp.kneeDb),
        FIXOMIC_FLOAT_PARAM("comp_attack_ms", "Attacco", 0.5f, 100.0f, 0.5f, comp.attackMs),
        FIXOMIC_FLOAT_PARAM("comp_release_ms", "Rilascio", 20.0f, 1000.0f, 1.0f, comp.releaseMs),
        FIXOMIC_FLOAT_PARAM("comp_makeup_db", "Guadagno", -12.0f, 24.0f, 0.1f, comp.makeupDb),
        // De-esser
        FIXOMIC_BOOL_PARAM("ess_on", "Attivo", ess.on),
        FIXOMIC_FLOAT_PARAM("ess_hz", "Frequenza", 3000.0f, 10000.0f, 10.0f, ess.hz),
        FIXOMIC_FLOAT_PARAM("ess_threshold_db", "Soglia", -24.0f, 0.0f, 0.1f, ess.thresholdDb),
        FIXOMIC_FLOAT_PARAM("ess_ratio", "Rapporto", 1.0f, 10.0f, 0.1f, ess.ratio),
        FIXOMIC_FLOAT_PARAM("ess_max_reduction_db", "Riduzione massima", 0.0f, 18.0f, 0.5f, ess.maxReductionDb),
        FIXOMIC_FLOAT_PARAM("ess_attack_ms", "Attacco", 0.1f, 10.0f, 0.1f, ess.attackMs),
        FIXOMIC_FLOAT_PARAM("ess_release_ms", "Rilascio", 10.0f, 300.0f, 1.0f, ess.releaseMs),
        // Peak limiter
        FIXOMIC_BOOL_PARAM("lim_on", "Attivo", lim.on),
        FIXOMIC_FLOAT_PARAM("lim_ceiling_db", "Tetto", -12.0f, 0.0f, 0.1f, lim.ceilingDb),
        FIXOMIC_FLOAT_PARAM("lim_release_ms", "Rilascio", 10.0f, 500.0f, 1.0f, lim.releaseMs),
    };
    return table;
}

#undef FIXOMIC_FLOAT_PARAM
#undef FIXOMIC_BOOL_PARAM

const Binding* findBinding(const juce::String& id) {
    for (const auto& binding : bindings()) {
        if (id == binding.spec.id) return &binding;
    }
    return nullptr;
}

float clampToSpec(const ParamSpec& spec, float value) {
    return std::clamp(value, spec.min, spec.max);
}

// Brings every parameter of `settings` inside its range (the computed values can leave it when the
// measures are extreme: a very quiet room, a very hot microphone).
void clampToRanges(VoiceSettings& settings) {
    for (const auto& binding : bindings()) {
        binding.set(settings, clampToSpec(binding.spec, binding.get(settings)));
    }
}

// ---- Presets -------------------------------------------------------------------------------------

// The spec's table (section 3). What the table leaves out keeps the module defaults.
struct EqPreset {
    float hpHz;
    float bodyDb;
    float mudDb, mudHz, mudQ;
    float presenceDb, presenceHz, presenceQ;
    float airDb, airHz;
};

PresetShape makeShape(float hysteresisDb, float rangeDb, float holdMs, float releaseMs, float gateFraction,
                      const EqPreset& eq, float ratio, float kneeDb, float attackMs, float compReleaseMs,
                      float compDepthDb, float essHz, float essThresholdDb, float essMaxReductionDb) {
    PresetShape shape{};
    VoiceSettings& v = shape.base;

    v.gate.openDb = -45.0f; // absolute value until "Impara" has measured the room
    v.gate.hysteresisDb = hysteresisDb;
    v.gate.rangeDb = rangeDb;
    v.gate.holdMs = holdMs;
    v.gate.releaseMs = releaseMs;

    v.eq.hpHz = eq.hpHz;
    v.eq.bodyDb = eq.bodyDb;
    v.eq.bodyHz = 150.0f; // "Corpo (shelf 150 Hz)" in every preset
    v.eq.mudDb = eq.mudDb;
    v.eq.mudHz = eq.mudHz;
    v.eq.mudQ = eq.mudQ;
    v.eq.presenceDb = eq.presenceDb;
    v.eq.presenceHz = eq.presenceHz;
    v.eq.presenceQ = eq.presenceQ;
    v.eq.airDb = eq.airDb;
    v.eq.airHz = eq.airHz;

    v.comp.thresholdDb = -24.0f; // absolute values until "Impara"
    v.comp.makeupDb = 6.0f;
    v.comp.ratio = ratio;
    v.comp.kneeDb = kneeDb;
    v.comp.attackMs = attackMs;
    v.comp.releaseMs = compReleaseMs;

    v.ess.hz = essHz;
    v.ess.thresholdDb = essThresholdDb;
    v.ess.maxReductionDb = essMaxReductionDb;

    v.lim.ceilingDb = -1.0f;

    shape.gateFraction = gateFraction;
    shape.compDepthDb = compDepthDb;
    return shape;
}

const std::array<PresetShape, 4>& presetShapes() {
    // A Q the table does not give is the module's default (mud 1.0, presence 0.9).
    static const EqPreset kClearEq{90.0f, 0.0f, -2.0f, 300.0f, 1.0f, 2.5f, 3500.0f, 0.9f, 1.5f, 10000.0f};
    static const EqPreset kWarmEq{70.0f, 2.5f, -1.5f, 400.0f, 1.0f, 1.0f, 2500.0f, 0.9f, -1.0f, 9000.0f};
    static const EqPreset kNoisyEq{120.0f, 0.0f, -3.0f, 250.0f, 1.2f, 2.0f, 3000.0f, 0.9f, -1.0f, 8000.0f};
    static const EqPreset kNaturalEq{80.0f, 0.0f, 0.0f, 300.0f, 1.0f, 0.0f, 3500.0f, 0.9f, 0.0f, 10000.0f};

    static const std::array<PresetShape, 4> shapes = {
        //        gate: hyst  range  hold  rel   frac   EQ         comp: ratio knee att  rel  depth  de-esser: Hz  thr   max
        makeShape(6.0f, -15.0f, 100.0f, 150.0f, 0.40f, kClearEq, 3.0f, 6.0f, 8.0f, 120.0f, 6.0f, 5500.0f, -8.0f, 8.0f),
        makeShape(6.0f, -12.0f, 120.0f, 200.0f, 0.35f, kWarmEq, 2.5f, 8.0f, 20.0f, 200.0f, 8.0f, 5000.0f, -9.0f, 6.0f),
        makeShape(8.0f, -30.0f, 150.0f, 150.0f, 0.50f, kNoisyEq, 3.0f, 6.0f, 10.0f, 150.0f, 6.0f, 6000.0f, -8.0f, 8.0f),
        makeShape(6.0f, -10.0f, 150.0f, 250.0f, 0.30f, kNaturalEq, 2.0f, 10.0f, 15.0f, 180.0f, 4.0f, 6000.0f, -6.0f, 6.0f),
    };
    return shapes;
}

size_t presetIndex(PresetId id) {
    const auto index = static_cast<size_t>(id);
    return index < 4 ? index : 0; // an out-of-range value falls back to the default preset
}

bool allFinite(const Measures& m) {
    for (float value : {m.noiseDb, m.speechDb, m.peakDb, m.sibilanceDb, m.sibilantFraction, m.bodyDevDb, m.mudDevDb,
                        m.presenceDevDb, m.airDevDb, m.speechSeconds}) {
        if (!std::isfinite(value)) return false;
    }
    return !m.inputVolumeDb.has_value() || std::isfinite(*m.inputVolumeDb);
}

// Rules of the gate mapping (spec section 4).
constexpr float kMinGateGapDb = 8.0f;      // open threshold at least this far above the noise
constexpr float kMinVoiceGapDb = 10.0f;    // ... and this far below the voice
constexpr float kWideSpreadDb = 18.0f;     // voice - noise from which the preset's position applies
constexpr float kShallowSpreadDb = 15.0f;  // voice - noise below which the gate must stay shallow
constexpr float kShallowRangeDb = -6.0f;
constexpr float kMinCloseGapDb = 3.0f;     // close threshold at least this far above the noise
constexpr float kMinHysteresisDb = 2.0f;   // lower end of the gate_hysteresis_db range
constexpr float kToneCorrectionGain = 0.5f; // half of the difference from the reference spectrum

// A value in dB as the notes show it: tenths at most, the ",0" dropped, a decimal comma, a real minus
// sign, and with `plus` a "+" in front of a positive value. Without the unit.
juce::String dbNumber(float value, bool plus) {
    const long tenths = std::lround(std::abs(value) * 10.0f);
    juce::String text(tenths / 10);
    if (tenths % 10 != 0) text << "," << juce::String(tenths % 10);
    if (tenths == 0) return text;
    if (value < 0.0f) return juce::String::fromUTF8("\u2212") + text;
    return plus ? "+" + text : text;
}

} // namespace

// ---- Public parameter API ------------------------------------------------------------------------

const std::vector<ParamSpec>& paramSpecs() {
    static const std::vector<ParamSpec> specs = [] {
        std::vector<ParamSpec> out;
        out.reserve(bindings().size());
        for (const auto& binding : bindings()) out.push_back(binding.spec);
        return out;
    }();
    return specs;
}

const ParamSpec* findParamSpec(const juce::String& id) {
    const Binding* binding = findBinding(id);
    return binding != nullptr ? &binding->spec : nullptr;
}

float getValue(const VoiceSettings& settings, const juce::String& id) {
    const Binding* binding = findBinding(id);
    return binding != nullptr ? binding->get(settings) : 0.0f;
}

void setValue(VoiceSettings& settings, const juce::String& id, float value) {
    if (!std::isfinite(value)) return;
    if (const Binding* binding = findBinding(id)) binding->set(settings, value);
}

float getValueAt(const VoiceSettings& settings, size_t index) noexcept {
    const auto& table = bindings();
    return index < table.size() ? table[index].get(settings) : 0.0f;
}

void setValueAt(VoiceSettings& settings, size_t index, float value) noexcept {
    const auto& table = bindings();
    if (index < table.size() && std::isfinite(value)) table[index].set(settings, value);
}

// ---- Presets -------------------------------------------------------------------------------------

juce::String presetKey(PresetId id) {
    switch (id) {
        case PresetId::clearCall: return "clear-call";
        case PresetId::warmFull: return "warm-full";
        case PresetId::noisyRoom: return "noisy-room";
        case PresetId::natural: return "natural";
    }
    return "clear-call";
}

std::optional<PresetId> presetFromKey(const juce::String& key) {
    for (PresetId id : {PresetId::clearCall, PresetId::warmFull, PresetId::noisyRoom, PresetId::natural}) {
        if (key == presetKey(id)) return id;
    }
    return std::nullopt;
}

juce::String presetName(PresetId id) {
    switch (id) {
        case PresetId::clearCall: return juce::String::fromUTF8("Chiara in chiamata");
        case PresetId::warmFull: return juce::String::fromUTF8("Calda e piena");
        case PresetId::noisyRoom: return juce::String::fromUTF8("Stanza rumorosa");
        case PresetId::natural: return juce::String::fromUTF8("Naturale");
    }
    return juce::String::fromUTF8("Chiara in chiamata");
}

const PresetShape& presetShape(PresetId id) {
    return presetShapes()[presetIndex(id)];
}

// ---- From measures to settings -------------------------------------------------------------------

VoiceSettings computeSettings(PresetId id, const Measures* measures, std::optional<float> currentVolumeDb) {
    const PresetShape& shape = presetShape(id);
    VoiceSettings out = shape.base;
    if (measures == nullptr || !allFinite(*measures)) return out;

    // The learned levels were taken at another microphone volume: move them by the difference.
    float shiftDb = 0.0f;
    if (measures->inputVolumeDb.has_value() && currentVolumeDb.has_value() && std::isfinite(*currentVolumeDb)) {
        shiftDb = *currentVolumeDb - *measures->inputVolumeDb;
    }
    const float noise = measures->noiseDb + shiftDb;
    const float speech = measures->speechDb + shiftDb;
    const float spread = speech - noise;

    // Gate: opens at a preset-chosen point between the noise and the voice, never closer than 8 dB
    // to the noise or 10 dB to the voice; with too little room it opens halfway and stays shallow.
    float open;
    if (spread >= kWideSpreadDb) {
        // Not std::clamp: at a spread of about 18 dB rounding can put the lower bound a hair above the
        // upper one, which std::clamp forbids. Here the lower bound wins.
        const float lo = noise + kMinGateGapDb;
        const float hi = speech - kMinVoiceGapDb;
        open = std::max(lo, std::min(noise + shape.gateFraction * spread, hi));
    } else {
        open = noise + 0.5f * spread;
    }
    // The close threshold must stay 3 dB above the noise while the hysteresis keeps its 2 dB minimum
    // (ParamSpec range), so the open threshold needs at least 5 dB of room above the noise.
    open = std::max(open, noise + kMinCloseGapDb + kMinHysteresisDb);
    const float close = std::max(open - out.gate.hysteresisDb, noise + kMinCloseGapDb);
    out.gate.openDb = open;
    out.gate.hysteresisDb = open - close; // the gate keeps only the hysteresis, not a second threshold
    if (spread < kShallowSpreadDb) out.gate.rangeDb = std::max(out.gate.rangeDb, kShallowRangeDb);

    // Compressor: threshold a preset depth below the voice; makeup brings the compressed voice to the target.
    const ParamSpec* thresholdSpec = findParamSpec("comp_threshold_db");
    out.comp.thresholdDb = clampToSpec(*thresholdSpec, speech - shape.compDepthDb);
    const float compressedSpeech =
        speech + Compressor::staticGainDb(speech, out.comp.thresholdDb, out.comp.ratio, out.comp.kneeDb);
    out.comp.makeupDb = std::clamp(kTargetSpeechDb - compressedSpeech, -6.0f, 20.0f);

    // De-esser: nothing to learn. It detects the high band relative to the whole signal, so its
    // threshold does not depend on the level; harsher sibilants exceed the preset's threshold more.

    // EQ: half of the deviation from the reference, bounded; body and mud only ever cut.
    const float k = kToneCorrectionGain;
    out.eq.bodyDb += std::min(0.0f, std::max(-3.0f, -k * measures->bodyDevDb));
    out.eq.mudDb += std::min(0.0f, std::max(-3.0f, -k * measures->mudDevDb));
    out.eq.presenceDb += std::clamp(-k * measures->presenceDevDb, -3.0f, 2.0f);
    out.eq.airDb += std::clamp(-k * measures->airDevDb, -3.0f, 2.0f);

    clampToRanges(out);
    return out;
}

juce::String adaptationNote(PresetId id, const VoiceSettings& adapted) {
    const VoiceSettings& base = presetShape(id).base;
    const auto fromTo = [](float before, float after, bool plus) {
        return "da " + dbNumber(before, plus) + " a " + dbNumber(after, plus) + " dB";
    };
    juce::String note = "Preset adattato: gate " + fromTo(base.gate.openDb, adapted.gate.openDb, false) +
                        ", compressore " + fromTo(base.comp.thresholdDb, adapted.comp.thresholdDb, false) +
                        ", guadagno " + fromTo(base.comp.makeupDb, adapted.comp.makeupDb, true);

    struct Band {
        const char* name;
        float before;
        float after;
    };
    juce::StringArray moved;
    for (const Band band : {Band{"corpo", base.eq.bodyDb, adapted.eq.bodyDb}, Band{"fango", base.eq.mudDb, adapted.eq.mudDb},
                            Band{"presenza", base.eq.presenceDb, adapted.eq.presenceDb},
                            Band{"aria", base.eq.airDb, adapted.eq.airDb}}) {
        const float change = band.after - band.before;
        if (std::lround(std::abs(change) * 10.0f) == 0) continue; // under a tenth: not a change to show
        moved.add(juce::String(band.name) + " " + dbNumber(change, true) + " dB");
    }
    if (!moved.isEmpty()) note << "; EQ " << moved.joinIntoString(", ");
    return note;
}

VoiceSettings applyOverrides(VoiceSettings settings, const Overrides& overrides) {
    for (const auto& [id, offset] : overrides) {
        if (!std::isfinite(offset)) continue;
        const Binding* binding = findBinding(id);
        if (binding == nullptr) continue;
        binding->set(settings, clampToSpec(binding->spec, binding->get(settings) + offset));
    }
    return settings;
}

} // namespace fixomic::voice
