#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <set>
#include <thread>
#include <unordered_map>
#include <vector>

#include "lle/core/clock.hpp"
#include "lle/core/hash_map.hpp"
#include "lle/core/histogram.hpp"
#include "lle/core/memory_pool.hpp"
#include "lle/core/spsc_queue.hpp"

using namespace lle;

TEST(SpscQueue, CapacityRoundsUpToPowerOfTwo) {
  SpscQueue<int> q(100);
  EXPECT_EQ(q.capacity(), 128u);
}

TEST(SpscQueue, FifoAndFullEmpty) {
  SpscQueue<int> q(4);
  int v;
  EXPECT_FALSE(q.try_pop(v));
  for (int i = 0; i < 4; ++i) EXPECT_TRUE(q.try_push(i));
  EXPECT_FALSE(q.try_push(99));
  EXPECT_EQ(q.size(), 4u);
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(q.try_pop(v));
    EXPECT_EQ(v, i);
  }
  EXPECT_TRUE(q.empty());
  // Wrap around many times.
  for (int i = 0; i < 1000; ++i) {
    ASSERT_TRUE(q.try_push(i));
    ASSERT_TRUE(q.try_pop(v));
    ASSERT_EQ(v, i);
  }
}

TEST(SpscQueue, FrontPopAndNonTrivialType) {
  SpscQueue<std::string> q(8);
  q.try_emplace("hello");
  q.try_emplace(5, 'x');
  ASSERT_NE(q.front(), nullptr);
  EXPECT_EQ(*q.front(), "hello");
  q.pop();
  EXPECT_EQ(*q.front(), "xxxxx");
  q.pop();
  EXPECT_EQ(q.front(), nullptr);
}

TEST(SpscQueue, PeekSeesOnlyPublishedElementsBehindFront) {
  SpscQueue<int> q(8);
  EXPECT_EQ(q.peek(0), nullptr);
  for (int i = 0; i < 5; ++i) q.try_push(i);
  ASSERT_NE(q.front(), nullptr);  // refreshes the consumer's cached head
  for (int i = 0; i < 5; ++i) {
    ASSERT_NE(q.peek(static_cast<std::size_t>(i)), nullptr);
    EXPECT_EQ(*q.peek(static_cast<std::size_t>(i)), i);
  }
  EXPECT_EQ(q.peek(5), nullptr);
  q.pop();
  q.pop();
  EXPECT_EQ(*q.peek(0), 2);
  EXPECT_EQ(*q.peek(2), 4);
  EXPECT_EQ(q.peek(3), nullptr);
}

TEST(SpscQueue, TwoThreadStressPreservesOrder) {
  constexpr uint64_t kN = 5'000'000;
  SpscQueue<uint64_t> q(1024);
  std::thread producer([&] {
    for (uint64_t i = 0; i < kN; ++i) q.push(i);
  });
  uint64_t expected = 0;
  bool ordered = true;
  while (expected < kN) {
    if (uint64_t* p = q.front()) {
      ordered &= (*p == expected);
      q.pop();
      ++expected;
    }
  }
  producer.join();
  EXPECT_TRUE(ordered);
  EXPECT_TRUE(q.empty());
}

TEST(ObjectPool, ReusesFreedSlotsLifo) {
  ObjectPool<uint64_t> pool(16, /*try_huge=*/false);
  uint64_t* a = pool.create(1);
  uint64_t* b = pool.create(2);
  EXPECT_NE(a, b);
  EXPECT_EQ(pool.in_use(), 2u);
  pool.destroy(b);
  uint64_t* c = pool.create(3);
  EXPECT_EQ(b, c);  // LIFO reuse keeps hot slots hot
  pool.destroy(a);
  pool.destroy(c);
  EXPECT_EQ(pool.in_use(), 0u);
}

TEST(ObjectPool, GrowsByChunksAndKeepsAddressesStable) {
  struct Obj {
    uint64_t a, b, c;
  };
  ObjectPool<Obj> pool(64, false);
  std::vector<Obj*> v;
  std::set<Obj*> unique;
  for (int i = 0; i < 1000; ++i) {
    Obj* o = pool.create(Obj{uint64_t(i), 0, 0});
    v.push_back(o);
    unique.insert(o);
  }
  EXPECT_EQ(unique.size(), 1000u);
  EXPECT_GE(pool.chunks(), 16u);
  for (int i = 0; i < 1000; ++i) EXPECT_EQ(v[i]->a, uint64_t(i));
  for (Obj* o : v) pool.destroy(o);
  EXPECT_EQ(pool.in_use(), 0u);
  EXPECT_EQ(reinterpret_cast<uintptr_t>(v[0]) % alignof(Obj), 0u);
}

TEST(U64HashMap, MatchesStdUnorderedMapUnderChurn) {
  U64HashMap<uint32_t> m(16);
  std::unordered_map<uint64_t, uint32_t> ref;
  std::mt19937_64 rng(7);
  for (int i = 0; i < 400'000; ++i) {
    const uint64_t key = rng() % 5000;  // small key space => lots of collisions and deletes
    const int op = static_cast<int>(rng() % 3);
    if (op == 0) {
      const bool inserted = m.insert(key, static_cast<uint32_t>(i));
      const bool ref_inserted = ref.emplace(key, static_cast<uint32_t>(i)).second;
      ASSERT_EQ(inserted, ref_inserted);
    } else if (op == 1) {
      ASSERT_EQ(m.erase(key), ref.erase(key) == 1);
    } else {
      const uint32_t* p = m.find(key);
      auto it = ref.find(key);
      ASSERT_EQ(p != nullptr, it != ref.end());
      if (p) {
        ASSERT_EQ(*p, it->second);
      }
    }
  }
  EXPECT_EQ(m.size(), ref.size());
  std::size_t seen = 0;
  m.for_each([&](uint64_t k, uint32_t v) {
    ++seen;
    EXPECT_EQ(ref.at(k), v);
  });
  EXPECT_EQ(seen, ref.size());
}

TEST(U64HashMap, TakeRemoves) {
  U64HashMap<int> m;
  m.insert(42, 7);
  int v = 0;
  EXPECT_TRUE(m.take(42, v));
  EXPECT_EQ(v, 7);
  EXPECT_FALSE(m.take(42, v));
  EXPECT_EQ(m.find(42), nullptr);
}

TEST(LatencyHistogram, BucketIndexRoundTrips) {
  for (uint64_t v : {0ull, 1ull, 63ull, 64ull, 65ull, 127ull, 128ull, 1000ull, 123456789ull, ~0ull}) {
    const auto i = LatencyHistogram::index_of(v);
    ASSERT_LT(i, LatencyHistogram::kBuckets);
    const uint64_t lo = LatencyHistogram::lower_bound_of(i);
    EXPECT_LE(lo, v);
    if (i + 1 < LatencyHistogram::kBuckets) {
      EXPECT_GT(LatencyHistogram::lower_bound_of(i + 1), v);
    }
  }
}

TEST(LatencyHistogram, PercentilesWithinRelativeError) {
  LatencyHistogram h;
  std::mt19937_64 rng(1);
  std::lognormal_distribution<double> d(6.0, 1.0);
  std::vector<uint64_t> xs;
  for (int i = 0; i < 200'000; ++i) {
    const auto x = static_cast<uint64_t>(d(rng));
    xs.push_back(x);
    h.record(x);
  }
  std::sort(xs.begin(), xs.end());
  for (double p : {50.0, 90.0, 99.0, 99.9}) {
    const double exact = static_cast<double>(xs[static_cast<std::size_t>(p / 100.0 * (xs.size() - 1))]);
    const double got = static_cast<double>(h.percentile(p));
    EXPECT_NEAR(got, exact, std::max(2.0, exact * 0.03)) << "p" << p;
  }
  EXPECT_EQ(h.min(), xs.front());
  EXPECT_EQ(h.max(), xs.back());
  EXPECT_EQ(h.count(), xs.size());
}

TEST(Clock, TicksAdvanceAndConvert) {
  const auto& clk = TickClock::instance();
  const uint64_t a = clk.ticks();
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  const uint64_t b = clk.ticks();
  ASSERT_GT(b, a);
  const double ms = static_cast<double>(clk.to_ns(b - a)) / 1e6;
  EXPECT_GT(ms, 15.0);
  EXPECT_LT(ms, 200.0);
}
