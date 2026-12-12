#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <vector>

#include "support/AllocCounter.h"
#include "support/VoiceSignals.h"
#include "voice/PreviewPlayer.h"
#include "voice/VoiceCore.h"
#include "voice/VoiceProcessor.h"

using Catch::Approx;
using namespace fixomic::voice;

namespace {

constexpr int kRate = 48000;
constexpr int kFade = PreviewPlayer::kFadeSamples;
constexpr int kSilence = PreviewPlayer::kStartSilenceSamples;

std::unique_ptr<VoiceProcessor> makeProcessor() {
    auto p = std::make_unique<VoiceProcessor>();
    p->setPlayConfigDetails(1, 1, kRate, 480);
    p->prepareToPlay(kRate, 480);
    return p;
}

std::shared_ptr<const Recording> makeRecording(std::vector<float> samples, double sampleRate = kRate) {
    auto recording = std::make_shared<Recording>();
    recording->samples = std::move(samples);
    recording->sampleRate = sampleRate;
    return recording;
}

std::vector<float> dc(int n, float value) { return std::vector<float>(static_cast<size_t>(n), value); }

// Two steady tones, at about -30 dBFS RMS: over the gate's threshold and under the compressor's, so
// that Voce's processing changes them (equalizer, makeup) without flattening them.
std::vector<float> twoTones(int n) {
    std::vector<float> out(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / kRate;
        out[static_cast<size_t>(i)] = static_cast<float>(0.03 * std::sin(2.0 * std::numbers::pi * 220.0 * t) +
                                                         0.02 * std::sin(2.0 * std::numbers::pi * 2200.0 * t));
    }
    return out;
}

// What a user reads: syllables and pauses, with the room's noise under them (seed 7).
std::vector<float> speech(int n) {
    fixomic::test::Reading options;
    options.seed = 7;
    return fixomic::test::reading(n, options);
}

// `total` samples from the player, asked for in blocks of `block` (the last one may be shorter).
std::vector<float> renderBlocks(PreviewPlayer& player, int total, int block = 480) {
    std::vector<float> out(static_cast<size_t>(total), -1.0f); // a sample render() forgot to write stays at -1
    for (int done = 0; done < total; done += block) {
        const int count = std::min(block, total - done);
        player.render(out.data() + done, count);
    }
    return out;
}

float rmsDb(const std::vector<float>& x, int from, int count) {
    return fixomic::test::rmsDbOf(std::vector<float>(x.begin() + from, x.begin() + from + count));
}

// What the editor does when the user moves a parameter.
void userSet(VoiceProcessor& p, const char* id, float value) {
    auto* parameter = p.parameters().getParameter(id);
    REQUIRE(parameter != nullptr);
    parameter->beginChangeGesture();
    parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
    parameter->endChangeGesture();
}

} // namespace

TEST_CASE("PreviewPlayer starts after 20 ms of silence and fades in over 10 ms", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto processor = makeProcessor();
    const int latency = processor->getLatencySamples();
    REQUIRE(latency == 144);

    PreviewPlayer player(*processor);
    CHECK_FALSE(player.isPlaying()); // not before start()
    player.start(makeRecording(dc(2 * kRate, 0.5f)), PreviewVersion::original);
    CHECK(player.isPlaying());
    CHECK(player.version() == PreviewVersion::original);
    CHECK(player.lengthSeconds() == Approx(2.0));
    CHECK(player.positionSeconds() == 0.0);

    const auto out = renderBlocks(player, 4800);
    for (int i = 0; i < kSilence; ++i) {
        INFO("sample " << i);
        REQUIRE(out[static_cast<size_t>(i)] == 0.0f);
    }
    // the output position is p = i - latency, i counted from the end of the silence: nothing sounds
    // while p < 0, and the fade-in is the ramp from p = 0
    const auto at = [&](int p) { return out[static_cast<size_t>(kSilence + latency + p)]; };
    CHECK(at(-1) == 0.0f);
    CHECK(at(0) == 0.0f);
    CHECK(at(1) == Approx(0.5f / kFade).margin(1e-7));
    CHECK(at(240) == Approx(0.25f).margin(1e-6));
    CHECK(out[static_cast<size_t>(kSilence + kFade - 1)] < 0.5f); // the brief's check: still fading at i = 479
    CHECK(at(kFade - 1) < 0.5f);
    CHECK(at(kFade) == 0.5f);
    CHECK(out[static_cast<size_t>(kSilence + kFade + latency + 10)] == 0.5f); // and past it
    for (int p = 1; p < kFade; ++p) { // a straight line up, never above the signal
        INFO("p " << p);
        REQUIRE(at(p) > at(p - 1));
    }

    // 4800 samples in: the input is at 3840, the output at 3840 - 144
    CHECK(player.positionSeconds() == Approx(static_cast<double>(4800 - kSilence - latency) / kRate).margin(1e-9));
    CHECK(player.isPlaying());
}

TEST_CASE("PreviewPlayer's voice version equals VoiceCore on the same recording", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto processor = makeProcessor();
    const int length = 2 * kRate; // a multiple of 480, as the blocks below
    const auto reading = speech(length);
    const VoiceSettings settings = processor->currentSettings();

    VoiceCore reference;
    const int latency = reference.prepare(kRate, 480);
    std::vector<float> expected = reading;
    for (int start = 0; start < length; start += 480) reference.process(expected.data() + start, 480, settings);

    PreviewPlayer player(*processor);
    player.start(makeRecording(reading), PreviewVersion::voice);
    const auto out = renderBlocks(player, kSilence + latency + length + 480, 480);

    // the window where neither the fade-in nor the dip at the wrap touches the output: p from kFade to
    // length - kFade, that is input index i = p + latency
    float peak = 0.0f;
    for (int i = latency + kFade; i < latency + length - kFade; ++i) {
        INFO("input index " << i);
        REQUIRE(out[static_cast<size_t>(kSilence + i)] == expected[static_cast<size_t>(i)]); // bit for bit
        peak = std::max(peak, std::abs(expected[static_cast<size_t>(i)]));
    }
    CHECK(peak > 0.05f); // the reading is heard, not only equal silence
    // Voce changed it: the same window of the original is another signal
    float difference = 0.0f;
    for (int i = latency + kFade; i < latency + length - kFade; ++i)
        difference = std::max(difference, std::abs(expected[static_cast<size_t>(i)] - reading[static_cast<size_t>(i - latency)]));
    CHECK(difference > 0.01f);
}

TEST_CASE("PreviewPlayer aligns the original with Voce's latency and switches at the same point", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto processor = makeProcessor();
    const int latency = processor->getLatencySamples();

    SECTION("the original's impulse comes out where Voce's latency puts it") {
        std::vector<float> impulse(static_cast<size_t>(2 * kRate), 0.0f);
        impulse[kRate] = 1.0f; // at 1 s
        PreviewPlayer player(*processor);
        player.start(makeRecording(impulse), PreviewVersion::original);
        const auto out = renderBlocks(player, kSilence + kRate + latency + 4800);
        const int expectedIndex = kSilence + kRate + latency;
        int nonZero = 0;
        for (int i = 0; i < static_cast<int>(out.size()); ++i) {
            if (out[static_cast<size_t>(i)] != 0.0f) {
                ++nonZero;
                CHECK(i == expectedIndex);
            }
        }
        CHECK(nonZero == 1);
        CHECK(out[static_cast<size_t>(expectedIndex)] == 1.0f);
    }

    SECTION("switching to the voice crossfades over 480 samples, with no jump in the position") {
        const auto tones = twoTones(2 * kRate);
        const auto recording = makeRecording(tones);
        PreviewPlayer original(*processor), voice(*processor), switching(*processor);
        original.start(recording, PreviewVersion::original);
        voice.start(recording, PreviewVersion::voice);
        switching.start(recording, PreviewVersion::original);

        constexpr int kBlock = 480;
        const int switchBlock = 70;                     // well inside the first pass
        const int totalBlocks = switchBlock + 20;
        std::vector<float> a(static_cast<size_t>(totalBlocks * kBlock)), b = a, c = a;
        double lastPosition = switching.positionSeconds();
        for (int block = 0; block < totalBlocks; ++block) {
            if (block == switchBlock) {
                switching.setVersion(PreviewVersion::voice);
                CHECK(switching.version() == PreviewVersion::voice);
            }
            const size_t offset = static_cast<size_t>(block * kBlock);
            original.render(a.data() + offset, kBlock);
            voice.render(b.data() + offset, kBlock);
            switching.render(c.data() + offset, kBlock);
            // the position follows the recording, whichever version is heard
            CHECK(switching.positionSeconds() == original.positionSeconds());
            CHECK(switching.positionSeconds() == voice.positionSeconds());
            // a whole block of recording per block, once the start silence and the latency are past
            if (block >= 3) CHECK(switching.positionSeconds() - lastPosition == Approx(480.0 / kRate).margin(1e-12));
            lastPosition = switching.positionSeconds();
        }

        const int from = switchBlock * kBlock;
        float spread = 0.0f; // how far apart the two versions are where they cross
        for (int k = 0; k < kFade; ++k) spread = std::max(spread, std::abs(a[static_cast<size_t>(from + k)] - b[static_cast<size_t>(from + k)]));
        REQUIRE(spread > 0.005f);

        for (int t = 0; t < from; ++t) {
            INFO("sample " << t);
            REQUIRE(c[static_cast<size_t>(t)] == a[static_cast<size_t>(t)]); // the original until asked
        }
        for (int k = 0; k < kFade; ++k) { // the weight moves 1 / 480 per sample
            const float w = static_cast<float>(k + 1) / kFade;
            const float expected = a[static_cast<size_t>(from + k)] * (1.0f - w) + b[static_cast<size_t>(from + k)] * w;
            INFO("crossfade sample " << k);
            REQUIRE(c[static_cast<size_t>(from + k)] == Approx(expected).margin(1e-6));
        }
        for (int t = from + kFade; t < totalBlocks * kBlock; ++t) {
            INFO("sample " << t);
            REQUIRE(c[static_cast<size_t>(t)] == b[static_cast<size_t>(t)]); // then the voice, bit for bit: the
                                                                           // core had been fed all along
        }
    }
}

TEST_CASE("PreviewPlayer loops with a dip of 10 ms and no step", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto processor = makeProcessor();
    const int latency = processor->getLatencySamples();
    constexpr int length = kRate; // 1 s

    PreviewPlayer player(*processor);
    player.start(makeRecording(dc(length, 0.5f)), PreviewVersion::original);
    const auto out = renderBlocks(player, 3 * kRate);

    const float bound = 0.5f / kFade * 1.01f;
    float biggestStep = 0.0f;
    for (size_t i = 1; i < out.size(); ++i) biggestStep = std::max(biggestStep, std::abs(out[i] - out[i - 1]));
    CHECK(out.front() == 0.0f);
    CHECK(biggestStep <= bound);
    CHECK(biggestStep > 0.5f / kFade * 0.9f); // and the ramps are really there

    // the wrap: the output position goes from length - 1 (a 480th of the way up) to 0 (silent)
    const int wrap = kSilence + latency + length; // the output index of p = 0 on the second pass
    CHECK(out[static_cast<size_t>(wrap - 1)] == Approx(0.5f / kFade).margin(1e-7));
    CHECK(out[static_cast<size_t>(wrap)] == 0.0f);
    CHECK(out[static_cast<size_t>(wrap + kFade)] == 0.5f);
    CHECK(out[static_cast<size_t>(wrap - kFade - 1)] == 0.5f);
    float lowest = 1.0f;
    for (int p = kFade; p < length - kFade; ++p) lowest = std::min(lowest, out[static_cast<size_t>(kSilence + latency + p)]);
    CHECK(lowest == 0.5f); // flat between the dips

    // the second pass is the first one again
    for (int p = 0; p < length; ++p) {
        const size_t first = static_cast<size_t>(kSilence + latency + p);
        REQUIRE(out[first + length] == out[first]);
    }
    CHECK(player.isPlaying());
    // 3 s in, the output is at 3 s - 20 ms - 144 samples, of the third pass: 1 s - 20 ms - 144 samples in
    CHECK(player.positionSeconds() == Approx(static_cast<double>(3 * kRate - kSilence - latency - 2 * length) / kRate).margin(1e-9));
}

TEST_CASE("PreviewPlayer hears a parameter change within one block", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto processor = makeProcessor();
    auto untouched = makeProcessor();
    const auto recording = makeRecording(twoTones(3 * kRate));
    PreviewPlayer player(*processor), control(*untouched);
    player.start(recording, PreviewVersion::voice);
    control.start(recording, PreviewVersion::voice);

    std::vector<float> before = renderBlocks(player, kRate / 2);
    renderBlocks(control, kRate / 2);
    const float levelBefore = rmsDb(before, kRate / 2 - 4800, 4800);
    REQUIRE(levelBefore > -45.0f); // heard: the gate is open

    userSet(*processor, "comp_makeup_db", processor->currentSettings().comp.makeupDb + 6.0f);

    // the very next block already differs from the player whose parameter did not move
    std::vector<float> firstBlock(480), controlBlock(480);
    player.render(firstBlock.data(), 480);
    control.render(controlBlock.data(), 480);
    CHECK(firstBlock != controlBlock);

    std::vector<float> after = renderBlocks(player, 4800);
    const float levelAfter = rmsDb(after, 0, 4800);
    INFO("before " << levelBefore << " dB, after " << levelAfter << " dB");
    CHECK(levelAfter - levelBefore > 5.0f);
}

TEST_CASE("PreviewPlayer stops with a 10 ms fade and then outputs silence", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto processor = makeProcessor();
    PreviewPlayer player(*processor);
    player.start(makeRecording(dc(2 * kRate, 0.5f)), PreviewVersion::original);
    const auto steady = renderBlocks(player, 4800);
    REQUIRE(steady.back() == 0.5f);

    player.requestStop();
    CHECK(player.isPlaying()); // until the output has faded
    const auto fading = renderBlocks(player, kFade - 1);
    CHECK(player.isPlaying()); // 479 samples in: a 480th of the signal is left
    for (int k = 0; k < kFade - 1; ++k) {
        INFO("sample " << k);
        REQUIRE(fading[static_cast<size_t>(k)] == Approx(0.5f * static_cast<float>(kFade - 1 - k) / kFade).margin(1e-6));
    }
    const auto last = renderBlocks(player, 1);
    CHECK(last[0] == 0.0f);
    CHECK_FALSE(player.isPlaying()); // 480 samples after the request

    const auto later = renderBlocks(player, 4800);
    CHECK(*std::max_element(later.begin(), later.end()) == 0.0f);
    CHECK(*std::min_element(later.begin(), later.end()) == 0.0f);
    CHECK_FALSE(player.isPlaying());
}

TEST_CASE("PreviewPlayer stops in the middle of one render() call", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto processor = makeProcessor();
    PreviewPlayer player(*processor);
    player.start(makeRecording(dc(2 * kRate, 0.5f)), PreviewVersion::original);
    renderBlocks(player, 4800);
    player.requestStop();
    const auto out = renderBlocks(player, 2000, 2000); // one call, longer than the fade and than a chunk
    CHECK_FALSE(player.isPlaying());
    CHECK(out[0] > 0.49f);
    for (int i = kFade; i < 2000; ++i) {
        INFO("sample " << i);
        REQUIRE(out[static_cast<size_t>(i)] == 0.0f);
    }
}

TEST_CASE("PreviewPlayer outputs silence when it has nothing to play", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto processor = makeProcessor();
    PreviewPlayer player(*processor);

    std::vector<float> out(480, 1.0f);
    player.render(out.data(), static_cast<int>(out.size()));
    CHECK(*std::max_element(out.begin(), out.end()) == 0.0f);
    CHECK(*std::min_element(out.begin(), out.end()) == 0.0f);
    player.render(out.data(), 0); // nothing asked, nothing touched
    player.render(out.data(), -5);

    player.start(nullptr, PreviewVersion::original);
    CHECK_FALSE(player.isPlaying());
    player.start(makeRecording({}), PreviewVersion::original);
    CHECK_FALSE(player.isPlaying());
    player.start(makeRecording(dc(100, 0.5f), 0.0), PreviewVersion::original);
    CHECK_FALSE(player.isPlaying());
    CHECK(player.lengthSeconds() == 0.0);
    CHECK(player.positionSeconds() == 0.0);
}

TEST_CASE("PreviewPlayer starts again from the beginning once it has stopped", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto processor = makeProcessor();
    const auto first = makeRecording(speech(kRate));
    const auto second = makeRecording(twoTones(kRate + 100)); // another length, to see nothing is left over

    PreviewPlayer used(*processor);
    used.start(first, PreviewVersion::voice);
    renderBlocks(used, 20000);
    used.requestStop();
    renderBlocks(used, kFade);
    REQUIRE_FALSE(used.isPlaying());

    used.start(second, PreviewVersion::voice);
    CHECK(used.isPlaying());
    CHECK(used.positionSeconds() == 0.0);
    CHECK(used.lengthSeconds() == Approx((kRate + 100.0) / kRate));
    PreviewPlayer fresh(*processor);
    fresh.start(second, PreviewVersion::voice);
    const auto a = renderBlocks(used, 30000);
    const auto b = renderBlocks(fresh, 30000);
    CHECK(a == b); // bit for bit: the core, the position, the fades start over
}

TEST_CASE("PreviewPlayer's original is the same whatever the block size", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto processor = makeProcessor();
    const auto recording = makeRecording(speech(kRate / 2));
    PreviewPlayer reference(*processor);
    reference.start(recording, PreviewVersion::original);
    const auto expected = renderBlocks(reference, 2 * kRate, 480);
    for (int block : {1, 7, 479, 481, 1000, 2 * kRate}) {
        INFO("block " << block);
        PreviewPlayer player(*processor);
        player.start(recording, PreviewVersion::original);
        CHECK(renderBlocks(player, 2 * kRate, block) == expected); // a render() longer than the recording too
    }
}

TEST_CASE("PreviewPlayer does not allocate while rendering", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto processor = makeProcessor();
    PreviewPlayer player(*processor);
    player.start(makeRecording(twoTones(kRate)), PreviewVersion::original); // 1 s: it wraps within the test

    std::vector<float> out(4800);
    for (int i = 0; i < 4; ++i) player.render(out.data(), 4800); // warm: past the silence and into the loop

    double lastPosition = player.positionSeconds();
    bool wrapped = false;
    float peak = 0.0f;
    fixomic::test::startCountingAllocations();
    for (int i = 0; i < 30; ++i) { // 3 s: three passes
        if (i == 5) player.setVersion(PreviewVersion::voice);
        if (i == 14) player.setVersion(PreviewVersion::original);
        const int n = (i % 3 == 0) ? 4800 : (i % 3 == 1 ? 480 : 1021); // blocks above and below a chunk
        player.render(out.data(), n);
        if (player.positionSeconds() < lastPosition) wrapped = true;
        lastPosition = player.positionSeconds();
        for (int k = 0; k < n; ++k) peak = std::max(peak, std::abs(out[static_cast<size_t>(k)]));
    }
    player.requestStop();
    player.render(out.data(), 4800);
    player.render(out.data(), 4800); // stopped
    const int allocations = fixomic::test::stopCountingAllocations();

    CHECK(allocations == 0);
    CHECK(wrapped);        // a loop wrap really happened inside the window
    CHECK(peak > 0.01f);   // and the tones were really rendered
    CHECK_FALSE(player.isPlaying());
}
