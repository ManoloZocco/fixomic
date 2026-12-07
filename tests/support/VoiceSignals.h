#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <numbers>
#include <vector>

#include "voice/VoiceAnalysis.h"
#include "voice/VoiceDsp.h"

// Synthetic signals for the "Impara" tests: room noise and a reading made of syllables. Seeded, so
// every run sees the same samples.
namespace fixomic::test {

inline float rmsDbOf(const std::vector<float>& x) {
    double sum = 0.0;
    for (float v : x) sum += static_cast<double>(v) * v;
    return x.empty() ? -200.0f : static_cast<float>(10.0 * std::log10(sum / static_cast<double>(x.size()) + 1e-30));
}

inline void scaleToRmsDb(std::vector<float>& x, float rmsDb) {
    const float gain = voice::dbToGain(rmsDb - rmsDbOf(x));
    for (float& v : x) v *= gain;
}

// Pink noise (Paul Kellet's refined filter) at an exact RMS level, with the rumble under 30 Hz
// removed as a microphone would.
inline std::vector<float> pinkNoise(int n, float rmsDb, juce::int64 seed, double sampleRate = 48000.0) {
    juce::Random random(seed);
    voice::Svf rumble;
    rumble.setup(voice::SvfShape::highpass, sampleRate, 30.0f, 0.707f);
    std::vector<float> out(static_cast<size_t>(std::max(n, 0)));
    float b0 = 0, b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0;
    for (auto& v : out) {
        const float white = 2.0f * random.nextFloat() - 1.0f;
        b0 = 0.99886f * b0 + white * 0.0555179f;
        b1 = 0.99332f * b1 + white * 0.0750759f;
        b2 = 0.96900f * b2 + white * 0.1538520f;
        b3 = 0.86650f * b3 + white * 0.3104856f;
        b4 = 0.55000f * b4 + white * 0.5329522f;
        b5 = -0.7616f * b5 - white * 0.0168980f;
        v = rumble.process(b0 + b1 + b2 + b3 + b4 + b5 + b6 + white * 0.5362f);
        b6 = white * 0.115926f;
    }
    if (n > 0) scaleToRmsDb(out, rmsDb);
    return out;
}

// A sum of sinusoids generated with rotating phasors (cheap even in a Debug build).
class Partials {
public:
    void add(double hz, double amplitude, double phase, double sampleRate) {
        const double w = 2.0 * std::numbers::pi * hz / sampleRate;
        parts_.push_back({amplitude * std::cos(phase), amplitude * std::sin(phase), std::cos(w), std::sin(w)});
    }
    void clear() { parts_.clear(); }
    float next() {
        double sum = 0.0;
        for (auto& p : parts_) {
            sum += p.im;
            const double re = p.re * p.c - p.im * p.s;
            p.im = p.re * p.s + p.im * p.c;
            p.re = re;
        }
        return static_cast<float>(sum);
    }

private:
    struct Part {
        double re, im, c, s;
    };
    std::vector<Part> parts_;
};

struct Reading {
    double sampleRate = 48000.0;
    float levelDb = -28.0f;          // RMS of a voiced syllable's steady part
    float sibilantLevelDb = -32.0f;  // RMS of a sibilant's steady part
    int sibilantEvery = 10;          // every n-th syllable is a sibilant (0: none)
    bool voicedSibilants = false;    // sibilants are a voiced syllable with the hiss 6 dB under it
    float noiseDb = -60.0f;          // pink noise under the whole reading
    bool referenceSpectrum = false;  // voiced syllables shaped as kLtassDb instead of harmonics of 150 Hz
    std::function<double(double hz)> tilt; // extra gain (linear amplitude) per component, if set
    juce::int64 seed = 1;
};

// About 10 s of "reading": 200 ms syllables (20 ms ramps) separated by short pauses and, every few
// syllables, a longer one. Voiced syllables are harmonics of about 150 Hz up to 4 kHz falling at
// 6 dB per octave, or (referenceSpectrum) a dense set of partials whose power per third of an
// octave follows the reference speech spectrum. Sibilants are white noise high-passed at 5 kHz,
// alone or (voicedSibilants) 6 dB under a voiced syllable, which makes them milder.
inline std::vector<float> reading(int n, const Reading& options) {
    const double fs = options.sampleRate;
    std::vector<float> out = pinkNoise(n, options.noiseDb, options.seed + 1000, fs);
    if (options.noiseDb <= -200.0f) std::fill(out.begin(), out.end(), 0.0f);

    juce::Random random(options.seed);
    const int syllable = static_cast<int>(std::lround(0.2 * fs));
    const int ramp = static_cast<int>(std::lround(0.02 * fs));
    Partials partials;
    voice::Svf hp1, hp2;
    std::vector<float> chunk(static_cast<size_t>(syllable));

    const auto rmsOf = [](const std::vector<float>& x) {
        double sum = 0.0;
        for (float v : x) sum += static_cast<double>(v) * v;
        return std::sqrt(sum / static_cast<double>(std::max<size_t>(x.size(), 1)));
    };

    int position = static_cast<int>(std::lround(0.15 * fs));
    for (int index = 1; position + syllable <= n; ++index) {
        const bool sibilant = options.sibilantEvery > 0 && index % options.sibilantEvery == 0;
        std::vector<float> hiss;
        if (sibilant) {
            hp1.setup(voice::SvfShape::highpass, fs, 5000.0f, 0.707f);
            hp2.setup(voice::SvfShape::highpass, fs, 5000.0f, 0.707f);
            hp1.reset();
            hp2.reset();
            hiss.resize(chunk.size());
            for (auto& v : hiss) v = hp2.process(hp1.process(2.0f * random.nextFloat() - 1.0f));
            chunk = hiss;
        }
        if (!sibilant || options.voicedSibilants) {
            partials.clear();
            if (options.referenceSpectrum) {
                constexpr int perBand = 6;
                for (size_t band = 0; band < voice::kLtassHz.size(); ++band) {
                    const double power = std::pow(10.0, voice::kLtassDb[band] / 10.0);
                    for (int k = 0; k < perBand; ++k) {
                        const double hz = voice::kLtassHz[band] * std::pow(2.0, ((k + 0.5) / perBand - 0.5) / 3.0);
                        if (hz >= 0.45 * fs) continue;
                        const double gain = options.tilt ? options.tilt(hz) : 1.0;
                        partials.add(hz, gain * std::sqrt(2.0 * power / perBand),
                                     2.0 * std::numbers::pi * random.nextDouble(), fs);
                    }
                }
            } else {
                const double f0 = 150.0 * (0.9 + 0.2 * random.nextDouble());
                for (int k = 1; k * f0 <= 4000.0; ++k) {
                    const double gain = options.tilt ? options.tilt(k * f0) : 1.0;
                    partials.add(k * f0, gain / k, 2.0 * std::numbers::pi * random.nextDouble(), fs);
                }
            }
            for (auto& v : chunk) v = partials.next();
            if (sibilant) {
                const double voiced = std::max(rmsOf(chunk), 1e-12);
                const double noise = std::max(rmsOf(hiss), 1e-12);
                for (size_t i = 0; i < chunk.size(); ++i) {
                    chunk[i] = static_cast<float>(chunk[i] / voiced + 0.5 * hiss[i] / noise);
                }
            }
        }
        // steady part at the wanted RMS, then the ramps
        double sum = 0.0;
        for (int i = ramp; i < syllable - ramp; ++i) sum += static_cast<double>(chunk[static_cast<size_t>(i)]) * chunk[static_cast<size_t>(i)];
        const double rms = std::sqrt(sum / (syllable - 2 * ramp));
        const double gain = voice::dbToGain(sibilant ? options.sibilantLevelDb : options.levelDb) / std::max(rms, 1e-12);
        for (int i = 0; i < syllable; ++i) {
            const int edge = std::min(i, syllable - 1 - i);
            const double envelope = edge >= ramp ? 1.0 : 0.5 - 0.5 * std::cos(std::numbers::pi * edge / ramp);
            out[static_cast<size_t>(position + i)] += static_cast<float>(gain * envelope * chunk[static_cast<size_t>(i)]);
        }
        position += syllable + static_cast<int>(std::lround((index % 5 == 0 ? 0.35 : 0.04 + 0.12 * random.nextDouble()) * fs));
    }
    return out;
}

} // namespace fixomic::test
