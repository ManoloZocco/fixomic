// CPU cost of fixomic Voce. Hidden from normal runs by its [.] tag; run it on a Release build:
//   cmake -S . -B build-bench -G Ninja -DCMAKE_BUILD_TYPE=Release
//   cmake --build build-bench --target fixomic_tests
//   ./build-bench/fixomic_tests "[voice-bench]"
// A Debug build runs the same test, but its figure means nothing.

#include <catch2/catch_test_macros.hpp>

#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <vector>

#include "voice/VoiceProcessor.h"

using namespace fixomic::voice;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kBlock = 128;
constexpr double kSeconds = 60.0;
constexpr int kTotalSamples = static_cast<int>(kSeconds * kSampleRate);

// Deterministic noise: the same samples on every run.
class Noise {
public:
    float next() noexcept {
        state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<float>(static_cast<std::int32_t>(state_ >> 32)) * (1.0f / 2147483648.0f);
    }

private:
    std::uint64_t state_ = 0x2545F4914F6CDD1DULL;
};

float fromDb(float db) noexcept {
    return std::pow(10.0f, db / 20.0f);
}

// Sixty seconds of something that behaves like speech, with the sound of a quiet room under it:
//  - a voiced sound of harmonics up to 4 kHz on a fundamental that wanders between about 126 and
//    214 Hz (a slow melody and a 5.5 Hz vibrato);
//  - syllables about 4 a second, grouped into phrases of 5 to 9 syllables, with pauses of 0.6 to 1.8
//    s between them, so the gate opens and closes;
//  - an "s" noise burst, high-passed, at the end of one syllable in three;
//  - phrase levels from quiet to loud, so the compressor works;
//  - a "p" pop at the start of every other phrase: 15 ms of low-passed noise with an abrupt onset
//    near full scale, which the compressor's attack lets through and the limiter must catch.
std::vector<float> syntheticSpeech() {
    std::vector<float> out(static_cast<size_t>(kTotalSamples), 0.0f);
    Noise noise;
    const double twoPi = 2.0 * std::numbers::pi;

    constexpr int kHarmonics = 25;
    double phase = 0.0;
    float previousWhite = 0.0f;
    float popState = 0.0f;

    // The phrase level cycles through these (dB, peak of the voiced sound before the room noise).
    const float phraseGainsDb[] = {-14.0f, -8.0f, -18.0f, -3.0f, -11.0f, -22.0f, -6.0f};
    size_t phraseIndex = 0;

    int position = 0;
    while (position < kTotalSamples) {
        const int syllables = 5 + static_cast<int>(phraseIndex * 3 % 5);
        const float phraseGain = fromDb(phraseGainsDb[phraseIndex % std::size(phraseGainsDb)]);
        ++phraseIndex;

        for (int s = 0; s < syllables && position < kTotalSamples; ++s) {
            const int syllableLength = static_cast<int>((0.20 + 0.01 * ((s * 7 + phraseIndex) % 9)) * kSampleRate);
            const bool sibilant = (s + static_cast<int>(phraseIndex)) % 3 == 0;
            const int burstLength = sibilant ? static_cast<int>(0.09 * kSampleRate) : 0;
            const int voicedLength = syllableLength - burstLength;

            for (int i = 0; i < syllableLength && position < kTotalSamples; ++i, ++position) {
                const double t = position / kSampleRate;
                float sample = 0.0f;
                const int popLength = static_cast<int>(0.015 * kSampleRate);
                if (s == 0 && phraseIndex % 2 == 0 && i < popLength) {
                    popState = 0.85f * popState + 0.15f * noise.next();
                    const float decay = 1.0f - static_cast<float>(i) / static_cast<float>(popLength);
                    sample += std::clamp(3.5f * popState * decay, -0.95f, 0.95f);
                }
                if (i < voicedLength) {
                    const double f0 = 170.0 + 40.0 * std::sin(twoPi * 0.25 * t) + 4.0 * std::sin(twoPi * 5.5 * t);
                    phase += twoPi * f0 / kSampleRate;
                    if (phase > twoPi) phase -= twoPi;
                    const int harmonics = std::min(kHarmonics, static_cast<int>(4000.0 / f0));
                    double voiced = 0.0;
                    for (int h = 1; h <= harmonics; ++h) voiced += std::sin(h * phase) / std::pow(h, 1.2);
                    // Syllable envelope: a raised sine, so the level rises and falls at the syllable rate.
                    const double x = static_cast<double>(i) / voicedLength;
                    const double envelope = std::pow(std::sin(std::numbers::pi * x), 1.5);
                    sample += static_cast<float>(0.55 * voiced * envelope) * phraseGain;
                } else {
                    const float white = noise.next();
                    const float highPassed = 0.5f * (white - previousWhite); // an "s": mostly above 5 kHz
                    previousWhite = white;
                    const double x = static_cast<double>(i - voicedLength) / std::max(1, burstLength);
                    const double envelope = std::sin(std::numbers::pi * x);
                    sample += static_cast<float>(1.4 * highPassed * envelope) * phraseGain;
                }
                out[static_cast<size_t>(position)] = sample;
            }
        }

        // The pause between phrases: nothing but the room.
        const double pauseSeconds = 0.6 + 0.3 * static_cast<double>(phraseIndex % 5);
        position += static_cast<int>(pauseSeconds * kSampleRate);
    }

    // The room: white noise at about -60 dBFS under all of it.
    const float roomGain = fromDb(-60.0f) * 1.7f;
    for (float& v : out) v += roomGain * noise.next();
    return out;
}

// Runs the signal through the processor in blocks of kBlock, in place.
void run(VoiceProcessor& processor, std::vector<float>& signal, bool trackMeters, float& maxCompDb, float& maxEssDb,
         float& maxLimDb, int& gateOpenings, int& gateClosings) {
    juce::MidiBuffer midi;
    bool wasOpen = false;
    for (int start = 0; start < kTotalSamples; start += kBlock) {
        float* channel = signal.data() + start;
        juce::AudioBuffer<float> block(&channel, 1, std::min(kBlock, kTotalSamples - start));
        processor.processBlock(block, midi);
        if (trackMeters) {
            const auto m = processor.meters();
            maxCompDb = std::max(maxCompDb, -m.compDb);
            maxEssDb = std::max(maxEssDb, -m.essDb);
            maxLimDb = std::max(maxLimDb, -m.limDb);
            if (m.gateOpen && !wasOpen) ++gateOpenings;
            if (!m.gateOpen && wasOpen) ++gateClosings;
            wasOpen = m.gateOpen;
        }
    }
}

std::unique_ptr<VoiceProcessor> makeClearCall() {
    auto processor = std::make_unique<VoiceProcessor>();
    processor->setPlayConfigDetails(1, 1, kSampleRate, kBlock);
    processor->prepareToPlay(kSampleRate, kBlock);
    processor->setPreset(PresetId::clearCall); // every module on, the preset's own values
    return processor;
}

} // namespace

TEST_CASE("fixomic Voce: 60 s of speech at 48 kHz in blocks of 128 cost under 1% of a core",
          "[.][voice-bench]") {
    const auto speech = syntheticSpeech();

    // First, an untimed pass that proves the signal reaches every module: the benchmark measures
    // nothing if the gate stays shut or the limiter never acts.
    {
        auto processor = makeClearCall();
        auto signal = speech;
        float comp = 0.0f, ess = 0.0f, lim = 0.0f;
        int openings = 0, closings = 0;
        run(*processor, signal, true, comp, ess, lim, openings, closings);
        std::printf("fixomic Voce signal: gate opened %d times and closed %d times; largest reduction: "
                    "compressor %.1f dB, de-esser %.1f dB, limiter %.1f dB\n",
                    openings, closings, comp, ess, lim);
        CHECK(openings > 20);
        CHECK(closings > 20);
        CHECK(comp > 3.0f);
        CHECK(ess > 0.5f);
        CHECK(lim > 0.5f);
    }

    // Then the timed one, on a fresh processor and its own copy of the signal.
    auto processor = makeClearCall();
    auto signal = speech;
    float comp = 0.0f, ess = 0.0f, lim = 0.0f;
    int openings = 0, closings = 0;

    const auto begin = std::chrono::steady_clock::now();
    run(*processor, signal, false, comp, ess, lim, openings, closings);
    const auto end = std::chrono::steady_clock::now();

    const double seconds = std::chrono::duration<double>(end - begin).count();
    const double share = seconds / kSeconds;
    std::printf("fixomic Voce CPU: %.1f s of audio processed in %.3f s = %.3f%% of one core\n", kSeconds, seconds,
                share * 100.0);
    std::fflush(stdout);

    for (float v : signal) REQUIRE(std::isfinite(v));
    CHECK(share < 0.01);
}
