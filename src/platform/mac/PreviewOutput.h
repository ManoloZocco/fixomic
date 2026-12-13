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
// new one; if it cannot, it stops and calls onStopped once, on the main queue.
//
// Whenever the timeline of the render calls jumps (the default output moved to another device, which the
// engine often follows without a notification, or the engine restarted) the first 10 ms it delivers are
// faded in from 0: the playback position is not reset, so it resumes mid-speech and would click.
//
// Message thread only (start, stop, isRunning, outputLatencySeconds, destruction). The Render runs on a
// Core Audio thread; stop() and the destructor wait for a call in flight to return.
class PreviewOutput final : public voice::PreviewSink {
public:
    PreviewOutput();
    ~PreviewOutput() override;
    PreviewOutput(const PreviewOutput&) = delete;
    PreviewOutput& operator=(const PreviewOutput&) = delete;

    bool start(double sampleRate, Render render) override;
    void stop() override;
    bool isRunning() const override;
    // The latency of the device the engine's output unit is using now (kAudioOutputUnitProperty_CurrentDevice
    // of the output node's audio unit), asked of the HAL at each call: the system moves the engine to
    // another output without a notification, so nothing is kept from start(). See
    // mac::deviceOutputLatencySeconds. 0 when it is not running or the device cannot be read.
    double outputLatencySeconds() const override;

    // For tests: posts AVAudioEngineConfigurationChangeNotification for this output's engine from a
    // background thread, as the system does when the output changes. With `engineStopped` the engine is
    // stopped first (the system does that too), so the restart has something to do; with `restartFails`
    // that restart is made to fail.
    void simulateOutputChangeForTesting(bool engineStopped, bool restartFails);

private:
    struct Session;
    void handleConfigurationChange(const std::shared_ptr<Session>& session);

    std::shared_ptr<Session> session_;
};

} // namespace fixomic::mac
