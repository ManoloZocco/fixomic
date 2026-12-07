#include "voice/VoiceDsp.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace fixomic::voice {

float dbToGain(float db) noexcept {
    return std::pow(10.0f, db / 20.0f);
}

float gainToDb(float gain) noexcept {
    if (!(gain > 0.0f)) return -200.0f;
    return 20.0f * std::log10(gain);
}

float onePoleCoefficient(float timeMs, double sampleRate) noexcept {
    if (!(timeMs > 0.0f)) return 1.0f;
    const double tau = static_cast<double>(timeMs) * 0.001;
    return static_cast<float>(1.0 - std::exp(-1.0 / (tau * sampleRate)));
}

void Svf::setup(SvfShape shape, double sampleRate, float hz, float q, float gainDb) noexcept {
    // A non-finite parameter would poison the coefficients for good: keep the previous ones.
    if (!std::isfinite(hz) || !std::isfinite(q) || !std::isfinite(gainDb)) return;

    shape_ = shape;
    const double clampedHz = std::clamp(static_cast<double>(hz), 10.0, 0.49 * sampleRate);
    const double qSafe = std::max(static_cast<double>(q), 0.01);
    const double a = std::pow(10.0, std::clamp(static_cast<double>(gainDb), -80.0, 80.0) / 40.0);

    double g = std::tan(std::numbers::pi * clampedHz / sampleRate);
    double k = 1.0 / qSafe;
    switch (shape) {
    case SvfShape::lowShelf: g /= std::sqrt(a); break;
    case SvfShape::highShelf: g *= std::sqrt(a); break;
    case SvfShape::bell: k = 1.0 / (qSafe * a); break;
    case SvfShape::lowpass:
    case SvfShape::bandpass:
    case SvfShape::highpass: break;
    }
    const double a1 = 1.0 / (1.0 + g * (g + k));
    const double a2 = g * a1;
    a1_ = static_cast<float>(a1);
    a2_ = static_cast<float>(a2);
    a3_ = static_cast<float>(g * a2);
    k_ = static_cast<float>(k);

    // Output mix: y = m0 * x + m1 * band + m2 * low (the highpass is x - k * band - low).
    double m0 = 1.0;
    double m1 = 0.0;
    double m2 = 0.0;
    switch (shape) {
    case SvfShape::lowpass: m0 = 0.0; m2 = 1.0; break;
    case SvfShape::bandpass: m0 = 0.0; m1 = k; break;
    case SvfShape::highpass: m1 = -k; m2 = -1.0; break;
    case SvfShape::bell: m1 = k * (a * a - 1.0); break;
    case SvfShape::lowShelf: m1 = k * (a - 1.0); m2 = a * a - 1.0; break;
    case SvfShape::highShelf: m0 = a * a; m1 = k * (1.0 - a) * a; m2 = 1.0 - a * a; break;
    }
    m0_ = static_cast<float>(m0);
    m1_ = static_cast<float>(m1);
    m2_ = static_cast<float>(m2);
}

void Svf::reset() noexcept {
    ic1_ = 0.0f;
    ic2_ = 0.0f;
}

Svf::Bands Svf::split(float x) noexcept {
    const float v3 = x - ic2_;
    const float v1 = a1_ * ic1_ + a2_ * v3;
    const float v2 = ic2_ + a2_ * ic1_ + a3_ * v3;
    ic1_ = 2.0f * v1 - ic1_;
    ic2_ = 2.0f * v2 - ic2_;
    return {v2, v1, x - k_ * v1 - v2};
}

float Svf::process(float x) noexcept {
    const float v3 = x - ic2_;
    const float v1 = a1_ * ic1_ + a2_ * v3;
    const float v2 = ic2_ + a2_ * ic1_ + a3_ * v3;
    ic1_ = 2.0f * v1 - ic1_;
    ic2_ = 2.0f * v2 - ic2_;
    return m0_ * x + m1_ * v1 + m2_ * v2;
}

void DelayLine::prepare(int maxDelay) {
    buffer_.assign(static_cast<size_t>(std::max(maxDelay, 0)) + 1, 0.0f);
    writeIndex_ = 0;
}

void DelayLine::reset() noexcept {
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
    writeIndex_ = 0;
}

float DelayLine::push(float x, int delay) noexcept {
    const int size = static_cast<int>(buffer_.size());
    if (size == 0) return x;
    const int d = std::clamp(delay, 0, size - 1);
    buffer_[static_cast<size_t>(writeIndex_)] = x;
    int readIndex = writeIndex_ - d;
    if (readIndex < 0) readIndex += size;
    writeIndex_ = writeIndex_ + 1 == size ? 0 : writeIndex_ + 1;
    return buffer_[static_cast<size_t>(readIndex)];
}

void MeanSquare::setTime(float ms, double sampleRate) noexcept {
    coefficient_ = onePoleCoefficient(ms, sampleRate);
}

void MeanSquare::reset() noexcept {
    value_ = 0.0f;
}

float MeanSquare::process(float x) noexcept {
    value_ += coefficient_ * (x * x - value_);
    return value_;
}

} // namespace fixomic::voice
