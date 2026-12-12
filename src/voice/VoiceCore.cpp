#include "voice/VoiceCore.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <cmath>

#include "voice/VoiceDsp.h"

namespace fixomic::voice {

namespace {

int gateLookaheadFor(double sampleRate) {
    return static_cast<int>(std::lround(0.002 * sampleRate));
}
int limiterLookaheadFor(double sampleRate) {
    return static_cast<int>(std::lround(0.001 * sampleRate));
}

} // namespace

int VoiceCore::prepare(double sampleRate, int maxBlock) {
    settingsApplied_ = false; // the next process() hands every module its parameters afresh
    // At least one sample: process() steps through a block in pieces of this size.
    inputLevelDb_.assign(static_cast<size_t>(std::max(maxBlock, 1)), -200.0f);
    const int gateLookahead = gateLookaheadFor(sampleRate);
    const int limiterLookahead = limiterLookaheadFor(sampleRate);
    gate_.prepare(sampleRate, gateLookahead);
    eq_.prepare(sampleRate);
    comp_.prepare(sampleRate);
    ess_.prepare(sampleRate);
    lim_.prepare(sampleRate, limiterLookahead);
    latencySamples_ = gateLookahead + limiterLookahead;
    return latencySamples_;
}

void VoiceCore::reset() noexcept {
    gate_.reset();
    eq_.reset();
    comp_.reset();
    ess_.reset();
    lim_.reset();
    settingsApplied_ = false;
}

void VoiceCore::process(float* io, int n, const VoiceSettings& settings) noexcept {
    juce::ScopedNoDenormals noDenormals;

    // Parameters -> modules. A module is handed its parameters only when they differ from the last
    // ones (spec section 2: coefficients are recomputed only on a change).
    const auto update = [this](auto& module, const auto& wanted, auto& applied) noexcept {
        if (settingsApplied_ && wanted == applied) return;
        module.setParams(wanted);
        applied = wanted;
        ++moduleParameterUpdates_;
    };
    update(gate_, settings.gate, appliedSettings_.gate);
    update(eq_, settings.eq, appliedSettings_.eq);
    update(comp_, settings.comp, appliedSettings_.comp);
    update(ess_, settings.ess, appliedSettings_.ess);
    update(lim_, settings.lim, appliedSettings_.lim);
    settingsApplied_ = true;
    ess_.setActivityFloorDb(gate_.closeDb());

    // NaN / inf are silence and nothing past +-1000 gets in: the square of a larger finite sample
    // could overflow a detector.
    for (int i = 0; i < n; ++i) io[i] = sanitizeSample(io[i]);

    // In pieces of inputLevelDb_'s size: the whole block, unless it is longer than the maxBlock given
    // to prepare() (the modules' meters then cover the last piece).
    const int piece = static_cast<int>(inputLevelDb_.size());
    for (int start = 0; start < n; start += piece) {
        float* part = io + start;
        const int count = std::min(piece, n - start);
        gate_.process(part, count, inputLevelDb_.data());
        eq_.process(part, count);
        comp_.process(part, count);
        ess_.process(part, count, inputLevelDb_.data());
        lim_.process(part, count);
    }
    resetNonFiniteModules();
}

void VoiceCore::resetNonFiniteModules() noexcept {
    // Spec section 2: a non-finite internal state is cleared by the next block. A few comparisons
    // per module; the modules' reset() never allocates.
    if (!gate_.isFinite()) gate_.reset();
    if (!eq_.isFinite()) eq_.reset();
    if (!comp_.isFinite()) comp_.reset();
    if (!ess_.isFinite()) ess_.reset();
    if (!lim_.isFinite()) lim_.reset();
}

} // namespace fixomic::voice
