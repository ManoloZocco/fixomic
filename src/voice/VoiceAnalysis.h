#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <vector>

#include "voice/VoiceSettings.h"

namespace fixomic::voice {

// The offline analysis behind "Impara": the room noise recorded while the user is silent, then the
// user reading a sentence, both mono at sampleRate. Pure computation: no state, no allocation
// beyond its own buffers, safe on any thread except the audio thread (it takes ~0.1 s of CPU for
// 13 s of audio).

// Long-term average speech spectrum, the universal one of D. Byrne et al., "An international
// comparison of long-term average speech spectra", JASA 96(4), 1994: dB per third of an octave at
// the standard centres 63 Hz..16 kHz.
inline constexpr std::array<float, 25> kLtassHz = {
    63.0f,   80.0f,   100.0f,  125.0f,  160.0f,  200.0f,  250.0f,  315.0f,   400.0f,   500.0f,   630.0f,   800.0f,  1000.0f,
    1250.0f, 1600.0f, 2000.0f, 2500.0f, 3150.0f, 4000.0f, 5000.0f, 6300.0f, 8000.0f, 10000.0f, 12500.0f, 16000.0f};
inline constexpr std::array<float, 25> kLtassDb = {
    38.6f, 43.5f, 54.4f, 57.7f, 56.8f, 60.2f, 60.3f, 59.0f, 62.1f, 62.1f, 60.5f, 56.8f, 53.7f,
    53.0f, 52.0f, 48.7f, 48.1f, 46.8f, 45.6f, 44.5f, 44.3f, 43.7f, 43.4f, 41.3f, 40.7f};

struct LearnOutcome {
    bool ok = false;
    Measures measures{};               // inputVolumeDb and when are left for the caller to fill
    juce::String failure;              // Italian, for the user, when !ok
    std::vector<juce::String> notes;   // Italian, one short line each, when ok
};

// Measures what computeSettings() needs (spec section 4), on 20 ms frames. Frames of digital
// silence (under -120 dBFS: exact zeros from a device warming up or a plugin upstream starting) are
// left out of every statistic:
//  - noise: 10th percentile of the frame levels of the silence, or of the reading if that is lower
//    (a noise made during the silence is then found in the pauses of the reading); with less than
//    1 s of silence left, of the reading alone;
//  - speech frames: frames of the reading more than 10 dB over the noise; the voice level is their
//    median, the peak the largest sample of the reading;
//  - sibilance: per speech frame, the level of the band over 5 kHz (the de-esser's detector) relative
//    to the whole frame; frames over -12 dB are sibilant. Only the result's note uses it: the
//    de-esser's threshold is relative and stays the preset's;
//  - tone: third-octave energy of the speech frames compared with kLtassDb, both normalised to the
//    same energy over the 200 Hz..8 kHz bands.
// Fails with learnNoAudioMessage() when the reading is all digital silence, otherwise with fewer
// than 3 s of speech. Never throws; non-finite samples count as silence and samples past +-1000 are
// limited to it; null pointers and negative counts count as no samples. Every measure of a
// successful outcome is finite.
LearnOutcome analyzeLearn(const float* silence, int silenceSamples, const float* speech, int speechSamples,
                          double sampleRate);

// Why Learn fails when no audio arrives (Italian, for the user): VoiceProcessor's timeout says the same.
// With a reason (why the app knows no audio can come, such as the engine's state as the panel shows
// it), "Non arriva audio a fixomic Voce." followed by the reason as a sentence of its own, instead of
// the general advice.
juce::String learnNoAudioMessage(const juce::String& reason = {});

} // namespace fixomic::voice
