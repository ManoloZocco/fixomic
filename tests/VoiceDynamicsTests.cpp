#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

#include "voice/Dynamics.h"

using Catch::Approx;
using namespace fixomic::voice;

namespace {

constexpr double kFs = 48000.0;
constexpr int kGateLookahead = 96;
constexpr int kLimiterLookahead = 48;

int msToSamples(double ms) {
    return static_cast<int>(std::lround(ms * kFs / 1000.0));
}

// White noise of the given RMS level, appended to `out`.
void appendNoise(std::vector<float>& out, std::mt19937& rng, float rmsDb, int count) {
    std::normal_distribution<float> dist(0.0f, dbToGain(rmsDb));
    for (int i = 0; i < count; ++i) out.push_back(dist(rng));
}

void appendSilence(std::vector<float>& out, int count) {
    out.insert(out.end(), static_cast<size_t>(count), 0.0f);
}

// Runs the gate one sample per call and records gainDb() and isOpen() after every sample.
struct GateTrace {
    std::vector<float> output;
    std::vector<float> gainDb;
    std::vector<bool> open;
};

GateTrace runGate(Gate& gate, const std::vector<float>& input) {
    GateTrace trace;
    for (const float x : input) {
        float s = x;
        gate.process(&s, 1);
        trace.output.push_back(s);
        trace.gainDb.push_back(gate.gainDb());
        trace.open.push_back(gate.isOpen());
    }
    return trace;
}

void setUpGate(Gate& gate, const GateParams& params = {}) {
    gate.prepare(kFs, kGateLookahead);
    gate.setParams(params);
    gate.reset();
}

} // namespace

TEST_CASE("Gate stays open between its thresholds", "[voice]") {
    std::mt19937 rng(1);
    Gate gate;
    setUpGate(gate); // open -45, hysteresis 6 -> close -51

    std::vector<float> loud;
    appendNoise(loud, rng, -40.0f, msToSamples(500));
    auto trace = runGate(gate, loud);
    CHECK(trace.open.back());
    CHECK(trace.gainDb.back() == Approx(0.0f).margin(0.01));

    // -48 dBFS is below open but above close: stays open, also after a full second.
    std::vector<float> middle;
    appendNoise(middle, rng, -48.0f, msToSamples(1000));
    trace = runGate(gate, middle);
    CHECK(std::all_of(trace.open.begin(), trace.open.end(), [](bool b) { return b; }));
    CHECK(trace.gainDb.back() == Approx(0.0f).margin(0.01));

    // -60 dBFS closes after hold + release.
    std::vector<float> quiet;
    appendNoise(quiet, rng, -60.0f, msToSamples(100 + 150 + 200));
    trace = runGate(gate, quiet);
    CHECK_FALSE(trace.open.back());
    CHECK(trace.gainDb.back() == Approx(-15.0f).margin(0.5));
}

TEST_CASE("Gate holds before releasing", "[voice]") {
    GateParams params;
    Gate gate;
    setUpGate(gate, params);
    std::mt19937 rng(2);

    std::vector<float> input;
    appendNoise(input, rng, -30.0f, msToSamples(500));
    const size_t silenceStart = input.size();
    appendSilence(input, msToSamples(100 + 150 + 200));

    // Replica of the gate's detector to find when the level falls below close.
    Svf hp;
    hp.setup(SvfShape::highpass, kFs, 100.0f, 0.707f);
    MeanSquare ms;
    ms.setTime(10.0f, kFs);
    size_t belowClose = 0;
    for (size_t i = 0; i < input.size(); ++i) {
        const float level = 10.0f * std::log10(ms.process(hp.process(input[i])) + 1e-12f);
        if (i >= silenceStart && level < gate.closeDb()) {
            belowClose = i;
            break;
        }
    }
    REQUIRE(belowClose > silenceStart);

    const auto trace = runGate(gate, input);
    CHECK(trace.gainDb[belowClose + static_cast<size_t>(msToSamples(params.holdMs - 5.0f))] == Approx(0.0f).margin(0.01));
    CHECK(trace.gainDb[belowClose + static_cast<size_t>(msToSamples(params.holdMs + params.releaseMs + 20.0f))] < -14.0f);
}

TEST_CASE("Gate lookahead keeps the onset", "[voice]") {
    Gate gate;
    setUpGate(gate);

    std::vector<float> input;
    appendSilence(input, msToSamples(500));
    const size_t burstStart = input.size();
    for (int i = 0; i < msToSamples(200); ++i) {
        input.push_back(dbToGain(-20.0f) * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * i / kFs)));
    }
    appendSilence(input, kGateLookahead);
    const auto trace = runGate(gate, input);

    // The burst reaches the output kGateLookahead samples later. Compare the energy of its first
    // 2 ms in and out: that is the gain the gate applied to the onset.
    double inSq = 0.0;
    double outSq = 0.0;
    const size_t span = static_cast<size_t>(msToSamples(2.0));
    for (size_t i = 0; i < span; ++i) {
        const float x = input[burstStart + i];
        const float y = trace.output[burstStart + i + kGateLookahead];
        inSq += static_cast<double>(x) * x;
        outSq += static_cast<double>(y) * y;
    }
    const double gainDb = 10.0 * std::log10(outSq / inSq);
    CHECK(gainDb > -1.0);
}

TEST_CASE("Gate off still delays by its lookahead", "[voice]") {
    GateParams params;
    params.on = false;
    Gate gate;
    setUpGate(gate, params);

    std::vector<float> input(static_cast<size_t>(kGateLookahead) * 3, 0.0f);
    input[10] = 1.0f;
    const auto trace = runGate(gate, input);
    for (size_t i = 0; i < input.size(); ++i) {
        const float expected = i == 10 + kGateLookahead ? 1.0f : 0.0f;
        CHECK(trace.output[i] == Approx(expected).margin(1e-6));
    }
    CHECK(trace.gainDb.back() == 0.0f);
}

TEST_CASE("Gate ignores rumble below 100 Hz", "[voice]") {
    Gate gate;
    setUpGate(gate);
    std::vector<float> input;
    for (int i = 0; i < msToSamples(2000); ++i) {
        input.push_back(dbToGain(-30.0f) * static_cast<float>(std::sin(2.0 * std::numbers::pi * 40.0 * i / kFs)));
    }
    const auto trace = runGate(gate, input);
    CHECK(std::none_of(trace.open.begin(), trace.open.end(), [](bool b) { return b; }));
    CHECK(trace.gainDb.back() == Approx(-15.0f).margin(0.01));
}

TEST_CASE("Gate closeDb is open minus hysteresis", "[voice]") {
    GateParams params;
    params.openDb = -40.0f;
    params.hysteresisDb = 8.0f;
    Gate gate;
    setUpGate(gate, params);
    CHECK(gate.closeDb() == Approx(-48.0f));
}

TEST_CASE("Gate starts at its target state and follows later changes smoothly", "[voice]") {
    // Params set after prepare() but before the first sample: no ramp from some other state.
    Gate gate;
    gate.prepare(kFs, kGateLookahead);
    GateParams off;
    off.on = false;
    gate.setParams(off);
    float s = 0.0f;
    gate.process(&s, 1);
    CHECK(gate.gainDb() == 0.0f);

    // Switching on with silence at the input closes the gate with the release time, not instantly.
    gate.setParams(GateParams{});
    std::vector<float> silence(static_cast<size_t>(msToSamples(5)), 0.0f);
    gate.process(silence.data(), static_cast<int>(silence.size()));
    CHECK(gate.gainDb() < 0.0f);
    CHECK(gate.gainDb() > -14.0f);
}

TEST_CASE("Gate treats a non-finite sample as silence", "[voice]") {
    Gate gate;
    setUpGate(gate);
    std::vector<float> input;
    for (int i = 0; i < msToSamples(600); ++i) {
        input.push_back(dbToGain(-20.0f) * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * i / kFs)));
    }
    const size_t nanAt = static_cast<size_t>(msToSamples(300));
    const size_t infAt = nanAt + 1000;
    const auto reference = runGate(gate, input);
    input[nanAt] = std::numeric_limits<float>::quiet_NaN();
    input[infAt] = -std::numeric_limits<float>::infinity();
    setUpGate(gate);
    const auto trace = runGate(gate, input);
    for (size_t i = 0; i < input.size(); ++i) {
        REQUIRE(std::isfinite(trace.output[i]));
        REQUIRE(std::isfinite(trace.gainDb[i]));
    }
    // Delayed by the look-ahead, the bad samples come out as zeros; everything after is intact.
    CHECK(trace.output[nanAt + kGateLookahead] == 0.0f);
    CHECK(trace.output[infAt + kGateLookahead] == 0.0f);
    CHECK(trace.open.back());
    CHECK(trace.output.back() == Approx(reference.output.back()).margin(1e-6));
}

TEST_CASE("Gate says when a huge sample left its state non-finite, and reset() recovers it", "[voice]") {
    Gate gate;
    setUpGate(gate);
    std::vector<float> input;
    for (int i = 0; i < msToSamples(200); ++i) {
        input.push_back(dbToGain(-20.0f) * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * i / kFs)));
    }
    CHECK(gate.isFinite());
    auto poisoned = input;
    poisoned[100] = 1.0e20f; // finite, but the detector's square overflows
    gate.process(poisoned.data(), static_cast<int>(poisoned.size()));
    CHECK_FALSE(gate.isFinite());

    gate.reset();
    CHECK(gate.isFinite());
    auto again = input;
    gate.process(again.data(), static_cast<int>(again.size()));
    CHECK(gate.isFinite());
    CHECK(gate.isOpen());
    CHECK(std::abs(again.back()) > 0.0f);
}

TEST_CASE("Gate hands out its detector's level for every sample", "[voice]") {
    std::vector<float> input;
    for (int i = 0; i < msToSamples(100); ++i) {
        // 1 kHz at -20 dBFS RMS
        input.push_back(dbToGain(-20.0f) * std::numbers::sqrt2_v<float> *
                        static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * i / kFs)));
    }
    for (int i = 0; i < msToSamples(100); ++i) input.push_back(0.0f);

    Gate reference;
    setUpGate(reference);
    auto expected = input;
    reference.process(expected.data(), static_cast<int>(expected.size()));

    Gate gate;
    setUpGate(gate);
    auto output = input;
    std::vector<float> levels(input.size(), 1.0f);
    gate.process(output.data(), static_cast<int>(output.size()), levels.data());
    CHECK(output == expected); // the audio is the same
    CHECK(levels.front() < -40.0f); // the 10 ms detector starts from nothing
    const size_t endOfTone = static_cast<size_t>(msToSamples(100)) - 1;
    CHECK(levels[endOfTone] == Approx(-20.0f).margin(0.5));
    CHECK(levels.back() < -60.0f); // 100 ms of silence later
    for (size_t i = 1; i <= endOfTone; ++i) REQUIRE(levels[i] >= levels[i - 1] - 0.1f);
}

TEST_CASE("Gate ignores parameters that are not finite", "[voice]") {
    std::vector<float> input;
    for (int i = 0; i < msToSamples(300); ++i) {
        const float level = i < msToSamples(150) ? -20.0f : -70.0f; // open, then closing
        input.push_back(dbToGain(level) * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * i / kFs)));
    }
    Gate reference;
    setUpGate(reference);
    const auto expected = runGate(reference, input);

    for (const auto& spoil : std::vector<void (*)(GateParams&)>{
             [](GateParams& p) { p.openDb = std::numeric_limits<float>::quiet_NaN(); },
             [](GateParams& p) { p.hysteresisDb = std::numeric_limits<float>::infinity(); },
             [](GateParams& p) { p.rangeDb = std::numeric_limits<float>::quiet_NaN(); },
             [](GateParams& p) { p.attackMs = std::numeric_limits<float>::infinity(); },
             [](GateParams& p) { p.holdMs = std::numeric_limits<float>::quiet_NaN(); },
             [](GateParams& p) { p.releaseMs = -std::numeric_limits<float>::infinity(); }}) {
        Gate gate;
        setUpGate(gate);
        GateParams params;
        spoil(params);
        gate.setParams(params);
        const auto trace = runGate(gate, input);
        CHECK(trace.output == expected.output);
        CHECK(gate.isFinite());
    }
}

TEST_CASE("Gate follows a range change while closed at the release rate", "[voice]") {
    GateParams params;
    params.rangeDb = -30.0f;
    Gate gate;
    setUpGate(gate, params); // starts closed at -30
    float first = 0.0f;
    gate.process(&first, 1); // leave the "fresh" state, where parameters snap
    REQUIRE(gate.gainDb() == Approx(-30.0f));

    params.rangeDb = -6.0f;
    gate.setParams(params);
    std::vector<float> silence(static_cast<size_t>(msToSamples(100)), 0.0f);
    gate.process(silence.data(), static_cast<int>(silence.size()));
    // The attack time (1 ms) would have reached -6 long ago; the release rate (6 dB over
    // releaseMs) has only moved about 4 dB in 100 ms.
    CHECK(gate.gainDb() < -25.0f);
    CHECK(gate.gainDb() > -28.0f);
}

namespace {

LimiterParams limiterParams(bool on = true) {
    LimiterParams params;
    params.on = on;
    return params;
}

void setUpLimiter(PeakLimiter& limiter, const LimiterParams& params, double fs = kFs, int lookahead = kLimiterLookahead) {
    limiter.prepare(fs, lookahead);
    limiter.setParams(params);
    limiter.reset();
}

} // namespace

TEST_CASE("PeakLimiter never exceeds the ceiling", "[voice]") {
    PeakLimiter limiter;
    setUpLimiter(limiter, limiterParams());
    std::mt19937 rng(7);
    std::normal_distribution<float> body(0.0f, dbToGain(-18.0f));
    std::uniform_real_distribution<float> chance(0.0f, 1.0f);
    std::uniform_real_distribution<float> peak(0.5f, 2.0f); // up to +6 dBFS

    std::vector<float> signal(static_cast<size_t>(10 * kFs));
    for (float& x : signal) {
        x = chance(rng) < 0.0005f ? (chance(rng) < 0.5f ? peak(rng) : -peak(rng)) : body(rng);
    }
    const float ceiling = dbToGain(-1.0f);
    float maxAbs = 0.0f;
    float maxInput = 0.0f;
    for (size_t i = 0; i < signal.size(); i += 64) {
        const int n = static_cast<int>(std::min<size_t>(64, signal.size() - i));
        for (int j = 0; j < n; ++j) maxInput = std::max(maxInput, std::abs(signal[i + static_cast<size_t>(j)]));
        limiter.process(signal.data() + i, n);
        for (int j = 0; j < n; ++j) maxAbs = std::max(maxAbs, std::abs(signal[i + static_cast<size_t>(j)]));
    }
    REQUIRE(maxInput > 1.5f); // the test really contains peaks well above the ceiling
    CHECK(maxAbs <= ceiling + 1e-6f);
    CHECK(limiter.gainReductionDb() <= 0.0f);
}

TEST_CASE("PeakLimiter never exceeds the ceiling at other settings", "[voice]") {
    LimiterParams params;
    params.ceilingDb = -6.0f;
    params.releaseMs = 5.0f;
    PeakLimiter limiter;
    setUpLimiter(limiter, params, 44100.0, 44);
    std::vector<float> signal(44100);
    for (size_t i = 0; i < signal.size(); ++i) {
        // Square wave at full scale with a few +6 dBFS spikes.
        signal[i] = (i / 50) % 2 == 0 ? 1.0f : -1.0f;
        if (i % 5000 == 123) signal[i] = 2.0f;
    }
    limiter.process(signal.data(), static_cast<int>(signal.size()));
    float maxAbs = 0.0f;
    for (const float y : signal) {
        REQUIRE(std::isfinite(y));
        maxAbs = std::max(maxAbs, std::abs(y));
    }
    CHECK(maxAbs <= dbToGain(-6.0f) + 1e-6f);
}

TEST_CASE("PeakLimiter is transparent below the ceiling", "[voice]") {
    PeakLimiter limiter;
    setUpLimiter(limiter, limiterParams());
    std::vector<float> input(static_cast<size_t>(kFs));
    for (size_t i = 0; i < input.size(); ++i) {
        input[i] = dbToGain(-12.0f) * static_cast<float>(std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(i) / kFs));
    }
    std::vector<float> output = input;
    limiter.process(output.data(), static_cast<int>(output.size()));
    for (size_t i = 0; i < input.size(); ++i) {
        const float expected = i >= kLimiterLookahead ? input[i - kLimiterLookahead] : 0.0f;
        REQUIRE(std::abs(output[i] - expected) < 1e-6f);
    }
    CHECK(limiter.gainReductionDb() == Approx(0.0f).margin(1e-6));
}

TEST_CASE("PeakLimiter off still delays by its lookahead", "[voice]") {
    PeakLimiter limiter;
    setUpLimiter(limiter, limiterParams(false));
    std::vector<float> signal(static_cast<size_t>(kLimiterLookahead) * 3, 0.0f);
    signal[5] = 2.0f; // far above the ceiling, but the limiter is off
    limiter.process(signal.data(), static_cast<int>(signal.size()));
    for (size_t i = 0; i < signal.size(); ++i) {
        const float expected = i == 5 + kLimiterLookahead ? 2.0f : 0.0f;
        CHECK(signal[i] == Approx(expected).margin(1e-6));
    }
    CHECK(limiter.gainReductionDb() == 0.0f);
}

TEST_CASE("PeakLimiter delays an impulse by exactly its lookahead", "[voice]") {
    PeakLimiter limiter;
    setUpLimiter(limiter, limiterParams());
    std::vector<float> signal(static_cast<size_t>(kLimiterLookahead) * 3, 0.0f);
    signal[0] = 0.5f;
    limiter.process(signal.data(), static_cast<int>(signal.size()));
    CHECK(signal[kLimiterLookahead] == Approx(0.5f).margin(1e-7));
    for (size_t i = 0; i < signal.size(); ++i) {
        if (i != kLimiterLookahead) CHECK(signal[i] == 0.0f);
    }
}

TEST_CASE("PeakLimiter recovers after a peak and reports the reduction", "[voice]") {
    PeakLimiter limiter;
    setUpLimiter(limiter, limiterParams());
    std::vector<float> signal(static_cast<size_t>(kFs), 0.1f);
    signal[1000] = 4.0f;
    limiter.process(signal.data(), 2000);
    CHECK(limiter.gainReductionDb() < -10.0f);
    const int rest = static_cast<int>(signal.size()) - 2000;
    limiter.process(signal.data() + 2000, rest - 1000);
    limiter.process(signal.data() + 2000 + rest - 1000, 1000); // the meter covers the last call only
    CHECK(limiter.gainReductionDb() == Approx(0.0f).margin(0.01));
    CHECK(signal.back() == Approx(0.1f).margin(1e-4));
}

TEST_CASE("PeakLimiter ignores parameters that are not finite", "[voice]") {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    std::vector<float> input(4800, 0.1f);
    input[1000] = 4.0f;
    input[3000] = -3.0f;

    PeakLimiter reference;
    setUpLimiter(reference, limiterParams());
    auto expected = input;
    reference.process(expected.data(), static_cast<int>(expected.size()));

    for (const auto& spoil : std::vector<void (*)(LimiterParams&, float)>{
             [](LimiterParams& p, float v) { p.ceilingDb = v; }, [](LimiterParams& p, float v) { p.releaseMs = v; }}) {
        for (const float bad : {nan, inf, -inf}) {
            PeakLimiter limiter;
            setUpLimiter(limiter, limiterParams());
            LimiterParams params = limiterParams();
            spoil(params, bad);
            limiter.setParams(params);
            CHECK(limiter.isFinite());
            auto output = input;
            limiter.process(output.data(), static_cast<int>(output.size()));
            CHECK(output == expected);
        }
    }
}

TEST_CASE("PeakLimiter treats a non-finite sample as silence", "[voice]") {
    PeakLimiter limiter;
    setUpLimiter(limiter, limiterParams());
    std::vector<float> input(4800);
    for (size_t i = 0; i < input.size(); ++i) {
        input[i] = dbToGain(-12.0f) * static_cast<float>(std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(i) / kFs));
    }
    std::vector<float> output = input;
    output[1000] = std::numeric_limits<float>::quiet_NaN();
    output[2000] = std::numeric_limits<float>::infinity();
    limiter.process(output.data(), static_cast<int>(output.size()));
    for (size_t i = 0; i < output.size(); ++i) {
        REQUIRE(std::isfinite(output[i]));
        float expected = i >= kLimiterLookahead ? input[i - kLimiterLookahead] : 0.0f;
        if (i == 1000 + kLimiterLookahead || i == 2000 + kLimiterLookahead) expected = 0.0f;
        REQUIRE(std::abs(output[i] - expected) < 1e-6f);
    }
    CHECK(limiter.gainReductionDb() == Approx(0.0f).margin(1e-6));
}

// ---- Compressor ----------------------------------------------------------------------------

namespace {

// Compressor holds atomics and cannot be returned by value: configure it in the constructor.
struct TestCompressor : Compressor {
    explicit TestCompressor(const CompressorParams& params, double fs = kFs) {
        prepare(fs);
        setParams(params);
        reset();
    }
};

std::vector<float> sineAtRmsDb(float rmsDb, int count, double hz = 1000.0, double fs = kFs) {
    std::vector<float> out(static_cast<size_t>(count));
    const float amplitude = dbToGain(rmsDb) * std::numbers::sqrt2_v<float>;
    for (int i = 0; i < count; ++i) {
        out[static_cast<size_t>(i)] = amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * i / fs));
    }
    return out;
}

double rmsOf(const std::vector<float>& v, size_t from, size_t to) {
    double sum = 0.0;
    for (size_t i = from; i < to; ++i) sum += static_cast<double>(v[i]) * v[i];
    return std::sqrt(sum / static_cast<double>(to - from));
}

void processInBlocks(Compressor& compressor, std::vector<float>& signal, int block = 480) {
    for (size_t i = 0; i < signal.size(); i += static_cast<size_t>(block)) {
        const int n = static_cast<int>(std::min<size_t>(static_cast<size_t>(block), signal.size() - i));
        compressor.process(signal.data() + i, n);
    }
}

} // namespace

TEST_CASE("Compressor static curve follows the soft knee", "[voice]") {
    // threshold -24, ratio 3, knee 6: knee spans -27..-21.
    CHECK(Compressor::staticGainDb(-40.0f, -24.0f, 3.0f, 6.0f) == Approx(0.0f).margin(1e-6));
    CHECK(Compressor::staticGainDb(-27.0f, -24.0f, 3.0f, 6.0f) == Approx(0.0f).margin(1e-6));
    CHECK(Compressor::staticGainDb(-24.0f, -24.0f, 3.0f, 6.0f) == Approx(-0.5f).margin(0.05));
    CHECK(Compressor::staticGainDb(-21.0f, -24.0f, 3.0f, 6.0f) == Approx(-2.0f).margin(0.01)); // = hard curve here
    CHECK(Compressor::staticGainDb(-12.0f, -24.0f, 3.0f, 6.0f) == Approx(-8.0f).margin(0.01));
    // Hard knee, and degenerate settings do not divide by zero or amplify.
    CHECK(Compressor::staticGainDb(-12.0f, -24.0f, 4.0f, 0.0f) == Approx(-9.0f).margin(1e-5));
    CHECK(Compressor::staticGainDb(-24.0f, -24.0f, 4.0f, 0.0f) == Approx(0.0f).margin(1e-6));
    CHECK(Compressor::staticGainDb(-12.0f, -24.0f, 0.5f, 6.0f) == Approx(0.0f).margin(1e-6));
    CHECK(Compressor::staticGainDb(-12.0f, -24.0f, 3.0f, -4.0f) == Approx(-8.0f).margin(0.01));
}

TEST_CASE("Compressor settles on the static curve", "[voice]") {
    CompressorParams params;
    params.makeupDb = 0.0f;
    TestCompressor compressor(params);
    auto signal = sineAtRmsDb(-12.0f, static_cast<int>(kFs));
    const auto input = signal;
    processInBlocks(compressor, signal);
    const size_t from = signal.size() - 4800;
    const double gainDb = 20.0 * std::log10(rmsOf(signal, from, signal.size()) / rmsOf(input, from, input.size()));
    CHECK(gainDb == Approx(-8.0).margin(0.3));
    CHECK(compressor.gainReductionDb() == Approx(-8.0f).margin(0.3));
}

TEST_CASE("Compressor applies makeup and starts at its target", "[voice]") {
    // Far below the threshold only the makeup acts, from the very first block.
    TestCompressor compressor({}); // makeup +6
    auto signal = sineAtRmsDb(-50.0f, 4800);
    const auto input = signal;
    processInBlocks(compressor, signal);
    const double gainDb = 20.0 * std::log10(rmsOf(signal, 480, 4800) / rmsOf(input, 480, 4800));
    CHECK(gainDb == Approx(6.0).margin(0.1));
    CHECK(compressor.gainReductionDb() == Approx(0.0f).margin(1e-3));

    // A later makeup change glides rather than steps.
    CompressorParams params;
    params.makeupDb = 0.0f;
    compressor.setParams(params);
    std::vector<float> next = sineAtRmsDb(-50.0f, 480);
    compressor.process(next.data(), 480);
    const double early = 20.0 * std::log10(rmsOf(next, 0, 48) / rmsOf(input, 0, 48));
    CHECK(early > 4.0);
}

TEST_CASE("Compressor attacks and releases with its time constants", "[voice]") {
    CompressorParams params;
    params.makeupDb = 0.0f;
    params.attackMs = 20.0f;
    params.releaseMs = 200.0f;
    TestCompressor compressor(params);

    // Loud burst: after 5 ms the reduction has only just begun, after 200 ms it is nearly done.
    auto burst = sineAtRmsDb(-12.0f, static_cast<int>(kFs));
    std::vector<float> head(burst.begin(), burst.begin() + 240);
    compressor.process(head.data(), 240);
    CHECK(compressor.gainReductionDb() > -3.0f);
    std::vector<float> rest(burst.begin() + 240, burst.begin() + 9600);
    compressor.process(rest.data(), static_cast<int>(rest.size()));
    CHECK(compressor.gainReductionDb() < -6.0f);
    std::vector<float> longer(burst.begin() + 9600, burst.end());
    compressor.process(longer.data(), static_cast<int>(longer.size()));
    REQUIRE(compressor.gainReductionDb() == Approx(-8.0f).margin(0.3));

    // Back to silence: after 50 ms the release is still holding most of the reduction.
    std::vector<float> silence(2400, 0.0f);
    compressor.process(silence.data(), 2400);
    CHECK(compressor.gainReductionDb() < -4.0f);
}

TEST_CASE("Compressor ignores parameters that are not finite", "[voice]") {
    const auto input = sineAtRmsDb(-12.0f, 9600);
    TestCompressor reference({});
    auto expected = input;
    processInBlocks(reference, expected);

    for (const auto& spoil : std::vector<void (*)(CompressorParams&)>{
             [](CompressorParams& p) { p.thresholdDb = std::numeric_limits<float>::quiet_NaN(); },
             [](CompressorParams& p) { p.ratio = std::numeric_limits<float>::infinity(); },
             [](CompressorParams& p) { p.kneeDb = std::numeric_limits<float>::quiet_NaN(); },
             [](CompressorParams& p) { p.attackMs = std::numeric_limits<float>::infinity(); },
             [](CompressorParams& p) { p.releaseMs = -std::numeric_limits<float>::infinity(); },
             [](CompressorParams& p) { p.makeupDb = std::numeric_limits<float>::quiet_NaN(); }}) {
        TestCompressor compressor({});
        CompressorParams params;
        spoil(params);
        compressor.setParams(params);
        auto output = input;
        processInBlocks(compressor, output);
        CHECK(output == expected);
        CHECK(compressor.isFinite());
    }
}

TEST_CASE("Compressor says when a huge sample left its state non-finite, and reset() recovers it", "[voice]") {
    TestCompressor compressor({});
    const auto input = sineAtRmsDb(-20.0f, 4800);
    CHECK(compressor.isFinite());
    auto poisoned = input;
    poisoned[100] = 1.0e20f; // finite, but the detector's square overflows
    processInBlocks(compressor, poisoned);
    CHECK_FALSE(compressor.isFinite());

    compressor.reset();
    CHECK(compressor.isFinite());
    auto again = input;
    processInBlocks(compressor, again);
    for (const float y : again) REQUIRE(std::isfinite(y));
    CHECK(rmsOf(again, 2400, 4800) > 0.0);
}

TEST_CASE("Compressor off passes the input, fades on a switch and stays finite", "[voice]") {
    CompressorParams params;
    params.on = false;
    TestCompressor compressor(params);
    const auto input = sineAtRmsDb(-12.0f, 4800);
    auto output = input;
    compressor.process(output.data(), static_cast<int>(output.size()));
    CHECK(output == input);
    CHECK(compressor.gainReductionDb() == 0.0f);

    // On again: the first sample is still dry, the effect comes in over 10 ms.
    params.on = true;
    compressor.setParams(params);
    auto louder = sineAtRmsDb(-12.0f, 48000);
    auto processed = louder;
    for (size_t i = 0; i < processed.size(); ++i) compressor.process(processed.data() + i, 1);
    CHECK(processed[1] == Approx(louder[1]).margin(1e-3));
    CHECK(rmsOf(processed, 40000, 48000) > 0.0);

    // Switch off: after the fade the output is the input exactly.
    params.on = false;
    compressor.setParams(params);
    auto again = louder;
    for (size_t i = 0; i < again.size(); ++i) compressor.process(again.data() + i, 1);
    for (size_t i = 480; i < again.size(); ++i) REQUIRE(again[i] == louder[i]);
    CHECK(compressor.gainReductionDb() == 0.0f);

    // A NaN and an inf in the middle do not poison it.
    params.on = true;
    compressor.setParams(params);
    auto bad = sineAtRmsDb(-12.0f, 9600);
    bad[3000] = std::numeric_limits<float>::quiet_NaN();
    bad[4000] = std::numeric_limits<float>::infinity();
    processInBlocks(compressor, bad);
    for (const float y : bad) REQUIRE(std::isfinite(y));
}
