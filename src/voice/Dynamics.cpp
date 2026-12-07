#include "voice/Dynamics.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace fixomic::voice {

namespace {

constexpr float kDetectorHighpassHz = 100.0f;
constexpr float kDetectorHighpassQ = 0.707f;
constexpr float kDetectorTimeMs = 10.0f;

int msToSamples(float ms, double sampleRate) noexcept {
    return std::max(0, static_cast<int>(std::lround(static_cast<double>(ms) * sampleRate / 1000.0)));
}

bool allFinite(std::initializer_list<float> values) noexcept {
    for (const float v : values) {
        if (!std::isfinite(v)) return false;
    }
    return true;
}

} // namespace

// ---- Gate ----------------------------------------------------------------------------------

void Gate::prepare(double sampleRate, int lookaheadSamples) {
    sampleRate_ = sampleRate;
    lookahead_ = std::max(lookaheadSamples, 0);
    delay_.prepare(lookahead_);
    highpass_.setup(SvfShape::highpass, sampleRate_, kDetectorHighpassHz, kDetectorHighpassQ);
    meanSquare_.setTime(kDetectorTimeMs, sampleRate_);
    setParams(params_);
    reset();
}

void Gate::setParams(const GateParams& params) noexcept {
    if (!allFinite({params.openDb, params.hysteresisDb, params.rangeDb, params.attackMs, params.holdMs,
                    params.releaseMs})) {
        return;
    }
    params_ = params;
    params_.hysteresisDb = std::max(params_.hysteresisDb, 0.0f);
    rangeDb_ = std::min(params_.rangeDb, 0.0f);
    holdSamples_ = msToSamples(params_.holdMs, sampleRate_);
    holdLeft_ = std::min(holdLeft_, holdSamples_);
    const float span = std::abs(rangeDb_);
    attackStep_ = span / static_cast<float>(std::max(1, msToSamples(params_.attackMs, sampleRate_)));
    releaseStep_ = span / static_cast<float>(std::max(1, msToSamples(params_.releaseMs, sampleRate_)));
    if (fresh_) snapToTarget();
}

void Gate::reset() noexcept {
    delay_.reset();
    highpass_.reset();
    meanSquare_.reset();
    openState_ = false;
    holdLeft_ = 0;
    fresh_ = true;
    snapToTarget();
}

bool Gate::isFinite() const noexcept {
    return highpass_.isFinite() && meanSquare_.isFinite() && std::isfinite(gain_);
}

void Gate::snapToTarget() noexcept {
    gain_ = params_.on ? rangeDb_ : 0.0f;
    gainDb_.store(gain_, std::memory_order_relaxed);
    open_.store(openState_, std::memory_order_relaxed);
}

void Gate::process(float* io, int n, float* detectorDb) noexcept {
    fresh_ = false;
    const float openDb = params_.openDb;
    const float closeDb = openDb - params_.hysteresisDb;
    float linear = dbToGain(gain_); // refreshed only while the gain moves
    for (int i = 0; i < n; ++i) {
        const float x = std::isfinite(io[i]) ? io[i] : 0.0f; // NaN / inf must not poison the state

        const float meanSquare = meanSquare_.process(highpass_.process(x));
        const float levelDb = 10.0f * std::log10(meanSquare + 1e-12f);
        if (detectorDb != nullptr) detectorDb[i] = levelDb;
        if (levelDb >= openDb) {
            openState_ = true;
            holdLeft_ = holdSamples_;
        } else if (levelDb < closeDb && openState_) {
            if (holdLeft_ > 0) --holdLeft_;
            else openState_ = false;
        }

        // Attack only while opening; closing and range changes move at the release rate.
        const float target = (!params_.on || openState_) ? 0.0f : rangeDb_;
        if (gain_ < target) {
            gain_ = std::min(target, gain_ + (target == 0.0f ? attackStep_ : releaseStep_));
            linear = dbToGain(gain_);
        } else if (gain_ > target) {
            gain_ = std::max(target, gain_ - releaseStep_);
            linear = dbToGain(gain_);
        }
        io[i] = delay_.push(x, lookahead_) * linear;
    }
    gainDb_.store(gain_, std::memory_order_relaxed);
    open_.store(openState_, std::memory_order_relaxed);
}

// ---- PeakLimiter ---------------------------------------------------------------------------

void PeakLimiter::prepare(double sampleRate, int lookaheadSamples) {
    sampleRate_ = sampleRate;
    lookahead_ = std::max(lookaheadSamples, 0);
    window_ = lookahead_ + 1;
    delay_.prepare(lookahead_);
    minValue_.assign(static_cast<size_t>(window_), 1.0f);
    minIndex_.assign(static_cast<size_t>(window_), 0);
    box_.assign(static_cast<size_t>(window_), 1.0f);
    setParams(params_);
    reset();
}

void PeakLimiter::setParams(const LimiterParams& params) noexcept {
    if (!allFinite({params.ceilingDb, params.releaseMs})) return;
    params_ = params;
    ceiling_ = dbToGain(params_.ceilingDb);
    releaseCoefficient_ = onePoleCoefficient(params_.releaseMs, sampleRate_);
}

void PeakLimiter::reset() noexcept {
    delay_.reset();
    minHead_ = 0;
    minCount_ = 0;
    sampleCounter_ = 0;
    std::fill(box_.begin(), box_.end(), 1.0f);
    boxPos_ = 0;
    boxSum_ = static_cast<double>(window_);
    gain_ = 1.0f;
    reductionDb_.store(0.0f, std::memory_order_relaxed);
}

bool PeakLimiter::isFinite() const noexcept {
    return std::isfinite(gain_) && std::isfinite(boxSum_);
}

void PeakLimiter::process(float* io, int n) noexcept {
    float lowestGain = 1.0f;
    const int capacity = window_;
    for (int i = 0; i < n; ++i) {
        const float x = std::isfinite(io[i]) ? io[i] : 0.0f; // NaN / inf must not poison the state

        // Gain this sample needs to stay at or under the ceiling.
        const float magnitude = std::abs(x);
        const float required = (params_.on && magnitude > ceiling_) ? ceiling_ / magnitude : 1.0f;

        // Sliding minimum of `required` over the last `window_` samples. The deque holds
        // (index, value) pairs with increasing values; the front is the minimum.
        if (minCount_ > 0 && minIndex_[static_cast<size_t>(minHead_)] <= sampleCounter_ - window_) {
            minHead_ = minHead_ + 1 == capacity ? 0 : minHead_ + 1;
            --minCount_;
        }
        while (minCount_ > 0) {
            int back = minHead_ + minCount_ - 1;
            if (back >= capacity) back -= capacity;
            if (minValue_[static_cast<size_t>(back)] < required) break;
            --minCount_;
        }
        int slot = minHead_ + minCount_;
        if (slot >= capacity) slot -= capacity;
        minValue_[static_cast<size_t>(slot)] = required;
        minIndex_[static_cast<size_t>(slot)] = sampleCounter_;
        ++minCount_;
        ++sampleCounter_;
        const float held = minValue_[static_cast<size_t>(minHead_)];

        // Moving average of the held minimum over the same window: the gain ramps down over
        // `window_` samples and reaches the held value exactly when the peak leaves the delay.
        boxSum_ += static_cast<double>(held) - static_cast<double>(box_[static_cast<size_t>(boxPos_)]);
        box_[static_cast<size_t>(boxPos_)] = held;
        boxPos_ = boxPos_ + 1 == capacity ? 0 : boxPos_ + 1;
        const float target = std::min(1.0f, static_cast<float>(boxSum_ / static_cast<double>(capacity)));

        // Instant attack onto the smoothed target, one-pole release back up.
        if (target < gain_) gain_ = target;
        else gain_ += (target - gain_) * releaseCoefficient_;
        lowestGain = std::min(lowestGain, gain_);

        io[i] = delay_.push(x, lookahead_) * gain_;
    }
    reductionDb_.store(lowestGain >= 1.0f ? 0.0f : gainToDb(lowestGain), std::memory_order_relaxed);
}

// ---- Compressor ----------------------------------------------------------------------------

namespace {

constexpr float kCompressorDetectorMs = 5.0f;
constexpr float kMakeupSmoothingMs = 20.0f;

} // namespace

float Compressor::staticGainDb(float inputDb, float thresholdDb, float ratio, float kneeDb) noexcept {
    const float slope = 1.0f / std::max(ratio, 1.0f) - 1.0f;
    const float knee = std::max(kneeDb, 0.0f);
    const float over = inputDb - thresholdDb;
    if (2.0f * over < -knee) return 0.0f;
    if (knee > 0.0f && 2.0f * std::abs(over) <= knee) {
        const float d = over + knee / 2.0f;
        return slope * d * d / (2.0f * knee);
    }
    return slope * over;
}

void Compressor::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    meanSquare_.setTime(kCompressorDetectorMs, sampleRate_);
    makeupCoefficient_ = onePoleCoefficient(kMakeupSmoothingMs, sampleRate_);
    fade_.prepare(sampleRate_);
    setParams(params_);
    reset();
}

void Compressor::setParams(const CompressorParams& params) noexcept {
    if (!allFinite({params.thresholdDb, params.ratio, params.kneeDb, params.attackMs, params.releaseMs,
                    params.makeupDb})) {
        return;
    }
    const bool wasIdle = fade_.idle(params_.on);
    params_ = params;
    attackCoefficient_ = onePoleCoefficient(params_.attackMs, sampleRate_);
    releaseCoefficient_ = onePoleCoefficient(params_.releaseMs, sampleRate_);
    if (fresh_) fade_.snap(params_.on);
    if (fresh_ || wasIdle) settle();
}

void Compressor::reset() noexcept {
    fade_.snap(params_.on);
    fresh_ = true;
    settle();
}

void Compressor::settle() noexcept {
    meanSquare_.reset();
    gr_ = 0.0f;
    makeup_ = params_.makeupDb;
    clear_ = true;
    reductionDb_.store(0.0f, std::memory_order_relaxed);
}

bool Compressor::isFinite() const noexcept {
    return meanSquare_.isFinite() && std::isfinite(gr_) && std::isfinite(makeup_);
}

void Compressor::process(float* io, int n) noexcept {
    fresh_ = false;
    if (fade_.idle(params_.on)) {
        if (!clear_) settle(); // switched off and faded out: clean slate for the next switch-on
        return;
    }
    clear_ = false;

    float deepest = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float x = std::isfinite(io[i]) ? io[i] : 0.0f;

        const float levelDb = 10.0f * std::log10(meanSquare_.process(x) + 1e-12f);
        const float target = staticGainDb(levelDb, params_.thresholdDb, params_.ratio, params_.kneeDb);
        gr_ += (target - gr_) * (target < gr_ ? attackCoefficient_ : releaseCoefficient_);
        makeup_ += (params_.makeupDb - makeup_) * makeupCoefficient_;
        deepest = std::min(deepest, gr_);

        const float wet = x * dbToGain(gr_ + makeup_);
        const float mix = fade_.next(params_.on);
        io[i] = mix >= 1.0f ? wet : x + mix * (wet - x);
    }
    reductionDb_.store(deepest, std::memory_order_relaxed);
}

} // namespace fixomic::voice
