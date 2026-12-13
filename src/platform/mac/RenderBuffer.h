#pragma once

#include <CoreAudio/CoreAudioTypes.h>

#include <cstddef>
#include <cstring>

namespace fixomic::mac {

// The mono float buffer an output render block may write `frames` samples into: the list's first buffer
// when it has data for them. When it has not (no buffer, no data, or a buffer shorter than `frames`),
// whatever the list does hold is zeroed so that the output plays silence, and nullptr is returned: the
// caller reports silence too. No allocation, lock or throw: for the render thread.
inline float* monoOutputBuffer(AudioBufferList* list, std::size_t frames) noexcept
{
    if (list == nullptr)
        return nullptr;
    if (list->mNumberBuffers > 0 && list->mBuffers[0].mData != nullptr
        && list->mBuffers[0].mDataByteSize >= frames * sizeof(float))
        return static_cast<float*>(list->mBuffers[0].mData);
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i)
        if (list->mBuffers[i].mData != nullptr)
            std::memset(list->mBuffers[i].mData, 0, list->mBuffers[i].mDataByteSize);
    return nullptr;
}

} // namespace fixomic::mac
