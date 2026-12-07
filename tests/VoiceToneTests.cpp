#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

#include "voice/Tone.h"

using Catch::Approx;
using namespace fixomic::voice;

namespace {

constexpr double kFs = 48000.0;
constexpr int kBlock = 480;

std::vector<float> sine(double hz, float amplitude, int count, double fs = kFs) {
    std::vector<float> out(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        out[static_cast<size_t>(i)] = amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * i / fs));
    }
    return out;
}

template <class Module>
void run(Module& module, std::vector<float>& signal, int block = kBlock) {
    for (size_t i = 0; i < signal.size(); i += static_cast<size_t>(block)) {
        const int n = static_cast<int>(std::min<size_t>(static_cast<size_t>(block), signal.size() - i));
        module.process(signal.data() + i, n);
    }
}

double rms(const std::vector<float>& v, size_t from, size_t to) {
    double sum = 0.0;
    for (size_t i = from; i < to; ++i) sum += static_cast<double>(v[i]) * v[i];
    return std::sqrt(sum / static_cast<double>(to - from));
}

// Gain in dB of a sine through the module, measured on the second half of a 1 s run.
template <class Module>
float sineGainDb(Module& module, double hz, double fs = kFs) {
    const int total = static_cast<int>(fs);
    const auto input = sine(hz, 0.1f, total, fs);
    auto output = input;
    run(module, output);
    const size_t from = static_cast<size_t>(total) / 2;
    return static_cast<float>(20.0 * std::log10(rms(output, from, static_cast<size_t>(total)) / rms(input, from, static_cast<size_t>(total))));
}

Equalizer makeEqualizer(const EqParams& params, double fs = kFs) {
    Equalizer eq;
    eq.prepare(fs);
    eq.setParams(params);
    eq.reset();
    return eq;
}

EqParams flatEq() {
    EqParams params;
    params.hpOn = false;
    return params;
}

float maxStep(const std::vector<float>& v, size_t from, size_t to) {
    float best = 0.0f;
    for (size_t i = from + 1; i < to; ++i) best = std::max(best, std::abs(v[i] - v[i - 1]));
    return best;
}

} // namespace

TEST_CASE("Equalizer applies its bands", "[voice]") {
    EqParams params;
    params.presenceDb = 6.0f;
    auto eq = makeEqualizer(params);
    CHECK(sineGainDb(eq, 3500.0) == Approx(6.0f).margin(0.3));

    // Highpass at 90 Hz: 30 Hz is well down, 1 kHz untouched.
    params.presenceDb = 0.0f;
    eq = makeEqualizer(params);
    CHECK(sineGainDb(eq, 30.0) < -15.0f);
    CHECK(sineGainDb(eq, 1000.0) == Approx(0.0f).margin(0.1));

    // Body shelf, mud bell and air shelf.
    EqParams others = flatEq();
    others.bodyDb = 4.0f;
    others.mudDb = -5.0f;
    others.airDb = 3.0f;
    eq = makeEqualizer(others);
    CHECK(sineGainDb(eq, 40.0) == Approx(4.0f).margin(0.4));
    CHECK(sineGainDb(eq, 300.0) == Approx(-5.0f).margin(0.8)); // the body shelf still adds a little here
    CHECK(sineGainDb(eq, 20000.0) == Approx(3.0f).margin(0.6));
}

TEST_CASE("Equalizer is an exact passthrough when flat", "[voice]") {
    auto eq = makeEqualizer(flatEq());
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    std::vector<float> input(48000);
    for (float& x : input) x = dist(rng);
    auto output = input;
    run(eq, output);
    float maxErr = 0.0f;
    for (size_t i = 0; i < input.size(); ++i) maxErr = std::max(maxErr, std::abs(output[i] - input[i]));
    CHECK(maxErr < 1e-4f);
}

TEST_CASE("Equalizer changes do not click", "[voice]") {
    const int total = 48000;
    const auto input = sine(1000.0, dbToGain(-12.0f), total);

    // Steady state with +12 dB of presence from the start.
    EqParams loud = flatEq();
    loud.presenceDb = 12.0f;
    auto steadyEq = makeEqualizer(loud);
    auto steady = input;
    run(steadyEq, steady);
    const float steadyStep = maxStep(steady, 24000, 48000);

    // Same signal, presence jumping from 0 to +12 dB halfway, with blocks of odd sizes.
    EqParams flat = flatEq();
    auto eq = makeEqualizer(flat);
    auto output = input;
    std::vector<float> first(output.begin(), output.begin() + 24000);
    run(eq, first, 37);
    eq.setParams(loud);
    std::vector<float> second(output.begin() + 24000, output.end());
    run(eq, second, 37);
    std::copy(first.begin(), first.end(), output.begin());
    std::copy(second.begin(), second.end(), output.begin() + 24000);

    CHECK(maxStep(output, 0, output.size()) <= steadyStep * 1.1f);
    // It does get there: 1 kHz sees about +4.5 dB from this bell.
    CHECK(rms(output, 40000, 48000) / rms(steady, 40000, 48000) == Approx(1.0).margin(0.01));
}

TEST_CASE("Equalizer smooths a parameter step with a 20 ms time constant", "[voice]") {
    EqParams flat = flatEq();
    EqParams loud = flat;
    loud.presenceDb = 12.0f;
    auto eq = makeEqualizer(flat);
    const int total = 24000; // 500 ms
    const auto input = sine(3500.0, 0.1f, total);
    auto output = input;
    std::vector<float> warm(output.begin(), output.begin() + 4800);
    run(eq, warm);
    eq.setParams(loud);
    std::vector<float> rest(output.begin() + 4800, output.end());
    run(eq, rest, 37);
    std::copy(warm.begin(), warm.end(), output.begin());
    std::copy(rest.begin(), rest.end(), output.begin() + 4800);

    // Gain of the 3.5 kHz tone over a 4 ms window starting `ms` after the step.
    auto gainAt = [&](double ms) {
        const size_t from = 4800 + static_cast<size_t>(ms * kFs / 1000.0);
        const size_t to = from + 192;
        return 20.0 * std::log10(rms(output, from, to) / rms(input, from, to));
    };
    // One time constant in (20 ms) a one-pole has covered 63 % of the 12 dB: between 30 % and 85 %.
    CHECK(gainAt(18.0) > 0.30 * 12.0);
    CHECK(gainAt(18.0) < 0.85 * 12.0);
    // Still on its way at 5 ms, and in at 300 ms.
    CHECK(gainAt(3.0) < 0.30 * 12.0);
    CHECK(gainAt(300.0) == Approx(12.0).margin(0.3));
}

TEST_CASE("Equalizer is at rest once converged", "[voice]") {
    EqParams flat = flatEq();
    EqParams loud = flat;
    loud.presenceDb = 6.0f;
    loud.bodyDb = -3.0f;
    const auto input = sine(3500.0, 0.1f, 96000);

    // Settled after a change versus started at the same target: the smoothed values must have
    // snapped to the target exactly (a leftover 0.001 dB would show at about 1e-5).
    auto moved = makeEqualizer(flat);
    auto warm = input;
    warm.resize(24000);
    std::vector<float> first(warm.begin(), warm.begin() + 48);
    run(moved, first); // leave the fresh state, where parameters snap
    moved.setParams(loud);
    std::copy(first.begin(), first.end(), warm.begin());
    std::vector<float> second(warm.begin() + 48, warm.end());
    run(moved, second); // 500 ms, long past convergence
    auto fresh = makeEqualizer(loud);
    std::vector<float> tail(input.begin() + 24000, input.end());
    auto tailFresh = tail;
    std::vector<float> prime(input.begin(), input.begin() + 24000);
    run(fresh, prime);
    run(moved, tail);
    run(fresh, tailFresh);
    float maxDiff = 0.0f;
    for (size_t i = 0; i < tail.size(); ++i) maxDiff = std::max(maxDiff, std::abs(tail[i] - tailFresh[i]));
    CHECK(maxDiff < 1e-6f);

    // Repeating identical setParams() calls must not disturb a converged equalizer at all.
    auto plain = makeEqualizer(loud);
    auto repeated = makeEqualizer(loud);
    auto a = input;
    auto b = input;
    run(plain, a);
    for (size_t i = 0; i < b.size(); i += kBlock) {
        repeated.setParams(loud);
        repeated.process(b.data() + i, kBlock);
    }
    CHECK(a == b);
}

TEST_CASE("Equalizer starts at its target and converges to later changes", "[voice]") {
    // Parameters set before the first sample: no ramp.
    EqParams params = flatEq();
    params.presenceDb = 12.0f;
    Equalizer eq;
    eq.prepare(kFs);
    eq.setParams(params);
    auto input = sine(3500.0, 0.1f, 4800);
    auto output = input;
    run(eq, output);
    CHECK(20.0 * std::log10(rms(output, 1200, 4800) / rms(input, 1200, 4800)) == Approx(12.0).margin(0.5));

    // A later change settles on the new gain.
    params.presenceDb = -6.0f;
    eq.setParams(params);
    CHECK(sineGainDb(eq, 3500.0) == Approx(-6.0f).margin(0.3));
}

TEST_CASE("Equalizer fades out and back in on the on switch", "[voice]") {
    EqParams params = flatEq();
    params.presenceDb = 12.0f;
    auto eq = makeEqualizer(params);
    auto signal = sine(3500.0, 0.1f, 9600);
    auto warm = signal;
    run(eq, warm);

    params.on = false;
    eq.setParams(params);
    auto output = signal;
    run(eq, output, 1);
    // Fading takes 10 ms = 480 samples; after that the signal is the input, exactly.
    CHECK(std::abs(output[100]) != Approx(std::abs(signal[100])).margin(1e-3));
    for (size_t i = 480; i < output.size(); ++i) REQUIRE(output[i] == signal[i]);

    // Off and idle: parameters set now apply at once when switched on again.
    params.on = true;
    params.presenceDb = 6.0f;
    eq.setParams(params);
    CHECK(sineGainDb(eq, 3500.0) == Approx(6.0f).margin(0.3));
}

TEST_CASE("Equalizer works at 44.1 kHz and with a non-finite sample", "[voice]") {
    EqParams params;
    params.presenceDb = 6.0f;
    auto eq = makeEqualizer(params, 44100.0);
    CHECK(sineGainDb(eq, 3500.0, 44100.0) == Approx(6.0f).margin(0.3));

    auto signal = sine(1000.0, 0.1f, 4800);
    signal[1000] = std::numeric_limits<float>::quiet_NaN();
    signal[2000] = std::numeric_limits<float>::infinity();
    run(eq, signal);
    for (const float y : signal) REQUIRE(std::isfinite(y));
}

// ---- DeEsser -------------------------------------------------------------------------------

namespace {

// White noise through a 6 kHz highpass, scaled to the given RMS level.
std::vector<float> sibilance(float rmsDb, int count, unsigned seed = 3) {
    std::mt19937 rng(seed);
    std::normal_distribution<float> dist(0.0f, 1.0f);
    Svf highpass;
    highpass.setup(SvfShape::highpass, kFs, 6000.0f, 0.707f);
    std::vector<float> out(static_cast<size_t>(count));
    for (float& x : out) x = highpass.process(dist(rng));
    const float scale = dbToGain(rmsDb) / static_cast<float>(rms(out, 0, out.size()));
    for (float& x : out) x *= scale;
    return out;
}

// DeEsser holds atomics and cannot be returned by value: configure it in the constructor.
struct TestDeEsser : DeEsser {
    explicit TestDeEsser(const DeEsserParams& params = {}, float floorDb = -51.0f) {
        prepare(kFs);
        setParams(params);
        setActivityFloorDb(floorDb);
        reset();
    }
};

} // namespace

TEST_CASE("DeEsser is exact when idle", "[voice]") {
    TestDeEsser deEsser;
    std::vector<float> input(48000, 0.0f);
    const double tones[] = {200.0, 350.0, 600.0, 1000.0};
    for (const double hz : tones) {
        const auto s = sine(hz, 0.1f, 48000);
        for (size_t i = 0; i < input.size(); ++i) input[i] += s[i];
    }
    // A voice does not start with a click out of digital silence: 10 ms fade-in. (A cold start at
    // full amplitude does give the detector a brief, inaudible 0.1 dB reading while its 2 ms
    // averages are still empty.)
    for (size_t i = 0; i < 480; ++i) input[i] *= static_cast<float>(i) / 480.0f;
    auto output = input;
    run(deEsser, output);
    float maxErr = 0.0f;
    for (size_t i = 0; i < input.size(); ++i) maxErr = std::max(maxErr, std::abs(output[i] - input[i]));
    CHECK(maxErr < 1e-5f);
    CHECK(deEsser.gainReductionDb() == 0.0f);
}

TEST_CASE("DeEsser reduces sibilance relative to the whole signal", "[voice]") {
    TestDeEsser deEsser;
    const int total = 48000;
    auto input = sibilance(-26.0f, total);
    const auto voice = sine(300.0, 0.1f * dbToGain(-26.0f) * std::numbers::sqrt2_v<float>, total);
    for (size_t i = 0; i < input.size(); ++i) input[i] += voice[i];
    auto output = input;
    run(deEsser, output);
    CHECK(deEsser.gainReductionDb() < -3.0f);
    CHECK(deEsser.gainReductionDb() > -8.0f);
    CHECK(rms(output, 24000, 48000) < rms(input, 24000, 48000));

    // The low band comes through untouched: correlate with 300 Hz over whole periods.
    auto tone = [&](const std::vector<float>& v) {
        double c = 0.0;
        double s = 0.0;
        for (size_t i = 24000; i < 48000; ++i) {
            const double phase = 2.0 * std::numbers::pi * 300.0 * static_cast<double>(i) / kFs;
            c += static_cast<double>(v[i]) * std::cos(phase);
            s += static_cast<double>(v[i]) * std::sin(phase);
        }
        return std::hypot(c, s);
    };
    CHECK(tone(output) == Approx(tone(input)).epsilon(0.01));

    TestDeEsser only300;
    auto lowOnly = sine(300.0, 0.1f, total);
    run(only300, lowOnly);
    CHECK(only300.gainReductionDb() == 0.0f);
}

TEST_CASE("DeEsser does not act below the activity floor", "[voice]") {
    TestDeEsser deEsser({}, -51.0f);
    auto input = sibilance(-70.0f, 48000);
    auto output = input;
    run(deEsser, output);
    CHECK(deEsser.gainReductionDb() == 0.0f);
    CHECK(output == input);

    // The same signal above the floor is reduced.
    TestDeEsser loud({}, -80.0f);
    run(loud, input);
    CHECK(loud.gainReductionDb() < -3.0f);
}

TEST_CASE("DeEsser compares the floor with the activity level it is given, when given one", "[voice]") {
    // The processor passes the plugin input's level, as the gate's detector hears it.
    const auto runWith = [](DeEsser& deEsser, std::vector<float>& signal, float activityDb) {
        const std::vector<float> activity(static_cast<size_t>(kBlock), activityDb);
        for (size_t i = 0; i < signal.size(); i += static_cast<size_t>(kBlock)) {
            const int n = static_cast<int>(std::min<size_t>(static_cast<size_t>(kBlock), signal.size() - i));
            deEsser.process(signal.data() + i, n, activity.data());
        }
    };

    // Loud sibilance, but its activity level is under the floor: untouched, bit for bit.
    const auto loud = sibilance(-26.0f, 48000);
    TestDeEsser quietInput; // floor -51
    auto output = loud;
    runWith(quietInput, output, -70.0f);
    CHECK(quietInput.gainReductionDb() == 0.0f);
    CHECK(output == loud);

    // Faint sibilance (under the floor on its own) whose activity level is over it: reduced.
    TestDeEsser loudInput;
    auto faint = sibilance(-70.0f, 48000);
    runWith(loudInput, faint, -20.0f);
    CHECK(loudInput.gainReductionDb() < -3.0f);
}

TEST_CASE("DeEsser caps the reduction and honours the ratio", "[voice]") {
    DeEsserParams params;
    params.maxReductionDb = 3.0f;
    TestDeEsser capped(params);
    auto signal = sibilance(-26.0f, 48000);
    run(capped, signal);
    CHECK(capped.gainReductionDb() == Approx(-3.0f).margin(0.05));

    params = {};
    params.ratio = 1.0f; // no reduction at a ratio of 1
    TestDeEsser flat(params);
    signal = sibilance(-26.0f, 48000);
    run(flat, signal);
    CHECK(flat.gainReductionDb() == 0.0f);
}

TEST_CASE("DeEsser off passes the input and a switch fades", "[voice]") {
    DeEsserParams params;
    params.on = false;
    TestDeEsser deEsser(params);
    const auto input = sibilance(-26.0f, 4800);
    auto output = input;
    run(deEsser, output);
    CHECK(output == input);
    CHECK(deEsser.gainReductionDb() == 0.0f);

    // Switching on mid-stream ramps the effect in over 10 ms instead of jumping.
    params.on = true;
    deEsser.setParams(params);
    auto louder = sibilance(-26.0f, 48000);
    auto processed = louder;
    run(deEsser, processed, 1);
    CHECK(processed[0] == Approx(louder[0]).margin(1e-6));
    CHECK(deEsser.gainReductionDb() < -3.0f);
}

TEST_CASE("DeEsser says when a huge sample left its state non-finite, and reset() recovers it", "[voice]") {
    TestDeEsser deEsser;
    const auto input = sibilance(-26.0f, 4800);
    CHECK(deEsser.isFinite());
    auto poisoned = input;
    poisoned[100] = 1.0e20f; // finite, but the level detectors' square overflows
    run(deEsser, poisoned);
    CHECK_FALSE(deEsser.isFinite());

    deEsser.reset();
    CHECK(deEsser.isFinite());
    auto again = input;
    run(deEsser, again);
    for (const float y : again) REQUIRE(std::isfinite(y));
    CHECK(deEsser.gainReductionDb() < -3.0f);
}

TEST_CASE("Equalizer says when an overflowing signal left its state non-finite, and reset() recovers it", "[voice]") {
    EqParams params;
    params.presenceDb = 12.0f;
    params.airDb = 12.0f;
    auto eq = makeEqualizer(params);
    CHECK(eq.isFinite());
    // Full-scale floats boosted by 12 dB overflow between the bands.
    std::vector<float> huge(480);
    for (size_t i = 0; i < huge.size(); ++i) huge[i] = (i / 4) % 2 == 0 ? std::numeric_limits<float>::max() : -std::numeric_limits<float>::max();
    run(eq, huge);
    CHECK_FALSE(eq.isFinite());

    eq.reset();
    CHECK(eq.isFinite());
    auto again = sine(1000.0, 0.1f, 4800);
    run(eq, again);
    for (const float y : again) REQUIRE(std::isfinite(y));
    CHECK(rms(again, 2400, 4800) > 0.05);
}

TEST_CASE("DeEsser survives non-finite input and ignores a non-finite floor", "[voice]") {
    TestDeEsser deEsser;
    deEsser.setActivityFloorDb(std::numeric_limits<float>::quiet_NaN());
    auto signal = sibilance(-26.0f, 4800);
    signal[100] = std::numeric_limits<float>::quiet_NaN();
    signal[200] = std::numeric_limits<float>::infinity();
    run(deEsser, signal);
    for (const float y : signal) REQUIRE(std::isfinite(y));
    CHECK(std::isfinite(deEsser.gainReductionDb()));
    CHECK(deEsser.gainReductionDb() < -3.0f); // the floor is still -51
}
