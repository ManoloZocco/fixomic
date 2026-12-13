#include <catch2/catch_test_macros.hpp>

#include <juce_audio_processors/juce_audio_processors.h>

#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "app/PreviewController.h"
#include "voice/Preview.h"
#include "voice/PreviewPlayer.h"
#include "voice/PreviewSink.h"
#include "voice/VoiceProcessor.h"

using namespace fixomic;
using voice::PreviewVersion;

namespace {

using Clock = std::chrono::steady_clock;

constexpr int kDelayMs = PreviewController::kUnmuteDelayMs;

// Services the main run loop (JUCE's message queue and timers on macOS) until `done` or `ms` passed.
bool pumpUntil(const std::function<bool()>& done, int ms = 2000) {
    const auto end = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(ms);
    while (!done() && juce::Time::getMillisecondCounter() < end)
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.005, false);
    return done();
}

void pumpFor(int ms) {
    pumpUntil([] { return false; }, ms);
}

// What happened to the sink and to fixomic Mic's silence, in the order it happened, with when.
struct Log {
    struct Event {
        std::string what;
        Clock::time_point at;
    };
    std::vector<Event> events;

    void add(std::string what) { events.push_back({std::move(what), Clock::now()}); }
    std::vector<std::string> names() const {
        std::vector<std::string> out;
        for (const auto& e : events) out.push_back(e.what);
        return out;
    }
    int count(const std::string& what) const {
        return static_cast<int>(
            std::count_if(events.begin(), events.end(), [&](const Event& e) { return e.what == what; }));
    }
    // The time of the n-th (0-based) event called `what`.
    Clock::time_point at(const std::string& what, int n = 0) const {
        for (const auto& e : events)
            if (e.what == what && n-- == 0) return e.at;
        FAIL("no such event: " << what);
        return {};
    }
    static double ms(Clock::time_point from, Clock::time_point to) {
        return std::chrono::duration<double, std::milli>(to - from).count();
    }
};

// A sink that plays nothing: the test calls the Render by hand, as the output's thread would.
struct FakeSink final : voice::PreviewSink {
    explicit FakeSink(Log& l) : log(l) {}

    bool start(double sampleRate, Render r) override {
        ++starts;
        rate = sampleRate;
        log.add(startResult ? "start" : "start failed");
        if (!startResult) return false;
        render = std::move(r);
        running = true;
        return true;
    }
    void stop() override {
        ++stops;
        log.add("stop");
        if (onStopCalled) onStopCalled();
        running = false;
        render = nullptr; // synchronous: nothing renders after it
    }
    bool isRunning() const override { return running; }
    double outputLatencySeconds() const override { return latency; }

    // What the output does by itself when it cannot go on: it is stopped, then it says so.
    void stopByItself() {
        running = false;
        render = nullptr;
        if (onStopped) onStopped();
    }

    // The next `n` samples, as the output's thread asks for them.
    std::vector<float> pull(int n, int block = 480) {
        REQUIRE(render);
        std::vector<float> out(static_cast<size_t>(n), -1.0f);
        for (int done = 0; done < n; done += block) render(out.data() + done, std::min(block, n - done));
        return out;
    }

    Log& log;
    bool startResult = true;
    bool running = false;
    double latency = 0.0; // what outputLatencySeconds() says: set it at any time, as the device may change
    int starts = 0, stops = 0;
    double rate = 0.0;
    Render render;
    std::function<void()> onStopCalled; // runs inside stop(), before the sink lets go of the Render
};

// What juce::Logger was asked to write while it lives.
struct LogCapture final : juce::Logger {
    LogCapture() { juce::Logger::setCurrentLogger(this); }
    ~LogCapture() override { juce::Logger::setCurrentLogger(nullptr); }
    void logMessage(const juce::String& message) override { messages.add(message); }
    bool contains(const juce::String& text) const {
        return std::any_of(messages.begin(), messages.end(), [&](const juce::String& m) { return m.contains(text); });
    }
    juce::StringArray messages;
};

float peak(const std::vector<float>& x) {
    float p = 0.0f;
    for (float v : x) p = std::max(p, std::abs(v));
    return p;
}

// A processor that has recorded `seconds` of a tone (at `rate`), or none.
std::unique_ptr<voice::VoiceProcessor> makeProcessor(bool withRecording = true, double rate = 48000.0,
                                                     double seconds = 1.5) {
    auto p = std::make_unique<voice::VoiceProcessor>();
    p->setPlayConfigDetails(1, 1, rate, 480);
    p->prepareToPlay(rate, 480);
    if (!withRecording) return p;

    p->startRecording();
    juce::AudioBuffer<float> buffer(1, 480);
    juce::MidiBuffer midi;
    const auto blocks = static_cast<int>(std::lround(seconds * rate / 480.0));
    for (int b = 0; b < blocks; ++b) {
        for (int i = 0; i < 480; ++i) {
            const double t = static_cast<double>(b * 480 + i) / rate;
            buffer.setSample(0, i, static_cast<float>(0.3 * std::sin(2.0 * std::numbers::pi * 440.0 * t)));
        }
        p->processBlock(buffer, midi);
    }
    p->stopRecording();
    REQUIRE(p->recording() != nullptr);
    return p;
}

// The controller under test with its fake sink and a log of the silence hook.
struct Rig {
    explicit Rig(bool callListening = false) {
        auto fake = std::make_unique<FakeSink>(log);
        sink = fake.get();
        PreviewController::Hooks hooks;
        hooks.mute = [this](bool muted) { log.add(muted ? "mute(true)" : "mute(false)"); };
        hooks.callListening = [this] { return listening; };
        hooks.anyCapturing = [this] { return capturing; };
        listening = callListening;
        controller = std::make_unique<PreviewController>(std::move(fake), std::move(hooks));
    }

    // Plays the sink until the player is silent, as the output would after a stop.
    void drain() { sink->pull(2 * voice::PreviewPlayer::kFadeSamples); }

    Log log;
    FakeSink* sink = nullptr;
    bool listening = false;
    bool capturing = false; // a Voce learns or records
    std::unique_ptr<PreviewController> controller; // last: destroyed first, while the log is alive
};

} // namespace

TEST_CASE("PreviewController mutes before playing and unmutes 100 ms after the player stops", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor(true, 44100.0);
    Rig r;
    auto& c = *r.controller;
    CHECK_FALSE(c.previewing());
    CHECK_FALSE(c.isTimerRunningForTesting());

    c.toggle(*p, PreviewVersion::original);
    // The silence comes first: nothing of the Mac's output may reach fixomic Mic before it is on.
    CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start"});
    CHECK(r.sink->rate == 44100.0); // the recording's rate, not the app's
    CHECK(c.previewing());
    CHECK(c.isTimerRunningForTesting());
    CHECK(c.state(*p).playing);
    CHECK(c.state(*p).version == PreviewVersion::original);
    CHECK(c.state(*p).lengthSeconds > 1.4);

    // The Render is the player's: silence for the start, then the recording.
    const auto heard = r.sink->pull(8820);
    CHECK(peak(heard) > 0.1f);
    CHECK(c.state(*p).positionSeconds > 0.0);
    // The silence stays on for as long as it plays, however long the timer ticks go by.
    pumpFor(150);
    CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start"});

    const auto stopRequested = Clock::now();
    c.stop();
    CHECK_FALSE(c.state(*p).playing);   // the user sees it stopped at once...
    CHECK(c.previewing());              // ...but the silence stays on
    CHECK(r.sink->stops == 0);          // and the sink goes on until the output is silent

    // The output fades over 10 ms and is silent after it.
    const auto fade = r.sink->pull(1920);
    CHECK(peak(std::vector<float>(fade.end() - 960, fade.end())) == 0.0f);

    REQUIRE(pumpUntil([&] { return r.sink->stops == 1; }));
    CHECK(Log::ms(stopRequested, r.log.at("stop")) < 450.0); // not by the 500 ms bound
    CHECK(c.previewing());                                  // the delay has not gone by
    CHECK(r.log.count("mute(false)") == 0);

    REQUIRE(pumpUntil([&] { return !c.previewing(); }));
    CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start", "stop", "mute(false)"});
    CHECK(Log::ms(r.log.at("stop"), r.log.at("mute(false)")) >= kDelayMs);
    CHECK_FALSE(c.state(*p).playing);
    CHECK_FALSE(c.isTimerRunningForTesting()); // nothing left to watch
}

TEST_CASE("PreviewController toggles, switches version and plays one processor at a time", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    auto q = makeProcessor();
    const std::weak_ptr<const voice::Recording> recording = p->recording();
    Rig r;
    auto& c = *r.controller;

    c.toggle(*p, PreviewVersion::original);
    REQUIRE(r.sink->starts == 1);
    // Whoever holds the recording is the processor and the player: the Render holds nothing of it,
    // since its last reference must never be released on the output's thread.
    CHECK(recording.use_count() == 2);

    SECTION("the other version is a switch, the one that plays stops") {
        r.sink->pull(4800);
        c.toggle(*p, PreviewVersion::voice);
        CHECK(r.sink->starts == 1);
        CHECK(r.sink->stops == 0);
        CHECK(c.state(*p).playing);
        CHECK(c.state(*p).version == PreviewVersion::voice);
        CHECK(c.state(*p).positionSeconds > 0.0); // it went on from where it was

        c.toggle(*p, PreviewVersion::original);
        CHECK(c.state(*p).version == PreviewVersion::original);
        CHECK(r.sink->starts == 1);

        c.toggle(*p, PreviewVersion::original); // the one that plays: stop
        CHECK_FALSE(c.state(*p).playing);
        r.drain();
        REQUIRE(pumpUntil([&] { return r.sink->stops == 1; }));

        // It plays again from the start, within the delay: the silence is not lifted and put back.
        c.toggle(*p, PreviewVersion::voice);
        CHECK(r.sink->starts == 2);
        CHECK(c.state(*p).playing);
        CHECK(c.state(*p).version == PreviewVersion::voice);
        CHECK(c.state(*p).positionSeconds == 0.0);
        pumpFor(kDelayMs + 100);
        CHECK(r.log.count("mute(true)") == 1);
        CHECK(r.log.count("mute(false)") == 0);
        CHECK(c.previewing());
    }

    SECTION("a second processor takes over after the first has faded out") {
        r.sink->pull(4800);
        c.toggle(*q, PreviewVersion::original);
        CHECK_FALSE(c.state(*p).playing);
        CHECK(c.state(*q).playing); // asked for: the button shows it
        CHECK(c.state(*q).version == PreviewVersion::original);
        // p is still fading out: the sink is left alone until the output is silent, so no click.
        CHECK(r.sink->starts == 1);
        CHECK(r.sink->stops == 0);
        pumpFor(100);
        CHECK(r.sink->stops == 0);

        r.drain();
        REQUIRE(pumpUntil([&] { return r.sink->starts == 2; }));
        CHECK(r.sink->stops == 1);
        CHECK(c.state(*q).playing);
        CHECK_FALSE(c.state(*p).playing);
        // The silence went on through the change.
        CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start", "stop", "start"});
        // q plays: its own recording, from the start.
        CHECK(peak(r.sink->pull(9600)) > 0.1f);
        CHECK(recording.use_count() == 1); // p's player is gone, on the message thread, after the sink stopped

        // Back to p while q plays, then to nobody: the last ask wins.
        c.toggle(*p, PreviewVersion::voice);
        c.toggle(*q, PreviewVersion::original);
        CHECK_FALSE(c.state(*p).playing);
        CHECK(c.state(*q).playing);
        c.toggle(*q, PreviewVersion::original); // q is the target of the pending start: it cancels
        CHECK_FALSE(c.state(*q).playing);
        r.drain();
        REQUIRE(pumpUntil([&] { return !c.previewing(); }));
        CHECK(r.sink->starts == 2);
        CHECK(r.log.count("mute(false)") == 1);
    }

    SECTION("asking again for the processor that is fading out plays it once the sink is silent") {
        r.sink->pull(4800);
        c.stop();
        c.toggle(*p, PreviewVersion::voice);
        CHECK(c.state(*p).playing);
        CHECK(c.state(*p).version == PreviewVersion::voice);
        CHECK(r.sink->starts == 1);
        r.drain();
        REQUIRE(pumpUntil([&] { return r.sink->starts == 2; }));
        CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start", "stop", "start"});
        CHECK(c.state(*p).playing);
        CHECK(c.state(*p).positionSeconds == 0.0); // from the start: a new player
    }

    SECTION("stop() drops what was waiting for the fade") {
        r.sink->pull(4800);
        c.toggle(*q, PreviewVersion::voice);
        c.stop();
        CHECK_FALSE(c.state(*q).playing);
        r.drain();
        REQUIRE(pumpUntil([&] { return !c.previewing(); }));
        CHECK(r.sink->starts == 1);
        CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start", "stop", "mute(false)"});
    }
}

TEST_CASE("PreviewController does nothing without a recording", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto empty = makeProcessor(false);
    Rig r;
    auto& c = *r.controller;

    c.toggle(*empty, PreviewVersion::original);
    c.toggle(*empty, PreviewVersion::voice);
    CHECK(r.sink->starts == 0);
    CHECK(r.log.events.empty()); // nor mute(true)
    CHECK_FALSE(c.previewing());
    CHECK_FALSE(c.state(*empty).playing);
    CHECK_FALSE(c.isTimerRunningForTesting());

    // Asking for it while another one plays leaves that one alone.
    auto p = makeProcessor();
    c.toggle(*p, PreviewVersion::original);
    c.toggle(*empty, PreviewVersion::original);
    CHECK(c.state(*p).playing);
    CHECK_FALSE(c.state(*empty).playing);
    r.sink->pull(4800);
    pumpFor(100);
    CHECK(r.sink->stops == 0);
    CHECK(r.sink->starts == 1);
}

TEST_CASE("PreviewController stops when fixomic leaves the foreground or the sink stops", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    Rig r;
    auto& c = *r.controller;
    const auto ended = std::vector<std::string>{"mute(true)", "start", "stop", "mute(false)"};

    SECTION("fixomic leaves the foreground") {
        c.appActiveChanged(true); // nothing to do
        c.toggle(*p, PreviewVersion::original);
        c.appActiveChanged(true);
        r.sink->pull(2400);
        CHECK(c.state(*p).playing);

        c.appActiveChanged(false);
        CHECK_FALSE(c.state(*p).playing);
        r.drain();
        REQUIRE(pumpUntil([&] { return !c.previewing(); }));
        CHECK(r.log.names() == ended);
        CHECK(Log::ms(r.log.at("stop"), r.log.at("mute(false)")) >= kDelayMs);
    }

    SECTION("the sink stopped by itself") {
        c.toggle(*p, PreviewVersion::voice);
        r.sink->pull(2400);
        r.sink->stopByItself();
        // The output is gone: the player is destroyed with the sink told to stop, and the user sees it.
        CHECK_FALSE(c.state(*p).playing);
        CHECK(c.previewing()); // the silence is lifted after the delay, as for any stop
        REQUIRE(pumpUntil([&] { return !c.previewing(); }));
        CHECK(r.log.names() == ended);
        CHECK(Log::ms(r.log.at("stop"), r.log.at("mute(false)")) >= kDelayMs);
    }

    SECTION("a sink that is no longer running without having said so") {
        c.toggle(*p, PreviewVersion::original);
        r.sink->running = false; // nobody called onStopped
        REQUIRE(pumpUntil([&] { return !c.previewing(); }));
        CHECK(r.log.names() == ended);
        CHECK_FALSE(c.state(*p).playing);
    }

    SECTION("a stop the output never finishes is ended after 500 ms") {
        c.toggle(*p, PreviewVersion::original);
        r.sink->pull(2400);
        const auto stopRequested = Clock::now();
        c.stop();
        // The output is not rendering (stalled): the player never gets to fade out.
        pumpFor(300);
        CHECK(r.sink->stops == 0);
        CHECK(r.log.count("mute(false)") == 0);
        REQUIRE(pumpUntil([&] { return !c.previewing(); }, 3000));
        CHECK(r.log.names() == ended);
        CHECK(Log::ms(stopRequested, r.log.at("stop")) >= 500.0);
        CHECK(Log::ms(r.log.at("stop"), r.log.at("mute(false)")) >= kDelayMs);
    }

    SECTION("a stop that the sink's end overtakes while a switch waits") {
        auto q = makeProcessor();
        c.toggle(*p, PreviewVersion::original);
        c.toggle(*q, PreviewVersion::original); // p fades out, q waits
        r.sink->stopByItself();                 // the output is gone before it did
        // q is tried on what is left of the output: here the fake takes it.
        CHECK(r.sink->starts == 2);
        CHECK(c.state(*q).playing);
        CHECK_FALSE(c.state(*p).playing);
    }
}

TEST_CASE("PreviewController forgets a processor at once and unmutes when destroyed", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    auto q = makeProcessor();
    const std::weak_ptr<const voice::Recording> recording = p->recording();

    SECTION("forget(p) while p plays") {
        Rig r;
        auto& c = *r.controller;
        c.toggle(*p, PreviewVersion::voice);
        r.sink->pull(4800);
        // Order: the sink stops first, and only then the player (which holds the recording) goes.
        long countWhenSinkStopped = 0;
        r.sink->onStopCalled = [&] { countWhenSinkStopped = recording.use_count(); };

        c.forget(*p);
        r.sink->onStopCalled = nullptr; // it refers to this scope
        CHECK(r.sink->stops == 1);              // before forget() returned, without a fade
        CHECK(countWhenSinkStopped == 2);       // the player was still there when the sink stopped...
        CHECK(recording.use_count() == 1);      // ...and is gone now
        CHECK_FALSE(c.state(*p).playing);

        // The processor is not referenced any more: it can be destroyed, and the timer goes on.
        p.reset();
        REQUIRE(pumpUntil([&] { return !c.previewing(); }));
        CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start", "stop", "mute(false)"});
        CHECK(Log::ms(r.log.at("stop"), r.log.at("mute(false)")) >= kDelayMs);
    }

    SECTION("forget(p) while p fades out for q") {
        Rig r;
        auto& c = *r.controller;
        c.toggle(*p, PreviewVersion::original);
        r.sink->pull(2400);
        c.toggle(*q, PreviewVersion::original);
        c.forget(*p);
        CHECK(r.sink->stops == 1);
        CHECK(r.sink->starts == 2); // q goes on at once: the fade was cut short
        CHECK(c.state(*q).playing);
        CHECK(recording.use_count() == 1);
        p.reset();
        r.sink->pull(2400);
    }

    SECTION("forget(q) while q waits for p") {
        Rig r;
        auto& c = *r.controller;
        c.toggle(*p, PreviewVersion::original);
        r.sink->pull(2400);
        c.toggle(*q, PreviewVersion::original);
        c.forget(*q);
        CHECK_FALSE(c.state(*q).playing);
        CHECK(c.state(*p).playing == false); // p is on its way out
        q.reset();
        r.drain();
        REQUIRE(pumpUntil([&] { return !c.previewing(); }));
        CHECK(r.sink->starts == 1);
        CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start", "stop", "mute(false)"});
    }

    SECTION("forget() of a processor that does not play changes nothing") {
        Rig r;
        auto& c = *r.controller;
        c.toggle(*p, PreviewVersion::original);
        c.forget(*q);
        CHECK(r.sink->stops == 0);
        CHECK(c.state(*p).playing);
        r.sink->pull(2400);
    }

    SECTION("destroying the controller while playing") {
        Rig r;
        r.controller->toggle(*p, PreviewVersion::original);
        r.sink->pull(2400);
        CHECK(recording.use_count() == 2);
        r.controller.reset();
        // The sink was stopped (the fake is gone, its stop is in the log) and the silence lifted at
        // once, not after the delay: it must not outlast the controller.
        CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start", "stop", "mute(false)"});
        CHECK(recording.use_count() == 1);
        pumpFor(kDelayMs + 100);
        CHECK(r.log.count("mute(false)") == 1); // and no timer is left to do it again
    }

    SECTION("destroying the controller while the silence waits for its delay") {
        Rig r;
        r.controller->toggle(*p, PreviewVersion::original);
        r.controller->stop();
        r.drain();
        REQUIRE(pumpUntil([&] { return r.sink->stops == 1; }));
        REQUIRE(r.controller->previewing());
        r.controller.reset();
        CHECK(r.log.count("mute(false)") == 1);
        pumpFor(kDelayMs + 100);
        CHECK(r.log.count("mute(false)") == 1);
    }

    SECTION("destroying a controller that never played unmutes nothing") {
        Rig r;
        r.controller.reset();
        CHECK(r.log.count("mute(true)") == 0);
        CHECK(r.log.count("mute(false)") == 0);
    }
}

TEST_CASE("PreviewController releases the silence when the sink cannot start", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    const std::weak_ptr<const voice::Recording> recording = p->recording();
    Rig r;
    auto& c = *r.controller;
    r.sink->startResult = false;

    c.toggle(*p, PreviewVersion::original);
    CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start failed"}); // silence first, still
    CHECK_FALSE(c.state(*p).playing);
    CHECK(recording.use_count() == 1); // the player is gone

    REQUIRE(pumpUntil([&] { return !c.previewing(); }));
    CHECK(r.log.count("mute(false)") == 1);
    CHECK(Log::ms(r.log.at("start failed"), r.log.at("mute(false)")) >= kDelayMs);
    CHECK_FALSE(c.isTimerRunningForTesting());

    // And it can be tried again.
    r.sink->startResult = true;
    c.toggle(*p, PreviewVersion::original);
    CHECK(c.state(*p).playing);
    CHECK(r.sink->running);
}

TEST_CASE("PreviewController tells whether an app is listening to fixomic Mic", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    Rig r;
    CHECK_FALSE(r.controller->state(*p).callListening);
    r.listening = true;
    CHECK(r.controller->state(*p).callListening);
    r.controller->toggle(*p, PreviewVersion::original);
    CHECK(r.controller->state(*p).callListening);
}

TEST_CASE("The preview is a plain registration", "[preview]") {
    struct Idle final : voice::Preview {
        void toggle(voice::VoiceProcessor&, PreviewVersion) override {}
        void stop() override {}
        voice::PreviewState state(const voice::VoiceProcessor&) const override { return {}; }
    } idle;

    CHECK(voice::preview() == nullptr); // buttons off
    voice::setPreview(&idle);
    CHECK(voice::preview() == &idle);
    voice::setPreview(nullptr);
    CHECK(voice::preview() == nullptr);

    const voice::PreviewState state;
    CHECK_FALSE(state.playing);
    CHECK(state.version == PreviewVersion::original);
    CHECK(state.positionSeconds == 0.0);
    CHECK(state.lengthSeconds == 0.0);
    CHECK_FALSE(state.callListening);
}

// ---- the silence waits for the output's latency ---------------------------------------------------------

TEST_CASE("PreviewController's release delay is the output's latency plus a margin, never under 100 ms", "[preview]") {
    using C = PreviewController;
    CHECK(C::unmuteDelayMs(0.0) == 100);
    CHECK(C::unmuteDelayMs(0.010) == 100);   // built-in or USB: the old delay
    CHECK(C::unmuteDelayMs(0.050) == 100);
    CHECK(C::unmuteDelayMs(0.0501) == 101);
    CHECK(C::unmuteDelayMs(0.100) == 150);
    CHECK(C::unmuteDelayMs(0.300) == 350);   // Bluetooth
    CHECK(C::unmuteDelayMs(2.0) == 2050);    // AirPlay
    CHECK(C::unmuteDelayMs(-1.0) == 100);    // not a latency
    CHECK(C::unmuteDelayMs(std::nan("")) == 100);
    CHECK(C::unmuteDelayMs(std::numeric_limits<double>::infinity()) == 100);
    // A reading that cannot be right does not hold the silence for minutes.
    CHECK(C::unmuteDelayMs(1.0e6) == static_cast<int>(C::kMaxLatencySeconds * 1000.0) + C::kLatencyMarginMs);
}

TEST_CASE("PreviewController keeps fixomic Mic silent until the speaker has played what is left", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    Rig r;
    auto& c = *r.controller;
    const auto ended = std::vector<std::string>{"mute(true)", "start", "stop", "mute(false)"};

    // Plays, stops and waits for the silence to be lifted; returns when, after the sink stopped.
    const auto releaseDelayMs = [&](double latencyAtStop) {
        c.toggle(*p, PreviewVersion::original);
        r.sink->pull(2400);
        r.sink->latency = latencyAtStop;
        c.stop();
        r.drain();
        REQUIRE(pumpUntil([&] { return !c.previewing(); }, 6000));
        CHECK(r.log.names() == ended);
        return Log::ms(r.log.at("stop"), r.log.at("mute(false)"));
    };

    SECTION("a Bluetooth speaker, 0.3 s: the silence stays on for 0.35 s after the sink stopped") {
        r.sink->latency = 0.3;
        const double delay = releaseDelayMs(0.3);
        CHECK(delay >= 350.0);
        CHECK(delay < 350.0 + 400.0); // and it is lifted after it, not left on
    }

    SECTION("no latency: the old 100 ms") {
        const double delay = releaseDelayMs(0.0);
        CHECK(delay >= static_cast<double>(kDelayMs));
        CHECK(delay < 100.0 + 250.0);
    }

    SECTION("the latency is read when the playback is released, not only when it started") {
        // Built-in at the start; the system moved the audio to a Bluetooth speaker meanwhile, with no
        // notification: the sink says so now.
        r.sink->latency = 0.0;
        const double delay = releaseDelayMs(0.3);
        CHECK(delay >= 350.0);
    }

    SECTION("and a speaker that was slow at the start but is not any more does not hold it") {
        r.sink->latency = 0.3;
        const double delay = releaseDelayMs(0.0);
        CHECK(delay >= static_cast<double>(kDelayMs));
        CHECK(delay < 350.0);
    }

    SECTION("a long latency is not cut by the 500 ms bound on a stop the output never finishes") {
        r.sink->latency = 0.6;
        c.toggle(*p, PreviewVersion::original);
        r.sink->pull(2400);
        const auto stopRequested = Clock::now();
        c.stop(); // the output is stalled: no pull, the player never fades out
        REQUIRE(pumpUntil([&] { return !c.previewing(); }, 6000));
        CHECK(r.log.names() == ended);
        CHECK(Log::ms(stopRequested, r.log.at("stop")) >= 500.0);                  // the bound forced the stop...
        CHECK(Log::ms(r.log.at("stop"), r.log.at("mute(false)")) >= 650.0);        // ...and the latency still counted
        CHECK(Log::ms(stopRequested, r.log.at("mute(false)")) >= 500.0 + 650.0);
    }

    SECTION("a sink that stopped by itself leaves what it last said") {
        r.sink->latency = 0.3;
        c.toggle(*p, PreviewVersion::original);
        r.sink->pull(2400);
        r.sink->stopByItself(); // not running any more: it cannot be asked
        REQUIRE(pumpUntil([&] { return !c.previewing(); }, 6000));
        CHECK(r.log.names() == ended);
        CHECK(Log::ms(r.log.at("stop"), r.log.at("mute(false)")) >= 350.0);
    }

    SECTION("forget() while it plays waits for the latency too") {
        r.sink->latency = 0.3;
        c.toggle(*p, PreviewVersion::original);
        r.sink->pull(2400);
        c.forget(*p);
        REQUIRE(pumpUntil([&] { return !c.previewing(); }, 6000));
        CHECK(r.log.names() == ended);
        CHECK(Log::ms(r.log.at("stop"), r.log.at("mute(false)")) >= 350.0);
    }

    SECTION("what a playback waited for is not carried over to the next one") {
        CHECK(releaseDelayMs(0.3) >= 350.0);
        r.log.events.clear();
        // The speaker is gone and the next start fails: nothing of the first playback is left to drain.
        r.sink->startResult = false;
        c.toggle(*p, PreviewVersion::original);
        REQUIRE(pumpUntil([&] { return !c.previewing(); }, 6000));
        CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start failed", "mute(false)"});
        const double delay = Log::ms(r.log.at("start failed"), r.log.at("mute(false)"));
        CHECK(delay >= static_cast<double>(kDelayMs));
        CHECK(delay < 350.0);
    }

    SECTION("a switch that cannot start keeps what the first playback was waiting for") {
        auto q = makeProcessor();
        r.sink->latency = 0.3;
        c.toggle(*p, PreviewVersion::original);
        r.sink->pull(2400);
        c.toggle(*q, PreviewVersion::original); // q waits for p to fade out
        r.sink->startResult = false;            // and the output will not start for it
        r.drain();
        REQUIRE(pumpUntil([&] { return !c.previewing(); }, 6000));
        CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start", "stop", "start failed", "mute(false)"});
        CHECK(Log::ms(r.log.at("stop"), r.log.at("mute(false)")) >= 350.0);
    }
}

// ---- an output that stops rendering without saying so ---------------------------------------------------

TEST_CASE("PreviewController ends a playback whose output stops rendering without saying so", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    Rig r;
    auto& c = *r.controller;

    SECTION("no render for 1 s: the sink is stopped and the silence lifted") {
        c.toggle(*p, PreviewVersion::original);
        r.sink->pull(4800);
        REQUIRE(c.state(*p).playing);
        const auto lastRender = Clock::now(); // coreaudiod restarts, the Mac sleeps: nothing renders again
        pumpFor(600);
        CHECK(c.state(*p).playing); // not yet: a late buffer is no reason
        CHECK(r.sink->stops == 0);

        REQUIRE(pumpUntil([&] { return !c.previewing(); }, 4000));
        CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start", "stop", "mute(false)"});
        CHECK_FALSE(c.state(*p).playing);
        CHECK(Log::ms(lastRender, r.log.at("stop")) >= static_cast<double>(PreviewController::kStallBoundMs));
        CHECK(Log::ms(lastRender, r.log.at("stop")) < PreviewController::kStallBoundMs + 500.0);
        CHECK(Log::ms(r.log.at("stop"), r.log.at("mute(false)")) >= static_cast<double>(kDelayMs));
        CHECK_FALSE(c.isTimerRunningForTesting());
    }

    SECTION("an output that renders is left alone however long it plays") {
        c.toggle(*p, PreviewVersion::original);
        const auto end = Clock::now() + std::chrono::milliseconds(PreviewController::kStallBoundMs + 400);
        while (Clock::now() < end) {
            r.sink->pull(480);
            pumpFor(10);
        }
        CHECK(c.state(*p).playing);
        CHECK(r.sink->stops == 0);
        CHECK(r.log.count("mute(false)") == 0);
    }
}

// ---- nothing starts while a Voce captures ---------------------------------------------------------------

TEST_CASE("PreviewController does not start while a Voce learns or records", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto p = makeProcessor();
    auto q = makeProcessor();
    Rig r;
    auto& c = *r.controller;
    CHECK(c.canStart());

    SECTION("toggle() starts nothing, mutes nothing") {
        r.capturing = true;
        CHECK_FALSE(c.canStart());
        c.toggle(*p, PreviewVersion::original);
        CHECK(r.log.events.empty());
        CHECK(r.sink->starts == 0);
        CHECK_FALSE(c.previewing());
        CHECK_FALSE(c.state(*p).playing);
        CHECK_FALSE(c.isTimerRunningForTesting());

        r.capturing = false;
        CHECK(c.canStart());
        c.toggle(*p, PreviewVersion::original);
        CHECK(r.sink->starts == 1);
        CHECK(c.state(*p).playing);
    }

    SECTION("a switch to another processor is a start too") {
        c.toggle(*p, PreviewVersion::original);
        r.sink->pull(2400);
        r.capturing = true;
        c.toggle(*q, PreviewVersion::original);
        CHECK_FALSE(c.state(*q).playing); // not even waiting
        CHECK(c.state(*p).playing);       // p goes on until the app stops it
        c.toggle(*p, PreviewVersion::original); // and what plays can always be stopped
        CHECK_FALSE(c.state(*p).playing);
    }

    SECTION("a start that waits for the fade out is dropped if a Voce began to capture meanwhile") {
        c.toggle(*p, PreviewVersion::original);
        r.sink->pull(2400);
        c.toggle(*q, PreviewVersion::original); // waits for p to fade out
        REQUIRE(c.state(*q).playing);
        r.capturing = true;
        r.drain();
        REQUIRE(pumpUntil([&] { return !c.previewing(); }));
        CHECK(r.sink->starts == 1);
        CHECK(r.log.names() == std::vector<std::string>{"mute(true)", "start", "stop", "mute(false)"});
        CHECK_FALSE(c.state(*q).playing);
    }

    SECTION("without the hook nothing is refused") {
        PreviewController::Hooks none;
        auto fake = std::make_unique<FakeSink>(r.log);
        auto* sink = fake.get();
        PreviewController bare(std::move(fake), std::move(none));
        CHECK(bare.canStart());
        bare.toggle(*p, PreviewVersion::original);
        CHECK(sink->starts == 1);
    }
}

TEST_CASE("PreviewController says in the log when the output does not start", "[preview]") {
    juce::ScopedJuceInitialiser_GUI gui;
    LogCapture log;
    auto p = makeProcessor();
    Rig r;
    r.sink->startResult = false;
    r.controller->toggle(*p, PreviewVersion::original);
    CHECK(log.contains("PreviewController: the output did not start"));
    REQUIRE(pumpUntil([&] { return !r.controller->previewing(); }));
}
