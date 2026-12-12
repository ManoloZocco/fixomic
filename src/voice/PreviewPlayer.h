#pragma once

#include <array>
#include <atomic>
#include <memory>

#include "voice/FadeIn.h"
#include "voice/VoiceCore.h"
#include "voice/VoiceProcessor.h"

namespace fixomic::voice {

// Which of the two the user hears in "Prova la tua voce".
enum class PreviewVersion { original, voice };

// Plays the user's recording in a loop, either as recorded or through a VoiceCore of its own running
// fixomic Voce's processing with the settings the plugin has now, so that moving a parameter is heard
// at once and switching between the two happens at the same point of the recording.
//
// Pure logic: it owns no audio device. An output callback calls render(); the message thread calls
// everything else. The timeline, in samples of the recording's rate:
//   - after kStartSilenceSamples of zeros the input index i starts at 0, and from then on the core is
//     fed rec[i mod length], whichever version is heard, so that switching finds it in a steady state;
//   - the output position is p = i - L, with L the core's latency: the core's output at i is the
//     processed rec[p], and the original is read at p, so both versions are time-aligned. The output is
//     silent while p < 0 (the first pass only: the core has nothing to say yet);
//   - one gain g(p) = min(1, p / kFadeSamples, (length - p) / kFadeSamples) is applied to the output: it
//     is the fade-in of the start and, at every wrap, the dip of 10 ms that hides the jump from the end of
//     the recording to its start;
//   - the stop fade (linear over kFadeSamples) and the crossfade between the versions (it moves
//     1 / kFadeSamples per sample toward the requested one) come on top.
//
// Threading: start() runs only while no render() can run (the player is stopped and so is the output):
// it allocates. render() never allocates, locks, logs or throws. Everything the message thread asks for
// (version, stop) and reads back (playing, position, length) goes through atomics.
//
// The player keeps the shared_ptr it was started with for its whole life and render() never copies,
// resets or swaps it: the last reference to a 30 s buffer must not be released on the audio thread. A
// new start() on a stopped player replaces it, on the message thread.
class PreviewPlayer {
public:
    static constexpr int kFadeSamples = kPreviewFadeSamples; // 10 ms at 48 kHz
    static constexpr int kStartSilenceSamples = 960; // 20 ms at 48 kHz

    // Reads processor.currentSettings() and nothing else of it; the processor must outlive the player.
    explicit PreviewPlayer(const VoiceProcessor& processor);

    // ---- message thread ----------------------------------------------------------------------

    // Starts at position 0 with `version`: prepares the core at the recording's rate. Only on a
    // stopped player. An empty recording, or one with no sample rate, leaves the player stopped.
    void start(std::shared_ptr<const Recording> recording, PreviewVersion version);
    void setVersion(PreviewVersion version) noexcept;
    // The output fades to silence over kFadeSamples of render(); isPlaying() is then false.
    void requestStop() noexcept;

    // False before start() and once the stop fade has finished.
    bool isPlaying() const noexcept;
    PreviewVersion version() const noexcept; // the one asked for last (the crossfade may still be running)
    // Where the next sample to be output sits in the recording, as of the end of the last render();
    // 0 while the start silence and the core's latency are still going by.
    double positionSeconds() const noexcept;
    double lengthSeconds() const noexcept;

    // ---- output thread -----------------------------------------------------------------------

    // Writes n samples (mono): silence when not playing. Any n. The settings and the requests are read
    // once per call, so a change is heard within one block.
    void render(float* out, int n) noexcept;

private:
    // The core is fed, and the output computed, in pieces of this size: a scratch buffer on the
    // player and no allocation in render(), whatever n is. It is also the core's maxBlock.
    static constexpr int kChunk = 480;

    const VoiceProcessor& processor_;

    // ---- shared with the message thread
    std::atomic<bool> playing_{false};
    std::atomic<PreviewVersion> requested_{PreviewVersion::original};
    std::atomic<bool> stopRequested_{false};
    std::atomic<int> positionSamples_{0};
    std::atomic<int> lengthSamples_{0};
    std::atomic<double> sampleRate_{48000.0};

    // ---- the output thread's, written by start() while it cannot run
    std::shared_ptr<const Recording> recording_; // held, never touched by render()
    const float* samples_ = nullptr;             // recording_'s samples
    int length_ = 0;
    int latency_ = 0;
    VoiceCore core_;
    std::array<float, kChunk> scratch_{};
    int silenceLeft_ = 0;     // zeros still to come before the input starts
    int inputIndex_ = 0;      // next sample of the recording to feed the core, wrapping
    int outputPosition_ = 0;  // p of the next output sample: negative until the core's latency has gone by
    int versionFade_ = 0;     // 0 (original) .. kFadeSamples (voice): the crossfade's progress
    int stopProgress_ = 0;    // 0 .. kFadeSamples, counted once the stop has been seen
    bool stopping_ = false;
    bool finished_ = false;
};

} // namespace fixomic::voice
