#include "voice/PreviewPlayer.h"

#include <algorithm>

namespace fixomic::voice {

namespace {

// The gain of the loop's edges at output position p of a recording of `length` samples: a linear ramp up
// over the first kFadeSamples and down over the last ones. It is 0 at p = 0 (so the first sample after
// a wrap is silent) and 1 / kFadeSamples at the last one. Integer arithmetic until the division, so a
// full-scale position gives exactly 1.
float edgeGain(int p, int length) noexcept {
    const int edge = std::min(p, length - p);
    if (edge >= PreviewPlayer::kFadeSamples) return 1.0f;
    return static_cast<float>(std::max(edge, 0)) / PreviewPlayer::kFadeSamples;
}

} // namespace

PreviewPlayer::PreviewPlayer(const VoiceProcessor& processor) : processor_(processor) {}

void PreviewPlayer::start(std::shared_ptr<const Recording> recording, PreviewVersion version) {
    // Whatever the player did before is over: the output no longer reads it, so the old recording may
    // go here, on the message thread, and never on the output's.
    playing_.store(false, std::memory_order_release);
    recording_.reset();
    samples_ = nullptr;
    length_ = 0;
    positionSamples_.store(0, std::memory_order_relaxed);
    lengthSamples_.store(0, std::memory_order_relaxed);
    requested_.store(version, std::memory_order_relaxed);
    stopRequested_.store(false, std::memory_order_relaxed);

    if (!recording || recording->samples.empty() || !(recording->sampleRate > 0.0)) return;

    recording_ = std::move(recording);
    samples_ = recording_->samples.data();
    length_ = static_cast<int>(recording_->samples.size());
    sampleRate_.store(recording_->sampleRate, std::memory_order_relaxed);
    lengthSamples_.store(length_, std::memory_order_relaxed);

    latency_ = core_.prepare(recording_->sampleRate, kChunk); // allocates: the reason start() is not for a running output
    silenceLeft_ = kStartSilenceSamples;
    inputIndex_ = 0;
    outputPosition_ = -latency_;
    versionFade_ = version == PreviewVersion::voice ? kFadeSamples : 0; // starts on the version asked for
    stopProgress_ = 0;
    stopping_ = false;
    finished_ = false;

    // Everything above is the output thread's to read once it sees this: the release pairs with the
    // acquire at the top of render().
    playing_.store(true, std::memory_order_release);
}

// The requests are independent scalars: nothing else is published through them, so relaxed is enough;
// render() acts on them at its next call.
void PreviewPlayer::setVersion(PreviewVersion version) noexcept {
    requested_.store(version, std::memory_order_relaxed);
}

void PreviewPlayer::requestStop() noexcept { stopRequested_.store(true, std::memory_order_relaxed); }

// The acquire pairs with the release render() does when the stop fade is over: the caller that sees
// false knows the output has read the recording for the last time.
bool PreviewPlayer::isPlaying() const noexcept { return playing_.load(std::memory_order_acquire); }

PreviewVersion PreviewPlayer::version() const noexcept { return requested_.load(std::memory_order_relaxed); }

double PreviewPlayer::positionSeconds() const noexcept {
    return static_cast<double>(positionSamples_.load(std::memory_order_relaxed)) /
           sampleRate_.load(std::memory_order_relaxed);
}

double PreviewPlayer::lengthSeconds() const noexcept {
    return static_cast<double>(lengthSamples_.load(std::memory_order_relaxed)) /
           sampleRate_.load(std::memory_order_relaxed);
}

void PreviewPlayer::render(float* out, int n) noexcept {
    if (n <= 0) return;
    if (!playing_.load(std::memory_order_acquire)) {
        std::fill_n(out, n, 0.0f);
        return;
    }

    // Once per call: a parameter change or a request is heard from the next block on.
    const VoiceSettings settings = processor_.currentSettings();
    const bool wantVoice = requested_.load(std::memory_order_relaxed) == PreviewVersion::voice;
    if (stopRequested_.load(std::memory_order_relaxed)) stopping_ = true;

    int done = 0;
    while (done < n && !finished_) {
        const int count = std::min(n - done, kChunk);
        const int silent = std::min(silenceLeft_, count); // the leading zeros of the start
        const int live = count - silent;
        silenceLeft_ -= silent;

        // The core hears the recording whichever version is played, so that a switch finds it in a
        // steady state and Voce's output is as continuous as the recording is.
        for (int j = 0; j < live; ++j) {
            scratch_[static_cast<size_t>(j)] = samples_[inputIndex_];
            if (++inputIndex_ == length_) inputIndex_ = 0;
        }
        if (live > 0) core_.process(scratch_.data(), live, settings);

        for (int j = 0; j < count; ++j) {
            // The crossfade moves a step per sample toward the requested version, in integers so that it
            // lands exactly on 0 or 1.
            if (wantVoice) versionFade_ = std::min(versionFade_ + 1, kFadeSamples);
            else versionFade_ = std::max(versionFade_ - 1, 0);

            float y = 0.0f;
            if (j >= silent) {
                const int p = outputPosition_;
                if (p >= 0) {
                    const float weight = static_cast<float>(versionFade_) / kFadeSamples;
                    const float original = samples_[p];
                    const float voice = scratch_[static_cast<size_t>(j - silent)];
                    y = (original * (1.0f - weight) + voice * weight) * edgeGain(p, length_);
                }
                if (++outputPosition_ == length_) outputPosition_ = 0;
            }

            if (stopping_) {
                stopProgress_ = std::min(stopProgress_ + 1, kFadeSamples);
                y *= static_cast<float>(kFadeSamples - stopProgress_) / kFadeSamples;
                if (stopProgress_ == kFadeSamples) finished_ = true;
            }
            out[done + j] = y;
        }
        done += count;
    }
    if (done < n) std::fill(out + done, out + n, 0.0f); // the stop fade ended inside this call

    // Position of the next output sample; nothing else is published with it.
    positionSamples_.store(std::max(outputPosition_, 0), std::memory_order_relaxed);
    if (finished_) playing_.store(false, std::memory_order_release);
}

} // namespace fixomic::voice
