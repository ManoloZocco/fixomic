#include "core/ClipWatch.h"

#include <algorithm>

namespace fixomic {

bool ClipWatch::update(std::uint32_t clippedBlocks, bool running, double nowSeconds) {
    const bool was = clipping_;
    if (!running) {
        reset();
        return clipping_ != was;
    }
    if (!baseline_) {
        baseline_ = clippedBlocks;
        return false;
    }
    const std::uint32_t added = clippedBlocks - *baseline_;   // unsigned: wraps around like the count
    baseline_ = clippedBlocks;
    clippedAt_.erase(std::remove_if(clippedAt_.begin(), clippedAt_.end(),
                                    [&](double t) { return nowSeconds - t > kWindowSeconds; }),
                     clippedAt_.end());
    if (added > 0) {
        clippedAt_.push_back(nowSeconds);
        lastClippedAt_ = nowSeconds;
        if (static_cast<int>(clippedAt_.size()) >= kTicksToWarn) clipping_ = true;
    } else if (clipping_ && nowSeconds - lastClippedAt_ >= kQuietSeconds) {
        clipping_ = false;
    }
    return clipping_ != was;
}

bool ClipWatch::clipping() const { return clipping_; }

void ClipWatch::reset() {
    baseline_.reset();
    clippedAt_.clear();
    clipping_ = false;
}

} // namespace fixomic
