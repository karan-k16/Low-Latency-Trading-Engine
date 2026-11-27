#pragma once

#include <sys/mman.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <utility>
#include <vector>

#include "lle/core/compiler.hpp"

namespace lle {

// Allocates a page-aligned, pre-faulted region. On Linux it first tries 2 MiB
// huge pages (MAP_HUGETLB) to cut TLB misses, then falls back to normal pages.
class PageRegion {
 public:
  PageRegion() = default;
  explicit PageRegion(std::size_t bytes, bool try_huge = true) { allocate(bytes, try_huge); }
  ~PageRegion() { release(); }

  PageRegion(const PageRegion&) = delete;
  PageRegion& operator=(const PageRegion&) = delete;
  PageRegion(PageRegion&& o) noexcept { swap(o); }
  PageRegion& operator=(PageRegion&& o) noexcept {
    if (this != &o) {
      release();
      swap(o);
    }
    return *this;
  }

  void* data() const noexcept { return ptr_; }
  std::size_t size() const noexcept { return size_; }
  bool huge() const noexcept { return huge_; }

 private:
  void allocate(std::size_t bytes, [[maybe_unused]] bool try_huge) {
    if (bytes == 0) return;
#if defined(__linux__) && defined(MAP_HUGETLB)
    if (try_huge) {
      constexpr std::size_t kHuge = 2u << 20;
      const std::size_t hbytes = (bytes + kHuge - 1) & ~(kHuge - 1);
      void* p = ::mmap(nullptr, hbytes, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | MAP_POPULATE, -1, 0);
      if (p != MAP_FAILED) {
        ptr_ = p;
        size_ = hbytes;
        huge_ = true;
        return;
      }
    }
#endif
    const std::size_t page = 16384;  // safe multiple of 4K and Apple's 16K pages
    const std::size_t pbytes = (bytes + page - 1) & ~(page - 1);
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(__linux__)
    flags |= MAP_POPULATE;
#endif
    void* p = ::mmap(nullptr, pbytes, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (p == MAP_FAILED) throw std::bad_alloc();
#if defined(__linux__) && defined(MADV_HUGEPAGE)
    ::madvise(p, pbytes, MADV_HUGEPAGE);
#endif
    // Touch every page up front so the hot path never takes a page fault.
    std::memset(p, 0, pbytes);
    ptr_ = p;
    size_ = pbytes;
    huge_ = false;
  }

  void release() noexcept {
    if (ptr_) ::munmap(ptr_, size_);
    ptr_ = nullptr;
    size_ = 0;
  }

  void swap(PageRegion& o) noexcept {
    std::swap(ptr_, o.ptr_);
    std::swap(size_, o.size_);
    std::swap(huge_, o.huge_);
  }

  void* ptr_{nullptr};
  std::size_t size_{0};
  bool huge_{false};
};

// Fixed-size object pool backed by pre-faulted page regions with an intrusive
// LIFO free list. allocate()/deallocate() are a couple of loads and stores;
// LIFO reuse keeps recently freed (cache-hot) slots in circulation. When a
// chunk is exhausted the pool grows by another chunk of the same size (slow
// path) so it never fails outright under bursty load.
template <typename T>
class ObjectPool {
  union Slot {
    Slot* next;
    alignas(T) unsigned char storage[sizeof(T)];
  };

 public:
  explicit ObjectPool(std::size_t chunk_capacity = 1 << 16, bool try_huge = true)
      : chunk_capacity_(chunk_capacity ? chunk_capacity : 1), try_huge_(try_huge) {
    grow();
  }

  ObjectPool(const ObjectPool&) = delete;
  ObjectPool& operator=(const ObjectPool&) = delete;

  LLE_ALWAYS_INLINE T* allocate() {
    if (LLE_UNLIKELY(free_ == nullptr)) grow();
    Slot* s = free_;
    free_ = s->next;
    ++in_use_;
    return reinterpret_cast<T*>(s->storage);
  }

  LLE_ALWAYS_INLINE void deallocate(T* p) noexcept {
    Slot* s = reinterpret_cast<Slot*>(p);
    s->next = free_;
    free_ = s;
    --in_use_;
  }

  template <typename... Args>
  LLE_ALWAYS_INLINE T* create(Args&&... args) {
    return new (allocate()) T(std::forward<Args>(args)...);
  }

  LLE_ALWAYS_INLINE void destroy(T* p) noexcept {
    p->~T();
    deallocate(p);
  }

  std::size_t in_use() const noexcept { return in_use_; }
  std::size_t capacity() const noexcept { return chunks_.size() * chunk_capacity_; }
  std::size_t chunks() const noexcept { return chunks_.size(); }
  bool huge_pages() const noexcept { return !chunks_.empty() && chunks_.front().huge(); }

 private:
  LLE_NOINLINE void grow() {
    PageRegion region(sizeof(Slot) * chunk_capacity_, try_huge_);
    Slot* slots = static_cast<Slot*>(region.data());
    // Thread the free list so slot 0 is handed out first (sequential access).
    for (std::size_t i = chunk_capacity_; i-- > 0;) {
      slots[i].next = free_;
      free_ = &slots[i];
    }
    chunks_.push_back(std::move(region));
  }

  Slot* free_{nullptr};
  std::size_t in_use_{0};
  std::size_t chunk_capacity_;
  bool try_huge_;
  std::vector<PageRegion> chunks_;
};

}  // namespace lle
