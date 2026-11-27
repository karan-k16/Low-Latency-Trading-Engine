#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include "lle/core/compiler.hpp"

namespace lle {

// Open-addressing hash map from uint64 keys to small trivially-copyable values.
// Linear probing over a flat array (one cache line usually covers the probe
// sequence), Fibonacci hashing, and backward-shift deletion so there are no
// tombstones and probe lengths stay short under heavy add/delete churn.
// Fibonacci rather than identity hashing because NASDAQ order references come
// from several interleaved +4 sequences; their low bits collide into long
// linear-probing clusters (measured 2.3x slower on a real session).
// The key ~0 is reserved as the empty marker.
template <typename V>
class U64HashMap {
  struct Entry {
    uint64_t key;
    V value;
  };

 public:
  static constexpr uint64_t kEmpty = ~0ull;

  explicit U64HashMap(std::size_t expected = 1 << 16) { rehash(capacity_for(expected)); }

  LLE_ALWAYS_INLINE V* find(uint64_t key) noexcept {
    std::size_t i = home(key);
    while (true) {
      Entry& e = slots_[i];
      if (e.key == key) return &e.value;
      if (e.key == kEmpty) return nullptr;
      i = (i + 1) & mask_;
    }
  }

  LLE_ALWAYS_INLINE const V* find(uint64_t key) const noexcept {
    return const_cast<U64HashMap*>(this)->find(key);
  }

  LLE_ALWAYS_INLINE void prefetch(uint64_t key) const noexcept { LLE_PREFETCH(&slots_[home(key)]); }

  // Returns false (and leaves the map unchanged) if the key already exists.
  LLE_ALWAYS_INLINE bool insert(uint64_t key, V value) {
    if (LLE_UNLIKELY((size_ + 1) * 2 > capacity_)) rehash(capacity_ * 2);
    std::size_t i = home(key);
    while (true) {
      Entry& e = slots_[i];
      if (e.key == kEmpty) {
        e.key = key;
        e.value = value;
        ++size_;
        return true;
      }
      if (e.key == key) return false;
      i = (i + 1) & mask_;
    }
  }

  LLE_ALWAYS_INLINE bool erase(uint64_t key) noexcept {
    std::size_t i = home(key);
    while (true) {
      if (slots_[i].key == key) break;
      if (slots_[i].key == kEmpty) return false;
      i = (i + 1) & mask_;
    }
    erase_at(i);
    return true;
  }

  // Finds and removes in a single probe sequence.
  LLE_ALWAYS_INLINE bool take(uint64_t key, V& out) noexcept {
    std::size_t i = home(key);
    while (true) {
      if (slots_[i].key == key) break;
      if (slots_[i].key == kEmpty) return false;
      i = (i + 1) & mask_;
    }
    out = slots_[i].value;
    erase_at(i);
    return true;
  }

  void clear() noexcept {
    for (std::size_t i = 0; i < capacity_; ++i) slots_[i].key = kEmpty;
    size_ = 0;
  }

  std::size_t size() const noexcept { return size_; }
  std::size_t capacity() const noexcept { return capacity_; }

  template <typename F>
  void for_each(F&& f) const {
    for (std::size_t i = 0; i < capacity_; ++i)
      if (slots_[i].key != kEmpty) f(slots_[i].key, slots_[i].value);
  }

 private:
  static std::size_t capacity_for(std::size_t expected) {
    std::size_t cap = 16;
    while (cap < expected * 2) cap <<= 1;
    return cap;
  }

  LLE_ALWAYS_INLINE std::size_t home(uint64_t key) const noexcept {
    return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> shift_);
  }

  LLE_ALWAYS_INLINE void erase_at(std::size_t i) noexcept {
    std::size_t j = i;
    while (true) {
      j = (j + 1) & mask_;
      if (slots_[j].key == kEmpty) break;
      const std::size_t h = home(slots_[j].key);
      // Move entry j back into the hole at i unless its home lies cyclically in (i, j].
      const bool stays = (i <= j) ? (i < h && h <= j) : (i < h || h <= j);
      if (!stays) {
        slots_[i] = slots_[j];
        i = j;
      }
    }
    slots_[i].key = kEmpty;
    --size_;
  }

  LLE_NOINLINE void rehash(std::size_t new_cap) {
    std::unique_ptr<Entry[]> old = std::move(slots_);
    const std::size_t old_cap = capacity_;
    slots_.reset(new Entry[new_cap]);
    capacity_ = new_cap;
    mask_ = new_cap - 1;
    shift_ = 64u - static_cast<unsigned>(__builtin_ctzll(new_cap));
    size_ = 0;
    for (std::size_t i = 0; i < new_cap; ++i) slots_[i].key = kEmpty;
    for (std::size_t i = 0; i < old_cap; ++i)
      if (old[i].key != kEmpty) insert(old[i].key, old[i].value);
  }

  std::unique_ptr<Entry[]> slots_;
  std::size_t capacity_{0};
  std::size_t mask_{0};
  unsigned shift_{64};
  std::size_t size_{0};
};

}  // namespace lle
