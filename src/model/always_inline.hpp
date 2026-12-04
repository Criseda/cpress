// CPRESS_ALWAYS_INLINE: inlines a function at every call, where the
// compiler's own judgement would keep it out of line. Only for a function a
// measurement shows it pays for; the comment at each use says what was
// measured.
//
// A macro, and with prefetch.hpp one of the two preprocessor conditionals
// in model code: each compiler spells this its own way, and an attribute
// one compiler does not know is a warning on another. A compiler with
// neither spelling gets plain `inline`, which is correct, only slower.
#pragma once

#if defined(__GNUC__) || defined(__clang__)
#define CPRESS_ALWAYS_INLINE [[gnu::always_inline]] inline
#elif defined(_MSC_VER)
#define CPRESS_ALWAYS_INLINE __forceinline
#else
#define CPRESS_ALWAYS_INLINE inline
#endif
