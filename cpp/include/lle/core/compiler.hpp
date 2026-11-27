#pragma once

#include <cstddef>

#define LLE_LIKELY(x) __builtin_expect(!!(x), 1)
#define LLE_UNLIKELY(x) __builtin_expect(!!(x), 0)
#if defined(LLE_PROFILE_FRAMES)
// Profiling build (-DLLE_PROFILE_FRAMES=ON): keep hot-path functions as real
// frames so perf/flame graphs can attribute time. Never use for timing numbers.
#define LLE_ALWAYS_INLINE inline __attribute__((noinline))
#else
#define LLE_ALWAYS_INLINE inline __attribute__((always_inline))
#endif
#define LLE_NOINLINE __attribute__((noinline))
#define LLE_PREFETCH(addr) __builtin_prefetch((addr))
#define LLE_PREFETCH_W(addr) __builtin_prefetch((addr), 1)

namespace lle {

// Apple M-series cores use 128-byte cache lines; x86 and most other ARM cores use 64.
#if defined(__APPLE__) && defined(__aarch64__)
inline constexpr std::size_t kCacheLine = 128;
#else
inline constexpr std::size_t kCacheLine = 64;
#endif

}  // namespace lle
