#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>
#include <atomic>
#include <chrono>
#include <limits>
#include <thread>

#include "dsp/AecStage.h"
#include "dsp/Meter.h"
#include "dsp/PluginChain.h"
#include "dsp/ProcessingGraph.h"
#include "support/AllocCounter.h"
#include "support/FpState.h"
#include "support/TestPlugin.h"

using fixomic::AecStage;
using fixomic::Meter;
using fixomic::PluginChain;
using fixomic::ProcessingGraph;
using fixomic::test::TestPlugin;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kBlock = 128;

// Owns a prepared AEC stage + chain (one gain-2 plugin) + graph.
struct Rig {
    AecStage aec;
    PluginChain chain;
    ProcessingGraph graph{aec, chain};

    explicit Rig(bool withGainPlugin = true) {
        aec.prepare(kSampleRate, kBlock);
        chain.prepare(kSampleRate, kBlock);
        if (withGainPlugin) chain.add(std::make_unique<TestPlugin>("x2", 2.0f));
        graph.prepare(kSampleRate, kBlock);
    }

    // Feeds mic/ref through the graph in blocks of `block`; returns the two output channels.
    void run(const std::vector<float>& mic, const std::vector<float>* ref, std::vector<float>& outL,
             std::vector<float>& outR, int block = kBlock) {
        outL.assign(mic.size(), 0.0f);
        outR.assign(mic.size(), 0.0f);
        for (size_t pos = 0; pos < mic.size(); pos += static_cast<size_t>(block)) {
            const int n = static_cast<int>(std::min<size_t>(static_cast<size_t>(block), mic.size() - pos));
            graph.process(mic.data() + pos, ref != nullptr ? ref->data() + pos : nullptr, outL.data() + pos,
                          outR.data() + pos, n);
        }
    }
};

std::vector<float> ramp(size_t n) {
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = 0.001f * static_cast<float>(i % 400) - 0.2f;
    return v;
}

} // namespace

TEST_CASE("Meter starts at the floor and tracks the block peak", "[meter]") {
    Meter m;
    m.prepare(kSampleRate);
    REQUIRE(m.peakDb() <= -100.0f);

    std::vector<float> block(kBlock, 0.0f);
    block[10] = -0.5f;
    m.push(block.data(), kBlock);
    REQUIRE(m.peakDb() == Catch::Approx(-6.02f).margin(0.05f));

    block[10] = 1.0f;
    m.push(block.data(), kBlock);
    REQUIRE(m.peakDb() == Catch::Approx(0.0f).margin(0.01f));
}

TEST_CASE("Meter decays at 20 dB per second and never goes below -100 dB", "[meter]") {
    Meter m;
    m.prepare(kSampleRate);
    std::vector<float> loud(kBlock, 1.0f);
    m.push(loud.data(), kBlock);

    const std::vector<float> silence(kBlock, 0.0f);
    const int blocksPerHalfSecond = static_cast<int>(0.5 * kSampleRate / kBlock);
    for (int i = 0; i < blocksPerHalfSecond; ++i) m.push(silence.data(), kBlock);
    // 0 dB peak, then 0.5 s of silence (the pushing block itself decays too, hence the margin).
    REQUIRE(m.peakDb() == Catch::Approx(-10.0f).margin(0.3f));

    for (int i = 0; i < 100 * 375; ++i) m.push(silence.data(), kBlock);
    REQUIRE(m.peakDb() == -100.0f);
}

TEST_CASE("Meter holds a peak louder than the decayed level", "[meter]") {
    Meter m;
    m.prepare(kSampleRate);
    std::vector<float> loud(kBlock, 0.8f), quiet(kBlock, 0.1f);
    m.push(loud.data(), kBlock);
    m.push(quiet.data(), kBlock);   // decay over one block is ~0.05 dB: 0.8 stays on top
    REQUIRE(m.peakDb() > -2.0f);
}

TEST_CASE("Meter counts the blocks that reach -1 dBFS", "[meter]") {
    Meter m;
    m.prepare(kSampleRate);
    REQUIRE(m.clippedBlocks() == 0);

    std::vector<float> block(kBlock, 0.0f);
    block[3] = 0.88f;   // -1.1 dBFS: loud, not clipping
    m.push(block.data(), kBlock);
    REQUIRE(m.clippedBlocks() == 0);

    block[3] = -0.9f;   // -0.9 dBFS
    m.push(block.data(), kBlock);
    block[3] = 1.0f;
    m.push(block.data(), kBlock);
    REQUIRE(m.clippedBlocks() == 2);

    // The decayed peak of an earlier block does not count again.
    const std::vector<float> silence(kBlock, 0.0f);
    m.push(silence.data(), kBlock);
    REQUIRE(m.clippedBlocks() == 2);
    REQUIRE(Meter::kClipDb == -1.0f);
}

TEST_CASE("ProcessingGraph counts input clipping on the raw mic, also under bypass", "[graph][meter]") {
    Rig rig;
    std::vector<float> mic(4 * kBlock, 0.0f);
    mic[5] = 1.0f;
    mic[kBlock + 5] = 0.95f;
    std::vector<float> l, r;
    rig.run(mic, nullptr, l, r);
    REQUIRE(rig.graph.inputMeter.clippedBlocks() == 2);

    rig.graph.setBypass(true);
    rig.run(mic, nullptr, l, r);
    REQUIRE(rig.graph.inputMeter.clippedBlocks() == 4);
}

TEST_CASE("ProcessingGraph bypass copies mic to both channels and skips the chain", "[graph]") {
    Rig rig;
    rig.graph.setBypass(true);
    const auto mic = ramp(4 * kBlock);
    std::vector<float> l, r;
    rig.run(mic, nullptr, l, r);
    REQUIRE(l == mic);
    REQUIRE(r == mic);
    REQUIRE_FALSE(rig.graph.aecActive());
}

TEST_CASE("ProcessingGraph bypass skips the AEC even with a reference", "[graph]") {
    Rig rig;
    rig.graph.setAecEnabled(true);
    rig.graph.setBypass(true);
    const auto mic = ramp(4 * kBlock);
    const std::vector<float> ref(mic.size(), 0.1f);
    std::vector<float> l, r;
    rig.run(mic, &ref, l, r);
    REQUIRE(l == mic);
    REQUIRE(r == mic);
    REQUIRE_FALSE(rig.graph.aecActive());
}

TEST_CASE("ProcessingGraph outputs silence when the mic is absent", "[graph]") {
    Rig rig;
    rig.graph.setMicPresent(false);
    std::vector<float> l, r;
    // The mic pointer must not even be read: pass nullptr.
    l.assign(kBlock, 1.0f);
    r.assign(kBlock, 1.0f);
    rig.graph.process(nullptr, nullptr, l.data(), r.data(), kBlock);
    REQUIRE(std::all_of(l.begin(), l.end(), [](float v) { return v == 0.0f; }));
    REQUIRE(std::all_of(r.begin(), r.end(), [](float v) { return v == 0.0f; }));
    REQUIRE(rig.graph.outputMeter.peakDb() <= -100.0f);
    REQUIRE_FALSE(rig.graph.aecActive());
}

TEST_CASE("ProcessingGraph without a reference tap leaves the AEC inactive and adds no delay", "[graph]") {
    Rig rig;
    rig.graph.setAecEnabled(true);
    const auto mic = ramp(5 * kBlock);
    std::vector<float> l, r;
    rig.run(mic, nullptr, l, r);
    REQUIRE_FALSE(rig.graph.aecActive());
    for (size_t i = 0; i < mic.size(); ++i) {
        REQUIRE(l[i] == 2.0f * mic[i]);
        REQUIRE(r[i] == 2.0f * mic[i]);
    }
}

TEST_CASE("ProcessingGraph with AEC disabled ignores the reference", "[graph]") {
    Rig rig;
    const auto mic = ramp(3 * kBlock);
    const std::vector<float> ref(mic.size(), 0.1f);
    std::vector<float> l, r;
    rig.run(mic, &ref, l, r);
    REQUIRE_FALSE(rig.graph.aecActive());
    for (size_t i = 0; i < mic.size(); ++i) REQUIRE(l[i] == 2.0f * mic[i]);
}

TEST_CASE("ProcessingGraph with AEC and a reference delays the mic by the AEC latency", "[graph]") {
    Rig rig(false);   // empty chain: pure AEC delay
    rig.graph.setAecEnabled(true);
    const int total = rig.aec.latencySamples();
    REQUIRE(total > 0);

    std::vector<float> mic(4800, 0.0f);
    const std::vector<float> ref(4800, 0.0f);
    mic[0] = 1.0f;
    std::vector<float> l, r;
    rig.run(mic, &ref, l, r);
    REQUIRE(rig.graph.aecActive());

    size_t peak = 0;
    for (size_t i = 0; i < l.size(); ++i)
        if (std::abs(l[i]) > std::abs(l[peak])) peak = i;
    INFO("peak at " << peak << ", AEC latency " << total);
    REQUIRE(peak >= static_cast<size_t>(total - 8));
    REQUIRE(peak <= static_cast<size_t>(total + 8));
    REQUIRE(std::abs(l[peak]) >= 0.1f);
    REQUIRE(l == r);
}

TEST_CASE("ProcessingGraph runs the chain after the AEC", "[graph]") {
    Rig rig;   // chain: gain 2
    rig.graph.setAecEnabled(true);
    const int total = rig.aec.latencySamples();

    std::vector<float> mic(4800, 0.0f);
    const std::vector<float> ref(4800, 0.0f);
    mic[0] = 0.4f;   // doubled by the chain, it stays below the output's +-1 limit
    std::vector<float> l, r;
    rig.run(mic, &ref, l, r);

    size_t peak = 0;
    for (size_t i = 0; i < l.size(); ++i)
        if (std::abs(l[i]) > std::abs(l[peak])) peak = i;
    REQUIRE(peak >= static_cast<size_t>(total - 8));
    REQUIRE(peak <= static_cast<size_t>(total + 8));
    // The AEC output of the impulse is attenuated by the APM; the chain must double whatever the
    // AEC alone produces.
    Rig aecOnly(false);
    aecOnly.graph.setAecEnabled(true);
    std::vector<float> l2, r2;
    aecOnly.run(mic, &ref, l2, r2);
    for (size_t i = 0; i < l.size(); ++i) REQUIRE(l[i] == Catch::Approx(2.0f * l2[i]).margin(1e-6));
}

TEST_CASE("ProcessingGraph meters follow input and output", "[graph]") {
    Rig rig;
    std::vector<float> mic(kBlock, 0.25f), l(kBlock), r(kBlock);
    rig.graph.process(mic.data(), nullptr, l.data(), r.data(), kBlock);
    REQUIRE(rig.graph.inputMeter.peakDb() == Catch::Approx(-12.04f).margin(0.05f));
    REQUIRE(rig.graph.outputMeter.peakDb() == Catch::Approx(-6.02f).margin(0.05f));
}

TEST_CASE("ProcessingGraph handles blocks longer than maxBlockSize and n == 0", "[graph]") {
    Rig rig;
    const auto mic = ramp(3 * kBlock + 17);
    std::vector<float> l, r;
    rig.run(mic, nullptr, l, r, static_cast<int>(mic.size()));
    for (size_t i = 0; i < mic.size(); ++i) {
        REQUIRE(l[i] == 2.0f * mic[i]);
        REQUIRE(r[i] == 2.0f * mic[i]);
    }
    rig.graph.process(mic.data(), nullptr, l.data(), r.data(), 0);   // must not crash
}

TEST_CASE("ProcessingGraph process may run in place on the left output", "[graph]") {
    Rig rig;
    const auto mic = ramp(kBlock);
    std::vector<float> l = mic, r(kBlock);
    rig.graph.process(l.data(), nullptr, l.data(), r.data(), kBlock);
    for (size_t i = 0; i < mic.size(); ++i) {
        REQUIRE(l[i] == 2.0f * mic[i]);
        REQUIRE(r[i] == 2.0f * mic[i]);
    }
}

TEST_CASE("ProcessingGraph process never allocates", "[graph][alloc]") {
    Rig rig;
    rig.graph.setAecEnabled(true);
    std::vector<float> mic(kBlock, 0.1f), ref(kBlock, 0.2f), l(kBlock), r(kBlock);
    std::vector<float> longMic(3 * kBlock + 17, 0.1f), longRef(3 * kBlock + 17, 0.2f), ll(longMic.size()),
        lr(longMic.size());
    // One warm-up block of each kind, then count.
    rig.graph.process(mic.data(), ref.data(), l.data(), r.data(), kBlock);

    fixomic::test::startCountingAllocations();
    for (int i = 0; i < 20; ++i) rig.graph.process(mic.data(), ref.data(), l.data(), r.data(), kBlock);
    rig.graph.process(longMic.data(), longRef.data(), ll.data(), lr.data(), static_cast<int>(longMic.size()));
    rig.graph.process(mic.data(), nullptr, l.data(), r.data(), kBlock);   // AEC toggles inactive
    rig.graph.setBypass(true);
    rig.graph.process(mic.data(), ref.data(), l.data(), r.data(), kBlock);
    rig.graph.setBypass(false);
    rig.graph.setMicPresent(false);
    rig.graph.process(mic.data(), ref.data(), l.data(), r.data(), kBlock);
    REQUIRE(fixomic::test::stopCountingAllocations() == 0);
}

TEST_CASE("ProcessingGraph before prepare passes the mic through", "[graph]") {
    AecStage aec;
    PluginChain chain;
    ProcessingGraph graph(aec, chain);
    const auto mic = ramp(kBlock);
    std::vector<float> l(kBlock), r(kBlock);
    graph.process(mic.data(), nullptr, l.data(), r.data(), kBlock);
    REQUIRE(l == mic);
    REQUIRE(r == mic);
}

namespace {

constexpr int kMute = 14400;   // 300 ms at 48 kHz
constexpr int kFade = 960;     // 20 ms

// Startup-muted output of a constant mic through an empty chain (unity), fed in `block`s.
std::vector<float> startupMuted(int block, float level = 0.5f) {
    Rig rig(false);
    rig.graph.armStartupMute(kMute, kFade);
    const std::vector<float> mic(static_cast<size_t>(kMute + kFade + 2000), level);
    std::vector<float> l, r;
    rig.run(mic, nullptr, l, r, block);
    REQUIRE(l == r);
    return l;
}

void requireStartupShape(const std::vector<float>& out, float level) {
    for (int i = 0; i < kMute; ++i) {
        INFO("sample " << i);
        REQUIRE(out[static_cast<size_t>(i)] == 0.0f);
    }
    for (int k = 0; k < kFade; ++k) {
        INFO("fade sample " << k);
        REQUIRE(out[static_cast<size_t>(kMute + k)]
                == Catch::Approx(level * static_cast<float>(k) / kFade).margin(1e-6));
    }
    for (size_t i = kMute + kFade; i < out.size(); ++i) {
        INFO("sample " << i);
        REQUIRE(out[i] == level);
    }
}

} // namespace

TEST_CASE("ProcessingGraph startup mute: silence, then a linear fade-in, then unity", "[graph]") {
    requireStartupShape(startupMuted(kBlock), 0.5f);
}

TEST_CASE("ProcessingGraph startup mute works across odd and oversized block boundaries", "[graph]") {
    requireStartupShape(startupMuted(77), 0.5f);
    requireStartupShape(startupMuted(4096), 0.5f);   // longer than maxBlockSize: chunked
    requireStartupShape(startupMuted(1), 0.5f);
}

TEST_CASE("ProcessingGraph startup mute also covers bypass and is re-armable", "[graph]") {
    Rig rig(false);
    rig.graph.setBypass(true);
    rig.graph.armStartupMute(kMute, kFade);
    const std::vector<float> mic(static_cast<size_t>(kMute + kFade + 500), -0.25f);
    std::vector<float> l, r;
    rig.run(mic, nullptr, l, r);
    requireStartupShape(l, -0.25f);
    requireStartupShape(r, -0.25f);

    // Armed again (next openIO): starts over.
    rig.graph.armStartupMute(kMute, kFade);
    rig.run(mic, nullptr, l, r);
    requireStartupShape(l, -0.25f);

    // Not armed: no mute at all.
    Rig plain(false);
    plain.run(mic, nullptr, l, r);
    REQUIRE(l == mic);
}

TEST_CASE("ProcessingGraph startup mute keeps the output meter silent while muted", "[graph]") {
    Rig rig(false);
    rig.graph.armStartupMute(kMute, kFade);
    const std::vector<float> mic(static_cast<size_t>(kMute / 2), 0.9f);
    std::vector<float> l, r;
    rig.run(mic, nullptr, l, r);
    REQUIRE(rig.graph.outputMeter.peakDb() <= -100.0f);
    REQUIRE(rig.graph.inputMeter.peakDb() > -1.0f);
}

TEST_CASE("ProcessingGraph startup mute never allocates", "[graph][alloc]") {
    Rig rig;
    rig.graph.setAecEnabled(true);
    std::vector<float> mic(kBlock, 0.1f), ref(kBlock, 0.2f), l(kBlock), r(kBlock);
    rig.graph.process(mic.data(), ref.data(), l.data(), r.data(), kBlock);   // warm-up

    fixomic::test::startCountingAllocations();
    rig.graph.armStartupMute(kMute, kFade);
    for (int i = 0; i < (kMute + kFade) / kBlock + 20; ++i)
        rig.graph.process(mic.data(), ref.data(), l.data(), r.data(), kBlock);
    REQUIRE(fixomic::test::stopCountingAllocations() == 0);
    REQUIRE(l[0] != 0.0f);   // past the fade by now
}

TEST_CASE("ProcessingGraph under global bypass still serves a VST3 parameter flush request", "[graph]") {
    Rig rig(false);
    auto vst3 = std::make_unique<TestPlugin>("vst3");
    vst3->pretendVst3();
    rig.chain.add(std::move(vst3));
    rig.graph.setBypass(true);

    std::atomic<bool> stop{false};
    std::thread audio([&] {
        std::vector<float> mic(kBlock, 0.1f), outL(kBlock), outR(kBlock);
        while (!stop) {
            rig.graph.process(mic.data(), nullptr, outL.data(), outR.data(), kBlock);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    const int before = TestPlugin::zeroLengthBlocks.load();
    const bool acknowledged = rig.chain.flushPluginParametersOnAudioThread(500);
    stop = true;
    audio.join();
    REQUIRE(acknowledged);
    REQUIRE(TestPlugin::zeroLengthBlocks.load() == before + 1);
}

// ---- final review fixes -------------------------------------------------------------------------

TEST_CASE("ProcessingGraph processes with denormals flushed to zero and restores the caller's mode",
          "[graph][denormals]") {
    using fixomic::test::denormalResultFlushed;
    using fixomic::test::flushToZeroFlagSet;
    Rig rig(false);
    auto probe = std::make_unique<TestPlugin>("probe");
    int calls = 0;
    bool flushedInside = false, flagInside = false;
    probe->onProcess = [&](juce::AudioBuffer<float>&) {
        ++calls;
        flushedInside = denormalResultFlushed();
        flagInside = flushToZeroFlagSet();
    };
    rig.chain.add(std::move(probe));
    rig.graph.setAecEnabled(true);

    REQUIRE_FALSE(denormalResultFlushed());   // the test thread keeps IEEE denormals
    std::vector<float> mic(kBlock, 0.1f), ref(kBlock, 0.1f), l(kBlock), r(kBlock);
    for (const float* reference : {static_cast<const float*>(nullptr), static_cast<const float*>(ref.data())}) {
        calls = 0;
        flushedInside = flagInside = false;
        rig.graph.process(mic.data(), reference, l.data(), r.data(), kBlock);
        REQUIRE(calls == 1);
        REQUIRE(flushedInside);
#if defined(__aarch64__) || defined(__x86_64__)
        REQUIRE(flagInside);   // FPCR.FZ / MXCSR FTZ+DAZ, as the CPU reports it
#endif
        REQUIRE_FALSE(denormalResultFlushed());   // restored on the way out
        REQUIRE_FALSE(flushToZeroFlagSet());
    }
}

TEST_CASE("ProcessingGraph output is finite and within +-1 whatever the chain emits", "[graph]") {
    constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
    constexpr float kInf = std::numeric_limits<float>::infinity();
    Rig rig(false);
    auto wild = std::make_unique<TestPlugin>("wild");
    wild->onProcess = [=](juce::AudioBuffer<float>& b) {
        constexpr float pattern[] = {kNaN, kInf, -kInf, 3.5f, -2.0f, 0.25f};
        for (int c = 0; c < b.getNumChannels(); ++c) {
            float* x = b.getWritePointer(c);
            for (int i = 0; i < b.getNumSamples(); ++i) x[i] = pattern[i % 6];
        }
    };
    rig.chain.add(std::move(wild));

    for (const bool aec : {false, true}) {
        rig.graph.setAecEnabled(aec);
        const std::vector<float> mic(4 * kBlock, 0.1f), ref(4 * kBlock, 0.0f);
        std::vector<float> l, r;
        rig.run(mic, &ref, l, r, 77);   // odd blocks: the pattern restarts in every block
        for (const auto* out : {&l, &r}) {
            for (const float s : *out) {
                REQUIRE(std::isfinite(s));
                REQUIRE(std::abs(s) <= 1.0f);
            }
        }
        // Block of 77 samples: NaN and +-inf become 0, out-of-range samples are clamped, the rest kept.
        REQUIRE(l[0] == 0.0f);
        REQUIRE(l[1] == 0.0f);
        REQUIRE(l[2] == 0.0f);
        REQUIRE(l[3] == 1.0f);
        REQUIRE(l[4] == -1.0f);
        REQUIRE(l[5] == 0.25f);
        REQUIRE(l == r);
        REQUIRE(std::isfinite(rig.graph.outputMeter.peakDb()));
        REQUIRE(rig.graph.outputMeter.peakDb() <= 0.0f);
    }
}

TEST_CASE("ProcessingGraph sanitising the output never allocates", "[graph][alloc]") {
    Rig rig(false);
    auto wild = std::make_unique<TestPlugin>("wild");
    wild->onProcess = [](juce::AudioBuffer<float>& b) {
        b.setSample(0, 0, std::numeric_limits<float>::infinity());
    };
    rig.chain.add(std::move(wild));
    std::vector<float> mic(kBlock, 0.1f), l(kBlock), r(kBlock);
    rig.graph.process(mic.data(), nullptr, l.data(), r.data(), kBlock);   // warm-up
    fixomic::test::startCountingAllocations();
    for (int i = 0; i < 10; ++i) rig.graph.process(mic.data(), nullptr, l.data(), r.data(), kBlock);
    REQUIRE(fixomic::test::stopCountingAllocations() == 0);
    REQUIRE(l[0] == 0.0f);
}

namespace {

// 1 kHz at -6 dBFS: passes the APM's high-pass filter, and with a silent reference the AEC3 leaves it
// almost untouched.
std::vector<float> tone(size_t n) {
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 1000.0 * static_cast<double>(i) / kSampleRate));
    return v;
}

float maxAbs(const std::vector<float>& v, size_t from = 0, size_t to = SIZE_MAX) {
    float peak = 0.0f;
    for (size_t i = from; i < std::min(to, v.size()); ++i) peak = std::max(peak, std::abs(v[i]));
    return peak;
}

} // namespace

TEST_CASE("ProcessingGraph mutes the AEC's stale audio when it resumes", "[graph][aec]") {
    Rig rig(false);   // empty chain: the output is the AEC's
    rig.graph.setAecEnabled(true);
    const int latency = rig.aec.latencySamples();
    REQUIRE(latency > 0);
    const auto speech = tone(4800);
    const std::vector<float> silence(4800, 0.0f), ref(4800, 0.0f);
    std::vector<float> l, r;
    rig.run(speech, &ref, l, r);   // the AEC's FIFOs and the APM now hold the tone
    REQUIRE(maxAbs(l, static_cast<size_t>(latency) + 480) > 0.1f);

    // Paused, then resumed on silence: anything that comes out is audio from before the pause.
    SECTION("after a global bypass") {
        rig.graph.setBypass(true);
        rig.run(silence, &ref, l, r);
        rig.graph.setBypass(false);
    }
    SECTION("after the AEC was switched off") {
        rig.graph.setAecEnabled(false);
        rig.run(silence, &ref, l, r);
        rig.graph.setAecEnabled(true);
    }
    SECTION("after a block without the microphone") {
        rig.graph.setMicPresent(false);
        rig.run(silence, &ref, l, r);
        rig.graph.setMicPresent(true);
    }
    SECTION("after blocks without a reference") {
        rig.run(silence, nullptr, l, r);
    }
    rig.run(silence, &ref, l, r);
    REQUIRE(rig.graph.aecActive());
    // The AEC's latency plus one frame (its filters' tail) is silent; the fade-in that follows lets
    // through only the very end of that tail, far below hearing.
    const size_t muted = static_cast<size_t>(latency + 480);
    INFO("stale audio after resume, AEC latency " << latency);
    REQUIRE(maxAbs(l, 0, muted) == 0.0f);
    REQUIRE(maxAbs(l) < 1.0e-4f);   // -80 dBFS
    REQUIRE(l == r);

    // New audio comes through again once the muted stretch and the fade-in are over.
    rig.run(speech, &ref, l, r);
    REQUIRE(maxAbs(l, static_cast<size_t>(latency) + ProcessingGraph::kResumeFadeSamples + 480) > 0.1f);
}

TEST_CASE("ProcessingGraph does not mute the AEC's first activation or a steady run", "[graph][aec]") {
    Rig rig(false);
    rig.graph.setAecEnabled(true);
    const auto speech = tone(9600);
    const std::vector<float> ref(9600, 0.0f);
    std::vector<float> continuous, l, r;
    rig.run(speech, &ref, continuous, r);

    // The same signal fed again with no pause: no muted stretch at the seam.
    Rig again(false);
    again.graph.setAecEnabled(true);
    const std::vector<float> first(speech.begin(), speech.begin() + 4800), second(speech.begin() + 4800, speech.end());
    std::vector<float> l1, l2;
    again.run(first, &ref, l1, r);
    again.run(second, &ref, l2, r);
    l1.insert(l1.end(), l2.begin(), l2.end());
    REQUIRE(l1 == continuous);
}

// ---- preview mute -------------------------------------------------------------------------------

namespace {

constexpr int kPreviewFade = ProcessingGraph::kPreviewMuteFadeSamples;

// Gain of sample k while the preview mute falls from unity (0 from sample kPreviewFade - 1 on), and
// while it rises from 0 (unity from sample kPreviewFade - 1 on).
float fallingGain(int k) {
    return static_cast<float>(std::max(kPreviewFade - k - 1, 0)) / static_cast<float>(kPreviewFade);
}
float risingGain(int k) {
    return static_cast<float>(std::min(k + 1, kPreviewFade)) / static_cast<float>(kPreviewFade);
}

// A constant mic at unity or muted through the preview mute: the fall, the silence, the meter after
// it, and the rise. `chainSeen` (may be null) counts the samples the chain processed.
void requirePreviewFade(Rig& rig, float level, const int* chainSeen) {
    const std::vector<float> mic(8 * kBlock, level);
    std::vector<float> l, r;

    rig.run(mic, nullptr, l, r);   // unmuted: the mic passes unchanged
    REQUIRE(l == mic);
    REQUIRE(r == mic);
    REQUIRE_FALSE(rig.graph.previewMuted());

    rig.graph.setPreviewMute(true);
    const int seenBefore = chainSeen != nullptr ? *chainSeen : 0;
    rig.run(mic, nullptr, l, r);
    for (size_t k = 0; k < mic.size(); ++k) {
        INFO("muted sample " << k);
        REQUIRE(l[k] == Catch::Approx(level * fallingGain(static_cast<int>(k))).margin(1e-6));
        REQUIRE(r[k] == l[k]);
    }
    REQUIRE(rig.graph.previewMuted());
    if (chainSeen != nullptr) REQUIRE(*chainSeen - seenBefore == static_cast<int>(mic.size()));

    // Six seconds of silence: the output meter falls from the mic's -6 dB to its floor (about 4.7 s).
    rig.run(std::vector<float>(6 * 48000, level), nullptr, l, r);
    REQUIRE(rig.graph.outputMeter.peakDb() <= -100.0f);
    REQUIRE(rig.graph.previewMuted());

    rig.graph.setPreviewMute(false);
    rig.run(mic, nullptr, l, r);
    for (size_t k = 0; k < mic.size(); ++k) {
        INFO("rising sample " << k);
        REQUIRE(l[k] == Catch::Approx(level * risingGain(static_cast<int>(k))).margin(1e-6));
        REQUIRE(r[k] == l[k]);
    }
    REQUIRE_FALSE(rig.graph.previewMuted());
}

} // namespace

TEST_CASE("Preview mute fades the graph's output to silence and back", "[graph][preview]") {
    REQUIRE(kPreviewFade == 480);   // 10 ms at 48 kHz
    Rig rig(false);
    int chainSeen = 0;
    auto probe = std::make_unique<TestPlugin>("probe");
    probe->onProcess = [&](juce::AudioBuffer<float>& b) { chainSeen += b.getNumSamples(); };
    rig.chain.add(std::move(probe));

    SECTION("through the chain, which keeps processing the mic") {
        requirePreviewFade(rig, 0.5f, &chainSeen);
    }
    SECTION("bypassed") {
        rig.graph.setBypass(true);
        requirePreviewFade(rig, 0.5f, nullptr);
    }
}

TEST_CASE("Preview mute leaves the AEC and the chain running underneath", "[graph][preview][aec]") {
    constexpr int kMutedSamples = 2048;   // 16 blocks: the fall, the hold, then the rise
    const auto input = tone(8192);
    const std::vector<float> ref(input.size(), 0.0f);

    // Control: the same AEC and chain, never muted.
    Rig control(false);
    control.graph.setAecEnabled(true);
    std::vector<float> expected, unused;
    control.run(input, &ref, expected, unused);

    Rig muted(false);
    int chainSeen = 0;
    auto probe = std::make_unique<TestPlugin>("probe");
    probe->onProcess = [&](juce::AudioBuffer<float>& b) { chainSeen += b.getNumSamples(); };
    muted.chain.add(std::move(probe));
    muted.graph.setAecEnabled(true);
    muted.graph.setPreviewMute(true);
    const std::vector<float> micMuted(input.begin(), input.begin() + kMutedSamples);
    const std::vector<float> refMuted(ref.begin(), ref.begin() + kMutedSamples);
    std::vector<float> l, r, l2, r2;
    muted.run(micMuted, &refMuted, l, r);
    REQUIRE(muted.graph.aecActive());   // the AEC runs under the mute
    REQUIRE(chainSeen == kMutedSamples);

    muted.graph.setPreviewMute(false);
    const std::vector<float> micRising(input.begin() + kMutedSamples, input.end());
    const std::vector<float> refRising(ref.begin() + kMutedSamples, ref.end());
    muted.run(micRising, &refRising, l2, r2);
    l.insert(l.end(), l2.begin(), l2.end());
    r.insert(r.end(), r2.begin(), r2.end());
    REQUIRE(chainSeen == static_cast<int>(input.size()));

    for (size_t k = kPreviewFade; k < static_cast<size_t>(kMutedSamples); ++k) REQUIRE(l[k] == 0.0f);
    REQUIRE(r == l);
    // Once the rise is over, the output is the control's bit for bit: the AEC and the chain never paused.
    for (size_t k = kMutedSamples + kPreviewFade; k < input.size(); ++k) REQUIRE(l[k] == expected[k]);
}

TEST_CASE("Preview mute ramp continues from its current gain when it flips mid-ramp", "[graph][preview]") {
    constexpr int kFlip = 240;   // half of the fall
    Rig rig(false);
    const std::vector<float> mic(1024, 0.5f);
    std::vector<float> l, r, l2, r2;

    rig.graph.setPreviewMute(true);
    rig.run(std::vector<float>(mic.begin(), mic.begin() + kFlip), nullptr, l, r);
    REQUIRE_FALSE(rig.graph.previewMuted());   // half way down: not silent yet
    rig.graph.setPreviewMute(false);
    rig.run(std::vector<float>(mic.begin() + kFlip, mic.end()), nullptr, l2, r2);
    l.insert(l.end(), l2.begin(), l2.end());
    REQUIRE_FALSE(rig.graph.previewMuted());

    // Falls to the flip level (240 / 480), then rises from it one step per sample: no jump at the flip.
    for (int k = 0; k < static_cast<int>(mic.size()); ++k) {
        INFO("sample " << k);
        const int level = k < kFlip ? kPreviewFade - (k + 1) : k + 1;
        const float gain = static_cast<float>(std::min(level, kPreviewFade)) / static_cast<float>(kPreviewFade);
        REQUIRE(l[static_cast<size_t>(k)] == Catch::Approx(0.5f * gain).margin(1e-6));
    }
    for (size_t k = 1; k < l.size(); ++k)
        REQUIRE(std::abs(l[k] - l[k - 1]) <= 0.5f / kPreviewFade * 1.001f);
}

TEST_CASE("Preview mute also runs through the mic-absent and not-prepared branches", "[graph][preview]") {
    SECTION("mic absent: the fall still runs, so the mic comes back already silent") {
        Rig rig(false);
        rig.graph.setPreviewMute(true);
        rig.graph.setMicPresent(false);
        std::vector<float> l(kBlock, 1.0f), r(kBlock, 1.0f);
        for (int i = 0; i < 4; ++i) rig.graph.process(nullptr, nullptr, l.data(), r.data(), kBlock);
        REQUIRE(rig.graph.previewMuted());

        rig.graph.setMicPresent(true);
        const std::vector<float> mic(kBlock, 0.5f);
        rig.graph.process(mic.data(), nullptr, l.data(), r.data(), kBlock);
        REQUIRE(std::all_of(l.begin(), l.end(), [](float v) { return v == 0.0f; }));
        REQUIRE(std::all_of(r.begin(), r.end(), [](float v) { return v == 0.0f; }));
    }
    SECTION("not prepared: the mic passes through, faded") {
        fixomic::AecStage aec;
        PluginChain chain;
        ProcessingGraph graph(aec, chain);
        graph.setPreviewMute(true);
        const std::vector<float> mic(4 * kBlock, 0.5f);
        std::vector<float> l(mic.size()), r(mic.size());
        for (size_t pos = 0; pos < mic.size(); pos += kBlock)
            graph.process(mic.data() + pos, nullptr, l.data() + pos, r.data() + pos, kBlock);
        for (int k = 0; k < static_cast<int>(mic.size()); ++k) {
            INFO("sample " << k);
            REQUIRE(l[static_cast<size_t>(k)] == Catch::Approx(0.5f * fallingGain(k)).margin(1e-6));
            REQUIRE(r[static_cast<size_t>(k)] == l[static_cast<size_t>(k)]);
        }
        REQUIRE(graph.previewMuted());
    }
}

TEST_CASE("Preview mute never allocates", "[graph][preview][alloc]") {
    Rig rig;
    rig.graph.setAecEnabled(true);
    std::vector<float> mic(kBlock, 0.1f), ref(kBlock, 0.2f), l(kBlock), r(kBlock);
    rig.graph.process(mic.data(), ref.data(), l.data(), r.data(), kBlock);   // warm-up

    fixomic::test::startCountingAllocations();
    rig.graph.setPreviewMute(true);
    for (int i = 0; i < 10; ++i) rig.graph.process(mic.data(), ref.data(), l.data(), r.data(), kBlock);
    const bool muted = rig.graph.previewMuted();   // 1280 samples: the fall is over
    rig.graph.setPreviewMute(false);
    for (int i = 0; i < 10; ++i) rig.graph.process(mic.data(), ref.data(), l.data(), r.data(), kBlock);
    REQUIRE(fixomic::test::stopCountingAllocations() == 0);
    REQUIRE(muted);
    REQUIRE(l[kBlock - 1] != 0.0f);
}
