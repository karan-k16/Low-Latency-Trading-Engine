#include <benchmark/benchmark.h>

#include <memory>
#include <random>
#include <thread>
#include <unordered_map>
#include <vector>

#include "lle/book/book_manager.hpp"
#include "lle/core/clock.hpp"
#include "lle/core/hash_map.hpp"
#include "lle/core/memory_pool.hpp"
#include "lle/core/spsc_queue.hpp"
#include "lle/gen/itch_generator.hpp"
#include "lle/itch/codec.hpp"
#include "lle/itch/parser.hpp"
#include "lle/net/moldudp64.hpp"

using namespace lle;

namespace {

const std::vector<uint8_t>& synthetic_stream() {
  static const std::vector<uint8_t> s = [] {
    gen::GeneratorConfig cfg;
    cfg.num_messages = 2'000'000;
    cfg.num_symbols = 16;
    return gen::ItchGenerator(cfg).generate_stream();
  }();
  return s;
}

uint64_t count_messages(const std::vector<uint8_t>& s) {
  uint64_t n = 0;
  itch::for_each_raw(s.data(), s.size(), [&](const uint8_t*, std::size_t) { ++n; });
  return n;
}

struct DecodeAllHandler {
  uint64_t sink = 0;
  template <class M>
  void on(const M& m) {
    sink += m.timestamp;
  }
};

}  // namespace

static void BM_DecodeAddOrder(benchmark::State& state) {
  itch::AddOrder a;
  a.order_ref = 123456789;
  a.price = 1'234'500;
  a.shares = 300;
  itch::set_symbol(a.stock, "AAPL");
  uint8_t buf[64];
  itch::encode(a, buf);
  for (auto _ : state) {
    benchmark::DoNotOptimize(buf);
    itch::AddOrder m;
    itch::decode(buf, m);
    benchmark::DoNotOptimize(m);
  }
  state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_DecodeAddOrder);

static void BM_ParseStreamDecodeAll(benchmark::State& state) {
  const auto& s = synthetic_stream();
  const uint64_t n = count_messages(s);
  for (auto _ : state) {
    DecodeAllHandler h;
    itch::parse_stream(s.data(), s.size(), h);
    benchmark::DoNotOptimize(h.sink);
  }
  state.SetItemsProcessed(static_cast<int64_t>(state.iterations() * n));
  state.SetBytesProcessed(static_cast<int64_t>(state.iterations() * s.size()));
}
BENCHMARK(BM_ParseStreamDecodeAll)->Unit(benchmark::kMillisecond);

static void BM_BookManagerReplay(benchmark::State& state) {
  const auto& s = synthetic_stream();
  const uint64_t n = count_messages(s);
  for (auto _ : state) {
    state.PauseTiming();
    auto books = std::make_unique<book::BookManager>();
    state.ResumeTiming();
    itch::parse_stream(s.data(), s.size(), *books);
    benchmark::DoNotOptimize(books->live_orders());
    state.PauseTiming();
    books.reset();
    state.ResumeTiming();
  }
  state.SetItemsProcessed(static_cast<int64_t>(state.iterations() * n));
}
BENCHMARK(BM_BookManagerReplay)->Unit(benchmark::kMillisecond)->UseRealTime();

// Steady-state add + delete a few ticks from the touch on a populated book.
static void BM_BookAddDeleteNearTouch(benchmark::State& state) {
  book::BookManager bm;
  uint64_t id = 1;
  for (int i = 0; i < 50; ++i) {
    bm.add_order(1, id++, book::Side::Buy, static_cast<itch::Price>(1'000'000 - i * 100), 100);
    bm.add_order(1, id++, book::Side::Sell, static_cast<itch::Price>(1'000'100 + i * 100), 100);
  }
  std::mt19937 rng(1);
  std::vector<itch::Price> offs(4096);
  for (auto& o : offs) o = static_cast<itch::Price>((rng() % 5) * 100);
  std::size_t k = 0;
  for (auto _ : state) {
    const itch::Price p = 1'000'000 - offs[k++ & 4095];
    bm.add_order(1, id, book::Side::Buy, p, 100);
    bm.remove(id);
    ++id;
  }
  state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK(BM_BookAddDeleteNearTouch);

static void BM_U64HashMapInsertErase(benchmark::State& state) {
  U64HashMap<uint64_t> m(1 << 20);
  for (uint64_t i = 1; i <= 500'000; ++i) m.insert(i, i);
  uint64_t next = 500'001, oldest = 1;
  for (auto _ : state) {
    m.insert(next, next);
    ++next;
    m.erase(oldest++);
  }
  state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK(BM_U64HashMapInsertErase);

static void BM_StdUnorderedMapInsertErase(benchmark::State& state) {
  std::unordered_map<uint64_t, uint64_t> m;
  m.reserve(1 << 20);
  for (uint64_t i = 1; i <= 500'000; ++i) m.emplace(i, i);
  uint64_t next = 500'001, oldest = 1;
  for (auto _ : state) {
    m.emplace(next, next);
    ++next;
    m.erase(oldest++);
  }
  state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK(BM_StdUnorderedMapInsertErase);

struct alignas(8) Obj56 {
  uint64_t f[7];
};

static void BM_PoolAllocFree(benchmark::State& state) {
  ObjectPool<Obj56> pool(1 << 16);
  std::vector<Obj56*> live(1024);
  for (auto& p : live) p = pool.allocate();
  std::size_t i = 0;
  for (auto _ : state) {
    pool.deallocate(live[i & 1023]);
    live[i & 1023] = pool.allocate();
    benchmark::DoNotOptimize(live[i & 1023]);
    ++i;
  }
  state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_PoolAllocFree);

static void BM_NewDelete(benchmark::State& state) {
  std::vector<Obj56*> live(1024);
  for (auto& p : live) p = new Obj56;
  std::size_t i = 0;
  for (auto _ : state) {
    delete live[i & 1023];
    live[i & 1023] = new Obj56;
    benchmark::DoNotOptimize(live[i & 1023]);
    ++i;
  }
  for (auto* p : live) delete p;
  state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_NewDelete);

static void BM_SpscSingleThreadPushPop(benchmark::State& state) {
  SpscQueue<uint64_t> q(1024);
  uint64_t v = 0;
  for (auto _ : state) {
    q.try_push(v);
    q.try_pop(v);
    benchmark::DoNotOptimize(v);
  }
  state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_SpscSingleThreadPushPop);

// Cross-core throughput of 64-byte messages (the feed handler's slot size).
static void BM_SpscCrossThread64B(benchmark::State& state) {
  struct alignas(64) Slot {
    uint64_t v[8];
  };
  constexpr uint64_t kN = 2'000'000;
  for (auto _ : state) {
    SpscQueue<Slot> q(4096);
    std::thread prod([&] {
      Slot s{};
      for (uint64_t i = 0; i < kN; ++i) {
        s.v[0] = i;
        q.push(s);
      }
    });
    uint64_t got = 0, sum = 0;
    while (got < kN) {
      if (Slot* s = q.front()) {
        sum += s->v[0];
        q.pop();
        ++got;
      }
    }
    prod.join();
    benchmark::DoNotOptimize(sum);
  }
  state.SetItemsProcessed(static_cast<int64_t>(state.iterations() * kN));
}
BENCHMARK(BM_SpscCrossThread64B)->Unit(benchmark::kMillisecond)->UseRealTime();

static void BM_MoldSessionPackets(benchmark::State& state) {
  const auto& s = synthetic_stream();
  std::vector<std::string> packets;
  mold::PacketBuilder pb("BENCH");
  itch::for_each_raw(s.data(), s.size(), [&](const uint8_t* m, std::size_t len) {
    if (!pb.fits(len)) packets.emplace_back(pb.flush());
    pb.add(m, static_cast<uint16_t>(len));
  });
  uint64_t msgs = 0;
  for (auto _ : state) {
    mold::Session sess;
    uint64_t bytes = 0;
    for (const auto& p : packets)
      sess.on_packet(reinterpret_cast<const uint8_t*>(p.data()), p.size(),
                     [&](const uint8_t*, uint16_t len, uint64_t) { bytes += len; });
    msgs = sess.stats().messages;
    benchmark::DoNotOptimize(bytes);
  }
  state.SetItemsProcessed(static_cast<int64_t>(state.iterations() * msgs));
}
BENCHMARK(BM_MoldSessionPackets)->Unit(benchmark::kMillisecond);

static void BM_ClockCycles(benchmark::State& state) {
  for (auto _ : state) benchmark::DoNotOptimize(cycles());
}
BENCHMARK(BM_ClockCycles);

static void BM_ClockNowNs(benchmark::State& state) {
  for (auto _ : state) benchmark::DoNotOptimize(now_ns());
}
BENCHMARK(BM_ClockNowNs);

BENCHMARK_MAIN();
