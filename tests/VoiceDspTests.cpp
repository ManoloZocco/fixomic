#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

#include "voice/VoiceDsp.h"

using Catch::Approx;
using namespace fixomic::voice;

namespace {

constexpr double kFs = 48000.0;

// Steady-state RMS gain in dB of a 1 s sine through the filter, discarding the first 0.2 s.
float magnitudeDb(Svf& svf, double hz, double fs) {
    svf.reset();
    const int total = static_cast<int>(fs);
    const int skip = static_cast<int>(0.2 * fs);
    double inSq = 0.0;
    double outSq = 0.0;
    for (int i = 0; i < total; ++i) {
        const float x = static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * i / fs));
        const float y = svf.process(x);
        if (i >= skip) {
            inSq += static_cast<double>(x) * x;
            outSq += static_cast<double>(y) * y;
        }
    }
    return static_cast<float>(10.0 * std::log10(outSq / inSq));
}

} // namespace

TEST_CASE("dB and gain conversions round-trip", "[voice]") {
    CHECK(dbToGain(0.0f) == Approx(1.0f));
    CHECK(dbToGain(-6.0206f) == Approx(0.5f).margin(1e-4));
    CHECK(gainToDb(1.0f) == Approx(0.0f).margin(1e-6));
    CHECK(gainToDb(0.1f) == Approx(-20.0f).margin(1e-4));
    CHECK(gainToDb(0.0f) == -200.0f);
    CHECK(gainToDb(-1.0f) == -200.0f);
}

TEST_CASE("onePoleCoefficient follows 1 - exp(-1 / (tau * fs))", "[voice]") {
    CHECK(onePoleCoefficient(10.0f, 48000.0) == Approx(1.0f - std::exp(-1.0f / (0.010f * 48000.0f))).epsilon(1e-5));
    CHECK(onePoleCoefficient(0.0f, 48000.0) == 1.0f);
    CHECK(onePoleCoefficient(-5.0f, 48000.0) == 1.0f);
}

TEST_CASE("Svf bell has its gain at the centre frequency", "[voice]") {
    Svf svf;
    svf.setup(SvfShape::bell, kFs, 1000.0f, 1.0f, 6.0f);
    CHECK(magnitudeDb(svf, 1000.0, kFs) == Approx(6.0f).margin(0.1));
    CHECK(magnitudeDb(svf, 100.0, kFs) == Approx(0.0f).margin(0.5));
    CHECK(magnitudeDb(svf, 10000.0, kFs) == Approx(0.0f).margin(0.5));
}

TEST_CASE("Svf shelves reach their gain far from the corner", "[voice]") {
    Svf low;
    low.setup(SvfShape::lowShelf, kFs, 150.0f, 0.707f, 6.0f);
    CHECK(magnitudeDb(low, 30.0, kFs) == Approx(6.0f).margin(0.3));
    CHECK(magnitudeDb(low, 5000.0, kFs) == Approx(0.0f).margin(0.2));

    Svf high;
    high.setup(SvfShape::highShelf, kFs, 8000.0f, 0.707f, -6.0f);
    CHECK(magnitudeDb(high, 18000.0, kFs) == Approx(-6.0f).margin(0.4));
    CHECK(magnitudeDb(high, 500.0, kFs) == Approx(0.0f).margin(0.2));
}

TEST_CASE("Svf highpass is -3 dB at the cutoff with Q 0.707", "[voice]") {
    Svf svf;
    svf.setup(SvfShape::highpass, kFs, 100.0f, 0.707f);
    CHECK(magnitudeDb(svf, 100.0, kFs) == Approx(-3.0f).margin(0.2));
    CHECK(magnitudeDb(svf, 25.0, kFs) < -20.0f);
}

TEST_CASE("Svf lowpass and bandpass have the expected shape", "[voice]") {
    Svf lp;
    lp.setup(SvfShape::lowpass, kFs, 1000.0f, 0.707f);
    CHECK(magnitudeDb(lp, 1000.0, kFs) == Approx(-3.0f).margin(0.2));
    CHECK(magnitudeDb(lp, 100.0, kFs) == Approx(0.0f).margin(0.2));
    CHECK(magnitudeDb(lp, 10000.0, kFs) < -30.0f);

    Svf bp;
    bp.setup(SvfShape::bandpass, kFs, 1000.0f, 2.0f);
    CHECK(magnitudeDb(bp, 1000.0, kFs) == Approx(0.0f).margin(0.1));
    CHECK(magnitudeDb(bp, 100.0, kFs) < -15.0f);
    CHECK(magnitudeDb(bp, 10000.0, kFs) < -15.0f);
}

TEST_CASE("Svf works at 44.1 kHz and clamps an out-of-range frequency", "[voice]") {
    Svf svf;
    svf.setup(SvfShape::bell, 44100.0, 1000.0f, 1.0f, 6.0f);
    CHECK(magnitudeDb(svf, 1000.0, 44100.0) == Approx(6.0f).margin(0.1));

    // Far above Nyquist: must stay finite and stable.
    svf.setup(SvfShape::lowpass, kFs, 1e6f, 0.707f);
    float last = 0.0f;
    for (int i = 0; i < 1000; ++i) last = svf.process(i % 2 ? 1.0f : -1.0f);
    CHECK(std::isfinite(last));
    svf.setup(SvfShape::highpass, kFs, -5.0f, 0.707f);
    for (int i = 0; i < 1000; ++i) last = svf.process(1.0f);
    CHECK(std::isfinite(last));
}

TEST_CASE("Svf split reconstructs the input exactly", "[voice]") {
    Svf svf;
    svf.setup(SvfShape::lowpass, kFs, 6000.0f, 0.9f);
    std::mt19937 rng(42);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    float maxErr = 0.0f;
    for (int i = 0; i < 48000; ++i) {
        const float x = dist(rng);
        const auto b = svf.split(x);
        maxErr = std::max(maxErr, std::abs(b.low + svf.k() * b.band + b.high - x));
    }
    CHECK(maxErr < 1e-5f);
}

TEST_CASE("Svf ignores non-finite parameters and keeps its previous coefficients", "[voice]") {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    Svf svf;
    svf.setup(SvfShape::bell, kFs, 1000.0f, 1.0f, 6.0f);
    const float before = magnitudeDb(svf, 1000.0, kFs);
    REQUIRE(before == Approx(6.0f).margin(0.1));

    svf.setup(SvfShape::bell, kFs, nan, 1.0f, 6.0f);
    svf.setup(SvfShape::bell, kFs, 1000.0f, inf, 6.0f);
    svf.setup(SvfShape::lowpass, kFs, 1000.0f, 1.0f, -inf);
    svf.setup(SvfShape::highShelf, kFs, 1000.0f, nan, nan);
    CHECK(magnitudeDb(svf, 1000.0, kFs) == Approx(before).margin(1e-4));
    CHECK(std::isfinite(svf.process(0.5f)));
}

TEST_CASE("Svf bell and shelves match the textbook output mix", "[voice]") {
    // Reference: the mixes computed from the split bands, with A = 10^(gainDb / 40).
    struct Case {
        SvfShape shape;
        float hz;
        float gainDb;
    };
    const Case cases[] = {{SvfShape::bell, 3500.0f, 6.0f},
                          {SvfShape::bell, 300.0f, -9.0f},
                          {SvfShape::lowShelf, 150.0f, 5.0f},
                          {SvfShape::highShelf, 10000.0f, -7.0f},
                          {SvfShape::lowpass, 2000.0f, 0.0f},
                          {SvfShape::bandpass, 2000.0f, 0.0f},
                          {SvfShape::highpass, 2000.0f, 0.0f}};
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    for (const Case& c : cases) {
        Svf out;
        Svf ref;
        out.setup(c.shape, kFs, c.hz, 0.9f, c.gainDb);
        ref.setup(c.shape, kFs, c.hz, 0.9f, c.gainDb);
        const float a = std::pow(10.0f, c.gainDb / 40.0f);
        float maxErr = 0.0f;
        for (int i = 0; i < 4800; ++i) {
            const float x = dist(rng);
            const auto b = ref.split(x);
            const float k = ref.k();
            float expected = x;
            switch (c.shape) {
            case SvfShape::lowpass: expected = b.low; break;
            case SvfShape::bandpass: expected = k * b.band; break;
            case SvfShape::highpass: expected = b.high; break;
            case SvfShape::bell: expected = x + k * (a * a - 1.0f) * b.band; break;
            case SvfShape::lowShelf: expected = x + k * (a - 1.0f) * b.band + (a * a - 1.0f) * b.low; break;
            case SvfShape::highShelf: expected = a * a * x + k * (1.0f - a) * a * b.band + (1.0f - a * a) * b.low; break;
            }
            maxErr = std::max(maxErr, std::abs(out.process(x) - expected));
        }
        CHECK(maxErr < 1e-5f);
    }
}

TEST_CASE("DelayLine returns the sample from delay samples ago", "[voice]") {
    DelayLine line;
    line.prepare(256);
    constexpr int kDelay = 144;
    int firstNonZero = -1;
    for (int i = 0; i < 400; ++i) {
        const float y = line.push(i == 0 ? 1.0f : 0.0f, kDelay);
        if (y != 0.0f && firstNonZero < 0) {
            firstNonZero = i;
            CHECK(y == 1.0f);
        }
    }
    CHECK(firstNonZero == kDelay);

    // A zero delay is a pass-through; reset() clears the history.
    CHECK(line.push(0.7f, 0) == 0.7f);
    line.reset();
    for (int i = 0; i < 300; ++i) CHECK(line.push(0.0f, kDelay) == 0.0f);
}

TEST_CASE("MeanSquare and Svf say when their state is no longer finite", "[voice]") {
    MeanSquare ms;
    ms.setTime(10.0f, kFs);
    CHECK(ms.isFinite());
    ms.process(1.0e20f); // finite, but its square overflows
    ms.process(0.1f);    // inf - inf: NaN from here on
    CHECK_FALSE(ms.isFinite());
    ms.reset();
    CHECK(ms.isFinite());

    Svf svf;
    svf.setup(SvfShape::highpass, kFs, 100.0f, 0.707f);
    CHECK(svf.isFinite());
    svf.process(std::numeric_limits<float>::infinity());
    CHECK_FALSE(svf.isFinite());
    svf.reset();
    CHECK(svf.isFinite());
    CHECK(std::isfinite(svf.process(0.5f)));
}

TEST_CASE("sanitizeSample silences non-finite samples and limits huge ones", "[voice]") {
    CHECK(sanitizeSample(0.25f) == 0.25f);
    CHECK(sanitizeSample(-999.0f) == -999.0f);
    CHECK(sanitizeSample(1.0e20f) == kMaxSampleMagnitude);
    CHECK(sanitizeSample(-std::numeric_limits<float>::max()) == -kMaxSampleMagnitude);
    CHECK(sanitizeSample(std::numeric_limits<float>::quiet_NaN()) == 0.0f);
    CHECK(sanitizeSample(-std::numeric_limits<float>::infinity()) == 0.0f);
    CHECK(kMaxSampleMagnitude == 1000.0f);
}

TEST_CASE("MeanSquare settles to the mean square of a sine", "[voice]") {
    MeanSquare ms;
    ms.setTime(10.0f, kFs);
    for (int i = 0; i < 48000; ++i) {
        ms.process(0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * i / kFs)));
    }
    CHECK(ms.value() == Approx(0.125f).epsilon(0.02));
    ms.reset();
    CHECK(ms.value() == 0.0f);
}
