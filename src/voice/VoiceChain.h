#pragma once

#include "dsp/PluginChain.h"
#include "voice/VoiceProcessor.h"

#include <vector>

namespace fixomic::voice {

// The fixomic Voce instances in the chain, in chain order (bypassed ones included, missing slots
// skipped). Message thread only; do not keep the pointers: a chain edit may destroy the plugins.
std::vector<VoiceProcessor*> voiceProcessors(const PluginChain&);

// True if any Voce in the chain, bypassed or not, is learning (VoiceProcessor::isLearning()): the
// engine must then keep the microphone open. Message thread only.
bool anyVoiceLearning(const PluginChain&);

} // namespace fixomic::voice
