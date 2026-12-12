#pragma once

#include <memory>

#include "voice/PreviewSink.h"

namespace fixomic::mac {

// The Mac's output for replaying the user's voice in "Prova la tua voce": an AVAudioEngine with one
// mono AVAudioSourceNode at the sample rate given to start(), connected to the main mixer, which
// converts to the default output's rate and spreads the mono over its channels. It is separate from the
// fixomic engine and its private aggregate: it plays on whatever the default output is (headphones or
// speakers) and only while the preview runs.
//
// When the output changes (headphones plugged or unplugged, another default output) it restarts on the
// new one, fading in over the first 10 ms it delivers there (the playback position is not reset, so
// it resumes mid-speech and a jump from silence to the signal's level would click); if it cannot, it
// stops and calls onStopped once, on the main queue.
//
// Message thread only (start, stop, isRunning, destruction). The Render runs on a Core Audio thread;
// stop() and the destructor wait for a call in flight to return.
class PreviewOutput final : public voice::PreviewSink {
public:
    PreviewOutput();
    ~PreviewOutput() override;
    PreviewOutput(const PreviewOutput&) = delete;
    PreviewOutput& operator=(const PreviewOutput&) = delete;

    bool start(double sampleRate, Render render) override;
    void stop() override;
    bool isRunning() const override;

    // For tests: posts AVAudioEngineConfigurationChangeNotification for this output's engine from a
    // background thread, as the system does when the output changes. With `engineStopped` the engine is
    // stopped first (the system does that too), so the restart has something to do; with `restartFails`
    // that restart is made to fail.
    void simulateOutputChangeForTesting(bool engineStopped, bool restartFails);

    // For tests: how many times a restart on a new output has armed the fade-in (0 after a start; it survives a stop, so a failed restart can be checked).
    int fadeInsArmedForTesting() const;

private:
    struct Session;
    void handleConfigurationChange(const std::shared_ptr<Session>& session);

    std::shared_ptr<Session> session_;
    int fadeInsArmed_ = 0; // main thread only; reset by start()
};

} // namespace fixomic::mac
