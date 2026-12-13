#include "voice/Preview.h"

namespace fixomic::voice {

namespace {

// Read and written on the message thread only: a plain pointer is enough.
Preview*& registered() noexcept {
    static Preview* preview = nullptr;
    return preview;
}

} // namespace

void setPreview(Preview* preview) noexcept { registered() = preview; }

Preview* preview() noexcept { return registered(); }

} // namespace fixomic::voice
