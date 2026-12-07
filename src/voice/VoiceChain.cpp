#include "voice/VoiceChain.h"

#include <algorithm>

namespace fixomic::voice {

std::vector<VoiceProcessor*> voiceProcessors(const PluginChain& chain) {
    std::vector<VoiceProcessor*> voices;
    const int count = static_cast<int>(chain.slots().size());
    for (int i = 0; i < count; ++i)
        if (auto* voice = dynamic_cast<VoiceProcessor*>(chain.pluginAt(i))) voices.push_back(voice);
    return voices;
}

bool anyVoiceLearning(const PluginChain& chain) {
    const auto voices = voiceProcessors(chain);
    return std::any_of(voices.begin(), voices.end(), [](const VoiceProcessor* voice) { return voice->isLearning(); });
}

} // namespace fixomic::voice
