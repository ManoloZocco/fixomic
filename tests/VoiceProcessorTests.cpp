#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_audio_processors/juce_audio_processors.h>

#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <numbers>
#include <random>
#include <thread>
#include <vector>

#include "dsp/PluginChain.h"
#include "support/AllocCounter.h"
#include "support/VoiceSignals.h"
#include "voice/VoiceCore.h"
#include "voice/VoiceProcessor.h"

using Catch::Approx;
using namespace fixomic::voice;

namespace {

constexpr int kBlock = 512;

std::unique_ptr<VoiceProcessor> makeProcessor(double sampleRate = 48000.0, int block = kBlock) {
    auto p = std::make_unique<VoiceProcessor>();
    p->setPlayConfigDetails(1, 1, sampleRate, block);
    p->prepareToPlay(sampleRate, block);
    return p;
}

float param(VoiceProcessor& p, const char* id) {
    return p.parameters().getRawParameterValue(id)->load();
}

// What the editor does: a gesture around a value change.
void userSet(VoiceProcessor& p, const char* id, float value) {
    auto* parameter = p.parameters().getParameter(id);
    REQUIRE(parameter != nullptr);
    parameter->beginChangeGesture();
    parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
    parameter->endChangeGesture();
}

void load(VoiceProcessor& p, const juce::String& xml) {
    const auto utf8 = xml.toStdString();
    p.setStateInformation(utf8.data(), static_cast<int>(utf8.size()));
}

juce::String saved(VoiceProcessor& p) {
    juce::MemoryBlock block;
    p.getStateInformation(block);
    return block.toString();
}

// A <Mic> entry; noise -60 / speech -30 unless given.
juce::String micXml(const juce::String& uid, const juce::String& name, float noise = -60.0f, float speech = -30.0f,
                    float presenceDev = 0.0f, const juce::String& volume = {}) {
    return "<Mic uid=\"" + uid + "\" channel=\"0\" name=\"" + name + "\" time=\"1700000000000\" noise=\"" +
           juce::String(noise) + "\" speech=\"" + juce::String(speech) + "\" peak=\"-12\" sib=\"-10\" sibFrac=\"0\"" +
           " body=\"0\" mud=\"0\" presence=\"" + juce::String(presenceDev) + "\" air=\"0\" speechSeconds=\"8\"" +
           (volume.isEmpty() ? juce::String() : " volumeDb=\"" + volume + "\"") + "/>";
}

juce::String stateXml(const juce::String& body, const juce::String& preset = "clear-call", int version = 1) {
    return "<FixomicVoce version=\"" + juce::String(version) + "\" preset=\"" + preset + "\">" + body +
           "</FixomicVoce>";
}

void process(VoiceProcessor& p, juce::AudioBuffer<float>& buffer) {
    juce::MidiBuffer midi;
    p.processBlock(buffer, midi);
}

void switchEverythingOff(VoiceProcessor& p) {
    for (const char* id : {"gate_on", "eq_on", "comp_on", "ess_on", "lim_on"}) userSet(p, id, 0.0f);
}

// 10 s of reading (seed 7) at -26 dBFS RMS over pink noise at -60 dBFS. reading() would add its own
// -60 dB noise by default, so that is switched off and the noise is added here.
std::vector<float> testReading() {
    constexpr int n = 10 * 48000;
    fixomic::test::Reading options;
    options.seed = 7;
    options.noiseDb = -200.0f;
    auto signal = fixomic::test::reading(n, options);
    fixomic::test::scaleToRmsDb(signal, -26.0f);
    const auto noise = fixomic::test::pinkNoise(n, -60.0f, 1007);
    for (int i = 0; i < n; ++i) signal[static_cast<size_t>(i)] += noise[static_cast<size_t>(i)];
    return signal;
}

// The input through processBlock() in blocks of `block` samples; what comes out, in order.
std::vector<float> processInBlocks(VoiceProcessor& p, const std::vector<float>& input, int block) {
    std::vector<float> out = input;
    juce::MidiBuffer midi;
    const int total = static_cast<int>(out.size());
    for (int start = 0; start < total; start += block) {
        const int count = std::min(block, total - start);
        float* channel[1] = {out.data() + start};
        juce::AudioBuffer<float> view(channel, 1, count);
        p.processBlock(view, midi);
    }
    return out;
}

} // namespace

TEST_CASE("VoiceProcessor describes itself as fixomic Voce", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto d = VoiceProcessor::description();
    CHECK(d.name == "fixomic Voce");
    CHECK(d.manufacturerName == "fixomic");
    CHECK(d.pluginFormatName == "fixomic");
    CHECK(d.fileOrIdentifier == "fixomic:voce");
    CHECK(d.category == "Fx");
    CHECK(d.numInputChannels == 1);
    CHECK(d.numOutputChannels == 1);
    CHECK_FALSE(d.isInstrument);
    CHECK(d.uniqueId == 0x66786d76);
    CHECK(d.version == "1.0");
    CHECK(VoiceProcessor::isVoice(d));

    auto other = d;
    other.fileOrIdentifier = "fixomic:other";
    CHECK_FALSE(VoiceProcessor::isVoice(other));
    other = d;
    other.pluginFormatName = "AudioUnit";
    CHECK_FALSE(VoiceProcessor::isVoice(other));

    VoiceProcessor p;
    juce::PluginDescription fromInstance;
    p.fillInPluginDescription(fromInstance);
    CHECK(VoiceProcessor::isVoice(fromInstance));
    CHECK(p.getName() == "fixomic Voce");
    CHECK_FALSE(p.acceptsMidi());
    CHECK_FALSE(p.producesMidi());
    CHECK(p.getTailLengthSeconds() == 0.0);
    CHECK(p.getNumPrograms() == 1);
    CHECK(p.hasEditor());
}

TEST_CASE("VoiceProcessor creates its editor through the factory when there is one", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    VoiceProcessor p;
    std::unique_ptr<juce::AudioProcessorEditor> generic(p.createEditor());
    REQUIRE(generic != nullptr);
    CHECK(dynamic_cast<juce::GenericAudioProcessorEditor*>(generic.get()) != nullptr);
    generic.reset();

    static int factoryCalls = 0;
    factoryCalls = 0;
    VoiceProcessor::setEditorFactory([](VoiceProcessor& processor) -> juce::AudioProcessorEditor* {
        ++factoryCalls;
        return new juce::GenericAudioProcessorEditor(processor);
    });
    std::unique_ptr<juce::AudioProcessorEditor> made(p.createEditor());
    VoiceProcessor::setEditorFactory(nullptr);
    CHECK(made != nullptr);
    CHECK(factoryCalls == 1);
}

TEST_CASE("VoiceProcessor reports 144 samples of latency at 48 kHz", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor(48000.0);
    CHECK(p->getLatencySamples() == 144);
    // the same with every module switched off
    switchEverythingOff(*p);
    CHECK(p->getLatencySamples() == 144);

    auto q = makeProcessor(44100.0);
    CHECK(q->getLatencySamples() == 132); // 88 + 44
}

TEST_CASE("VoiceProcessor is mono only", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    VoiceProcessor p;
    juce::AudioProcessor::BusesLayout stereo;
    stereo.inputBuses.add(juce::AudioChannelSet::stereo());
    stereo.outputBuses.add(juce::AudioChannelSet::stereo());
    juce::AudioProcessor::BusesLayout mono;
    mono.inputBuses.add(juce::AudioChannelSet::mono());
    mono.outputBuses.add(juce::AudioChannelSet::mono());
    juce::AudioProcessor::BusesLayout monoToStereo;
    monoToStereo.inputBuses.add(juce::AudioChannelSet::mono());
    monoToStereo.outputBuses.add(juce::AudioChannelSet::stereo());

    CHECK_FALSE(p.setBusesLayout(stereo));
    CHECK_FALSE(p.setBusesLayout(monoToStereo));
    CHECK(p.setBusesLayout(mono));
    CHECK(p.getTotalNumInputChannels() == 1);
    CHECK(p.getTotalNumOutputChannels() == 1);

    SECTION("in a PluginChain it takes a mono slot") {
        fixomic::PluginChain chain;
        chain.prepare(48000.0, kBlock);
        chain.add(std::make_unique<VoiceProcessor>());
        const auto slots = chain.slots();
        REQUIRE(slots.size() == 1);
        CHECK(slots[0].name == "fixomic Voce");
        CHECK(slots[0].latencySamples == 144);
        REQUIRE(chain.pluginAt(0) != nullptr);
        CHECK(chain.pluginAt(0)->getTotalNumInputChannels() == 1);

        // A stereo block comes out with both channels equal (channel 0 processed, copied to 1).
        juce::AudioBuffer<float> stereoBlock(2, kBlock);
        for (int i = 0; i < kBlock; ++i) {
            stereoBlock.setSample(0, i, 0.3f * std::sin(0.05f * static_cast<float>(i)));
            stereoBlock.setSample(1, i, 0.9f); // ignored by a mono slot
        }
        juce::MidiBuffer midi;
        chain.process(stereoBlock, midi);
        for (int i = 0; i < kBlock; ++i) CHECK(stereoBlock.getSample(0, i) == stereoBlock.getSample(1, i));
    }
}

TEST_CASE("VoiceProcessor delays an impulse by its latency with neutral settings", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    struct Rate {
        double fs;
        int latency;
    };
    for (const Rate rate : {Rate{48000.0, 144}, Rate{44100.0, 132}}) {
        auto p = makeProcessor(rate.fs);
        switchEverythingOff(*p);
        juce::AudioBuffer<float> buffer(1, kBlock);
        buffer.clear();
        buffer.setSample(0, 0, 1.0f);
        process(*p, buffer);
        INFO("fs " << rate.fs);
        for (int i = 0; i < kBlock; ++i) {
            if (i == rate.latency) {
                CHECK(buffer.getSample(0, i) == Approx(1.0f).margin(1e-4));
            } else {
                CHECK(std::abs(buffer.getSample(0, i)) <= 1e-4f);
            }
        }
    }
}

TEST_CASE("VoiceProcessor does not allocate while processing", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    p->setPreset(PresetId::clearCall);

    juce::AudioBuffer<float> buffer(1, 256);
    juce::MidiBuffer midi;
    juce::Random random(7);
    const auto run = [&](int n) {
        for (int i = 0; i < n; ++i) {
            const float voice = 0.3f * std::sin(0.07f * static_cast<float>(i));
            buffer.setSample(0, i, voice + 0.02f * random.nextFloat());
        }
        juce::AudioBuffer<float> view(buffer.getArrayOfWritePointers(), 1, n);
        fixomic::test::startCountingAllocations();
        p->processBlock(view, midi);
        const int allocations = fixomic::test::stopCountingAllocations();
        CHECK(allocations == 0);
    };

    for (int round = 0; round < 4; ++round) {
        // from the third round on, a Learn is capturing the input
        if (round == 2) p->startLearn();
        if (round >= 2) REQUIRE(p->isLearning());
        for (const int n : {64, 128, 256, 1, 1, 64}) run(n);
        // between the rounds: a preset change, then a parameter that moves (outside the count)
        p->setPreset(round % 2 == 0 ? PresetId::warmFull : PresetId::noisyRoom);
        run(128);
        userSet(*p, "eq_presence_db", round % 2 == 0 ? 5.0f : -3.0f);
        run(64);
        userSet(*p, "comp_ratio", 2.0f + static_cast<float>(round));
        userSet(*p, "gate_on", round % 2 == 0 ? 0.0f : 1.0f);
        run(1);
        run(256);
    }
}

TEST_CASE("VoiceProcessor output stays finite and under the ceiling", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const float ceiling = dbToGain(-1.0f) + 1e-6f;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    enum class Signal { square0dB, peaksPlus6dB, silence, junk };
    for (PresetId preset : {PresetId::clearCall, PresetId::warmFull, PresetId::noisyRoom, PresetId::natural}) {
        for (Signal signal : {Signal::square0dB, Signal::peaksPlus6dB, Signal::silence, Signal::junk}) {
            for (const int block : {1, 64, 480, kBlock, 2000}) {
                auto p = makeProcessor();
                p->setPreset(preset);
                juce::AudioBuffer<float> buffer(1, block);
                const int total = 24000; // half a second
                float worst = 0.0f;
                bool allFinite = true;
                for (int done = 0; done < total; done += block) {
                    for (int i = 0; i < block; ++i) {
                        const int t = done + i;
                        float x = 0.0f;
                        switch (signal) {
                            case Signal::square0dB: x = (t / 50) % 2 == 0 ? 1.0f : -1.0f; break;
                            case Signal::peaksPlus6dB:
                                x = t % 997 == 0 ? 2.0f : (t % 1999 == 0 ? -2.0f : 0.05f * std::sin(0.1f * static_cast<float>(t)));
                                break;
                            case Signal::silence: x = 0.0f; break;
                            case Signal::junk: x = t % 211 == 0 ? nan : (t % 307 == 0 ? inf : (t % 401 == 0 ? -inf : 1.5f)); break;
                        }
                        buffer.setSample(0, i, x);
                    }
                    process(*p, buffer);
                    for (int i = 0; i < block; ++i) {
                        const float y = buffer.getSample(0, i);
                        if (!std::isfinite(y)) allFinite = false;
                        else worst = std::max(worst, std::abs(y));
                    }
                }
                INFO(presetKey(preset).toStdString() << " signal " << static_cast<int>(signal) << " block " << block);
                CHECK(allFinite);
                CHECK(worst <= ceiling);
            }
        }
    }
}

// Spec section 2: a non-finite internal state is cleared by the next block. One finite sample so large
// that its square overflows (1e20, the largest float) used to leave the detectors at NaN, and the
// output silent until the next prepareToPlay().
TEST_CASE("A huge finite input sample does not silence the processor", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    for (const float spike : {1.0e20f, std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()}) {
        INFO("spike " << spike);
        auto p = makeProcessor();
        juce::AudioBuffer<float> buffer(1, kBlock);
        int t = 0;
        // One block of a 300 Hz sine at -20 dBFS RMS (with the spike at `spikeAt`, if any); the
        // output's peak.
        const auto block = [&](int spikeAt) {
            for (int i = 0; i < kBlock; ++i, ++t) {
                buffer.setSample(0, i, 0.1414f * std::sin(2.0f * std::numbers::pi_v<float> * 300.0f * static_cast<float>(t) / 48000.0f));
            }
            if (spikeAt >= 0) buffer.setSample(0, spikeAt, spike);
            process(*p, buffer);
            float peak = 0.0f;
            for (int i = 0; i < kBlock; ++i) {
                const float y = buffer.getSample(0, i);
                REQUIRE(std::isfinite(y));
                peak = std::max(peak, std::abs(y));
            }
            return peak;
        };

        float before = 0.0f;
        for (int b = 0; b < 100; ++b) before = block(-1); // about a second
        REQUIRE(before > 0.05f);
        block(kBlock / 2);
        CHECK(std::max(block(-1), block(-1)) > 1.0e-4f); // not silent within two blocks
        float after = 0.0f;
        for (int b = 0; b < 100; ++b) after = block(-1);
        CHECK(after == Approx(before).epsilon(0.05)); // and back to normal a second later
    }
}

TEST_CASE("VoiceProcessor handles blocks larger than the prepared size like smaller ones", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    constexpr int total = 4096;
    std::vector<float> input(total);
    for (int i = 0; i < total; ++i) input[static_cast<size_t>(i)] = 0.4f * std::sin(0.03f * static_cast<float>(i)) * (i % 700 < 400 ? 1.0f : 0.05f);

    const auto render = [&](int block) {
        auto p = makeProcessor(48000.0, kBlock); // prepared for 512 whatever the block
        std::vector<float> out(total);
        juce::AudioBuffer<float> buffer(1, block);
        for (int done = 0; done < total; done += block) {
            for (int i = 0; i < block; ++i) buffer.setSample(0, i, input[static_cast<size_t>(done + i)]);
            process(*p, buffer);
            for (int i = 0; i < block; ++i) out[static_cast<size_t>(done + i)] = buffer.getSample(0, i);
        }
        return out;
    };
    const auto small = render(256);
    const auto large = render(2048); // four times the prepared size
    for (int i = 0; i < total; ++i) CHECK(large[static_cast<size_t>(i)] == Approx(small[static_cast<size_t>(i)]).margin(1e-5));
}

TEST_CASE("VoiceProcessor copies channel 0 to any extra channel and updates its meters", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    juce::AudioBuffer<float> buffer(2, kBlock);
    for (int i = 0; i < kBlock; ++i) {
        buffer.setSample(0, i, 0.5f * std::sin(0.2f * static_cast<float>(i)));
        buffer.setSample(1, i, 0.8f);
    }
    process(*p, buffer);
    for (int i = 0; i < kBlock; ++i) CHECK(buffer.getSample(1, i) == buffer.getSample(0, i));

    const auto m = p->meters();
    CHECK(m.inputDb == Approx(-6.0f).margin(0.1)); // peak 0.5
    CHECK(m.outputDb <= 0.0f);
    CHECK(m.outputDb > -200.0f);
    CHECK(m.gateDb <= 0.0f);
    CHECK(m.compDb <= 0.0f);
    CHECK(m.essDb <= 0.0f);
    CHECK(m.limDb <= 0.0f);

    buffer.clear();
    process(*p, buffer);
    CHECK(p->meters().inputDb <= -100.0f);

    juce::AudioBuffer<float> empty(1, 0);
    process(*p, empty); // a zero-length block (VST3 parameter flush) is harmless
}

TEST_CASE("Parameters follow the spec table and start at the Chiara in chiamata preset", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    VoiceProcessor p;
    const auto expected = computeSettings(PresetId::clearCall, nullptr, std::nullopt);
    for (const auto& spec : paramSpecs()) {
        INFO(spec.id);
        auto* parameter = p.parameters().getParameter(spec.id);
        REQUIRE(parameter != nullptr);
        CHECK(parameter->getName(64) == spec.name);
        if (spec.isBool) {
            CHECK(dynamic_cast<juce::AudioParameterBool*>(parameter) != nullptr);
        } else {
            CHECK(dynamic_cast<juce::AudioParameterFloat*>(parameter) != nullptr);
            CHECK(parameter->convertFrom0to1(0.0f) == Approx(spec.min));
            CHECK(parameter->convertFrom0to1(1.0f) == Approx(spec.max));
        }
        CHECK(param(p, spec.id) == Approx(getValue(expected, spec.id)).margin(spec.step));
    }
    CHECK(p.getParameters().size() == static_cast<int>(paramSpecs().size()));
    CHECK(p.preset() == PresetId::clearCall);
    CHECK_FALSE(p.isModified());
}

TEST_CASE("Preset and overrides round-trip through the state", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto a = makeProcessor();
    a->setPreset(PresetId::warmFull);
    const float computed = computeSettings(PresetId::warmFull, nullptr, std::nullopt).eq.presenceDb;
    userSet(*a, "eq_presence_db", computed + 1.5f);
    REQUIRE(a->isModified());

    const auto xmlText = saved(*a);
    const auto xml = juce::parseXML(xmlText);
    REQUIRE(xml != nullptr);
    CHECK(xml->hasTagName("FixomicVoce"));
    CHECK(xml->getIntAttribute("version") == 1);
    CHECK(xml->getStringAttribute("preset") == "warm-full");
    // only the preset, the offsets and the measures are saved, never the parameter values
    for (auto* child : xml->getChildIterator()) CHECK((child->hasTagName("Overrides") || child->hasTagName("Measures")));
    CHECK_FALSE(xmlText.contains("PARAM"));
    CHECK_FALSE(xmlText.contains("eq_air_db"));

    VoiceProcessor b;
    juce::MemoryBlock block;
    a->getStateInformation(block);
    b.setStateInformation(block.getData(), static_cast<int>(block.getSize()));
    CHECK(b.preset() == PresetId::warmFull);
    CHECK(b.isModified());
    CHECK(param(b, "eq_presence_db") == Approx(computed + 1.5f).margin(0.06));
    // an untouched parameter is the preset's
    CHECK(param(b, "eq_air_db") == Approx(computeSettings(PresetId::warmFull, nullptr, std::nullopt).eq.airDb).margin(0.06));

    SECTION("the offsets saved are the user's, a bool included") {
        userSet(*a, "ess_on", 0.0f);
        const auto parsed = juce::parseXML(saved(*a));
        REQUIRE(parsed != nullptr);
        const auto* overrides = parsed->getChildByName("Overrides");
        REQUIRE(overrides != nullptr);
        std::map<juce::String, double> seen;
        for (auto* o : overrides->getChildIterator()) seen[o->getStringAttribute("id")] = o->getDoubleAttribute("d");
        CHECK(seen.size() == 2);
        CHECK(seen["eq_presence_db"] == Approx(1.5).margin(0.06));
        CHECK(seen["ess_on"] == Approx(-1.0));
    }
}

TEST_CASE("An edit that lands back on the computed value is not an offset", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    VoiceProcessor p;
    const float base = computeSettings(PresetId::clearCall, nullptr, std::nullopt).eq.presenceDb;
    userSet(p, "eq_presence_db", base + 2.0f);
    CHECK(p.isModified());
    userSet(p, "eq_presence_db", base);
    CHECK_FALSE(p.isModified());
}

TEST_CASE("A user edit made off the message thread is recorded, not recomputed", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    VoiceProcessor p;
    std::thread worker([&] {
        auto* parameter = p.parameters().getParameter("eq_presence_db");
        parameter->setValueNotifyingHost(parameter->convertTo0to1(6.0f));
    });
    worker.join();
    CHECK(p.isModified());
    CHECK(param(p, "eq_presence_db") == Approx(6.0f).margin(0.06));
}

TEST_CASE("Measures are per microphone and overrides survive a switch", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    VoiceProcessor p;
    const MicKey a{"mic-a", 0};
    const MicKey b{"mic-b", 0};
    load(p, stateXml("<Measures>" + micXml("mic-a", "Mic A", -60.0f, -30.0f, 2.0f) + "</Measures>" +
                     "<Overrides><O id=\"eq_presence_db\" d=\"1.5\"/></Overrides>"));
    CHECK(p.isModified());
    CHECK_FALSE(p.currentMeasures().has_value()); // no microphone yet

    p.setMicrophone(a, "Mic A", std::nullopt);
    REQUIRE(p.currentMeasures().has_value());
    CHECK(p.currentMeasures()->noiseDb == Approx(-60.0f));
    CHECK(p.currentMicName() == "Mic A");
    CHECK(param(p, "gate_open_db") == Approx(-48.0f).margin(0.06)); // -60 + 0.4 * 30
    // presence: 2.5 - 0.5 * 2 = 1.5, plus the user's 1.5
    CHECK(param(p, "eq_presence_db") == Approx(3.0f).margin(0.06));

    p.setMicrophone(b, "Mic B", std::nullopt);
    CHECK_FALSE(p.currentMeasures().has_value());
    CHECK(p.currentMicName() == "Mic B");
    CHECK(param(p, "gate_open_db") == Approx(-45.0f).margin(0.06)); // the preset's absolute value
    CHECK(param(p, "eq_presence_db") == Approx(4.0f).margin(0.06)); // 2.5 + 1.5
    CHECK(p.isModified());

    p.setMicrophone(a, "Mic A", std::nullopt);
    CHECK(param(p, "gate_open_db") == Approx(-48.0f).margin(0.06));
    CHECK(param(p, "eq_presence_db") == Approx(3.0f).margin(0.06));
    CHECK(p.isModified());

    SECTION("a channel is part of the key") {
        p.setMicrophone(MicKey{"mic-a", 1}, "Mic A (2)", std::nullopt);
        CHECK_FALSE(p.currentMeasures().has_value());
    }
    SECTION("the measures are saved and come back") {
        VoiceProcessor q;
        load(q, saved(p));
        q.setMicrophone(a, "Mic A", std::nullopt);
        REQUIRE(q.currentMeasures().has_value());
        CHECK(q.currentMeasures()->presenceDevDb == Approx(2.0f));
        CHECK(q.currentMeasures()->speechSeconds == Approx(8.0f));
        CHECK(q.currentMeasures()->when.toMilliseconds() == 1700000000000LL);
        CHECK_FALSE(q.currentMeasures()->inputVolumeDb.has_value());
        CHECK(param(q, "gate_open_db") == Approx(-48.0f).margin(0.06));
    }
}

TEST_CASE("A microphone uid and name with XML characters, accents and a newline round-trip", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const juce::String uid = juce::String::fromUTF8("AppleUSB:\"mic\" & <1> \xc3\xa8\xe6\x97\xa5\nB");
    const juce::String name = juce::String::fromUTF8("Microfono \"Bl\xc3\xb9\" & <USB> \xe2\x80\x94 n\xc2\xb0" "1\r\nriga 2");

    // A state written by JUCE's own XML writer, so the escaping is not the test's.
    juce::XmlElement root("FixomicVoce");
    root.setAttribute("version", 1);
    root.setAttribute("preset", "clear-call");
    auto* mic = root.createNewChildElement("Measures")->createNewChildElement("Mic");
    mic->setAttribute("uid", uid);
    mic->setAttribute("channel", 3);
    mic->setAttribute("name", name);
    for (const char* field : {"time", "noise", "speech", "peak", "sib", "sibFrac", "body", "mud", "presence", "air",
                              "speechSeconds"}) {
        mic->setAttribute(field, 0);
    }
    mic->setAttribute("noise", -60);
    mic->setAttribute("speech", -30);

    VoiceProcessor p;
    load(p, root.toString());
    VoiceProcessor q;
    load(q, saved(p));
    q.setMicrophone(MicKey{uid, 3}, name, std::nullopt);
    REQUIRE(q.currentMeasures().has_value());
    CHECK(q.currentMeasures()->speechDb == Approx(-30.0f));
    q.setMicrophone(MicKey{uid.dropLastCharacters(1), 3}, name, std::nullopt); // a near miss is another microphone
    CHECK_FALSE(q.currentMeasures().has_value());

    const auto xml = juce::parseXML(saved(q));
    REQUIRE(xml != nullptr);
    const auto* measures = xml->getChildByName("Measures");
    REQUIRE(measures != nullptr);
    const auto* entry = measures->getChildByName("Mic");
    REQUIRE(entry != nullptr);
    CHECK(entry->getStringAttribute("uid") == uid);
    CHECK(entry->getStringAttribute("name") == name);
    CHECK(entry->getIntAttribute("channel") == 3);
}

TEST_CASE("setMicrophone recomputes only for another microphone or a volume change over 0.5 dB", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    VoiceProcessor p;
    const MicKey a{"mic-a", 0};
    load(p, stateXml("<Measures>" + micXml("mic-a", "Mic A", -57.0f, -27.0f, 0.0f, "-10") + "</Measures>"));

    p.setMicrophone(a, "Mic A", -10.0f);
    CHECK(param(p, "gate_open_db") == Approx(-45.0f).margin(0.06)); // -57 + 0.4 * 30
    CHECK(p.currentMeasures()->inputVolumeDb.value() == Approx(-10.0f));

    p.setMicrophone(a, "Mic A", -10.0f); // idempotent
    p.setMicrophone(a, "Mic A", -9.7f);  // 0.3 dB: not worth a recompute
    CHECK(param(p, "gate_open_db") == Approx(-45.0f).margin(0.06));
    p.setMicrophone(a, "Mic A", -7.0f); // the microphone is 3 dB hotter: the levels move up
    CHECK(param(p, "gate_open_db") == Approx(-42.0f).margin(0.06));
    p.setMicrophone(a, "Mic A", std::nullopt); // the volume is no longer known
    CHECK(param(p, "gate_open_db") == Approx(-45.0f).margin(0.06));
    p.setMicrophone(a, "Mic A", -10.0f);
    CHECK(param(p, "gate_open_db") == Approx(-45.0f).margin(0.06));
    p.setMicrophone(a, "Mic A", std::numeric_limits<float>::quiet_NaN()); // not a volume
    CHECK(param(p, "gate_open_db") == Approx(-45.0f).margin(0.06));
    CHECK_FALSE(p.isModified()); // recomputing never records an offset
}

TEST_CASE("A corrupt or future state falls back safely", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;

    SECTION("not XML, empty, wrong root") {
        for (const char* text : {"this is not xml", "<FixomicVoce", "", "<Other version=\"1\" preset=\"warm-full\"/>",
                                 "\xff\xfe\x01\x02"}) {
            VoiceProcessor p;
            p.setPreset(PresetId::natural);
            userSet(p, "eq_air_db", 3.0f);
            CHECK_NOTHROW(p.setStateInformation(text, static_cast<int>(std::strlen(text))));
            CHECK(p.preset() == PresetId::clearCall);
            CHECK_FALSE(p.isModified());
            CHECK_FALSE(p.currentMeasures().has_value());
        }
        VoiceProcessor p;
        CHECK_NOTHROW(p.setStateInformation(nullptr, 0));
        CHECK_NOTHROW(p.setStateInformation("x", -5));
        CHECK(p.preset() == PresetId::clearCall);
    }
    SECTION("an unknown preset") {
        VoiceProcessor p;
        load(p, stateXml("", "boh"));
        CHECK(p.preset() == PresetId::clearCall);
        CHECK_FALSE(p.isModified());
    }
    SECTION("non-finite numbers drop the entry that has them") {
        VoiceProcessor p;
        auto bad = micXml("mic-a", "Mic A");
        bad = bad.replace("noise=\"", "noise=\"nan\" was=\"");
        const auto good = micXml("mic-b", "Mic B");
        const auto infVolume = micXml("mic-c", "Mic C", -60.0f, -30.0f, 0.0f, "inf");
        load(p, stateXml("<Measures>" + bad + good + infVolume + "</Measures>" +
                         "<Overrides><O id=\"eq_air_db\" d=\"nan\"/><O id=\"eq_body_db\" d=\"inf\"/>"
                         "<O id=\"eq_mud_db\" d=\"-inf\"/><O id=\"eq_presence_db\" d=\"abc\"/></Overrides>"));
        CHECK_FALSE(p.isModified());
        p.setMicrophone(MicKey{"mic-a", 0}, "Mic A", std::nullopt);
        CHECK_FALSE(p.currentMeasures().has_value());
        CHECK(param(p, "gate_open_db") == Approx(-45.0f).margin(0.06));
        p.setMicrophone(MicKey{"mic-c", 0}, "Mic C", std::nullopt);
        CHECK_FALSE(p.currentMeasures().has_value());
        p.setMicrophone(MicKey{"mic-b", 0}, "Mic B", std::nullopt);
        CHECK(p.currentMeasures().has_value()); // the good entry stays
        for (const auto& spec : paramSpecs()) CHECK(std::isfinite(param(p, spec.id)));
    }
    SECTION("a time too large for a date drops the entry") {
        VoiceProcessor p;
        const auto good = micXml("mic-a", "Mic A");
        load(p, stateXml("<Measures>" + good + good.replace("mic-a", "mic-b").replace("1700000000000", "1e30") +
                         good.replace("mic-a", "mic-c").replace("1700000000000", "-1e19") + "</Measures>"));
        p.setMicrophone(MicKey{"mic-b", 0}, "Mic B", std::nullopt);
        CHECK_FALSE(p.currentMeasures().has_value());
        p.setMicrophone(MicKey{"mic-c", 0}, "Mic C", std::nullopt);
        CHECK_FALSE(p.currentMeasures().has_value());
        p.setMicrophone(MicKey{"mic-a", 0}, "Mic A", std::nullopt);
        REQUIRE(p.currentMeasures().has_value());
        CHECK(p.currentMeasures()->when.toMilliseconds() == 1700000000000LL);
    }
    SECTION("a missing measure field drops the entry") {
        VoiceProcessor p;
        load(p, stateXml("<Measures>" + micXml("mic-a", "Mic A").replace(" speech=\"", " speechX=\"") + "</Measures>"));
        p.setMicrophone(MicKey{"mic-a", 0}, "Mic A", std::nullopt);
        CHECK_FALSE(p.currentMeasures().has_value());
    }
    SECTION("a future version with unknown children keeps what it understands") {
        VoiceProcessor p;
        load(p, stateXml("<Mystery a=\"1\"><Deeper/></Mystery>"
                         "<Overrides extra=\"x\"><O id=\"eq_presence_db\" d=\"1\" more=\"y\"/>"
                         "<O id=\"no_such_param\" d=\"1\"/><O d=\"1\"/><Other/></Overrides>"
                         "<Measures>" + micXml("mic-a", "Mic A") + "<Strange/></Measures>",
                         "warm-full", 2));
        CHECK(p.preset() == PresetId::warmFull);
        CHECK(p.isModified());
        CHECK(param(p, "eq_presence_db") ==
              Approx(computeSettings(PresetId::warmFull, nullptr, std::nullopt).eq.presenceDb + 1.0f).margin(0.06));
        p.setMicrophone(MicKey{"mic-a", 0}, "Mic A", std::nullopt);
        CHECK(p.currentMeasures().has_value());
        // saved again, it is a version 1 state
        const auto xml = juce::parseXML(saved(p));
        REQUIRE(xml != nullptr);
        CHECK(xml->getIntAttribute("version") == 1);
    }
    SECTION("an override pushing a parameter out of range is clamped, not trusted") {
        VoiceProcessor p;
        load(p, stateXml("<Overrides><O id=\"eq_presence_db\" d=\"1e30\"/><O id=\"gate_on\" d=\"7\"/></Overrides>"));
        CHECK(param(p, "eq_presence_db") == Approx(12.0f));
        CHECK(param(p, "gate_on") == Approx(1.0f));
    }
    SECTION("a state loaded twice replaces the first") {
        VoiceProcessor p;
        load(p, stateXml("<Overrides><O id=\"eq_presence_db\" d=\"1\"/></Overrides>", "natural"));
        load(p, stateXml("", "noisy-room"));
        CHECK(p.preset() == PresetId::noisyRoom);
        CHECK_FALSE(p.isModified());
    }
}

TEST_CASE("Choosing a preset clears the modified flag", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    VoiceProcessor p;
    CHECK(p.chainSummary() == juce::String::fromUTF8("Chiara in chiamata"));
    userSet(p, "eq_presence_db", 7.0f);
    CHECK(p.isModified());
    CHECK(p.chainSummary() == juce::String::fromUTF8("Chiara in chiamata (modificato)"));

    p.setPreset(PresetId::natural);
    CHECK_FALSE(p.isModified());
    CHECK(p.preset() == PresetId::natural);
    CHECK(p.chainSummary() == juce::String::fromUTF8("Naturale"));
    const auto natural = computeSettings(PresetId::natural, nullptr, std::nullopt);
    for (const auto& spec : paramSpecs()) {
        INFO(spec.id);
        CHECK(param(p, spec.id) == Approx(getValue(natural, spec.id)).margin(spec.step));
    }

    // choosing the same preset again also drops the edits
    userSet(p, "comp_ratio", 8.0f);
    CHECK(p.isModified());
    p.setPreset(PresetId::natural);
    CHECK_FALSE(p.isModified());
    CHECK(param(p, "comp_ratio") == Approx(natural.comp.ratio).margin(0.06));
}

TEST_CASE("VoiceCore gives the same output as the processor for the same input and settings", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor(48000.0, 480);
    VoiceCore core;
    REQUIRE(core.prepare(48000.0, 480) == p->getLatencySamples());
    const auto input = testReading();
    std::vector<float> viaCore = input;
    for (int start = 0; start < static_cast<int>(input.size()); start += 480)
        core.process(viaCore.data() + start, 480, p->currentSettings());
    const auto viaProcessor = processInBlocks(*p, input, 480);
    CHECK(viaCore == viaProcessor); // bit for bit
}

TEST_CASE("VoiceCore after reset() processes like a freshly prepared one", "[voice]") {
    const auto input = testReading();
    const VoiceSettings settings = computeSettings(PresetId::noisyRoom, nullptr, std::nullopt);
    VoiceCore used;
    VoiceCore fresh;
    used.prepare(48000.0, 480);
    fresh.prepare(48000.0, 480);

    // a second of signal through `used` first, so that its state is not the prepared one
    std::vector<float> warmUp(input.begin(), input.begin() + 48000);
    for (int start = 0; start < 48000; start += 480) used.process(warmUp.data() + start, 480, settings);
    used.reset();

    std::vector<float> viaUsed(input.begin() + 48000, input.begin() + 2 * 48000);
    std::vector<float> viaFresh = viaUsed;
    for (int start = 0; start < 48000; start += 480) {
        used.process(viaUsed.data() + start, 480, settings);
        fresh.process(viaFresh.data() + start, 480, settings);
    }
    CHECK(viaUsed == viaFresh); // bit for bit
}

// Spec section 2: coefficients are recomputed only when a parameter changes. The processor hands a
// module its parameters (which recomputes its coefficients) only when they differ from the last ones.
TEST_CASE("The processor sets a module's parameters only when they change", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    juce::AudioBuffer<float> buffer(1, kBlock);
    for (int i = 0; i < kBlock; ++i) buffer.setSample(0, i, 0.1f * std::sin(0.05f * static_cast<float>(i)));
    const auto block = [&] {
        process(*p, buffer);
        return p->moduleParameterUpdatesForTesting();
    };

    const int first = block();
    CHECK(first == 5); // the first block after prepareToPlay() sets every module
    for (int i = 0; i < 20; ++i) CHECK(block() == first);

    userSet(*p, "ess_hz", 7000.0f);
    CHECK(block() == first + 1); // only the de-esser
    CHECK(block() == first + 1);
    userSet(*p, "gate_open_db", -50.0f);
    userSet(*p, "comp_ratio", 4.0f);
    CHECK(block() == first + 3);
    p->setPreset(PresetId::warmFull); // the gate, equalizer, compressor and de-esser differ; the limiter does not
    CHECK(block() == first + 7);

    p->prepareToPlay(48000.0, kBlock);
    CHECK(block() == first + 12); // prepared again: every module afresh
    CHECK(block() == first + 12);
}

TEST_CASE("The processor follows a parameter the user moves", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    userSet(*p, "gate_on", 0.0f);
    userSet(*p, "eq_on", 0.0f);
    userSet(*p, "comp_on", 1.0f);
    userSet(*p, "comp_makeup_db", 12.0f);
    userSet(*p, "comp_threshold_db", 0.0f); // nothing to compress: only the makeup acts
    userSet(*p, "ess_on", 0.0f);
    userSet(*p, "lim_on", 0.0f);

    juce::AudioBuffer<float> buffer(1, 4 * kBlock);
    for (int i = 0; i < buffer.getNumSamples(); ++i) buffer.setSample(0, i, 0.05f * std::sin(0.1f * static_cast<float>(i)));
    process(*p, buffer);
    float peak = 0.0f;
    for (int i = 3 * kBlock; i < 4 * kBlock; ++i) peak = std::max(peak, std::abs(buffer.getSample(0, i)));
    CHECK(peak == Approx(0.05f * dbToGain(12.0f)).epsilon(0.05)); // +12 dB
}

// Spec section 2: under the gate's close threshold the de-esser does nothing (it does not de-ess the
// hiss). The threshold is a level at the plugin's input: room noise that the compressor's makeup lifts
// over it on the way to the de-esser is still room noise.
TEST_CASE("The de-esser leaves room noise alone however much the makeup lifts it", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    // "Chiara in chiamata" learned on noise -60 and voice -30: the gate opens at -48 and closes at -54,
    // the compressor sits at -36 with +14 dB of makeup.
    load(*p, stateXml("<Measures>" + micXml("mic-a", "Mic A") + "</Measures>"));
    p->setMicrophone(MicKey{"mic-a", 0}, "Mic A", std::nullopt);
    REQUIRE(param(*p, "gate_open_db") - param(*p, "gate_hysteresis_db") == Approx(-54.0f).margin(0.1));
    REQUIRE(param(*p, "comp_makeup_db") == Approx(14.0f).margin(0.1));
    // The noise passes at full level, as it does in the gate's hold and release.
    userSet(*p, "gate_on", 0.0f);

    juce::AudioBuffer<float> buffer(1, kBlock);
    const auto play = [&](const std::vector<float>& input) {
        float deepest = 0.0f;
        for (size_t done = 0; done + kBlock <= input.size(); done += kBlock) {
            std::copy_n(input.begin() + static_cast<std::ptrdiff_t>(done), kBlock, buffer.getWritePointer(0));
            process(*p, buffer);
            deepest = std::min(deepest, p->meters().essDb);
        }
        return deepest;
    };

    // White noise at -60 dBFS RMS: under the close threshold at the input, about -45 dBFS at the
    // de-esser, mostly over 5 kHz.
    std::mt19937 rng(5);
    std::normal_distribution<float> white(0.0f, dbToGain(-60.0f));
    std::vector<float> noise(48000);
    for (float& x : noise) x = white(rng);
    CHECK(play(noise) == 0.0f);

    // Sibilant speech over the same kind of noise is still de-essed.
    fixomic::test::Reading options;
    options.sibilantEvery = 3;
    CHECK(play(fixomic::test::reading(3 * 48000, options)) < -3.0f);
}

// ---- "Impara" -------------------------------------------------------------------------------------

namespace {

const juce::String kNoAudio = juce::String::fromUTF8(
    "Non arriva audio a fixomic Voce: controlla il microfono e che fixomic e fixomic Voce non siano in bypass.");
const juce::String kMicChanged = juce::String::fromUTF8("Il microfono è cambiato durante «Impara»: riprova.");
const juce::String kTooShort = juce::String::fromUTF8("Registrazione troppo breve: almeno 1 secondo");

// What Learn hears: 3 s of room noise, 10 s of reading, then half a second more of noise.
std::vector<float> learnInput(double fs = 48000.0) {
    const auto samplesFor = [fs](double seconds) { return static_cast<int>(std::lround(seconds * fs)); };
    auto input = fixomic::test::pinkNoise(samplesFor(3.0), -60.0f, 11, fs);
    fixomic::test::Reading options;
    options.sampleRate = fs;
    const auto speech = fixomic::test::reading(samplesFor(10.0), options);
    const auto tail = fixomic::test::pinkNoise(samplesFor(0.5), -60.0f, 12, fs);
    input.insert(input.end(), speech.begin(), speech.end());
    input.insert(input.end(), tail.begin(), tail.end());
    return input;
}

// Plays input[from, to) through the processor in blocks, as the audio thread would.
void feed(VoiceProcessor& p, const std::vector<float>& input, size_t from, size_t to, int block = 480) {
    juce::AudioBuffer<float> buffer(1, block);
    juce::MidiBuffer midi;
    for (size_t position = from; position < to; position += static_cast<size_t>(block)) {
        const int n = static_cast<int>(std::min(static_cast<size_t>(block), to - position));
        std::copy_n(input.begin() + static_cast<std::ptrdiff_t>(position), n, buffer.getWritePointer(0));
        juce::AudioBuffer<float> view(buffer.getArrayOfWritePointers(), 1, n);
        p.processBlock(view, midi);
    }
}

// `seconds` of a sine at 48 kHz. 500 Hz is a whole number of periods in a block of 480 samples, so
// every such block has the same level.
std::vector<float> sine(double seconds, float amplitude = 0.5f, double hz = 500.0) {
    std::vector<float> out(static_cast<size_t>(std::lround(seconds * 48000.0)));
    for (size_t i = 0; i < out.size(); ++i) {
        const double phase = 2.0 * std::numbers::pi * hz * static_cast<double>(i) / 48000.0;
        out[i] = amplitude * static_cast<float>(std::sin(phase));
    }
    return out;
}

std::vector<float> allParams(VoiceProcessor& p) {
    std::vector<float> values;
    for (const auto& spec : paramSpecs()) values.push_back(param(p, spec.id));
    return values;
}

// The largest difference between two lists of parameter values. A parameter written again with the
// same value may differ from its first value in the last bits (recompute() skips a change under
// 1e-7 of the range), so "the same parameters" means under 1e-5 here: a step is 0.05 or more.
float largestDifference(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.size() != b.size()) return std::numeric_limits<float>::infinity();
    float largest = 0.0f;
    for (size_t i = 0; i < a.size(); ++i) largest = std::max(largest, std::abs(a[i] - b[i]));
    return largest;
}

int savedMicCount(VoiceProcessor& p) {
    const auto xml = juce::parseXML(saved(p));
    if (xml == nullptr || xml->getChildByName("Measures") == nullptr) return -1;
    return xml->getChildByName("Measures")->getNumChildElements();
}

// Services the main run loop (JUCE's message queue on macOS, so its timers too) until `done` or
// for at most `ms` milliseconds, as PluginCatalogTests does.
bool pumpMessagesUntil(const std::function<bool()>& done, int ms) {
    const auto end = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(ms);
    while (!done() && juce::Time::getMillisecondCounter() < end) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
    return done();
}

// An audio thread that plays noise through processBlock until told to stop.
struct AudioThread {
    VoiceProcessor& p;
    int block;
    std::atomic<bool> running{true};
    std::atomic<int> blocks{0};
    std::thread thread;
    AudioThread(VoiceProcessor& processor, int blockSize) : p(processor), block(blockSize) {
        thread = std::thread([this] {
            juce::AudioBuffer<float> buffer(1, block);
            juce::MidiBuffer midi;
            juce::Random random(3);
            // Filled once: the thread spends its time in processBlock, not in making noise.
            for (int i = 0; i < block; ++i) buffer.setSample(0, i, 0.01f * (2.0f * random.nextFloat() - 1.0f));
            while (running.load()) {
                p.processBlock(buffer, midi);
                blocks.fetch_add(1);
            }
        });
    }
    void waitForBlocks(int count) {
        const int target = blocks.load() + count;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (blocks.load() < target && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    }
    // Waits a random fraction of a block, so the main thread does not always act at the same
    // point of the audio thread's loop.
    static void jitter(juce::Random& random) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(random.nextInt(300));
        while (std::chrono::steady_clock::now() < until) {
        }
    }
    void stop() {
        running.store(false);
        thread.join();
    }
};

// Counts the changes of state that are not parameters, the ones PluginChain saves the config for.
struct StateChangeCounter final : juce::AudioProcessorListener {
    int count = 0;
    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
    void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& details) override {
        if (details.nonParameterStateChanged) ++count;
    }
};

} // namespace

TEST_CASE("Learn captures from processBlock and applies the result", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 100.0;
    p->setClockForTesting([&now] { return now; });
    const MicKey a{"mic-a", 0};
    load(*p, stateXml("<Measures>" + micXml("mic-a", "Mic A", -50.0f, -20.0f, 0.0f, "-10") + micXml("mic-b", "Mic B") +
                      "</Measures><Overrides><O id=\"eq_presence_db\" d=\"1.5\"/></Overrides>"));
    p->setMicrophone(a, "Mic A", -10.0f);
    REQUIRE(p->isModified());
    const auto paramsBefore = allParams(*p);
    const auto stateBefore = saved(*p);

    CHECK(p->learnStatus().phase == LearnPhase::idle);
    CHECK_FALSE(p->isLearning());
    p->startLearn();
    CHECK(p->isLearning());
    CHECK(p->learnStatus().phase == LearnPhase::waitingForAudio);
    p->pumpLearnForTesting();
    CHECK(p->learnStatus().phase == LearnPhase::waitingForAudio);
    CHECK(p->learnStatus().progress == 0.0f);

    const auto input = learnInput();
    constexpr size_t second = 48000;
    feed(*p, input, 0, second * 3 / 2);
    now += 1.5;
    p->pumpLearnForTesting();
    auto status = p->learnStatus();
    CHECK(status.phase == LearnPhase::silence);
    CHECK(status.progress == Approx(0.5f).margin(0.02));
    CHECK(status.levelDb == Approx(-60.0f).margin(6.0));

    feed(*p, input, second * 3 / 2, second * 8);
    now += 6.5;
    p->pumpLearnForTesting();
    status = p->learnStatus();
    CHECK(status.phase == LearnPhase::speech);
    CHECK(status.progress == Approx(0.5f).margin(0.02));
    CHECK(p->isLearning());

    feed(*p, input, second * 8, input.size());
    now += 5.5;
    p->pumpLearnForTesting();
    status = p->learnStatus();
    INFO(status.message);
    REQUIRE(status.phase == LearnPhase::done);
    CHECK_FALSE(p->isLearning());
    CHECK(status.progress == 1.0f);
    CHECK(status.message.isEmpty());
    CHECK(status.notes.size() >= 4);

    // Stored under the microphone in use, replacing its old measures, with the volume at the start.
    const auto m = p->currentMeasures();
    REQUIRE(m.has_value());
    CHECK(m->noiseDb == Approx(-60.0f).margin(2.0)); // the input, not the gated output
    CHECK(m->speechDb == Approx(-28.0f).margin(2.0));
    REQUIRE(m->inputVolumeDb.has_value());
    CHECK(*m->inputVolumeDb == Approx(-10.0f));
    CHECK(std::abs((juce::Time::getCurrentTime() - m->when).inSeconds()) < 60.0);
    CHECK(savedMicCount(*p) == 2);
    // offsets cleared, parameters recomputed from the preset and the new measures
    CHECK_FALSE(p->isModified());
    const auto expected = computeSettings(PresetId::clearCall, &*m, -10.0f);
    for (const auto& spec : paramSpecs()) {
        INFO(spec.id);
        CHECK(param(*p, spec.id) == Approx(getValue(expected, spec.id)).margin(spec.step));
    }
    // The last line says how much the preset was adapted (spec section 4.3).
    CHECK(status.notes.back() == adaptationNote(PresetId::clearCall, expected));
    CHECK(status.notes.back().startsWith("Preset adattato: gate da "));

    SECTION("undo puts back the preset, offsets and measures from before") {
        p->undoLearn();
        CHECK(p->learnStatus().phase == LearnPhase::idle);
        CHECK(p->isModified());
        REQUIRE(p->currentMeasures().has_value());
        CHECK(p->currentMeasures()->noiseDb == Approx(-50.0f));
        CHECK(saved(*p) == stateBefore);
        const auto paramsAfter = allParams(*p);
        for (size_t i = 0; i < paramsBefore.size(); ++i) CHECK(paramsAfter[i] == Approx(paramsBefore[i]));
        p->undoLearn(); // only once
        CHECK(saved(*p) == stateBefore);
    }
    SECTION("dismissing the result keeps it and forgets the undo") {
        p->cancelLearn();
        CHECK(p->learnStatus().phase == LearnPhase::idle);
        CHECK(p->learnStatus().notes.empty());
        p->undoLearn();
        REQUIRE(p->currentMeasures().has_value());
        CHECK(p->currentMeasures()->noiseDb == Approx(-60.0f).margin(2.0));
        CHECK_FALSE(p->isModified());
    }
    SECTION("the measures survive a state round trip") {
        VoiceProcessor q;
        load(q, saved(*p));
        q.setMicrophone(a, "Mic A", -10.0f);
        REQUIRE(q.currentMeasures().has_value());
        CHECK(q.currentMeasures()->speechDb == Approx(m->speechDb).margin(1e-3));
        CHECK(*q.currentMeasures()->inputVolumeDb == Approx(-10.0f));
    }
}

TEST_CASE("A successful Learn leaves its reading as the recording", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 200.0;
    p->setClockForTesting([&now] { return now; });
    p->setMicrophone(MicKey{"mic-a", 0}, "Mic A", std::nullopt);

    // A Learn that hears nothing leaves the recording as it was: none yet...
    p->startLearn();
    now += 5.0;
    p->pumpLearnForTesting();
    REQUIRE(p->learnStatus().phase == LearnPhase::failed);
    CHECK(p->recording() == nullptr);

    // ...or the free recording kept before it.
    p->startRecording();
    const auto tone = sine(2.0);
    feed(*p, tone, 0, tone.size());
    p->stopRecording();
    const auto earlier = p->recording();
    REQUIRE(earlier != nullptr);
    p->startLearn();
    now += 5.0;
    p->pumpLearnForTesting();
    REQUIRE(p->learnStatus().phase == LearnPhase::failed);
    CHECK(p->recording() == earlier);

    // A successful one keeps exactly its reading: the 10 s after the 3 s of room noise, unprocessed.
    const auto input = learnInput();
    p->startLearn();
    feed(*p, input, 0, input.size());
    p->pumpLearnForTesting();
    REQUIRE(p->learnStatus().phase == LearnPhase::done);
    const auto reading = p->recording();
    REQUIRE(reading != nullptr);
    CHECK(reading != earlier);
    CHECK(reading->sampleRate == 48000.0);
    const std::vector<float> speech(input.begin() + 3 * 48000, input.begin() + 13 * 48000);
    REQUIRE(reading->samples.size() == speech.size());
    CHECK(reading->samples == speech);

    SECTION("undo leaves the recording as it is") {
        p->undoLearn();
        CHECK(p->recording() == reading);
    }
    SECTION("dismissing the result leaves the recording as it is") {
        p->cancelLearn();
        CHECK(p->recording() == reading);
    }
}

TEST_CASE("Learn's reading is kept at the sample rate Learn ran at", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor(44100.0);
    double now = 300.0;
    p->setClockForTesting([&now] { return now; });
    p->setMicrophone(MicKey{"mic-a", 0}, "Mic A", std::nullopt);

    const auto input = learnInput(44100.0);
    p->startLearn();
    feed(*p, input, 0, input.size());
    p->pumpLearnForTesting();
    REQUIRE(p->learnStatus().phase == LearnPhase::done);
    const auto reading = p->recording();
    REQUIRE(reading != nullptr);
    CHECK(reading->sampleRate == 44100.0);
    const std::vector<float> speech(input.begin() + 3 * 44100, input.begin() + 13 * 44100);
    REQUIRE(reading->samples.size() == speech.size());
    CHECK(reading->samples == speech);
}

TEST_CASE("Learn keeps going when the preset changes and starts afresh when asked again", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 0.0;
    p->setClockForTesting([&now] { return now; });
    p->setMicrophone(MicKey{"mic-a", 0}, "Mic A", std::nullopt);
    const auto input = learnInput();

    p->startLearn();
    feed(*p, input, 0, 48000 * 4);
    now += 4.0;
    p->pumpLearnForTesting();
    CHECK(p->learnStatus().phase == LearnPhase::speech);

    SECTION("a preset chosen during Learn") {
        p->setPreset(PresetId::natural);
        CHECK(p->isLearning());
        feed(*p, input, 48000 * 4, input.size());
        p->pumpLearnForTesting();
        REQUIRE(p->learnStatus().phase == LearnPhase::done);
        CHECK(p->preset() == PresetId::natural);
        const auto m = p->currentMeasures();
        REQUIRE(m.has_value());
        CHECK_FALSE(m->inputVolumeDb.has_value()); // the device reported no volume
        const auto expected = computeSettings(PresetId::natural, &*m, std::nullopt);
        CHECK(param(*p, "gate_open_db") == Approx(expected.gate.openDb).margin(0.06));
        p->undoLearn();
        CHECK(p->preset() == PresetId::natural); // the preset it had when Learn finished
        CHECK_FALSE(p->currentMeasures().has_value());
    }
    SECTION("startLearn during a Learn starts over") {
        p->startLearn();
        CHECK(p->learnStatus().phase == LearnPhase::waitingForAudio);
        CHECK(p->learnStatus().progress == 0.0f);
        feed(*p, input, 0, 48000);
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::silence);
        CHECK(p->learnStatus().progress == Approx(1.0f / 3.0f).margin(0.02));
    }
    SECTION("loading a state ends it") {
        load(*p, stateXml("", "warm-full"));
        CHECK(p->learnStatus().phase == LearnPhase::idle);
        CHECK_FALSE(p->isLearning());
        feed(*p, input, 48000 * 4, input.size());
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::idle);
        CHECK_FALSE(p->currentMeasures().has_value());
    }
    SECTION("cancelLearn stops it and stores nothing") {
        p->cancelLearn();
        CHECK(p->learnStatus().phase == LearnPhase::idle);
        CHECK_FALSE(p->isLearning());
        feed(*p, input, 48000 * 4, input.size());
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::idle);
        CHECK_FALSE(p->currentMeasures().has_value());
        CHECK(savedMicCount(*p) == 0);
    }
}

TEST_CASE("Learn fails when no audio arrives", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 50.0;
    p->setClockForTesting([&now] { return now; });
    p->setMicrophone(MicKey{"mic-a", 0}, "Mic A", std::nullopt);

    SECTION("nothing at all for 5 s") {
        p->startLearn();
        now += 4.9;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::waitingForAudio);
        CHECK(p->isLearning());
        now += 0.1;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::failed);
        CHECK(p->learnStatus().message == kNoAudio);
        CHECK_FALSE(p->isLearning());
        // late audio changes nothing
        const auto input = learnInput();
        feed(*p, input, 0, input.size());
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::failed);
        CHECK_FALSE(p->currentMeasures().has_value());

        // and a new Learn starts clean
        p->startLearn();
        CHECK(p->learnStatus().phase == LearnPhase::waitingForAudio);
        CHECK(p->learnStatus().message.isEmpty());
        CHECK(p->isLearning());
    }
    SECTION("audio that stops half way") {
        const auto input = learnInput();
        p->startLearn();
        feed(*p, input, 0, 48000);
        now += 1.0;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::silence);
        now += 4.9;
        p->pumpLearnForTesting();
        CHECK(p->isLearning());
        now += 0.2;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::failed);
        CHECK(p->learnStatus().message == kNoAudio);
        CHECK_FALSE(p->isLearning());
    }
    SECTION("digital silence for the whole capture") {
        const std::vector<float> zeros(48000 * 27 / 2, 0.0f); // 13.5 s
        p->startLearn();
        feed(*p, zeros, 0, zeros.size());
        now += 13.5;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::failed);
        CHECK(p->learnStatus().message == kNoAudio);
        CHECK_FALSE(p->currentMeasures().has_value());
    }
    SECTION("a reading nobody hears") {
        const auto quiet = fixomic::test::pinkNoise(48000 * 27 / 2, -60.0f, 21); // 13.5 s
        p->startLearn();
        feed(*p, quiet, 0, quiet.size());
        now += 13.5;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::failed);
        CHECK(p->learnStatus().message ==
              juce::String::fromUTF8("Non ti ho sentito abbastanza: riprova più vicino al microfono."));
        CHECK_FALSE(p->currentMeasures().has_value());
    }
    // Spec section 4: when the microphone does not start within 5 s, Learn says why (the engine's
    // state). The app tells the processor while it waits.
    SECTION("the reason the app gives is the message's second sentence") {
        p->startLearn();
        p->setNoAudioReason("Questo microfono non supporta 48 kHz");
        now += 5.0;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::failed);
        CHECK(p->learnStatus().message == "Non arriva audio a fixomic Voce. Questo microfono non supporta 48 kHz.");
    }
    SECTION("a reason that ends a sentence gets no second full stop") {
        p->startLearn();
        p->setNoAudioReason(juce::String::fromUTF8("Errore \xe2\x80\x94 Impossibile avviare l'audio."));
        now += 5.0;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().message ==
              juce::String::fromUTF8("Non arriva audio a fixomic Voce. Errore \xe2\x80\x94 Impossibile avviare l'audio."));
    }
    SECTION("no reason, or one left from an earlier Learn: the message of today") {
        p->startLearn();
        p->setNoAudioReason("Driver non installato");
        p->setNoAudioReason({});
        now += 5.0;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().message == kNoAudio);

        p->setNoAudioReason("Driver non installato"); // after the failure: about nothing now
        p->startLearn();                               // a new Learn starts without a reason
        now += 5.0;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().message == kNoAudio);
    }
}

TEST_CASE("Learn's own timer moves it on, and runs only while capturing", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 0.0;
    p->setClockForTesting([&now] { return now; });
    p->setMicrophone(MicKey{"mic-a", 0}, "Mic A", std::nullopt);
    CHECK_FALSE(p->isLearnTimerRunningForTesting());

    SECTION("no audio: it gives up by itself") {
        p->startLearn();
        CHECK(p->isLearnTimerRunningForTesting());
        pumpMessagesUntil([] { return false; }, 200); // a few ticks
        CHECK(p->learnStatus().phase == LearnPhase::waitingForAudio);
        now += kLearnAudioTimeoutSeconds + 0.1;
        CHECK(pumpMessagesUntil([&] { return !p->isLearning(); }, 3000));
        CHECK(p->learnStatus().phase == LearnPhase::failed);
        CHECK(p->learnStatus().message == kNoAudio);
        CHECK_FALSE(p->isLearnTimerRunningForTesting());
    }
    SECTION("a whole Learn: the timer starts the analysis and applies its result") {
        const auto input = learnInput();
        p->startLearn();
        feed(*p, input, 0, input.size());
        now += 13.5;
        CHECK(pumpMessagesUntil([&] { return !p->isLearning(); }, 10000));
        INFO(p->learnStatus().message);
        CHECK(p->learnStatus().phase == LearnPhase::done);
        CHECK(p->currentMeasures().has_value());
        CHECK_FALSE(p->isLearnTimerRunningForTesting());
        p->undoLearn();
        CHECK_FALSE(p->isLearnTimerRunningForTesting());
    }
    SECTION("cancelled") {
        p->startLearn();
        p->cancelLearn();
        CHECK_FALSE(p->isLearnTimerRunningForTesting());
    }
    // The same timer drives a recording, and stops with it.
    SECTION("a recording with no audio: it gives up by itself") {
        p->startRecording();
        CHECK(p->isLearnTimerRunningForTesting());
        now += kLearnAudioTimeoutSeconds + 0.1;
        CHECK(pumpMessagesUntil([&] { return !p->isRecording(); }, 3000));
        CHECK(p->recordStatus().phase == RecordPhase::failed);
        CHECK(p->recordStatus().message == kNoAudio);
        CHECK_FALSE(p->isLearnTimerRunningForTesting());
    }
    SECTION("a recording that fills up: it stops and keeps it by itself") {
        const auto input = sine(31.0);
        p->startRecording();
        feed(*p, input, 0, input.size());
        CHECK(pumpMessagesUntil([&] { return !p->isRecording(); }, 3000));
        CHECK(p->recordStatus().phase == RecordPhase::idle);
        REQUIRE(p->recording() != nullptr);
        CHECK(p->recording()->samples.size() == 30u * 48000u);
        CHECK_FALSE(p->isLearnTimerRunningForTesting());
    }
    SECTION("a recording the user stops") {
        p->startRecording();
        CHECK(p->isLearnTimerRunningForTesting());
        p->stopRecording();
        CHECK_FALSE(p->isLearnTimerRunningForTesting());
    }
}

TEST_CASE("Undoing Learn gives back exactly the parameters from before, even if the volume drifted", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 0.0;
    p->setClockForTesting([&now] { return now; });
    const MicKey a{"mic-a", 0};
    load(*p, stateXml("<Measures>" + micXml("mic-a", "Mic A", -50.0f, -20.0f, 0.0f, "-10") + "</Measures>"));
    p->setMicrophone(a, "Mic A", -10.0f);
    const auto before = allParams(*p);
    const auto input = learnInput();

    p->startLearn();
    feed(*p, input, 0, 48000 * 5);
    now += 5.0;
    p->pumpLearnForTesting();
    p->setMicrophone(a, "Mic A", -9.7f); // 0.3 dB: not enough to recompute
    CHECK(largestDifference(allParams(*p), before) < 1.0e-5f);
    feed(*p, input, 48000 * 5, input.size());
    now += 8.5;
    p->pumpLearnForTesting();
    REQUIRE(p->learnStatus().phase == LearnPhase::done);
    p->setMicrophone(a, "Mic A", -9.7f); // the next tick

    SECTION("undone on the same microphone") {
        p->undoLearn();
        CHECK(largestDifference(allParams(*p), before) < 1.0e-5f);
        p->setMicrophone(a, "Mic A", -9.7f); // and the ticks after it change nothing
        CHECK(largestDifference(allParams(*p), before) < 1.0e-5f);
        p->setMicrophone(a, "Mic A", -9.0f); // a real change of volume still counts
        CHECK(largestDifference(allParams(*p), before) > 0.1f);
    }
    SECTION("undone after a switch to another microphone: the parameters stay those for it") {
        p->setMicrophone(MicKey{"mic-b", 0}, "Mic B", -9.7f);
        p->undoLearn();
        const auto expected = computeSettings(PresetId::clearCall, nullptr, -9.7f); // B has no measures
        for (const auto& spec : paramSpecs()) {
            INFO(spec.id);
            CHECK(param(*p, spec.id) == Approx(getValue(expected, spec.id)).margin(spec.step));
        }
    }
}

TEST_CASE("The host hears of every change of state that is not a parameter", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    StateChangeCounter counter;
    auto p = makeProcessor();
    double now = 0.0;
    p->setClockForTesting([&now] { return now; });
    p->addListener(&counter);
    const MicKey a{"mic-a", 0};
    const auto input = learnInput();

    p->setPreset(PresetId::natural);
    CHECK(counter.count == 1);
    p->setMicrophone(a, "Mic A", -10.0f); // the first microphone: recomputed
    CHECK(counter.count == 2);
    p->setMicrophone(a, "Mic A", -10.2f); // nothing to recompute
    CHECK(counter.count == 2);
    p->setMicrophone(a, "Mic A", -11.0f);
    CHECK(counter.count == 3);
    p->setMicrophone(MicKey{"mic-b", 0}, "Mic B", -11.0f);
    CHECK(counter.count == 4);
    p->setMicrophone(a, "Mic A", -11.0f);
    CHECK(counter.count == 5);

    p->startLearn(); // a Learn that fails stores nothing
    now += kLearnAudioTimeoutSeconds + 0.1;
    p->pumpLearnForTesting();
    REQUIRE(p->learnStatus().phase == LearnPhase::failed);
    CHECK(counter.count == 5);

    p->startLearn();
    feed(*p, input, 0, input.size());
    now += 13.5;
    p->pumpLearnForTesting();
    REQUIRE(p->learnStatus().phase == LearnPhase::done);
    CHECK(counter.count == 6);
    p->undoLearn();
    CHECK(counter.count == 7);
    p->undoLearn(); // nothing left to undo
    CHECK(counter.count == 7);
    p->removeListener(&counter);
}

TEST_CASE("Changing microphone cancels Learn", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 0.0;
    p->setClockForTesting([&now] { return now; });
    const MicKey a{"mic-a", 0};
    const MicKey b{"mic-b", 0};
    p->setMicrophone(a, "Mic A", -10.0f);
    const auto input = learnInput();

    const auto checkNothingStored = [&] {
        CHECK(p->learnStatus().phase == LearnPhase::failed);
        CHECK(p->learnStatus().message == kMicChanged);
        CHECK_FALSE(p->isLearning());
        feed(*p, input, 0, input.size());
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::failed);
        CHECK_FALSE(p->currentMeasures().has_value()); // nothing for B
        p->setMicrophone(a, "Mic A", -10.0f);
        CHECK_FALSE(p->currentMeasures().has_value()); // nor for A
        CHECK(savedMicCount(*p) == 0);
    };

    p->startLearn();
    feed(*p, input, 0, 48000 * 2);
    now += 2.0;
    p->pumpLearnForTesting();
    REQUIRE(p->learnStatus().phase == LearnPhase::silence);
    p->setMicrophone(a, "Mic A", -10.0f); // the same microphone again, as every tick does
    p->setMicrophone(a, "Mic A", -8.0f);  // its volume moved: still the same microphone
    CHECK(p->isLearning());

    SECTION("during the capture") {
        p->setMicrophone(b, "Mic B", -10.0f);
        checkNothingStored();
    }
    SECTION("during the analysis") {
        feed(*p, input, 48000 * 2, input.size());
        p->pumpLearnForTesting(false);
        REQUIRE(p->learnStatus().phase == LearnPhase::analyzing);
        CHECK(p->isLearning());
        p->setMicrophone(b, "Mic B", -10.0f);
        checkNothingStored();
    }
    SECTION("a channel is another microphone") {
        p->setMicrophone(MicKey{"mic-a", 1}, "Mic A (2)", -10.0f);
        CHECK(p->learnStatus().message == kMicChanged);
    }
}

TEST_CASE("Destroying the processor during Learn is safe", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;

    SECTION("destroyed while capturing, once the audio thread has stopped") {
        auto p = makeProcessor(48000.0, 64);
        p->startLearn();
        AudioThread audio(*p, 64);
        audio.waitForBlocks(200);
        audio.stop();
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::silence);
        p.reset(); // frees the capture buffer
    }
    SECTION("destroyed while analysing") {
        auto p = makeProcessor();
        const auto input = learnInput();
        p->startLearn();
        feed(*p, input, 0, input.size());
        p->pumpLearnForTesting(false);
        REQUIRE(p->learnStatus().phase == LearnPhase::analyzing);
        p.reset(); // joins the analysis thread
    }
    SECTION("started, restarted and cancelled while the audio thread writes") {
        // A buffer freed while the audio thread still copies into it is written after the free;
        // AddressSanitizer reports it only if the copy outlasts the free, and ASan frees about
        // 1 KB per microsecond while the copy writes about half that. So here one block fills the
        // whole (short) capture, every module is off so a block is mostly that copy, and Learn is
        // cancelled at a random moment soon after it starts.
        constexpr double kSilence = 0.1, kSpeech = 0.2;
        constexpr int kWholeCapture = 14400; // (0.1 + 0.2) s at 48 kHz, one block
        auto p = makeProcessor(48000.0, kWholeCapture);
        p->setLearnSecondsForTesting(kSilence, kSpeech);
        switchEverythingOff(*p);
        AudioThread audio(*p, kWholeCapture);
        juce::Random random(5);
        for (int round = 0; round < 300; ++round) {
            p->startLearn();
            AudioThread::jitter(random);
            if (round % 3 == 0) {
                p->startLearn(); // frees the first buffer while the audio thread may write
                AudioThread::jitter(random);
            }
            p->cancelLearn();
            CHECK_FALSE(p->isLearning());
        }
        p->startLearn();
        audio.waitForBlocks(2);
        audio.stop();
        p.reset();
    }
}

// ---- "Prova la tua voce": the free recording ---------------------------------------------------------

TEST_CASE("Recording keeps what processBlock heard, up to 30 s, raw", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 10.0;
    p->setClockForTesting([&now] { return now; });
    CHECK(p->recordStatus().phase == RecordPhase::idle);
    CHECK(p->recording() == nullptr);
    CHECK_FALSE(p->isRecording());
    CHECK_FALSE(p->isCapturing());

    SECTION("2 s, stopped by the user") {
        const auto input = sine(2.0);
        p->startRecording();
        CHECK(p->isRecording());
        CHECK(p->isCapturing());
        CHECK_FALSE(p->isLearning());
        CHECK(p->recordStatus().phase == RecordPhase::waitingForAudio);
        CHECK(p->recordStatus().seconds == 0.0);

        feed(*p, input, 0, input.size() / 2);
        now += 1.0;
        p->pumpLearnForTesting();
        auto status = p->recordStatus();
        CHECK(status.phase == RecordPhase::recording);
        CHECK(status.seconds == Approx(1.0).margin(1e-6));
        CHECK(status.levelDb == Approx(-9.03f).margin(0.1)); // a 0.5 sine
        CHECK(status.message.isEmpty());

        feed(*p, input, input.size() / 2, input.size());
        p->stopRecording();
        status = p->recordStatus();
        CHECK(status.phase == RecordPhase::idle);
        CHECK(status.seconds == 0.0);
        CHECK(status.levelDb == -200.0f);
        CHECK(status.message.isEmpty());
        CHECK_FALSE(p->isRecording());
        CHECK_FALSE(p->isCapturing());
        REQUIRE(p->recording() != nullptr);
        // Raw: the default preset would have changed every one of these samples.
        CHECK(p->recording()->samples.size() == 96000u);
        CHECK(p->recording()->samples == input);
        CHECK(p->recording()->sampleRate == 48000.0);
    }
    SECTION("31 s fed and no stop: the buffer is full at 30 s") {
        const auto input = sine(31.0);
        p->startRecording();
        feed(*p, input, 0, input.size());
        CHECK(p->isRecording()); // it is the timer that notices
        now += 31.0;
        p->pumpLearnForTesting();
        CHECK(p->recordStatus().phase == RecordPhase::idle);
        CHECK_FALSE(p->isCapturing());
        REQUIRE(p->recording() != nullptr);
        CHECK(p->recording()->samples.size() == 1440000u);
        CHECK(std::equal(p->recording()->samples.begin(), p->recording()->samples.end(), input.begin()));
        CHECK(p->recording()->samples.size() == static_cast<size_t>(kMaxRecordingSeconds * 48000.0));
    }
    SECTION("what was written after the buffer was full is not in it") {
        // The block that crosses 30 s is cut at the end of the buffer.
        auto input = sine(30.0);
        input.resize(input.size() + 100, 0.25f);
        p->startRecording();
        feed(*p, input, 0, input.size(), 512); // 1,440,000 is not a multiple of 512
        p->pumpLearnForTesting();
        REQUIRE(p->recording() != nullptr);
        CHECK(p->recording()->samples.size() == 1440000u);
        CHECK(std::equal(p->recording()->samples.begin(), p->recording()->samples.end(), input.begin()));
    }
    SECTION("the sample rate is the one the processor was prepared for") {
        auto q = makeProcessor(44100.0);
        q->setClockForTesting([&now] { return now; });
        q->startRecording();
        const std::vector<float> input(44100 * 2, 0.1f);
        feed(*q, input, 0, input.size());
        q->stopRecording();
        REQUIRE(q->recording() != nullptr);
        CHECK(q->recording()->sampleRate == 44100.0);
        CHECK(q->recording()->samples.size() == 88200u);
    }
}

TEST_CASE("Recording shorter than a second is not kept", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 10.0;
    p->setClockForTesting([&now] { return now; });
    p->startRecording();

    SECTION("half a second") {
        const auto input = sine(0.5);
        feed(*p, input, 0, input.size());
        p->stopRecording();
        CHECK(p->recordStatus().phase == RecordPhase::failed);
        CHECK(p->recordStatus().message == kTooShort);
        CHECK(p->recordStatus().message == "Registrazione troppo breve: almeno 1 secondo");
        CHECK(p->recording() == nullptr);
        CHECK_FALSE(p->isRecording());
        CHECK_FALSE(p->isCapturing());
        CHECK_FALSE(p->isLearnTimerRunningForTesting());
    }
    SECTION("one block under a second") {
        const auto input = sine(0.99); // 47520 samples
        feed(*p, input, 0, input.size());
        p->stopRecording();
        CHECK(p->recordStatus().phase == RecordPhase::failed);
        CHECK(p->recordStatus().message == kTooShort);
        CHECK(p->recording() == nullptr);
    }
    SECTION("exactly a second is kept") {
        const auto input = sine(1.0);
        feed(*p, input, 0, input.size());
        p->stopRecording();
        CHECK(p->recordStatus().phase == RecordPhase::idle);
        REQUIRE(p->recording() != nullptr);
        CHECK(p->recording()->samples.size() == 48000u);
    }
    SECTION("a recording kept before stays when the next one is too short") {
        const auto first = sine(2.0);
        feed(*p, first, 0, first.size());
        p->stopRecording();
        const auto kept = p->recording();
        REQUIRE(kept != nullptr);

        p->startRecording();
        const auto input = sine(0.5, 0.3f);
        feed(*p, input, 0, input.size());
        p->stopRecording();
        CHECK(p->recordStatus().phase == RecordPhase::failed);
        CHECK(p->recording() == kept);
    }
    SECTION("a new attempt clears the message") {
        p->stopRecording(); // nothing arrived
        CHECK(p->recordStatus().phase == RecordPhase::failed);
        p->startRecording();
        CHECK(p->recordStatus().phase == RecordPhase::waitingForAudio);
        CHECK(p->recordStatus().message.isEmpty());
    }
}

TEST_CASE("Recording gives up without audio and keeps what it had when audio stops", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 50.0;
    p->setClockForTesting([&now] { return now; });
    const auto reason = juce::String("Questo microfono non supporta 48 kHz");

    SECTION("no block at all for 5 s") {
        p->startRecording();
        p->setNoAudioReason(reason);
        now += 4.9;
        p->pumpLearnForTesting();
        CHECK(p->recordStatus().phase == RecordPhase::waitingForAudio);
        CHECK(p->isRecording());
        now += 0.1;
        p->pumpLearnForTesting();
        CHECK(p->recordStatus().phase == RecordPhase::failed);
        CHECK(p->recordStatus().message == learnNoAudioMessage(reason));
        CHECK(p->recordStatus().message == "Non arriva audio a fixomic Voce. Questo microfono non supporta 48 kHz.");
        CHECK(p->recording() == nullptr);
        CHECK_FALSE(p->isRecording());
        CHECK_FALSE(p->isCapturing());
        CHECK_FALSE(p->isLearnTimerRunningForTesting());

        // late audio changes nothing
        const auto input = sine(2.0);
        feed(*p, input, 0, input.size());
        p->pumpLearnForTesting();
        CHECK(p->recordStatus().phase == RecordPhase::failed);
        CHECK(p->recording() == nullptr);
    }
    SECTION("no reason known: the general message") {
        p->startRecording();
        now += 5.0;
        p->pumpLearnForTesting();
        CHECK(p->recordStatus().message == kNoAudio);
        CHECK(p->recordStatus().message == learnNoAudioMessage(""));
    }
    SECTION("a reason left from earlier is not this recording's") {
        p->setNoAudioReason("Driver non installato");
        p->startRecording(); // starts without a reason, as Learn does
        now += 5.0;
        p->pumpLearnForTesting();
        CHECK(p->recordStatus().message == kNoAudio);
    }
    SECTION("audio that stops after 2 s: the 2 s are kept") {
        const auto input = sine(2.0);
        p->startRecording();
        p->setNoAudioReason(reason);
        feed(*p, input, 0, input.size());
        now += 2.0;
        p->pumpLearnForTesting();
        CHECK(p->recordStatus().phase == RecordPhase::recording);
        now += 4.9;
        p->pumpLearnForTesting();
        CHECK(p->isRecording());
        CHECK(p->recording() == nullptr);
        now += 0.2;
        p->pumpLearnForTesting();
        CHECK(p->recordStatus().phase == RecordPhase::idle);
        CHECK(p->recordStatus().message.isEmpty());
        CHECK_FALSE(p->isCapturing());
        CHECK_FALSE(p->isLearnTimerRunningForTesting());
        REQUIRE(p->recording() != nullptr);
        CHECK(p->recording()->samples.size() == 96000u);
        CHECK(p->recording()->samples == input);
    }
    SECTION("audio that keeps coming does not time out") {
        const auto input = sine(12.0);
        p->startRecording();
        for (size_t at = 0; at < input.size(); at += 48000) {
            feed(*p, input, at, at + 48000);
            now += 1.0;
            p->pumpLearnForTesting();
        }
        CHECK(p->isRecording()); // 12 s in
        CHECK(p->recordStatus().seconds == Approx(12.0).margin(1e-6));
    }
    SECTION("audio that stops before a second: nothing is kept, and the message says no audio comes") {
        const auto input = sine(0.5);
        p->startRecording();
        p->setNoAudioReason(reason);
        feed(*p, input, 0, input.size());
        now += 0.5;
        p->pumpLearnForTesting();
        now += 5.0;
        p->pumpLearnForTesting();
        CHECK(p->recordStatus().phase == RecordPhase::failed);
        CHECK(p->recordStatus().message == learnNoAudioMessage(reason));
        CHECK(p->recording() == nullptr);
        CHECK_FALSE(p->isCapturing());
    }
    SECTION("digital silence for 2 s, then Stop: nothing is kept") {
        const std::vector<float> zeros(96000, 0.0f);
        p->startRecording();
        feed(*p, zeros, 0, zeros.size());
        now += 2.0;
        p->pumpLearnForTesting();
        CHECK(p->recordStatus().phase == RecordPhase::recording); // blocks do arrive
        p->stopRecording();
        CHECK(p->recordStatus().phase == RecordPhase::failed);
        CHECK(p->recordStatus().message == learnNoAudioMessage(""));
        CHECK(p->recording() == nullptr);
        CHECK_FALSE(p->isCapturing());
    }
    SECTION("under -120 dBFS is digital silence, over it is not") {
        const auto input = sine(2.0);
        std::vector<float> faint(input.size()), audible(input.size());
        for (size_t i = 0; i < input.size(); ++i) {
            faint[i] = 1.0e-6f * input[i] * 0.9f / 0.5f;   // peaks at -120.9 dBFS
            audible[i] = 1.0e-6f * input[i] * 1.2f / 0.5f; // peaks at -118.4 dBFS
        }
        p->startRecording();
        feed(*p, faint, 0, faint.size());
        p->stopRecording();
        CHECK(p->recordStatus().phase == RecordPhase::failed);
        CHECK(p->recordStatus().message == learnNoAudioMessage(""));
        CHECK(p->recording() == nullptr);

        p->startRecording();
        feed(*p, audible, 0, audible.size());
        p->stopRecording();
        CHECK(p->recordStatus().phase == RecordPhase::idle);
        REQUIRE(p->recording() != nullptr);
        CHECK(p->recording()->samples == audible);
    }
    SECTION("only an all-silent recording is dropped, not one that starts silent") {
        std::vector<float> input(48000, 0.0f);
        const auto voice = sine(1.0);
        input.insert(input.end(), voice.begin(), voice.end());
        p->startRecording();
        feed(*p, input, 0, input.size());
        p->stopRecording();
        CHECK(p->recordStatus().phase == RecordPhase::idle);
        REQUIRE(p->recording() != nullptr);
        CHECK(p->recording()->samples == input);
    }
    SECTION("Stop before any block arrived") {
        p->startRecording();
        p->setNoAudioReason(reason);
        p->stopRecording();
        CHECK(p->recordStatus().phase == RecordPhase::failed);
        CHECK(p->recordStatus().message == learnNoAudioMessage(reason));
        CHECK(p->recording() == nullptr);
    }
    SECTION("Stop with nothing recording does nothing") {
        p->stopRecording();
        CHECK(p->recordStatus().phase == RecordPhase::idle);
        CHECK(p->recording() == nullptr);
    }
}

TEST_CASE("Recording and Learn exclude each other", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 0.0;
    p->setClockForTesting([&now] { return now; });
    p->setMicrophone(MicKey{"mic-a", 0}, "Mic A", std::nullopt);
    const auto input = learnInput();

    SECTION("a recording cannot start while Learn captures") {
        p->startLearn();
        p->startRecording();
        CHECK_FALSE(p->isRecording());
        CHECK(p->isLearning());
        CHECK(p->isCapturing());
        CHECK(p->recordStatus().phase == RecordPhase::idle);
        // Learn has the capture, undisturbed
        feed(*p, input, 0, 48000);
        now += 1.0;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::silence);
        CHECK(p->learnStatus().progress == Approx(1.0f / 3.0f).margin(0.02));
        CHECK(p->recording() == nullptr);
        p->cancelLearn();
        CHECK_FALSE(p->isCapturing());
    }
    SECTION("nor while Learn analyses") {
        p->startLearn();
        feed(*p, input, 0, input.size());
        p->pumpLearnForTesting(false);
        REQUIRE(p->learnStatus().phase == LearnPhase::analyzing);
        p->startRecording();
        CHECK_FALSE(p->isRecording());
        CHECK(p->isCapturing());
        CHECK(p->recordStatus().phase == RecordPhase::idle);
        p->cancelLearn();
    }
    SECTION("the reason the app gave Learn is not cleared by a recording that cannot start") {
        p->startLearn();
        p->setNoAudioReason("Questo microfono non supporta 48 kHz");
        p->startRecording();
        now += kLearnAudioTimeoutSeconds;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().message == "Non arriva audio a fixomic Voce. Questo microfono non supporta 48 kHz.");
    }
    SECTION("Learn drops a recording in progress and the earlier one stays") {
        const auto first = sine(2.0);
        p->startRecording();
        feed(*p, first, 0, first.size());
        p->stopRecording();
        const auto earlier = p->recording();
        REQUIRE(earlier != nullptr);

        p->startRecording();
        feed(*p, input, 0, 48000 * 3);
        now += 3.0;
        p->pumpLearnForTesting();
        REQUIRE(p->recordStatus().phase == RecordPhase::recording);
        p->startLearn();
        CHECK_FALSE(p->isRecording());
        CHECK(p->isLearning());
        CHECK(p->isCapturing());
        CHECK(p->recordStatus().phase == RecordPhase::idle);
        CHECK(p->recording() == earlier);
        CHECK(p->learnStatus().phase == LearnPhase::waitingForAudio);

        // The audio now goes to Learn alone: a fresh buffer, nothing of the recording in it.
        feed(*p, input, 0, 48000);
        now += 1.0;
        p->pumpLearnForTesting();
        CHECK(p->learnStatus().phase == LearnPhase::silence);
        CHECK(p->learnStatus().progress == Approx(1.0f / 3.0f).margin(0.02));
        CHECK(p->recording() == earlier);
        p->cancelLearn();
        CHECK_FALSE(p->isCapturing());
        CHECK_FALSE(p->isLearnTimerRunningForTesting());
    }
    SECTION("Learn drops a recording in progress when there was none before") {
        p->startRecording();
        feed(*p, input, 0, 48000 * 2);
        p->startLearn();
        CHECK_FALSE(p->isRecording());
        CHECK(p->recording() == nullptr);
        p->cancelLearn();
        CHECK(p->recording() == nullptr);
    }
    SECTION("Learn also clears the message of a recording that failed") {
        p->startRecording();
        p->stopRecording();
        REQUIRE(p->recordStatus().phase == RecordPhase::failed);
        p->startLearn();
        CHECK(p->recordStatus().phase == RecordPhase::idle);
        CHECK(p->recordStatus().message.isEmpty());
        p->cancelLearn();
    }
    SECTION("what ends a Learn does not end a recording") {
        const auto voice = sine(2.0);
        p->startRecording();
        feed(*p, voice, 0, 48000);
        p->cancelLearn();
        p->undoLearn();
        load(*p, stateXml("", "warm-full"));
        p->setMicrophone(MicKey{"mic-b", 0}, "Mic B", std::nullopt);
        CHECK(p->isRecording());
        CHECK(p->isLearnTimerRunningForTesting());
        feed(*p, voice, 48000, voice.size());
        p->stopRecording();
        REQUIRE(p->recording() != nullptr);
        CHECK(p->recording()->samples == voice);
    }
    SECTION("startRecording during a recording starts over") {
        const auto first = sine(2.0, 0.5f, 500.0);
        const auto second = sine(1.5, 0.25f, 1000.0);
        p->startRecording();
        feed(*p, first, 0, first.size());
        now += 2.0;
        p->pumpLearnForTesting();
        REQUIRE(p->recordStatus().seconds == Approx(2.0).margin(1e-6));

        p->startRecording();
        CHECK(p->recordStatus().phase == RecordPhase::waitingForAudio);
        CHECK(p->recordStatus().seconds == 0.0);
        feed(*p, second, 0, second.size());
        p->stopRecording();
        REQUIRE(p->recording() != nullptr);
        CHECK(p->recording()->samples == second);
    }
}

TEST_CASE("A new recording replaces the previous one and the state never holds it", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 0.0;
    p->setClockForTesting([&now] { return now; });
    const auto stateWithout = saved(*p);

    const auto first = sine(1.0, 0.5f, 500.0);
    const auto second = sine(2.0, 0.25f, 1000.0);
    p->startRecording();
    feed(*p, first, 0, first.size());
    p->stopRecording();
    const auto firstKept = p->recording();
    REQUIRE(firstKept != nullptr);
    CHECK(firstKept->samples == first);

    p->startRecording();
    // the first one stays until the second is made
    CHECK(p->recording() == firstKept);
    feed(*p, second, 0, second.size());
    p->stopRecording();
    const auto secondKept = p->recording();
    REQUIRE(secondKept != nullptr);
    CHECK(secondKept != firstKept);
    CHECK(secondKept->samples == second);
    // whoever holds the first (a player) still has all of it
    CHECK(firstKept->samples == first);

    const auto stateWith = saved(*p);
    const auto xml = juce::parseXML(stateWith);
    REQUIRE(xml != nullptr);
    CHECK(xml->getChildByName("Recording") == nullptr);
    CHECK(xml->getNumChildElements() == juce::parseXML(stateWithout)->getNumChildElements());
    CHECK(stateWith.length() == stateWithout.length());
    CHECK(stateWith == stateWithout);
    // and a state load leaves it alone
    load(*p, stateWithout);
    CHECK(p->recording() == secondKept);
}

TEST_CASE("The reason Voce is inactive is kept for the window to show", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    CHECK(p->inactiveReason().isEmpty());
    p->setInactiveReason("Attiva fixomic Voce nella catena per registrare");
    CHECK(p->inactiveReason() == "Attiva fixomic Voce nella catena per registrare");
    p->startRecording(); // the processor itself does not refuse: the window does not offer it
    CHECK(p->isRecording());
    p->setInactiveReason({});
    CHECK(p->inactiveReason().isEmpty());
}

TEST_CASE("Recording does not allocate on the audio thread", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    double now = 0.0;
    p->setClockForTesting([&now] { return now; });
    p->startRecording(); // the buffer is allocated here, on this (the message) thread
    REQUIRE(p->isRecording());

    juce::AudioBuffer<float> buffer(1, 512);
    juce::MidiBuffer midi;
    juce::Random random(9);
    const auto run = [&](int n) {
        for (int i = 0; i < n; ++i) {
            buffer.setSample(0, i, 0.3f * std::sin(0.05f * static_cast<float>(i)) + 0.01f * random.nextFloat());
        }
        juce::AudioBuffer<float> view(buffer.getArrayOfWritePointers(), 1, n);
        fixomic::test::startCountingAllocations();
        p->processBlock(view, midi);
        const int allocations = fixomic::test::stopCountingAllocations();
        CHECK(allocations == 0);
    };

    for (const int n : {64, 128, 256, 1, 1, 64, 480, 512}) run(n);
    now += 1.0;
    p->pumpLearnForTesting();
    CHECK(p->recordStatus().seconds > 0.0); // it did record

    // On to the end of the buffer: 30 s is not a whole number of 512-sample blocks, so the last
    // one is cut, and the blocks after the end find the buffer full.
    for (int i = 0; i < 2815; ++i) run(512);
    p->pumpLearnForTesting();
    CHECK(p->recordStatus().phase == RecordPhase::idle);
    REQUIRE(p->recording() != nullptr);
    CHECK(p->recording()->samples.size() == 1440000u);
    // and blocks of other lengths after the recording is over
    for (const int n : {64, 512, 1}) run(n);
}

TEST_CASE("Recording is safe against the audio thread", "[voice]") {
    juce::ScopedJuceInitialiser_GUI gui;

    SECTION("destroyed while recording, once the audio thread has stopped") {
        auto p = makeProcessor(48000.0, 64);
        p->startRecording();
        AudioThread audio(*p, 64);
        audio.waitForBlocks(200);
        audio.stop();
        p->pumpLearnForTesting();
        CHECK(p->recordStatus().phase == RecordPhase::recording);
        p.reset(); // frees the capture buffer
    }
    SECTION("started, restarted, stopped and taken over by Learn while the audio thread writes") {
        // As for Learn: one block fills the whole (short) buffer, every module is off so a block is
        // mostly that copy, and the main thread acts at a random moment soon after the start. A
        // buffer freed while the copy goes on is written after the free, which AddressSanitizer
        // reports.
        constexpr double kShort = 0.3;
        constexpr int kWholeCapture = 14400; // 0.3 s at 48 kHz, one block
        auto p = makeProcessor(48000.0, kWholeCapture);
        p->setRecordingSecondsForTesting(kShort);
        p->setLearnSecondsForTesting(0.1, 0.2);
        switchEverythingOff(*p);
        AudioThread audio(*p, kWholeCapture);
        juce::Random random(5);
        for (int round = 0; round < 300; ++round) {
            p->startRecording();
            AudioThread::jitter(random);
            if (round % 3 == 0) {
                p->startRecording(); // starts over: frees the first buffer while the audio thread may write
                AudioThread::jitter(random);
            }
            switch (round % 4) {
                case 0: p->stopRecording(); break;
                case 1: p->startLearn(); break; // drops the recording
                case 2: p->pumpLearnForTesting(); p->stopRecording(); break;
                default: break;
            }
            p->cancelLearn();
            p->stopRecording();
            CHECK_FALSE(p->isCapturing());
        }
        p->startRecording();
        audio.waitForBlocks(2);
        audio.stop();
        p.reset();
    }
}
