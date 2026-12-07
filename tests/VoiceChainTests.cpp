#include <catch2/catch_test_macros.hpp>

#include <juce_audio_processors/juce_audio_processors.h>

#include "dsp/PluginChain.h"
#include "support/TestPlugin.h"
#include "voice/VoiceChain.h"
#include "voice/VoiceProcessor.h"

using fixomic::PluginChain;
using fixomic::test::TestPlugin;
using namespace fixomic::voice;

namespace {

constexpr int kBlock = 128;

// Adds a Voce to the chain and hands back a pointer to it (the chain owns it).
VoiceProcessor* addVoice(PluginChain& chain, int index = -1) {
    auto voice = std::make_unique<VoiceProcessor>();
    auto* raw = voice.get();
    chain.add(std::move(voice), index);
    return raw;
}

} // namespace

// Review Focus 2: the engine is asked to keep the microphone open exactly while some Voce learns, and
// the request must fall when its slot goes away. AppController turns this function into its
// learnDemand_ on every tick.
TEST_CASE("anyVoiceLearning is true while a Voce in the chain learns", "[voice][chain]") {
    juce::ScopedJuceInitialiser_GUI gui;
    PluginChain chain;
    chain.prepare(48000.0, kBlock);

    SECTION("an empty chain, or one without a Voce, is not learning") {
        CHECK_FALSE(anyVoiceLearning(chain));
        chain.add(std::make_unique<TestPlugin>("Other"));
        CHECK_FALSE(anyVoiceLearning(chain));
    }
    SECTION("an idle Voce is not learning") {
        addVoice(chain);
        CHECK_FALSE(anyVoiceLearning(chain));
    }
    SECTION("from startLearn until it is cancelled") {
        chain.add(std::make_unique<TestPlugin>("Other"));
        auto* voice = addVoice(chain, 0);
        voice->startLearn();
        CHECK(anyVoiceLearning(chain));
        voice->cancelLearn();
        CHECK_FALSE(anyVoiceLearning(chain));
    }
    SECTION("a bypassed Voce still counts: it is waiting for audio that will not come") {
        auto* voice = addVoice(chain);
        voice->startLearn();
        chain.setBypassed(0, true);
        CHECK(anyVoiceLearning(chain));
    }
    SECTION("the request falls when the slot is removed, before the plugin is destroyed") {
        chain.add(std::make_unique<TestPlugin>("Other"));
        auto* voice = addVoice(chain);
        voice->startLearn();
        REQUIRE(anyVoiceLearning(chain));
        chain.remove(1);
        CHECK_FALSE(anyVoiceLearning(chain));
        chain.collectGarbage();
        CHECK_FALSE(anyVoiceLearning(chain));
    }
    SECTION("one Voce learning among several is enough") {
        addVoice(chain);
        auto* second = addVoice(chain);
        second->startLearn();
        CHECK(anyVoiceLearning(chain));
    }
}

TEST_CASE("voiceProcessors lists the Voce slots, skipping other plugins", "[voice][chain]") {
    juce::ScopedJuceInitialiser_GUI gui;
    PluginChain chain;
    chain.prepare(48000.0, kBlock);
    CHECK(voiceProcessors(chain).empty());
    chain.add(std::make_unique<TestPlugin>("Other"));
    auto* first = addVoice(chain);
    chain.add(std::make_unique<TestPlugin>("Another"));
    auto* second = addVoice(chain);
    CHECK(voiceProcessors(chain) == std::vector<VoiceProcessor*>{first, second});
}

TEST_CASE("anyVoiceLearning over a list answers like the chain's", "[voice][chain]") {
    juce::ScopedJuceInitialiser_GUI gui;
    PluginChain chain;
    chain.prepare(48000.0, kBlock);
    CHECK_FALSE(anyVoiceLearning(std::vector<VoiceProcessor*>{}));
    addVoice(chain);
    auto* second = addVoice(chain);
    const auto voices = voiceProcessors(chain);
    CHECK_FALSE(anyVoiceLearning(voices));
    second->startLearn();
    CHECK(anyVoiceLearning(voices));
    CHECK(anyVoiceLearning(voices) == anyVoiceLearning(chain));
    second->cancelLearn();
    CHECK_FALSE(anyVoiceLearning(voices));
}

// The microphone fixomic Voce is told about: with no device configured there is no microphone, so
// the channel left in the config means nothing and the key is the unnamed one.
TEST_CASE("micKeyFor names no microphone when no device is configured", "[voice][chain]") {
    CHECK(micKeyFor("", 0) == MicKey{});
    CHECK(micKeyFor("", 1) == MicKey{});
    CHECK(micKeyFor("BuiltInMicrophoneDevice", 0) == MicKey{"BuiltInMicrophoneDevice", 0});
    CHECK(micKeyFor("AppleUSBAudioEngine:Focusrite", 1) == MicKey{"AppleUSBAudioEngine:Focusrite", 1});
}
