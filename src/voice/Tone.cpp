#include "voice/Tone.h"

#include <algorithm>
#include <cmath>

namespace fixomic::voice {

namespace {

constexpr float kShelfQ = 0.707f;
constexpr float kSmoothingMs = 20.0f;
constexpr int kUpdateInterval = 16; // samples between coefficient updates while moving
constexpr float kDbTolerance = 1e-3f;
constexpr float kLogTolerance = 1e-4f; // 0.01 % of a frequency or Q
constexpr float kMixTolerance = 1e-3f;

constexpr float kDeEsserQ = 0.707f;
constexpr float kDeEsserLevelMs = 2.0f;

float logOf(float value, float minimum) noexcept {
    return std::log(std::max(value, minimum));
}

} // namespace

// ---- Equalizer -----------------------------------------------------------------------------

Equalizer::Values Equalizer::targetFrom(const EqParams& p) noexcept {
    Values v{};
    v[kHpMix] = p.hpOn ? 1.0f : 0.0f;
    v[kHpHz] = logOf(p.hpHz, 1.0f);
    v[kBodyDb] = p.bodyDb;
    v[kBodyHz] = logOf(p.bodyHz, 1.0f);
    v[kMudDb] = p.mudDb;
    v[kMudHz] = logOf(p.mudHz, 1.0f);
    v[kMudQ] = logOf(p.mudQ, 0.05f);
    v[kPresenceDb] = p.presenceDb;
    v[kPresenceHz] = logOf(p.presenceHz, 1.0f);
    v[kPresenceQ] = logOf(p.presenceQ, 0.05f);
    v[kAirDb] = p.airDb;
    v[kAirHz] = logOf(p.airHz, 1.0f);
    return v;
}

void Equalizer::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    smoothing_ = onePoleCoefficient(kSmoothingMs, sampleRate_ / kUpdateInterval); // one step every 16 samples
    fade_.prepare(sampleRate_);
    setParams(params_);
    reset();
}

void Equalizer::setParams(const EqParams& params) noexcept {
    const Values target = targetFrom(params);
    if (!std::all_of(target.begin(), target.end(), [](float v) { return std::isfinite(v); })) return;

    const bool wasIdle = fade_.idle(params_.on);
    const bool changed = target != target_;
    params_ = params;
    if (changed) {
        target_ = target;
        converged_ = false;
    }
    if (fresh_) fade_.snap(params_.on);
    if (fresh_ || (wasIdle && (changed || !clear_))) settle();
}

void Equalizer::reset() noexcept {
    fade_.snap(params_.on);
    fresh_ = true;
    settle();
}

void Equalizer::settle() noexcept {
    highpass_.reset();
    body_.reset();
    mud_.reset();
    presence_.reset();
    air_.reset();
    current_ = target_;
    applyCoefficients();
    converged_ = true;
    sinceUpdate_ = 0;
    clear_ = true;
}

void Equalizer::applyCoefficients() noexcept {
    const auto hz = [this](Index i) { return std::exp(current_[i]); };
    highpass_.setup(SvfShape::highpass, sampleRate_, hz(kHpHz), kShelfQ);
    body_.setup(SvfShape::lowShelf, sampleRate_, hz(kBodyHz), kShelfQ, current_[kBodyDb]);
    mud_.setup(SvfShape::bell, sampleRate_, hz(kMudHz), hz(kMudQ), current_[kMudDb]);
    presence_.setup(SvfShape::bell, sampleRate_, hz(kPresenceHz), hz(kPresenceQ), current_[kPresenceDb]);
    air_.setup(SvfShape::highShelf, sampleRate_, hz(kAirHz), kShelfQ, current_[kAirDb]);
}

void Equalizer::stepSmoothing() noexcept {
    bool done = true;
    for (int i = 0; i < kCount; ++i) {
        float tolerance = kLogTolerance;
        if (i == kHpMix) tolerance = kMixTolerance;
        else if (i == kBodyDb || i == kMudDb || i == kPresenceDb || i == kAirDb) tolerance = kDbTolerance;
        const float distance = target_[static_cast<size_t>(i)] - current_[static_cast<size_t>(i)];
        if (std::abs(distance) <= tolerance) {
            current_[static_cast<size_t>(i)] = target_[static_cast<size_t>(i)];
        } else {
            current_[static_cast<size_t>(i)] += distance * smoothing_;
            done = false;
        }
    }
    applyCoefficients();
    converged_ = done;
}

bool Equalizer::isFinite() const noexcept {
    return highpass_.isFinite() && body_.isFinite() && mud_.isFinite() && presence_.isFinite() && air_.isFinite() &&
           std::all_of(current_.begin(), current_.end(), [](float v) { return std::isfinite(v); });
}

void Equalizer::process(float* io, int n) noexcept {
    fresh_ = false;
    if (fade_.idle(params_.on)) {
        if (!clear_) settle(); // switched off and faded out: clean slate for the next switch-on
        return;
    }
    clear_ = false;

    for (int i = 0; i < n; ++i) {
        const float x = std::isfinite(io[i]) ? io[i] : 0.0f;

        if (!converged_ && ++sinceUpdate_ >= kUpdateInterval) {
            sinceUpdate_ = 0;
            stepSmoothing();
        }

        float y = highpass_.process(x);
        const float hpMix = current_[kHpMix];
        if (hpMix < 1.0f) y = hpMix <= 0.0f ? x : x + hpMix * (y - x);
        y = body_.process(y);
        y = mud_.process(y);
        y = presence_.process(y);
        y = air_.process(y);

        const float mix = fade_.next(params_.on);
        io[i] = mix >= 1.0f ? y : x + mix * (y - x);
    }
}

// ---- DeEsser -------------------------------------------------------------------------------

void DeEsser::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    allLevel_.setTime(kDeEsserLevelMs, sampleRate_);
    highLevel_.setTime(kDeEsserLevelMs, sampleRate_);
    fade_.prepare(sampleRate_);
    setParams(params_);
    reset();
}

void DeEsser::setParams(const DeEsserParams& params) noexcept {
    if (!std::isfinite(params.hz) || !std::isfinite(params.thresholdDb) || !std::isfinite(params.ratio) ||
        !std::isfinite(params.maxReductionDb)) {
        return;
    }
    const bool wasIdle = fade_.idle(params_.on);
    params_ = params;
    params_.ratio = std::max(params_.ratio, 1.0f);
    params_.maxReductionDb = std::max(params_.maxReductionDb, 0.0f);
    split_.setup(SvfShape::highpass, sampleRate_, params_.hz, kDeEsserQ);
    attackCoefficient_ = onePoleCoefficient(params_.attackMs, sampleRate_);
    releaseCoefficient_ = onePoleCoefficient(params_.releaseMs, sampleRate_);
    if (fresh_) fade_.snap(params_.on);
    if (fresh_ || (wasIdle && !clear_)) settle();
}

void DeEsser::setActivityFloorDb(float floorDb) noexcept {
    if (std::isfinite(floorDb)) floorDb_ = floorDb;
}

void DeEsser::reset() noexcept {
    fade_.snap(params_.on);
    fresh_ = true;
    settle();
}

void DeEsser::settle() noexcept {
    split_.reset();
    allLevel_.reset();
    highLevel_.reset();
    reduction_ = 0.0f;
    clear_ = true;
    reductionDb_.store(0.0f, std::memory_order_relaxed);
}

bool DeEsser::isFinite() const noexcept {
    return split_.isFinite() && allLevel_.isFinite() && highLevel_.isFinite() && std::isfinite(reduction_);
}

void DeEsser::process(float* io, int n, const float* activityDb) noexcept {
    fresh_ = false;
    if (fade_.idle(params_.on)) {
        if (!clear_) settle(); // switched off and faded out: clean slate for the next switch-on
        return;
    }
    clear_ = false;

    float deepest = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float x = std::isfinite(io[i]) ? io[i] : 0.0f;

        const Svf::Bands bands = split_.split(x);
        const float allLevelDb = 10.0f * std::log10(allLevel_.process(x) + 1e-12f);
        const float highLevelDb = 10.0f * std::log10(highLevel_.process(bands.high) + 1e-12f);

        // How far the high band stands above the threshold, relative to the whole signal.
        float target = 0.0f;
        if ((activityDb != nullptr ? activityDb[i] : allLevelDb) >= floorDb_) {
            const float excess = (highLevelDb - allLevelDb) - params_.thresholdDb;
            target = std::min(params_.maxReductionDb, std::max(0.0f, excess * (1.0f - 1.0f / params_.ratio)));
        }
        reduction_ += (target - reduction_) * (target > reduction_ ? attackCoefficient_ : releaseCoefficient_);
        if (target == 0.0f && reduction_ < 1e-4f) reduction_ = 0.0f; // settle exactly at rest
        deepest = std::max(deepest, reduction_);

        // low + k * band + g * high; with g == 1 this is x, so pass x itself (phase exact).
        const float wet = reduction_ > 0.0f ? bands.low + split_.k() * bands.band + dbToGain(-reduction_) * bands.high : x;
        const float mix = fade_.next(params_.on);
        io[i] = mix >= 1.0f ? wet : x + mix * (wet - x);
    }
    reductionDb_.store(deepest > 0.0f ? -deepest : 0.0f, std::memory_order_relaxed);
}

} // namespace fixomic::voice
