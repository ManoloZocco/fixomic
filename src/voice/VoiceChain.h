#pragma once

#include "dsp/PluginChain.h"
#include "voice/VoiceProcessor.h"

#include <vector>

namespace fixomic::voice {

// The fixomic Voce instances in the chain, in chain order (bypassed ones included, missing slots
// skipped). Message thread only; do not keep the pointers: a chain edit may destroy the plugins.
std::vector<VoiceProcessor*> voiceProcessors(const PluginChain&);

// A Voce in the chain with whether its slot is bypassed.
struct VoiceSlot {
    VoiceProcessor* voice;
    bool bypassed;
};

// voiceProcessors() with each slot's bypass, in the same order. Message thread only; do not keep the
// pointers.
std::vector<VoiceSlot> voiceSlots(const PluginChain&);

// True if any Voce in the chain, bypassed or not, is learning (VoiceProcessor::isLearning()): the
// engine must then keep the microphone open. Message thread only.
bool anyVoiceLearning(const PluginChain&);
// The same over a list voiceProcessors() returned (one pass over the chain serves several checks).
bool anyVoiceLearning(const std::vector<VoiceProcessor*>&);

// True if any Voce in the list, bypassed or not, captures: learns or records (VoiceProcessor::isCapturing()).
// The engine must then keep the microphone open, as if something read fixomic Mic.
bool anyVoiceCapturing(const std::vector<VoiceProcessor*>&);

// The microphone the config names: its device UID and input channel, or the unnamed MicKey{} when
// no device is configured (the channel left in the config then means nothing).
MicKey micKeyFor(const juce::String& deviceUid, int channel);

} // namespace fixomic::voice
