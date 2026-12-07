#pragma once

#include <juce_core/juce_core.h>

#include <map>
#include <optional>
#include <vector>

#include "voice/Dynamics.h"
#include "voice/Tone.h"

namespace fixomic::voice {

// Everything the user can set on fixomic Voce, one struct per module. Pure data and pure logic:
// no audio processing here, and nothing in this file runs on the audio thread.
struct VoiceSettings {
    GateParams gate;
    EqParams eq;
    CompressorParams comp;
    DeEsserParams ess;
    LimiterParams lim;
};

// ---- Parameter table ---------------------------------------------------------------------------

// One entry per field of VoiceSettings. `id` is "<module>_<field>[_<unit>]" in lower case with the
// prefixes gate_, eq_, comp_, ess_ and lim_ (for example "eq_presence_db"). `name` is the short
// Italian label shown in the editor; two modules may share a word (the section implies the module).
// Bool parameters (every module's `on`, eq_hp_on) have the range 0..1 and read and write as 0 or 1.
struct ParamSpec {
    const char* id;
    const char* name;
    float min, max, step;
    bool isBool;
};

// Built once, never changes. The order is the editor's order.
const std::vector<ParamSpec>& paramSpecs();

// The spec with this id, or nullptr.
const ParamSpec* findParamSpec(const juce::String& id);

// Reads a parameter; 0 for an unknown id.
float getValue(const VoiceSettings& settings, const juce::String& id);
// Writes a parameter as it is (no clamping; a bool becomes `value >= 0.5`). Unknown ids and
// non-finite values are ignored.
void setValue(VoiceSettings& settings, const juce::String& id, float value);

// The same by position in paramSpecs(), with no string lookup and no allocation (what the audio
// thread uses). A position past the end reads 0 and writes nothing.
float getValueAt(const VoiceSettings& settings, size_t index) noexcept;
void setValueAt(VoiceSettings& settings, size_t index, float value) noexcept;

// ---- Presets -----------------------------------------------------------------------------------

enum class PresetId { clearCall, warmFull, noisyRoom, natural };

juce::String presetKey(PresetId id);                         // "clear-call", "warm-full", ...
std::optional<PresetId> presetFromKey(const juce::String& key);
juce::String presetName(PresetId id);                        // Italian display name

// A preset before any measurement: absolute thresholds (gate open -45 dBFS, compressor -24 dBFS,
// makeup +6 dB), plus the two numbers that place the thresholds once the levels are learned.
struct PresetShape {
    VoiceSettings base;
    float gateFraction; // where the gate opens between noise and voice (0..1)
    float compDepthDb;  // how far below the voice level the compressor threshold sits
};

const PresetShape& presetShape(PresetId id);

// Voice level the compressor's makeup aims for, in dBFS RMS while speaking.
inline constexpr float kTargetSpeechDb = -20.0f;

// ---- Learned measures --------------------------------------------------------------------------

// What "Impara" measures. Levels are dBFS at the microphone volume `inputVolumeDb` (macOS input
// volume in dB, if the device reports one). The deviations are dB of the voice's spectrum above
// the reference speech spectrum (positive = too much).
struct Measures {
    float noiseDb = 0.0f;           // background noise (N)
    float speechDb = 0.0f;          // median level of the speech frames (S)
    float peakDb = 0.0f;
    float sibilanceDb = 0.0f;       // 90th percentile of the high band / whole signal ratio (note only)
    float sibilantFraction = 0.0f;  // share of speech frames that are sibilant, 0..1 (note only)
    float bodyDevDb = 0.0f;
    float mudDevDb = 0.0f;
    float presenceDevDb = 0.0f;
    float airDevDb = 0.0f;
    float speechSeconds = 0.0f;
    std::optional<float> inputVolumeDb;
    juce::Time when;
};

// The settings for a preset, adapted to the measures if there are any. With no measures, or with
// any non-finite field in them, this is the preset base. When both `measures->inputVolumeDb` and
// `currentVolumeDb` are known, the learned noise and speech levels move by their difference (the
// peak is not used by the mapping). The sibilance measures change nothing: the de-esser detects
// relatively, so its threshold does not depend on the level and stays the preset's. Every value of
// the result lies inside its ParamSpec range.
VoiceSettings computeSettings(PresetId id, const Measures* measures, std::optional<float> currentVolumeDb);

// One line for Learn's result (Italian, for the user): how far the measures moved preset `id`, from
// its own values to `adapted`'s (what computeSettings() gave for it). The gate's and the compressor's
// thresholds and the makeup, then the EQ bands that moved, with their change: "Preset adattato: gate
// da −45 a −48 dB, compressore da −24 a −36 dB, guadagno da +6 a +14 dB; EQ presenza +1,5 dB". Tenths
// of a dB at most, with a decimal comma and a real minus sign.
juce::String adaptationNote(PresetId id, const VoiceSettings& adapted);

// ---- User adjustments --------------------------------------------------------------------------

// Parameter id -> offset from the computed value. A bool takes the offset like any other parameter:
// +1 turns an off switch on, -1 turns an on switch off, 0 keeps it.
using Overrides = std::map<juce::String, float>;

// settings + offsets, each result limited to the range of its ParamSpec. Unknown ids and
// non-finite offsets are ignored.
VoiceSettings applyOverrides(VoiceSettings settings, const Overrides& overrides);

} // namespace fixomic::voice
