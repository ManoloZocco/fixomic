#pragma once

#include <vector>

#include "voice/Dynamics.h"
#include "voice/Tone.h"
#include "voice/VoiceSettings.h"

namespace fixomic::voice {

// fixomic Voce's processing of one mono signal, without the plugin around it: gate, equalizer,
// compressor, de-esser and peak limiter, in that order. VoiceProcessor runs one on the plugin's input;
// a preview player runs another on a recording with the same settings, so both sound the same.
//
// Threading: prepare() allocates, so it runs off the audio thread. process() and reset() run on the
// audio thread; they never allocate, lock, log or throw. The meter getters read atomics and may be
// called from any thread. latencySamples() changes only in prepare(); parameterUpdates() is plain
// data that process() writes, for tests on the thread that calls it.
class VoiceCore {
public:
    // Sizes the modules for sampleRate and for blocks of up to maxBlock samples (at least one), and
    // resets them. Returns the latency in samples: the gate's look-ahead plus the limiter's.
    int prepare(double sampleRate, int maxBlock);

    // Processes n samples in place. A non-finite sample is silence and a finite one is limited to
    // +-kMaxSampleMagnitude; a module whose state is still non-finite afterwards is reset. A module is
    // handed its parameters only when they differ from the last ones (each hand-over recomputes its
    // coefficients); it smooths the change itself. A block longer than maxBlock is processed in
    // pieces. prepare() must come first.
    void process(float* io, int n, const VoiceSettings& settings) noexcept;

    // Clears the modules' signal state (delay lines, detectors, gains) as prepare() does; the sizes and
    // the latency stay. The next process() hands the modules their parameters again.
    void reset() noexcept;

    int latencySamples() const noexcept { return latencySamples_; }

    // The gain the gate applies now (<= 0 dB) and whether it is open; the largest gain reduction of
    // the last block in the compressor, the de-esser and the limiter (<= 0 dB).
    float gateDb() const noexcept { return gate_.gainDb(); }
    bool gateOpen() const noexcept { return gate_.isOpen(); }
    float compDb() const noexcept { return comp_.gainReductionDb(); }
    float essDb() const noexcept { return ess_.gainReductionDb(); }
    float limDb() const noexcept { return lim_.gainReductionDb(); }

    // Tests: how many times process() has handed a module its parameters.
    int parameterUpdates() const noexcept { return moduleParameterUpdates_; }

private:
    void resetNonFiniteModules() noexcept;

    Gate gate_;
    Equalizer eq_;
    Compressor comp_;
    DeEsser ess_;
    PeakLimiter lim_;
    // The input's level per sample as the gate's detector hears it: the de-esser's activity (it does
    // not de-ess what is under the gate's close threshold). Sized by prepare() to maxBlock; a longer
    // block is processed in pieces of this size.
    std::vector<float> inputLevelDb_;
    // What each module was last handed (valid once settingsApplied_); prepare() clears the flag.
    VoiceSettings appliedSettings_;
    bool settingsApplied_ = false;
    int moduleParameterUpdates_ = 0;
    int latencySamples_ = 0;
};

} // namespace fixomic::voice
