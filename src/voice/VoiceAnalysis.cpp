#include "voice/VoiceAnalysis.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "voice/VoiceDsp.h"

namespace fixomic::voice {

namespace {

constexpr double kFrameSeconds = 0.02;
constexpr float kFloorDb = -120.0f;           // level of a frame of digital silence (and of anything quieter)
constexpr double kMinRoomNoiseSeconds = 1.0;  // less room noise than this: the reading's pauses decide the noise
constexpr float kSpeechOverNoiseDb = 10.0f;   // a speech frame is this far over the noise
constexpr float kMinSpeechSeconds = 3.0f;
constexpr float kSibilanceHz = 5000.0f;       // the de-esser's detector: highpass at 5 kHz, Q 0.707
constexpr float kSibilanceQ = 0.707f;
constexpr float kSibilantRatioDb = -12.0f;    // a speech frame whose band over 5 kHz is this loud is sibilant
constexpr float kMinSibilantFraction = 0.01f; // below this the note says there are few sibilants
constexpr float kStrongSibilanceDb = -5.0f;
constexpr float kBandQ = 4.32f;               // a third of an octave
constexpr float kMaxDeviationDb = 30.0f;
constexpr float kClipDb = -0.5f;
constexpr float kLowSnrDb = 15.0f;            // computeSettings() keeps the gate shallow below this
constexpr float kToneNoteDb = 3.0f;           // a deviation worth a note (the EQ moves half of it)

juce::String text(const char* utf8) {
    return juce::String::fromUTF8(utf8);
}

// "−62 dB" (a real minus sign, whole decibels).
juce::String dbText(float db) {
    const int rounded = juce::roundToInt(db);
    if (rounded < 0) return text("\xe2\x88\x92") + juce::String(-rounded) + " dB";
    return juce::String(rounded) + " dB";
}

// A sample as the analysis takes it, as the processor does: not finite counts as silence, and
// anything past +-1000 (60 dB over full scale, junk from a broken plugin upstream) is limited so the
// filters stay finite.
float clean(float x) noexcept {
    return sanitizeSample(x);
}

float levelDb(double meanSquare) noexcept {
    if (!(meanSquare > 0.0)) return kFloorDb;
    return std::max(kFloorDb, static_cast<float>(10.0 * std::log10(meanSquare)));
}

// Level of each whole frame (a partial last frame is dropped).
std::vector<float> frameLevels(const float* x, int n, int frame) {
    std::vector<float> levels;
    if (x == nullptr || n < frame) return levels;
    levels.reserve(static_cast<size_t>(n / frame));
    for (int start = 0; start + frame <= n; start += frame) {
        double sum = 0.0;
        for (int i = start; i < start + frame; ++i) {
            const double v = clean(x[i]);
            sum += v * v;
        }
        levels.push_back(levelDb(sum / frame));
    }
    return levels;
}

// p in [0, 1], linear between the closest ranks. `values` must not be empty.
float percentile(std::vector<float> values, double p) {
    std::sort(values.begin(), values.end());
    const double rank = std::clamp(p, 0.0, 1.0) * static_cast<double>(values.size() - 1);
    const auto below = static_cast<size_t>(std::floor(rank));
    const size_t above = std::min(below + 1, values.size() - 1);
    const double t = rank - static_cast<double>(below);
    return static_cast<float>(values[below] + t * (values[above] - values[below]));
}

LearnOutcome failed(const juce::String& why = text("Non ti ho sentito abbastanza: riprova più vicino al microfono.")) {
    LearnOutcome outcome;
    outcome.failure = why;
    return outcome;
}

// The frames that are not digital silence (exact zeros, or under -120 dBFS): a device warming up or
// a plugin upstream starting is not room noise, and its -120 dB would drag the noise to the floor.
std::vector<float> audible(const std::vector<float>& levels) {
    std::vector<float> kept;
    kept.reserve(levels.size());
    for (float level : levels) {
        if (level > kFloorDb) kept.push_back(level);
    }
    return kept;
}

// Third-octave filter bank: per band two Svf bandpass sections at Q 4.32 in series. One section
// alone has skirts of 6 dB per octave, so the louder low bands of speech would leak into the bands
// above them by several dB; two sections fall at 12 dB per octave. The bank's relative bandwidth is
// the same in every band (constant Q), like the reference's thirds of an octave, so the two compare
// after normalisation.
struct Band {
    Svf first;
    Svf second;
    double energy = 0.0;
    double compensation = 1.0; // undoes the bilinear transform's narrowing of a band near Nyquist
    bool valid = false;
};

struct Tone {
    float body = 0.0f;
    float mud = 0.0f;
    float presence = 0.0f;
    float air = 0.0f;
};

Tone compareWithReference(const std::array<Band, kLtassHz.size()>& bands) {
    // Both spectra normalised to the same energy over the 200 Hz..8 kHz bands.
    double measuredSum = 0.0;
    double referenceSum = 0.0;
    for (size_t b = 0; b < bands.size(); ++b) {
        if (!bands[b].valid || kLtassHz[b] < 200.0f || kLtassHz[b] > 8000.0f) continue;
        measuredSum += bands[b].energy * bands[b].compensation;
        referenceSum += std::pow(10.0, kLtassDb[b] / 10.0);
    }
    if (!(measuredSum > 0.0) || !(referenceSum > 0.0)) return {};
    const double measuredNormDb = 10.0 * std::log10(measuredSum);
    const double referenceNormDb = 10.0 * std::log10(referenceSum);

    const auto deviation = [&](float lowHz, float highHz) {
        double sum = 0.0;
        int count = 0;
        for (size_t b = 0; b < bands.size(); ++b) {
            if (!bands[b].valid || kLtassHz[b] < lowHz || kLtassHz[b] > highHz) continue;
            const double measuredDb = 10.0 * std::log10(bands[b].energy * bands[b].compensation + 1e-30) - measuredNormDb;
            const double referenceDb = kLtassDb[b] - referenceNormDb;
            sum += measuredDb - referenceDb;
            ++count;
        }
        if (count == 0) return 0.0f;
        return std::clamp(static_cast<float>(sum / count), -kMaxDeviationDb, kMaxDeviationDb);
    };
    return {deviation(100.0f, 250.0f), deviation(315.0f, 630.0f), deviation(2000.0f, 5000.0f),
            deviation(6300.0f, 10000.0f)};
}

std::vector<juce::String> notesFor(const Measures& m) {
    std::vector<juce::String> notes;

    const juce::String noise = m.noiseDb < -50.0f ? text("basso") : (m.noiseDb < -40.0f ? text("medio") : text("alto"));
    notes.push_back(text("Rumore di fondo ") + noise + " (" + dbText(m.noiseDb) + ")");

    if (m.speechDb < -40.0f) {
        notes.push_back(text("Voce bassa (") + dbText(m.speechDb) +
                        text("): avvicinati al microfono o alzane il volume nelle Impostazioni"));
    } else if (m.speechDb > -12.0f) {
        notes.push_back(text("Voce molto forte (") + dbText(m.speechDb) +
                        text("): puoi abbassare il volume del microfono nelle Impostazioni"));
    } else {
        notes.push_back(text("Volume della voce buono (") + dbText(m.speechDb) + ")");
    }

    if (m.speechDb - m.noiseDb < kLowSnrDb) {
        notes.push_back(text("La voce è poco sopra il rumore (") + dbText(m.speechDb - m.noiseDb) +
                        text("): il gate resta leggero"));
    }
    if (m.peakDb > kClipDb) notes.push_back(text("Il microfono satura: abbassane il volume nelle Impostazioni"));

    // The de-esser's threshold is relative and stays the preset's: harsher sibilants exceed it more.
    if (m.sibilantFraction < kMinSibilantFraction) {
        notes.push_back(text("Poche sibilanti: il de-esser resta leggero"));
    } else if (m.sibilanceDb > kStrongSibilanceDb) {
        notes.push_back(text("Sibilanti forti: il de-esser interviene di più"));
    } else {
        notes.push_back(text("Sibilanti nella norma"));
    }

    const size_t before = notes.size();
    if (m.presenceDevDb < -kToneNoteDb) notes.push_back(text("Voce un po' cupa: un po' più di presenza"));
    if (m.presenceDevDb > kToneNoteDb) notes.push_back(text("Voce un po' tagliente: un po' meno presenza"));
    if (m.bodyDevDb > kToneNoteDb) notes.push_back(text("Voce un po' rimbombante: un po' meno corpo"));
    if (m.mudDevDb > kToneNoteDb) notes.push_back(text("Voce un po' impastata: un po' meno fango"));
    if (m.airDevDb < -kToneNoteDb) notes.push_back(text("Poca aria nella voce: un po' più di aria"));
    if (m.airDevDb > kToneNoteDb) notes.push_back(text("Molta aria nella voce: un po' meno aria"));
    if (notes.size() == before) notes.push_back(text("Timbro equilibrato: solo piccoli ritocchi"));
    return notes;
}

} // namespace

juce::String learnNoAudioMessage(const juce::String& reason) {
    const juce::String why = reason.trim();
    if (why.isEmpty()) {
        return text("Non arriva audio a fixomic Voce: controlla il microfono e che fixomic e fixomic Voce non siano "
                    "in bypass.");
    }
    const bool ended = why.endsWithChar('.') || why.endsWithChar('!') || why.endsWithChar('?') ||
                       why.endsWith(text("\xe2\x80\xa6"));
    return text("Non arriva audio a fixomic Voce. ") + why + (ended ? juce::String() : juce::String("."));
}

LearnOutcome analyzeLearn(const float* silence, int silenceSamples, const float* speech, int speechSamples,
                          double sampleRate) {
    try {
        if (!std::isfinite(sampleRate) || sampleRate < 8000.0) return failed();
        const int frame = std::max(1, static_cast<int>(std::lround(kFrameSeconds * sampleRate)));
        const double frameSeconds = frame / sampleRate;

        // ---- noise and speech frames, digital silence left out ---------------------------------------
        const auto silenceLevels = audible(frameLevels(silence, silenceSamples, frame));
        const auto speechLevels = frameLevels(speech, speechSamples, frame); // every frame, for the pass below
        const auto readingLevels = audible(speechLevels);
        if (readingLevels.empty()) return failed(learnNoAudioMessage());
        float noise = percentile(readingLevels, 0.1);
        if (static_cast<double>(silenceLevels.size()) * frameSeconds >= kMinRoomNoiseSeconds)
            noise = std::min(noise, percentile(silenceLevels, 0.1));
        const float threshold = noise + kSpeechOverNoiseDb; // over the floor, so no digital silence is speech

        std::vector<float> voiced;
        for (float level : readingLevels) {
            if (level > threshold) voiced.push_back(level);
        }
        const auto speechSeconds = static_cast<float>(static_cast<double>(voiced.size()) * frameSeconds);
        if (speechSeconds < kMinSpeechSeconds) return failed();

        // ---- one pass over the reading: peak, sibilance, third-octave energy ------------------------
        float peak = 0.0f;
        Svf sibilance;
        sibilance.setup(SvfShape::highpass, sampleRate, kSibilanceHz, kSibilanceQ);
        std::array<Band, kLtassHz.size()> bands;
        for (size_t b = 0; b < bands.size(); ++b) {
            const double w = 2.0 * std::numbers::pi * kLtassHz[b] / sampleRate;
            bands[b].valid = kLtassHz[b] < 0.45 * sampleRate;
            bands[b].compensation = bands[b].valid ? w / std::sin(w) : 1.0;
            bands[b].first.setup(SvfShape::bandpass, sampleRate, kLtassHz[b], kBandQ);
            bands[b].second.setup(SvfShape::bandpass, sampleRate, kLtassHz[b], kBandQ);
        }

        std::vector<float> ratios;      // every speech frame
        std::vector<float> sibilants;   // the sibilant ones
        ratios.reserve(voiced.size());
        for (size_t f = 0; f < speechLevels.size(); ++f) {
            const bool isSpeech = speechLevels[f] > threshold;
            double all = 0.0;
            double high = 0.0;
            const int start = static_cast<int>(f) * frame;
            for (int i = start; i < start + frame; ++i) {
                const float x = clean(speech[i]);
                peak = std::max(peak, std::abs(x));
                const float h = sibilance.process(x);
                all += static_cast<double>(x) * x;
                high += static_cast<double>(h) * h;
                for (auto& band : bands) {
                    if (!band.valid) continue;
                    const float y = band.second.process(band.first.process(x));
                    if (isSpeech) band.energy += static_cast<double>(y) * y;
                }
            }
            if (!isSpeech) continue;
            const auto ratio = static_cast<float>(10.0 * std::log10(std::max(high, 1e-30) / std::max(all, 1e-30)));
            ratios.push_back(ratio);
            if (ratio > kSibilantRatioDb) sibilants.push_back(ratio);
        }

        for (int i = static_cast<int>(speechLevels.size()) * frame; i < speechSamples; ++i) {
            peak = std::max(peak, std::abs(clean(speech[i]))); // the partial last frame
        }

        LearnOutcome outcome;
        outcome.ok = true;
        Measures& m = outcome.measures;
        m.noiseDb = noise;
        m.speechDb = percentile(voiced, 0.5);
        m.peakDb = std::max(kFloorDb, gainToDb(peak));
        m.speechSeconds = speechSeconds;
        m.sibilantFraction = static_cast<float>(sibilants.size()) / static_cast<float>(ratios.size());
        // With no sibilant frame: the 90th percentile of every speech frame (finite; only the note uses it).
        m.sibilanceDb = std::clamp(percentile(sibilants.empty() ? ratios : sibilants, 0.9), kFloorDb, 0.0f);
        const Tone tone = compareWithReference(bands);
        m.bodyDevDb = tone.body;
        m.mudDevDb = tone.mud;
        m.presenceDevDb = tone.presence;
        m.airDevDb = tone.air;
        outcome.notes = notesFor(m);
        return outcome;
    } catch (...) {
        // Out of memory for the frame lists: nothing measured.
        return failed();
    }
}

} // namespace fixomic::voice
