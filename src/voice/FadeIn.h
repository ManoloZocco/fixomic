#pragma once

#include <algorithm>
#include <cmath>

namespace fixomic::voice {

// The length of the short fades of the preview: the fade-in after an output change here, and the start,
// stop, wrap and version fades of PreviewPlayer (which takes it as its kFadeSamples). 10 ms at 48 kHz.
inline constexpr int kPreviewFadeSamples = 480;

// A linear fade-in over `length` samples, applied across successive buffers. The gain of the sample that
// is `index` samples into the ramp is index / length: 0 for the first, (length - 1) / length for the
// last one still inside the ramp, 1 from `length` on. Pure arithmetic: no allocation, lock or throw, so
// the render thread can use it.
inline float fadeInGain(int index, int length)
{
    if (length <= 0 || index >= length)
        return 1.0f;
    return static_cast<float>(std::max(index, 0)) / static_cast<float>(length);
}

// Multiplies the first samples of `mono` (n of them) by the ramp that begins `position` samples into it,
// and returns the position the next buffer begins at: min(position + n, length). Once position has
// reached `length` the buffer is left untouched.
inline int applyFadeIn(float* mono, int n, int position, int length)
{
    if (position >= length || n <= 0)
        return std::max(position, length);
    const int ramped = std::min(n, length - position);
    for (int i = 0; i < ramped; ++i)
        mono[i] *= fadeInGain(position + i, length);
    return position + ramped;
}

// Notices that the timeline of the render callbacks jumped: the sample time of a call is not the previous
// one plus the previous call's frames. That is what the render block sees when the default output moves
// to another device (even one of the same format, when the engine posts nothing and just goes on) and
// when the engine restarts: the first buffer on the new output starts at a level the signal has mid-word.
// Only the render thread touches it; plain members, no allocation, lock or throw.
struct TimelineJumpDetector {
    // Tolerance in frames. A sample-rate converter in the path (an output at 44.1 kHz fed from the
    // mixer's rate) may hand the callbacks timestamps that are off by a few frames on every buffer: that
    // is no jump, and taking it for one would restart the ramp on every buffer, a buzz over the whole
    // playback. The jumps seen on a real output change were 2820 to 29338 frames.
    static constexpr double kTolerance = 32.0;

    // `sampleTime` is the buffer's AudioTimeStamp::mSampleTime, `valid` whether the timestamp says so
    // (kAudioTimeStampSampleTimeValid), `frames` the buffer's length. Returns true when this buffer's
    // time differs from the expected one by more than kTolerance, in either direction. The first call
    // returns false (there is nothing to compare with: the player starts with silence and its own fade),
    // and a call without a valid sample time changes nothing and returns false.
    bool advance(double sampleTime, bool valid, int frames) noexcept
    {
        if (!valid)
            return false;
        const bool jumped = known_ && std::abs(sampleTime - expected_) > kTolerance;
        known_ = true;
        expected_ = sampleTime + frames;
        return jumped;
    }

private:
    bool known_ = false;
    double expected_ = 0.0;
};

// What the render block does after the signal is written: a jump in the timeline restarts the fade-in at
// 0, and the ramp is applied to the buffer wherever it stands (resting after kPreviewFadeSamples).
struct RenderFadeIn {
    void process(float* mono, int n, double sampleTime, bool timeValid) noexcept
    {
        if (detector.advance(sampleTime, timeValid, n))
            position = 0;
        if (position < kPreviewFadeSamples)
            position = applyFadeIn(mono, n, position, kPreviewFadeSamples);
    }

    TimelineJumpDetector detector;
    int position = kPreviewFadeSamples;   // how far into the ramp the next buffer is; resting = no fade
};

} // namespace fixomic::voice
