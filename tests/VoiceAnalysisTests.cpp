#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <functional>
#include <vector>

#include "support/VoiceSignals.h"
#include "voice/VoiceAnalysis.h"

using Catch::Approx;
using namespace fixomic::voice;
namespace signals = fixomic::test;

namespace {

int samples(double seconds, double sampleRate) {
    return static_cast<int>(std::lround(seconds * sampleRate));
}

LearnOutcome analyze(const std::vector<float>& silence, const std::vector<float>& speech, double sampleRate) {
    return analyzeLearn(silence.data(), static_cast<int>(silence.size()), speech.data(), static_cast<int>(speech.size()),
                        sampleRate);
}

// A Learn as the processor records it: 3 s of room noise, then 10 s of reading.
LearnOutcome analyzeReading(const signals::Reading& options, float silenceNoiseDb = -60.0f) {
    const double fs = options.sampleRate;
    const auto silence = signals::pinkNoise(samples(3.0, fs), silenceNoiseDb, options.seed + 7, fs);
    const auto speech = signals::reading(samples(10.0, fs), options);
    return analyze(silence, speech, fs);
}

bool hasNote(const LearnOutcome& outcome, const juce::String& text) {
    for (const auto& note : outcome.notes) {
        if (note == text) return true;
    }
    return false;
}

bool anyNoteContains(const LearnOutcome& outcome, const juce::String& text) {
    for (const auto& note : outcome.notes) {
        if (note.contains(text)) return true;
    }
    return false;
}

juce::String allNotes(const LearnOutcome& outcome) {
    juce::StringArray lines;
    for (const auto& note : outcome.notes) lines.add(note);
    return lines.joinIntoString(" | ");
}

const juce::String kNotEnough = juce::String::fromUTF8("Non ti ho sentito abbastanza: riprova più vicino al microfono.");

} // namespace

TEST_CASE("The reference speech spectrum is Byrne's, 63 Hz to 16 kHz", "[voice]") {
    REQUIRE(kLtassDb.size() == 25);
    REQUIRE(kLtassHz.size() == 25);
    CHECK(kLtassHz.front() == 63.0f);
    CHECK(kLtassHz[12] == 1000.0f);
    CHECK(kLtassHz.back() == 16000.0f);
    CHECK(kLtassDb.front() == Approx(38.6f));
    CHECK(kLtassDb[8] == Approx(62.1f));  // 400 Hz
    CHECK(kLtassDb[15] == Approx(48.7f)); // 2 kHz
    CHECK(kLtassDb.back() == Approx(40.7f));
    for (size_t i = 1; i < kLtassHz.size(); ++i) CHECK(kLtassHz[i] > kLtassHz[i - 1]);
}

TEST_CASE("analyzeLearn measures noise, voice level and sibilants of a reading", "[voice]") {
    SECTION("at 48 and 44.1 kHz") {
        for (const double fs : {48000.0, 44100.0}) {
            INFO("fs " << fs);
            signals::Reading options;
            options.sampleRate = fs;
            const auto outcome = analyzeReading(options);
            INFO(allNotes(outcome));
            REQUIRE(outcome.ok);
            CHECK(outcome.failure.isEmpty());
            const Measures& m = outcome.measures;
            CHECK(m.noiseDb == Approx(-60.0f).margin(2.0));
            CHECK(m.speechDb == Approx(-28.0f).margin(2.0));
            CHECK(m.speechSeconds > 3.0f);
            CHECK(m.speechSeconds <= 10.0f);
            CHECK(m.sibilantFraction > 0.01f);
            CHECK(m.sibilantFraction < 0.3f);
            CHECK(m.sibilanceDb >= -12.0f);
            CHECK(m.sibilanceDb <= 0.0f);
            CHECK(m.peakDb < -0.5f);
            CHECK(m.peakDb > m.speechDb);
            for (float v : {m.noiseDb, m.speechDb, m.peakDb, m.sibilanceDb, m.sibilantFraction, m.bodyDevDb, m.mudDevDb,
                            m.presenceDevDb, m.airDevDb, m.speechSeconds}) {
                CHECK(std::isfinite(v));
            }
            CHECK_FALSE(m.inputVolumeDb.has_value()); // the processor knows the volume, not the analysis
            // one line per measure at least: noise, voice, sibilants, tone
            CHECK(outcome.notes.size() >= 4);
            CHECK(anyNoteContains(outcome, "Rumore di fondo"));
            CHECK_FALSE(anyNoteContains(outcome, "satura"));
            CHECK_FALSE(anyNoteContains(outcome, "rumore"));
            // pure hiss: strong sibilants
            CHECK(m.sibilanceDb > -5.0f);
            CHECK(hasNote(outcome, juce::String::fromUTF8("Sibilanti forti: il de-esser interviene di più")));
        }
    }
    SECTION("milder sibilants are in the norm") {
        signals::Reading options;
        options.voicedSibilants = true;
        const auto outcome = analyzeReading(options);
        INFO(allNotes(outcome));
        REQUIRE(outcome.ok);
        CHECK(outcome.measures.sibilantFraction > 0.01f);
        CHECK(outcome.measures.sibilanceDb < -5.0f);
        CHECK(outcome.measures.sibilanceDb > -12.0f);
        CHECK(hasNote(outcome, juce::String::fromUTF8("Sibilanti nella norma")));
    }
    SECTION("noise made in the silence is found in the pauses of the reading") {
        signals::Reading options;
        const auto outcome = analyzeReading(options, -40.0f); // a fan was on during the silence only
        REQUIRE(outcome.ok);
        CHECK(outcome.measures.noiseDb == Approx(-60.0f).margin(2.0));
    }
    SECTION("a reading without sibilants has none") {
        signals::Reading options;
        options.sibilantEvery = 0;
        const auto outcome = analyzeReading(options);
        REQUIRE(outcome.ok);
        CHECK(outcome.measures.sibilantFraction < 0.01f);
        CHECK(std::isfinite(outcome.measures.sibilanceDb));
        CHECK(hasNote(outcome, juce::String::fromUTF8("Poche sibilanti: il de-esser resta leggero")));
    }
}

TEST_CASE("analyzeLearn fails without enough speech", "[voice]") {
    const double fs = 48000.0;
    const auto silence = signals::pinkNoise(samples(3.0, fs), -60.0f, 3, fs);

    SECTION("a reading at the level of the noise") {
        const auto speech = signals::pinkNoise(samples(10.0, fs), -60.0f, 4, fs);
        const auto outcome = analyze(silence, speech, fs);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.failure == kNotEnough);
    }
    SECTION("two seconds of speech are not enough") {
        signals::Reading options;
        auto speech = signals::reading(samples(10.0, fs), options);
        const auto quiet = signals::pinkNoise(samples(10.0, fs), -60.0f, 5, fs);
        for (size_t i = static_cast<size_t>(samples(3.0, fs)); i < speech.size(); ++i) speech[i] = quiet[i];
        const auto outcome = analyze(silence, speech, fs);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.failure == kNotEnough);
    }
    SECTION("digital silence, nothing at all, junk") {
        const std::vector<float> zeros(static_cast<size_t>(samples(10.0, fs)), 0.0f);
        CHECK(analyze(zeros, zeros, fs).failure == kNotEnough);
        CHECK(analyzeLearn(nullptr, 0, nullptr, 0, fs).failure == kNotEnough);
        CHECK(analyzeLearn(nullptr, 100, nullptr, -5, fs).failure == kNotEnough);
        signals::Reading options;
        const auto speech = signals::reading(samples(10.0, fs), options);
        CHECK_FALSE(analyze(silence, speech, 0.0).ok);
        CHECK_FALSE(analyze(silence, speech, std::nan("")).ok);
        std::vector<float> junk = speech;
        for (size_t i = 0; i < junk.size(); i += 97) junk[i] = std::nanf("");
        for (size_t i = 50; i < junk.size(); i += 101) junk[i] = INFINITY;
        for (size_t i = 70; i < junk.size(); i += 4801) junk[i] = (i % 2 == 0 ? 1.0f : -1.0f) * 3.0e38f;
        for (size_t i = 200000; i < 200960; ++i) junk[i] = (i % 2 == 0 ? 1.0f : -1.0f) * 3.0e38f; // a burst
        const auto outcome = analyze(silence, junk, fs);
        const Measures& m = outcome.measures;
        for (float v : {m.noiseDb, m.speechDb, m.peakDb, m.sibilanceDb, m.sibilantFraction, m.bodyDevDb, m.mudDevDb,
                        m.presenceDevDb, m.airDevDb, m.speechSeconds}) {
            CHECK(std::isfinite(v));
        }
    }
}

TEST_CASE("analyzeLearn warns about clipping and low SNR", "[voice]") {
    const double fs = 48000.0;

    SECTION("peaks at -0.2 dBFS") {
        signals::Reading options;
        const auto silence = signals::pinkNoise(samples(3.0, fs), -60.0f, 8, fs);
        auto speech = signals::reading(samples(10.0, fs), options);
        for (size_t i = 24000; i < speech.size(); i += 48000) speech[i] = dbToGain(-0.2f);
        const auto outcome = analyze(silence, speech, fs);
        INFO(allNotes(outcome));
        REQUIRE(outcome.ok);
        CHECK(outcome.measures.peakDb == Approx(-0.2f).margin(0.01));
        CHECK(anyNoteContains(outcome, "satura"));
        CHECK_FALSE(anyNoteContains(outcome, "rumore"));
    }
    SECTION("a voice 12 dB over the noise") {
        signals::Reading options;
        options.levelDb = -48.0f;
        options.sibilantLevelDb = -52.0f;
        const auto outcome = analyzeReading(options);
        INFO(allNotes(outcome));
        REQUIRE(outcome.ok);
        CHECK(outcome.measures.speechDb - outcome.measures.noiseDb < 15.0f);
        CHECK(anyNoteContains(outcome, "rumore"));
        CHECK_FALSE(anyNoteContains(outcome, "satura"));
    }
}

TEST_CASE("analyzeLearn measures tone against the LTASS", "[voice]") {
    const auto measure = [](double fs, std::function<double(double)> tilt) {
        signals::Reading options;
        options.sampleRate = fs;
        options.referenceSpectrum = true;
        options.sibilantEvery = 0;
        options.tilt = std::move(tilt);
        return analyzeReading(options);
    };

    for (const double fs : {48000.0, 44100.0}) {
        INFO("fs " << fs);
        {
            INFO("a voice with the reference spectrum deviates by little");
            const auto outcome = measure(fs, {});
            REQUIRE(outcome.ok);
            const Measures& m = outcome.measures;
            CHECK(std::abs(m.bodyDevDb) < 1.0f);
            CHECK(std::abs(m.mudDevDb) < 1.0f);
            CHECK(std::abs(m.presenceDevDb) < 1.0f);
            CHECK(std::abs(m.airDevDb) < 1.5f);
        }
        {
            INFO("+6 dB under 250 Hz is too much body");
            const auto outcome = measure(fs, [](double hz) { return hz < 250.0 ? 2.0 : 1.0; });
            REQUIRE(outcome.ok);
            CHECK(outcome.measures.bodyDevDb > 3.0f);
            CHECK(std::abs(outcome.measures.presenceDevDb) < 3.0f);
        }
        {
            INFO("-6 dB over 2 kHz is too little presence");
            const auto outcome = measure(fs, [](double hz) { return hz > 2000.0 ? 0.5 : 1.0; });
            INFO(allNotes(outcome));
            REQUIRE(outcome.ok);
            CHECK(outcome.measures.presenceDevDb < -3.0f);
            CHECK(outcome.measures.airDevDb < -3.0f);
            CHECK(std::abs(outcome.measures.bodyDevDb) < 3.0f);
            CHECK(anyNoteContains(outcome, "cupa"));
        }
    }
}
