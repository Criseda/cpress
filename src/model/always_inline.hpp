// CPRESS_ALWAYS_INLINE: inlines a function at every call, where the
// compiler would keep it out of line. Only where a measurement shows it
// pays; the comment at each use says why.
//
// A macro, because each compiler spells it differently and an unknown
// attribute is a warning. A compiler with neither spelling gets plain
// `inline`: correct, only slower.
#pragma once

#if defined(__GNUC__) || defined(__clang__)
#define CPRESS_ALWAYS_INLINE [[gnu::always_inline]] inline
#elif defined(_MSC_VER)
#define CPRESS_ALWAYS_INLINE __forceinline
#else
#define CPRESS_ALWAYS_INLINE inline
#endif
