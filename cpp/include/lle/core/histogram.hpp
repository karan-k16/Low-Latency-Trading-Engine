#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include "lle/core/compiler.hpp"

namespace lle {

// Log-linear latency histogram (HDR-style). Values below 2^kSubBits are
// recorded exactly; above that each power-of-two range is split into
// 2^kSubBits linear sub-buckets, giving <= 1/2^kSubBits (~1.6%) relative
// error over the full uint64 range with a fixed 3.8k-bucket footprint.
class LatencyHistogram {
 public:
  static constexpr unsigned kSubBits = 6;
  static constexpr uint64_t kSubCount = 1ull << kSubBits;
  static constexpr std::size_t kBuckets = (64 - kSubBits + 1) * kSubCount;

  LLE_ALWAYS_INLINE void record(uint64_t v) noexcept {
    ++counts_[index_of(v)];
    ++total_;
    sum_ += v;
    if (v < min_) min_ = v;
    if (v > max_) max_ = v;
  }

  void merge(const LatencyHistogram& o) noexcept {
    for (std::size_t i = 0; i < kBuckets; ++i) counts_[i] += o.counts_[i];
    total_ += o.total_;
    sum_ += o.sum_;
    min_ = std::min(min_, o.min_);
    max_ = std::max(max_, o.max_);
  }

  void reset() noexcept { *this = LatencyHistogram{}; }

  uint64_t count() const noexcept { return total_; }
  uint64_t min() const noexcept { return total_ ? min_ : 0; }
  uint64_t max() const noexcept { return max_; }
  double mean() const noexcept { return total_ ? static_cast<double>(sum_) / total_ : 0.0; }

  // Value at percentile p in [0, 100]; reports the bucket midpoint clamped to [min, max].
  uint64_t percentile(double p) const noexcept {
    if (total_ == 0) return 0;
    if (p <= 0) return min();
    if (p >= 100) return max_;
    const uint64_t rank = static_cast<uint64_t>(p / 100.0 * static_cast<double>(total_) + 0.5);
    const uint64_t target = rank == 0 ? 1 : rank;
    uint64_t seen = 0;
    for (std::size_t i = 0; i < kBuckets; ++i) {
      seen += counts_[i];
      if (seen >= target) {
        const uint64_t lo = lower_bound_of(i);
        const uint64_t hi = lower_bound_of(i + 1);
        const uint64_t mid = lo + (hi - lo) / 2;
        return std::clamp(mid, min(), max_);
      }
    }
    return max_;
  }

  std::string summary(const char* unit = "ns") const {
    char buf[384];
    std::snprintf(buf, sizeof(buf),
                  "count=%llu min=%llu p50=%llu p90=%llu p99=%llu p99.9=%llu p99.99=%llu "
                  "max=%llu mean=%.1f (%s)",
                  static_cast<unsigned long long>(count()), static_cast<unsigned long long>(min()),
                  static_cast<unsigned long long>(percentile(50)),
                  static_cast<unsigned long long>(percentile(90)),
                  static_cast<unsigned long long>(percentile(99)),
                  static_cast<unsigned long long>(percentile(99.9)),
                  static_cast<unsigned long long>(percentile(99.99)),
                  static_cast<unsigned long long>(max()), mean(), unit);
    return buf;
  }

  // (value, cumulative fraction) pairs for non-empty buckets; handy for plotting.
  std::vector<std::pair<uint64_t, double>> cdf() const {
    std::vector<std::pair<uint64_t, double>> out;
    uint64_t seen = 0;
    for (std::size_t i = 0; i < kBuckets; ++i) {
      if (!counts_[i]) continue;
      seen += counts_[i];
      out.emplace_back(lower_bound_of(i), static_cast<double>(seen) / static_cast<double>(total_));
    }
    return out;
  }

  static LLE_ALWAYS_INLINE std::size_t index_of(uint64_t v) noexcept {
    if (v < kSubCount) return static_cast<std::size_t>(v);
    const unsigned msb = 63u - static_cast<unsigned>(__builtin_clzll(v));
    const unsigned shift = msb - kSubBits;
    return (static_cast<std::size_t>(shift + 1) << kSubBits) +
           static_cast<std::size_t>((v >> shift) - kSubCount);
  }

  static uint64_t lower_bound_of(std::size_t idx) noexcept {
    if (idx < kSubCount) return idx;
    if (idx >= kBuckets) return std::numeric_limits<uint64_t>::max();
    const std::size_t group = idx >> kSubBits;  // >= 1
    const uint64_t sub = idx & (kSubCount - 1);
    const unsigned shift = static_cast<unsigned>(group - 1);
    return (kSubCount + sub) << shift;
  }

 private:
  std::array<uint64_t, kBuckets> counts_{};
  uint64_t total_{0};
  uint64_t sum_{0};
  uint64_t min_{std::numeric_limits<uint64_t>::max()};
  uint64_t max_{0};
};

}  // namespace lle
