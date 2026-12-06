// prefetch(): asks the processor to start loading a cache line that will be
// read soon. A hint only: it changes nothing the program sees, so it cannot
// change a prediction. A compiler without the builtin gets a no-op.
#pragma once

#if defined(__GNUC__) || defined(__clang__)

namespace cpress::model {

// Into every level of the cache, for reading. The empty volatile asm keeps
// the call: GCC treats __builtin_prefetch as having no effect, and deleted
// calls to functions that only prefetch. It emits no instruction.
inline void prefetch(const void* address) noexcept {
    __builtin_prefetch(address);
    asm volatile("");
}

}  // namespace cpress::model

#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))

#include <xmmintrin.h>

namespace cpress::model {

// Into every level of the cache (_MM_HINT_T0), for reading.
inline void prefetch(const void* address) noexcept {
    _mm_prefetch(static_cast<const char*>(address), _MM_HINT_T0);
}

}  // namespace cpress::model

#else

namespace cpress::model {

inline void prefetch(const void* /*address*/) noexcept {}

}  // namespace cpress::model

#endif
