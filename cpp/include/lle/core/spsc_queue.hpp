#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "lle/core/compiler.hpp"

namespace lle {

// Bounded single-producer / single-consumer lock-free ring buffer.
//
// - Capacity is rounded up to a power of two so the index wrap is a mask.
// - Head (written by the producer) and tail (written by the consumer) live on
//   separate cache lines, and each side keeps a private cached copy of the
//   other side's index so the shared line is only touched when the cached
//   view says the queue looks full/empty.
// - Indices are monotonically increasing 64-bit counters; they never wrap in
//   practice, which keeps the full/empty test a single subtraction.
template <typename T>
class SpscQueue {
  static_assert(std::is_nothrow_move_constructible_v<T> || std::is_trivially_copyable_v<T>,
                "SpscQueue element must be nothrow-movable");

 public:
  explicit SpscQueue(std::size_t capacity) {
    if (capacity < 2) capacity = 2;
    std::size_t cap = 1;
    while (cap < capacity) cap <<= 1;
    capacity_ = cap;
    mask_ = cap - 1;
    slots_ = static_cast<Slot*>(::operator new[](sizeof(Slot) * cap, std::align_val_t{kCacheLine}));
  }

  ~SpscQueue() {
    while (front()) pop();
    ::operator delete[](slots_, std::align_val_t{kCacheLine});
  }

  SpscQueue(const SpscQueue&) = delete;
  SpscQueue& operator=(const SpscQueue&) = delete;

  std::size_t capacity() const noexcept { return capacity_; }

  // ---- producer side ----

  template <typename... Args>
  LLE_ALWAYS_INLINE bool try_emplace(Args&&... args) noexcept(
      std::is_nothrow_constructible_v<T, Args&&...>) {
    const std::size_t head = head_.load(std::memory_order_relaxed);
    if (LLE_UNLIKELY(head - tail_cache_ >= capacity_)) {
      tail_cache_ = tail_.load(std::memory_order_acquire);
      if (head - tail_cache_ >= capacity_) return false;
    }
    new (&slots_[head & mask_].storage) T(std::forward<Args>(args)...);
    head_.store(head + 1, std::memory_order_release);
    return true;
  }

  LLE_ALWAYS_INLINE bool try_push(const T& v) noexcept(std::is_nothrow_copy_constructible_v<T>) {
    return try_emplace(v);
  }

  LLE_ALWAYS_INLINE bool try_push(T&& v) noexcept { return try_emplace(std::move(v)); }

  // Spins until there is room. Only use when the consumer is guaranteed to make progress.
  template <typename U>
  LLE_ALWAYS_INLINE void push(U&& v) {
    while (!try_emplace(std::forward<U>(v))) {
    }
  }

  // ---- consumer side ----

  LLE_ALWAYS_INLINE T* front() noexcept {
    const std::size_t tail = tail_.load(std::memory_order_relaxed);
    if (LLE_UNLIKELY(head_cache_ == tail)) {
      head_cache_ = head_.load(std::memory_order_acquire);
      if (head_cache_ == tail) return nullptr;
    }
    return std::launder(reinterpret_cast<T*>(&slots_[tail & mask_].storage));
  }

  // The element i places behind front(), or nullptr if it is not visible yet.
  // Only consults the cached head, so it never touches the producer's line;
  // meant for lookahead (prefetching), not for draining.
  LLE_ALWAYS_INLINE T* peek(std::size_t i) noexcept {
    const std::size_t tail = tail_.load(std::memory_order_relaxed);
    if (head_cache_ - tail <= i) return nullptr;
    return std::launder(reinterpret_cast<T*>(&slots_[(tail + i) & mask_].storage));
  }

  LLE_ALWAYS_INLINE void pop() noexcept {
    const std::size_t tail = tail_.load(std::memory_order_relaxed);
    std::launder(reinterpret_cast<T*>(&slots_[tail & mask_].storage))->~T();
    tail_.store(tail + 1, std::memory_order_release);
  }

  LLE_ALWAYS_INLINE bool try_pop(T& out) noexcept(std::is_nothrow_move_assignable_v<T>) {
    T* p = front();
    if (!p) return false;
    out = std::move(*p);
    pop();
    return true;
  }

  // Approximate when called concurrently; exact when quiescent.
  std::size_t size() const noexcept {
    const std::size_t head = head_.load(std::memory_order_acquire);
    const std::size_t tail = tail_.load(std::memory_order_acquire);
    return head - tail;
  }

  bool empty() const noexcept { return size() == 0; }

 private:
  struct Slot {
    alignas(T) unsigned char storage[sizeof(T)];
  };

  alignas(kCacheLine) std::atomic<std::size_t> head_{0};
  std::size_t tail_cache_{0};  // producer's view of tail_
  alignas(kCacheLine) std::atomic<std::size_t> tail_{0};
  std::size_t head_cache_{0};  // consumer's view of head_
  alignas(kCacheLine) Slot* slots_{nullptr};
  std::size_t capacity_{0};
  std::size_t mask_{0};
};

}  // namespace lle
