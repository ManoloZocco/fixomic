#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace fixomic {

// Whether the microphone clips, from the input meter's running count of clipped blocks
// (Meter::clippedBlocks), read about every 0.2 s (AppController's timer). A reading with at least one
// new clipped block counts; kTicksToWarn of them within kWindowSeconds turn it on: a single peak (a
// plosive, a cough) does not, speech at a gain that is too high does within a second. It goes off
// kQuietSeconds after the last such reading (long enough to stay on across the pauses of a
// conversation), at once when the microphone stops running, and on reset(). The first reading after a
// start or a reset is the baseline: blocks counted before it are not readings. Message thread.
class ClipWatch {
public:
    static constexpr int kTicksToWarn = 3;
    static constexpr double kWindowSeconds = 10.0;
    static constexpr double kQuietSeconds = 30.0;

    // `running`: the IO is open and the meter sees the microphone. Returns whether clipping() changed.
    bool update(std::uint32_t clippedBlocks, bool running, double nowSeconds);
    bool clipping() const;
    // The level is about to change (the volume was just set): forget the readings, off at once.
    void reset();

private:
    std::optional<std::uint32_t> baseline_;
    std::vector<double> clippedAt_;   // the readings with clipping, within kWindowSeconds
    double lastClippedAt_ = 0.0;      // the last of them, kept past the window for kQuietSeconds
    bool clipping_ = false;
};

} // namespace fixomic
