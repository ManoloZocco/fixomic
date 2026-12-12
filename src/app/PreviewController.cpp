#include "app/PreviewController.h"

#include <utility>

namespace fixomic {

namespace {

constexpr int kTimerHz = 30;

// A recording the player can play: with samples and a rate.
bool playable(const std::shared_ptr<const voice::Recording>& recording) {
    return recording != nullptr && !recording->samples.empty() && recording->sampleRate > 0.0;
}

} // namespace

PreviewController::PreviewController(std::unique_ptr<voice::PreviewSink> sink, Hooks hooks)
    : sink_(std::move(sink)), hooks_(std::move(hooks)) {
    jassert(sink_ != nullptr);
    sink_->onStopped = [this] { sinkStopped(); };
}

PreviewController::~PreviewController() {
    stopTimer();
    sink_->onStopped = nullptr;
    sink_->stop(); // synchronous: the output renders no more...
    player_.reset(); // ...so the player goes, with its reference to the recording
    pending_.reset();
    releaseAt_.reset();
    setMuted(false); // at once: the silence does not outlast the controller
}

void PreviewController::toggle(voice::VoiceProcessor& processor, voice::PreviewVersion version) {
    if (pending_ && pending_->processor == &processor) {
        // Asked for again while it waits for the fade out: the same version cancels, the other changes it.
        if (pending_->version == version) pending_.reset();
        else pending_->version = version;
        return;
    }
    if (player_ && !stopping_ && processor_ == &processor) {
        if (player_->version() == version) stop();
        else player_->setVersion(version); // the player crossfades
        return;
    }

    if (!playable(processor.recording())) return; // nothing to play: nothing changes, nothing is muted

    if (player_) {
        // Another processor, or the same one that is fading out: it starts once the output is silent.
        pending_ = Pending{&processor, version};
        beginStop();
        return;
    }
    startPlayback(processor, version);
}

void PreviewController::stop() {
    pending_.reset();
    beginStop();
}

voice::PreviewState PreviewController::state(const voice::VoiceProcessor& processor) const {
    voice::PreviewState state;
    state.callListening = hooks_.callListening && hooks_.callListening();
    if (pending_ && pending_->processor == &processor) {
        state.playing = true;
        state.version = pending_->version;
        if (const auto recording = processor.recording(); playable(recording))
            state.lengthSeconds = static_cast<double>(recording->samples.size()) / recording->sampleRate;
    } else if (player_ && !stopping_ && processor_ == &processor) {
        state.playing = true;
        state.version = player_->version();
        state.positionSeconds = player_->positionSeconds();
        state.lengthSeconds = player_->lengthSeconds();
    }
    return state;
}

void PreviewController::forget(const voice::VoiceProcessor& processor) {
    if (pending_ && pending_->processor == &processor) pending_.reset();
    if (player_ && processor_ == &processor) endPlayback();
}

void PreviewController::appActiveChanged(bool active) {
    if (!active) stop();
}

void PreviewController::startPlayback(voice::VoiceProcessor& processor, voice::PreviewVersion version) {
    auto recording = processor.recording();
    if (!playable(recording)) {
        scheduleRelease(); // the silence may be on already (a start that waited)
        return;
    }
    const double sampleRate = recording->sampleRate;

    // The player is made here, on the message thread, and starts while nothing can render it yet.
    auto player = std::make_unique<voice::PreviewPlayer>(processor);
    player->start(std::move(recording), version);
    if (!player->isPlaying()) {
        scheduleRelease();
        return;
    }

    // The silence first: not a sample of the output may reach fixomic Mic before it is on.
    setMuted(true);
    // The Render holds a plain pointer: nothing in it can be destroyed on the output's thread. The
    // player stays alive until the sink has stopped (endPlayback()).
    voice::PreviewPlayer* const raw = player.get();
    if (!sink_->start(sampleRate, [raw](float* mono, int n) { raw->render(mono, n); })) {
        scheduleRelease(); // `player` goes at the end of this scope: nothing ever rendered it
        return;
    }
    player_ = std::move(player);
    processor_ = &processor;
    stopping_ = false;
    updateTimer();
}

void PreviewController::beginStop() {
    if (!player_ || stopping_) return;
    stopping_ = true;
    stopDeadline_ = Clock::now() + std::chrono::milliseconds(kStopBoundMs);
    player_->requestStop();
}

void PreviewController::endPlayback() {
    sink_->stop();   // synchronous: after it the output never calls the Render again...
    player_.reset(); // ...so the player, and the recording it holds, can go (the message thread)
    processor_ = nullptr;
    stopping_ = false;

    if (pending_) {
        const Pending next = *pending_;
        pending_.reset();
        startPlayback(*next.processor, next.version); // keeps the silence on, or schedules its release
    } else {
        scheduleRelease();
    }
    updateTimer();
}

void PreviewController::sinkStopped() {
    if (player_) endPlayback();
}

void PreviewController::timerCallback() {
    if (player_) {
        // A stop is over when the output has made the player silent; but a stalled output never will,
        // and one that went away has nothing more to render.
        const bool silent = !player_->isPlaying();
        const bool overdue = stopping_ && Clock::now() >= stopDeadline_;
        if (silent || overdue || !sink_->isRunning()) endPlayback();
    }
    if (!player_ && releaseAt_ && Clock::now() >= *releaseAt_) setMuted(false);
    updateTimer();
}

void PreviewController::setMuted(bool muted) {
    releaseAt_.reset(); // on: a release in waiting is off; off: it has happened
    if (muted_ == muted) return;
    muted_ = muted;
    if (hooks_.mute) hooks_.mute(muted);
}

void PreviewController::scheduleRelease() {
    if (!muted_) return;
    releaseAt_ = Clock::now() + std::chrono::milliseconds(kUnmuteDelayMs);
    updateTimer();
}

void PreviewController::updateTimer() {
    const bool needed = player_ != nullptr || releaseAt_.has_value();
    if (needed && !isTimerRunning()) startTimerHz(kTimerHz);
    else if (!needed && isTimerRunning()) stopTimer();
}

} // namespace fixomic
