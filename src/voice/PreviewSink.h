#pragma once

#include <functional>

namespace fixomic::voice {

// Where the preview of "Prova la tua voce" is heard: a mono output at a given sample rate that pulls
// its samples from a Render. A plain interface with no platform types, so that code in src/voice and
// src/app can use it and tests can replace it with a fake. The Mac's implementation is
// mac::PreviewOutput.
class PreviewSink {
public:
    // Fills `mono` with `n` samples. Called on the output's own (real-time) thread: it must not
    // allocate, lock or log.
    using Render = std::function<void(float* mono, int n)>;

    virtual ~PreviewSink() = default;

    // Starts the output at `sampleRate` (mono) and calls `render` from then on. False if it cannot
    // start (no output device, bad arguments); nothing is left running then. Starting a running sink
    // restarts it with the new arguments.
    virtual bool start(double sampleRate, Render render) = 0;

    // Synchronous: when it returns, `render` is never called again. Does not call onStopped.
    virtual void stop() = 0;

    virtual bool isRunning() const = 0;

    // How long a sample takes from the Render to the air: the output device's latency (its own, its
    // safety offset, its buffer and its stream's), read from the device the output is using at this
    // moment, not the one it started on (the system moves the audio between outputs by itself). Zero when
    // it is not running or cannot be read; a sink with nothing to report keeps the default. Message
    // thread only, never from the Render: it may allocate. The controller reads it as it stops the sink.
    virtual double outputLatencySeconds() const { return 0.0; }

    // Called on the message thread, once, when the output has stopped by itself (the output device
    // went away and the sink could not move to the new one). isRunning() is false by then.
    std::function<void()> onStopped;
};

} // namespace fixomic::voice
