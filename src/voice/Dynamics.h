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
// and the getters never allocate, lock, log or throw. setParams(), reset(), process() and
// isFinite() belong to the same (audio) thread; the meter getters (gainDb, isOpen,
// gainReductionDb) are atomics that any thread may read.
//
// Every module's setParams() ignores the whole set if any value is not finite. Non-finite input
// samples count as silence; a finite sample so large that a detector's square overflows can still
// leave a state non-finite for good: isFinite() says so, and reset() recovers.

struct GateParams {
    bool on = true;
    float openDb = -45.0f;
    float hysteresisDb = 6.0f;
    float rangeDb = -15.0f;
    float attackMs = 1.0f;
    float holdMs = 100.0f;
    float releaseMs = 150.0f;
    bool operator==(const GateParams&) const = default;
};

// Downward gate with hysteresis, hold and a look-ahead: the detector listens to the live signal,
// the audio goes through a delay of lookaheadSamples, so the gate is already open when a word's
// onset arrives. Always delays by the look-ahead, switched on or off.
class Gate {
public:
    void prepare(double sampleRate, int lookaheadSamples);
    void reset() noexcept;
    void setParams(const GateParams& params) noexcept;
    // With detectorDb, also writes the detector's level (dB, the one compared with the thresholds)
    // for each of the n samples: the live input's, 2 ms ahead of the audio that comes out.
    void process(float* io, int n, float* detectorDb = nullptr) noexcept;
    // False once an internal state has gone non-finite; it stays so until reset().
    bool isFinite() const noexcept;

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
    bool operator==(const LimiterParams&) const = default;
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
    // False once an internal state has gone non-finite; it stays so until reset().
    bool isFinite() const noexcept;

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

struct CompressorParams {
    bool on = true;
    float thresholdDb = -24.0f;
    float ratio = 3.0f;
    float kneeDb = 6.0f;
    float attackMs = 8.0f;
    float releaseMs = 120.0f;
    float makeupDb = 6.0f;
    bool operator==(const CompressorParams&) const = default;
};

// Feed-forward compressor with a soft knee (Giannoulis et al., "Digital Dynamic Range Compressor
// Design", 2012): a 5 ms mean-square detector feeds the static curve, the gain reduction is smoothed
// with an attack (more reduction) and a release (less), and a 20 ms smoothed makeup follows.
class Compressor {
public:
    void prepare(double sampleRate);
    void reset() noexcept;
    void setParams(const CompressorParams& params) noexcept;
    void process(float* io, int n) noexcept;
    // False once an internal state has gone non-finite; it stays so until reset().
    bool isFinite() const noexcept;

    // Largest gain reduction applied during the last process() call, in dB (<= 0), makeup excluded.
    float gainReductionDb() const noexcept { return reductionDb_.load(std::memory_order_relaxed); }

    // Gain change in dB (<= 0) of the static curve at inputDb. A ratio below 1 counts as 1 and a
    // negative knee as 0 (hard knee).
    static float staticGainDb(float inputDb, float thresholdDb, float ratio, float kneeDb) noexcept;

private:
    void settle() noexcept;

    double sampleRate_ = 48000.0;
    CompressorParams params_;
    MeanSquare meanSquare_;
    OnOffFade fade_;
    float attackCoefficient_ = 1.0f;
    float releaseCoefficient_ = 1.0f;
    float makeupCoefficient_ = 1.0f;
    float gr_ = 0.0f;     // dB, <= 0
    float makeup_ = 0.0f; // dB
    bool fresh_ = true;
    bool clear_ = true;

    std::atomic<float> reductionDb_{0.0f};
};

} // namespace fixomic::voice
