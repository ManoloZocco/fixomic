#pragma once

#include <juce_events/juce_events.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

#include "voice/Preview.h"
#include "voice/PreviewPlayer.h"
#include "voice/PreviewSink.h"

namespace fixomic {

// Plays the user's recording on the Mac's output ("Prova la tua voce") and keeps fixomic Mic silent
// while it does, so that what the speakers or headphones play never reaches the apps that read it. The
// silence is the controller's to give and to take back, through Hooks::mute; it must never outlast
// the playback.
//
// A playback is a voice::PreviewPlayer (a new one for every start, never started again while the output
// could render it) whose render() is what the PreviewSink pulls. The sequence, all on the message thread:
//   - toggle(): the player is created and prepared (nothing can render it yet), then mute(true), then the
//     sink is started: not a sample of the output reaches fixomic Mic before the silence is on;
//   - stop(): the player is asked to fade out (10 ms); once the output has made it silent (the timer
//     sees isPlaying() false) the sink is stopped, the player destroyed and, unmuteDelayMs() after the
//     sink stopped, mute(false). The delay lets what the output still holds drain away first: the time
//     the output takes to bring a sample to the air (the sink's outputLatencySeconds(), read as the sink
//     stops, from the device it is on then) plus a margin, never less than kUnmuteDelayMs. A Bluetooth or
//     AirPlay speaker keeps playing long after the last sample left the Render;
//   - previewing() is true from the first toggle() until that mute(false).
// The sink stops before the player is destroyed, and the player (which holds the last reference to the
// recording) is only ever created and destroyed on the message thread: the Render handed to the sink
// holds nothing but a pointer to the player, so no 30 s buffer is freed on the output's thread.
//
// What ends a playback is not left to the player alone: the sink saying it stopped by itself
// (onStopped), the sink no longer running, a stop that has not finished kStopBoundMs after it was
// asked for (a stalled output never renders the fade), or an output that has stopped rendering without
// saying so (coreaudiod restarted, the Mac slept: the player's position has not moved for kStallBoundMs)
// all stop the sink and lift the silence anyway. The bound on a stop is about the sink confirming it;
// the release delay comes after it, whatever the latency.
//
// Nothing starts while a fixomic Voce learns or records (Hooks::anyCapturing): the microphone is what
// they listen to, and the silence the preview keeps on fixomic Mic is no time to record.
//
// One recording plays at a time. Asking for another processor while one plays fades the first out,
// stops the sink once it is silent and then starts the new one, with the silence kept on throughout. The
// same goes for asking again for the processor that is fading out. Only the last such ask waits.
//
// Whoever destroys a processor calls forget() first: a player reads its processor's settings from the
// output's thread, and the processor must not go while one can render it.
//
// The timer (30 Hz) runs only while a player exists or the silence waits for its delay.
class PreviewController final : public voice::Preview, private juce::Timer {
public:
    struct Hooks {
        // Silences (true) or restores (false) fixomic Mic. Called on the message thread, alternately.
        std::function<void(bool muted)> mute;
        // Whether an app is reading fixomic Mic now (the editor tells the user they are not heard).
        std::function<bool()> callListening;
        // Whether any fixomic Voce learns or records. Null: none does.
        std::function<bool()> anyCapturing;
    };

    static constexpr int kUnmuteDelayMs = 100; // the least from the sink stopping to mute(false)
    static constexpr int kLatencyMarginMs = 50; // on top of the output's latency (see unmuteDelayMs)
    static constexpr int kStopBoundMs = 500;   // how long a stop may take to fade out before it is forced
    static constexpr int kStallBoundMs = 1000; // how long a playing output may go without rendering
    // A latency beyond this is taken for a wrong reading: the silence must never be held for it.
    static constexpr double kMaxLatencySeconds = 5.0;

    // From the sink stopping to mute(false): max(kUnmuteDelayMs, latency + kLatencyMarginMs). Anything
    // that is not a latency (negative, NaN) counts as 0; more than kMaxLatencySeconds as that.
    static int unmuteDelayMs(double latencySeconds);

    // `sink` must not be null. The controller takes over its onStopped.
    PreviewController(std::unique_ptr<voice::PreviewSink> sink, Hooks hooks);
    ~PreviewController() override; // stops the sink and lifts the silence at once
    PreviewController(const PreviewController&) = delete;
    PreviewController& operator=(const PreviewController&) = delete;

    // ---- voice::Preview (message thread) -----------------------------------------------------
    void toggle(voice::VoiceProcessor&, voice::PreviewVersion) override;
    void stop() override;
    // `playing` is false as soon as a stop is asked for, though the output is still fading out; it is
    // true for a processor that waits for the one fading out to go.
    voice::PreviewState state(const voice::VoiceProcessor&) const override;
    // False while any fixomic Voce learns or records (Hooks::anyCapturing): toggle() then starts nothing.
    bool canStart() const override;

    // The processor is about to be destroyed: if it plays (or waits to), the output stops at once,
    // without the fade, and the player is gone when this returns. The silence is lifted after the delay.
    void forget(const voice::VoiceProcessor&);
    // fixomic left the foreground (false): stop().
    void appActiveChanged(bool active);

    // The silence is on: from the first toggle() that starts something until mute(false).
    bool previewing() const { return muted_; }

    // Tests: whether the timer runs.
    bool isTimerRunningForTesting() const { return isTimerRunning(); }

private:
    using Clock = std::chrono::steady_clock;

    struct Pending {
        voice::VoiceProcessor* processor;
        voice::PreviewVersion version;
    };

    void timerCallback() override;
    void startPlayback(voice::VoiceProcessor&, voice::PreviewVersion);
    void beginStop();     // asks the player to fade out, once
    bool stalled(Clock::time_point now); // the playing player has not moved for kStallBoundMs
    void endPlayback();   // stops the sink, destroys the player, then starts what waited or schedules the release
    void sinkStopped();   // PreviewSink::onStopped
    void setMuted(bool);  // hooks.mute on a change; true cancels a release in waiting
    void scheduleRelease(); // mute(false) in kUnmuteDelayMs, if the silence is on
    void updateTimer();

    std::unique_ptr<voice::PreviewSink> sink_;
    Hooks hooks_;

    // Message thread only. The player outlives every Render the sink has: it is destroyed after the sink
    // stopped.
    std::unique_ptr<voice::PreviewPlayer> player_;
    const voice::VoiceProcessor* processor_ = nullptr; // whose recording player_ plays; null without a player
    bool stopping_ = false;                            // player_ was asked to fade out
    Clock::time_point stopDeadline_;                   // when a stop that has not finished is forced
    std::optional<Pending> pending_;                   // starts when player_ is gone; only while stopping_
    bool muted_ = false;                               // mute(true) called, mute(false) not yet
    std::optional<Clock::time_point> releaseAt_;       // when mute(false) is due; only without a player
    // The output's latency as the sink reported it when it started and again just before it stopped; 0
    // until it ran, and again once the silence is lifted. Sets the delay of the next release.
    double latencySeconds_ = 0.0;
    // The watchdog's: where the player's position was when it was last seen to move, and when.
    double progressPosition_ = 0.0;
    Clock::time_point progressAt_;
};

} // namespace fixomic
