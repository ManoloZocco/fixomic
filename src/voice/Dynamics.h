#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "voice/VoiceDsp.h"

namespace fixomic::voice {

// Dynamics modules of the built-in voice processor, all mono and in place.
//
// Ruling for every module: after prepare() / reset() the module sits at its target state (no
// fade-in at start); only later parameter changes move smoothly.
//
// Threading: prepare() allocates and runs off the audio thread. setParams(), reset(), process()
// and the getters never allocate, lock, log or throw. setParams(), reset() and process() belong to
// the same (audio) thread; the meter getters (gainDb, isOpen, gainReductionDb) are atomics that
// any thread may read.

struct GateParams {
    bool on = true;
    float openDb = -45.0f;
    float hysteresisDb = 6.0f;
    float rangeDb = -15.0f;
    float attackMs = 1.0f;
    float holdMs = 100.0f;
    float releaseMs = 150.0f;
};

// Downward gate with hysteresis, hold and a look-ahead: the detector listens to the live signal,
// the audio goes through a delay of lookaheadSamples, so the gate is already open when a word's
// onset arrives. Always delays by the look-ahead, switched on or off.
class Gate {
public:
    void prepare(double sampleRate, int lookaheadSamples);
    void reset() noexcept;
    void setParams(const GateParams& params) noexcept;
    void process(float* io, int n) noexcept;

    // Gain currently applied, in dB (<= 0), as of the end of the last process() call.
    float gainDb() const noexcept { return gainDb_.load(std::memory_order_relaxed); }
    bool isOpen() const noexcept { return open_.load(std::memory_order_relaxed); }
    // Level below which the gate starts counting its hold: openDb - hysteresisDb. Audio thread only.
    float closeDb() const noexcept { return params_.openDb - params_.hysteresisDb; }

private:
    void snapToTarget() noexcept;

    double sampleRate_ = 48000.0;
    int lookahead_ = 0;
    GateParams params_;
    Svf highpass_;
    MeanSquare meanSquare_;
    DelayLine delay_;

    bool openState_ = false;
    bool fresh_ = true; // nothing processed since prepare()/reset(): parameters snap the gain
    int holdSamples_ = 0;
    int holdLeft_ = 0;
    float rangeDb_ = -15.0f;
    float gain_ = -15.0f; // dB
    float attackStep_ = 1.0f;
    float releaseStep_ = 1.0f;

    std::atomic<float> gainDb_{0.0f};
    std::atomic<bool> open_{false};
};

struct LimiterParams {
    bool on = true;
    float ceilingDb = -1.0f;
    float releaseMs = 60.0f;
};

// Look-ahead peak limiter ("peak hold + box filter"): the gain needed for each sample is held as a
// sliding minimum over lookahead + 1 samples, smoothed by a moving average of the same length, so
// it ramps down just before the peak that is delayed by lookahead samples arrives. Never exceeds
// the ceiling. Always delays by the look-ahead, switched on or off.
class PeakLimiter {
public:
    void prepare(double sampleRate, int lookaheadSamples);
    void reset() noexcept;
    void setParams(const LimiterParams& params) noexcept;
    void process(float* io, int n) noexcept;

    // Largest gain reduction applied during the last process() call, in dB (<= 0).
    float gainReductionDb() const noexcept { return reductionDb_.load(std::memory_order_relaxed); }

private:
    double sampleRate_ = 48000.0;
    int lookahead_ = 0;
    int window_ = 1; // lookahead + 1
    LimiterParams params_;
    float ceiling_ = 1.0f;
    float releaseCoefficient_ = 1.0f;
    DelayLine delay_;

    // Sliding minimum: monotonic deque in a fixed ring (values increase from front to back).
    std::vector<float> minValue_;
    std::vector<std::int64_t> minIndex_;
    int minHead_ = 0;
    int minCount_ = 0;
    std::int64_t sampleCounter_ = 0;

    // Moving average of the minimum.
    std::vector<float> box_;
    int boxPos_ = 0;
    double boxSum_ = 0.0;

    float gain_ = 1.0f;
    std::atomic<float> reductionDb_{0.0f};
};

} // namespace fixomic::voice
