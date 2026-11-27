#pragma once

#include <time.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <thread>

#include "lle/core/compiler.hpp"

#if defined(__x86_64__)
#include <x86intrin.h>
#endif

namespace lle {

// Monotonic wall clock in nanoseconds.
LLE_ALWAYS_INLINE uint64_t now_ns() noexcept {
#if defined(__APPLE__)
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#else
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1'000'000'000ull + static_cast<uint64_t>(ts.tv_nsec);
#endif
}

// Raw hardware counter. x86: invariant TSC (~CPU base frequency).
// aarch64: the generic timer (cntvct_el0). Apple silicon ticks at 24 MHz; recent
// macOS reports cntfrq = 1 GHz and scales the count, so values are in ns but
// still advance in ~41.7 ns steps (see TickClock::resolution_ns).
LLE_ALWAYS_INLINE uint64_t cycles() noexcept {
#if defined(__x86_64__)
  return __rdtsc();
#elif defined(__aarch64__)
  uint64_t v;
  asm volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(v)::"memory");
  return v;
#else
  return now_ns();
#endif
}

// Converts counter ticks to nanoseconds. Calibrated once at startup.
class TickClock {
 public:
  TickClock() {
    calibrate();
    uint64_t steps[201];
    for (auto& s : steps) {
      const uint64_t a = cycles();
      uint64_t b;
      while ((b = cycles()) == a) {
      }
      s = b - a;
    }
    std::nth_element(std::begin(steps), std::begin(steps) + 100, std::end(steps));
    resolution_ns_ = static_cast<double>(steps[100]) * ns_per_tick_;
  }

  LLE_ALWAYS_INLINE uint64_t ticks() const noexcept { return cycles(); }
  LLE_ALWAYS_INLINE uint64_t to_ns(uint64_t ticks) const noexcept {
    return static_cast<uint64_t>(static_cast<double>(ticks) * ns_per_tick_);
  }
  double ns_per_tick() const noexcept { return ns_per_tick_; }
  // Smallest observable step between two reads, which can be coarser than one tick.
  double resolution_ns() const noexcept { return resolution_ns_; }

  static const TickClock& instance() {
    static const TickClock clk;
    return clk;
  }

 private:
  void calibrate() {
#if defined(__aarch64__)
    uint64_t freq;
    asm volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    if (freq != 0) {
      ns_per_tick_ = 1e9 / static_cast<double>(freq);
      return;
    }
#endif
#if defined(__x86_64__) || defined(__aarch64__)
    const uint64_t t0 = now_ns();
    const uint64_t c0 = cycles();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const uint64_t t1 = now_ns();
    const uint64_t c1 = cycles();
    ns_per_tick_ = static_cast<double>(t1 - t0) / static_cast<double>(c1 - c0);
#else
    ns_per_tick_ = 1.0;
#endif
  }

  double ns_per_tick_{1.0};
  double resolution_ns_{1.0};
};

}  // namespace lle
