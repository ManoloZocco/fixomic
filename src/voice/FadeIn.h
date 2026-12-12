#pragma once

#include <algorithm>

namespace fixomic::voice {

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

} // namespace fixomic::voice
