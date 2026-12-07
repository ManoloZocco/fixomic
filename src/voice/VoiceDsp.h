#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace fixomic::voice {

// Small DSP building blocks for the built-in voice processor. Everything is computed from the
// sample rate passed in; nothing assumes 48 kHz.

// Decibels <-> linear gain. gainToDb() returns -200 for a gain <= 0.
float dbToGain(float db) noexcept;
float gainToDb(float gain) noexcept;

// Coefficient of a one-pole smoother with time constant timeMs: 1 - exp(-1 / (tau * fs)).
// timeMs <= 0 gives 1 (no smoothing).
float onePoleCoefficient(float timeMs, double sampleRate) noexcept;

// The largest sample magnitude the voice processor lets in: 60 dB over full scale, beyond any real
// signal (junk from a broken plugin upstream), yet small enough that its square, and any gain the
// modules can apply to it, stay finite.
inline constexpr float kMaxSampleMagnitude = 1000.0f;

// A sample as the voice processor takes it: a non-finite one is silence, anything past
// +-kMaxSampleMagnitude is limited to it.
inline float sanitizeSample(float x) noexcept {
    return std::isfinite(x) ? std::clamp(x, -kMaxSampleMagnitude, kMaxSampleMagnitude) : 0.0f;
}

enum class SvfShape { lowpass, bandpass, highpass, bell, lowShelf, highShelf };

// Zero-delay-feedback state variable filter (trapezoidal integration, after Andrew Simper's
// "SvfLinearTrapOptimised2"), mono. bandpass has unity gain at the centre; bell and the shelves
// have gainDb at the centre / far from the corner.
//
// Threading: setup() and reset() are cheap and allocation-free; call them from the thread that
// also calls process()/split(), or while those are not running. process() and split() never
// allocate, lock or log.
class Svf {
public:
    struct Bands {
        float low = 0.0f;
        float band = 0.0f;
        float high = 0.0f;
    };

    // hz is clamped to [10, 0.49 * sampleRate] and gainDb to +-80. Keeps the filter state, so it can
    // be called while processing to retune. A non-finite hz, q or gainDb is ignored: the previous
    // coefficients stay.
    void setup(SvfShape shape, double sampleRate, float hz, float q, float gainDb = 0.0f) noexcept;
    void reset() noexcept;

    float process(float x) noexcept;

    // Exact decomposition x = low + k() * band + high, whatever the shape set by setup().
    Bands split(float x) noexcept;

    // The damping k (1 / Q, or 1 / (Q * A) for a bell) the filter currently uses.
    float k() const noexcept { return k_; }

    // False once the filter state has gone non-finite (fed inf, or overflowed): it stays so until
    // reset().
    bool isFinite() const noexcept { return std::isfinite(ic1_) && std::isfinite(ic2_); }

private:
    SvfShape shape_ = SvfShape::lowpass;
    float a1_ = 0.0f;
    float a2_ = 0.0f;
    float a3_ = 0.0f;
    float k_ = 1.0f;
    // Output mix y = m0 * x + m1 * band + m2 * low, set by setup() for the current shape.
    float m0_ = 0.0f;
    float m1_ = 0.0f;
    float m2_ = 1.0f;
    float ic1_ = 0.0f;
    float ic2_ = 0.0f;
};

// Fixed-size delay line of whole samples.
//
// Threading: prepare() allocates and must run off the audio thread; reset() and push() never
// allocate.
class DelayLine {
public:
    // Room for delays up to maxDelay samples (clamped to >= 0). Clears the history.
    void prepare(int maxDelay);
    void reset() noexcept;

    // Writes x and returns the sample written `delay` calls ago (delay 0 returns x). delay is
    // clamped to [0, maxDelay]. Returns x unchanged if the line was never prepared.
    float push(float x, int delay) noexcept;

private:
    std::vector<float> buffer_;
    int writeIndex_ = 0;
};

// One-pole running mean of x^2.
//
// Threading: all methods are allocation-free.
class MeanSquare {
public:
    void setTime(float ms, double sampleRate) noexcept;
    void reset() noexcept;

    // Updates the mean with x and returns it.
    float process(float x) noexcept;
    float value() const noexcept { return value_; }
    // False once the mean has gone non-finite (a sample whose square overflows, about 1.8e19): it
    // stays so until reset().
    bool isFinite() const noexcept { return std::isfinite(value_); }

private:
    float coefficient_ = 1.0f;
    float value_ = 0.0f;
};

// Linear dry/processed crossfade for a module's on switch: 0 = dry, 1 = fully processed. Takes
// `ms` to cross; snap() jumps to the state with no fade (the "start at target" ruling). Counts
// whole samples, so it reaches 0 and 1 exactly.
//
// Threading: all methods are allocation-free.
class OnOffFade {
public:
    void prepare(double sampleRate, float ms = 10.0f) noexcept {
        steps_ = std::max(1, static_cast<int>(std::lround(static_cast<double>(ms) * 0.001 * sampleRate)));
        pos_ = std::clamp(pos_, 0, steps_);
    }
    void snap(bool on) noexcept { pos_ = on ? steps_ : 0; }

    // Moves one sample toward `on` and returns the processed share.
    float next(bool on) noexcept {
        pos_ = on ? std::min(pos_ + 1, steps_) : std::max(pos_ - 1, 0);
        return pos_ == steps_ ? 1.0f : static_cast<float>(pos_) / static_cast<float>(steps_);
    }
    // Switched off and fully faded out: the module may skip its processing.
    bool idle(bool on) const noexcept { return !on && pos_ == 0; }

private:
    int steps_ = 1;
    int pos_ = 1;
};

} // namespace fixomic::voice
