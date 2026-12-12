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

std::vector<VoiceSlot> voiceSlots(const PluginChain& chain) {
    std::vector<VoiceSlot> slots;
    const auto info = chain.slots();
    for (size_t i = 0; i < info.size(); ++i)
        if (auto* voice = dynamic_cast<VoiceProcessor*>(chain.pluginAt(static_cast<int>(i))))
            slots.push_back({voice, info[i].bypassed});
    return slots;
}

bool anyVoiceLearning(const PluginChain& chain) { return anyVoiceLearning(voiceProcessors(chain)); }

bool anyVoiceLearning(const std::vector<VoiceProcessor*>& voices) {
    return std::any_of(voices.begin(), voices.end(), [](const VoiceProcessor* voice) { return voice->isLearning(); });
}

bool anyVoiceCapturing(const std::vector<VoiceProcessor*>& voices) {
    return std::any_of(voices.begin(), voices.end(), [](const VoiceProcessor* voice) { return voice->isCapturing(); });
}

MicKey micKeyFor(const juce::String& deviceUid, int channel) {
    if (deviceUid.isEmpty()) return MicKey{};
    return MicKey{deviceUid, channel};
}

} // namespace fixomic::voice
