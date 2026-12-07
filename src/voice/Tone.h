#pragma once

#include <array>
#include <atomic>

#include "voice/VoiceDsp.h"

namespace fixomic::voice {

// Tone modules of the built-in voice processor, all mono and in place. Same rulings and threading
// as src/voice/Dynamics.h: after prepare() / reset() each module sits at its target (no fade at
// start, the on/off mix included); the 10 ms dry/processed crossfade happens on later toggles; a
// module that is off and faded out skips its processing and clears its state.

struct EqParams {
    bool on = true;
    bool hpOn = true;
    float hpHz = 90.0f;
    float bodyDb = 0.0f;
    float bodyHz = 150.0f;
    float mudDb = 0.0f;
    float mudHz = 300.0f;
    float mudQ = 1.0f;
    float presenceDb = 0.0f;
    float presenceHz = 3500.0f;
    float presenceQ = 0.9f;
    float airDb = 0.0f;
    float airHz = 10000.0f;
    bool operator==(const EqParams&) const = default;
};

// Highpass, low shelf (body), bell (mud), bell (presence), high shelf (air). Parameters are smoothed
// with a one-pole (20 ms; gains in dB, frequencies and Q in log); the filter coefficients are
// recomputed every 16 samples while a parameter is still moving and never at rest. A band at 0 dB
// and a highpass that is off are exact passthroughs.
class Equalizer {
public:
    void prepare(double sampleRate);
    void reset() noexcept;
    // Ignored as a whole if any value is not finite.
    void setParams(const EqParams& params) noexcept;
    void process(float* io, int n) noexcept;
    // False once an internal state has gone non-finite; it stays so until reset().
    bool isFinite() const noexcept;

private:
    enum Index {
        kHpMix, // 1 = highpass in, 0 = out
        kHpHz,
        kBodyDb,
        kBodyHz,
        kMudDb,
        kMudHz,
        kMudQ,
        kPresenceDb,
        kPresenceHz,
        kPresenceQ,
        kAirDb,
        kAirHz,
        kCount
    };
    using Values = std::array<float, kCount>;

    static Values targetFrom(const EqParams& params) noexcept;
    void settle() noexcept; // clear the filters and jump the smoothed values to the targets
    void stepSmoothing() noexcept;
    void applyCoefficients() noexcept;

    double sampleRate_ = 48000.0;
    EqParams params_;
    Svf highpass_;
    Svf body_;
    Svf mud_;
    Svf presence_;
    Svf air_;
    OnOffFade fade_;

    Values target_{};
    Values current_{};
    float smoothing_ = 1.0f; // one-pole coefficient for a 16-sample step
    int sinceUpdate_ = 0;
    bool converged_ = true;
    bool fresh_ = true; // nothing processed since prepare()/reset(): parameters snap
    bool clear_ = true; // filter state is clear (set while skipping as idle)
};

struct DeEsserParams {
    bool on = true;
    float hz = 5500.0f;
    float thresholdDb = -8.0f;
    float ratio = 4.0f;
    float maxReductionDb = 8.0f;
    float attackMs = 0.5f;
    float releaseMs = 50.0f;
    bool operator==(const DeEsserParams&) const = default;
};

// Split-band de-esser: Svf::split() at hz gives low + k * band + high exactly, and only the high
// part is attenuated, so with no reduction the output is the input bit for bit (phase exact). The
// detector compares the high band's level to the whole signal's, so it acts on sibilance relative
// to the voice rather than on an absolute level, and stays idle while an activity level is under a
// floor: its own input's level, or one it is given (the voice processor gives the plugin input's
// level, as the gate's detector hears it, and the gate's close threshold as the floor).
class DeEsser {
public:
    void prepare(double sampleRate);
    void reset() noexcept;
    void setParams(const DeEsserParams& params) noexcept;
    // Activity level (dBFS) below which the de-esser does nothing: hiss is not sibilance.
    // Ignored if not finite.
    void setActivityFloorDb(float floorDb) noexcept;
    // activityDb, if given, holds the activity level of each of the n samples; without it the
    // activity level is the de-esser's own input level (2 ms mean square).
    void process(float* io, int n, const float* activityDb = nullptr) noexcept;
    // False once an internal state has gone non-finite; it stays so until reset().
    bool isFinite() const noexcept;

    // Largest gain reduction applied during the last process() call, in dB (<= 0).
    float gainReductionDb() const noexcept { return reductionDb_.load(std::memory_order_relaxed); }

private:
    void settle() noexcept;

    double sampleRate_ = 48000.0;
    DeEsserParams params_;
    float floorDb_ = -51.0f;
    Svf split_;
    MeanSquare allLevel_;
    MeanSquare highLevel_;
    OnOffFade fade_;
    float attackCoefficient_ = 1.0f;
    float releaseCoefficient_ = 1.0f;
    float reduction_ = 0.0f; // dB, >= 0
    bool fresh_ = true;
    bool clear_ = true;

    std::atomic<float> reductionDb_{0.0f};
};

} // namespace fixomic::voice
