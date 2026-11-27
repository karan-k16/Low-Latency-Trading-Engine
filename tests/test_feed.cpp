#include <gtest/gtest.h>

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <thread>

#include "lle/feed/feed.hpp"
#include "lle/gen/itch_generator.hpp"
#include "lle/net/pcap_source.hpp"
#include "lle/net/udp_receiver.hpp"

using namespace lle;

namespace {

book::BookManagerConfig small_cfg() {
  book::BookManagerConfig c;
  c.expected_orders = 1 << 14;
  c.order_pool_chunk = 1 << 14;
  c.level_pool_chunk = 1 << 10;
  c.huge_pages = false;
  return c;
}

gen::GeneratorConfig gen_cfg() {
  gen::GeneratorConfig cfg;
  cfg.num_messages = 100'000;
  cfg.num_symbols = 5;
  return cfg;
}

void expect_books_equal(const book::BookManager& a, const book::BookManager& b) {
  ASSERT_EQ(a.live_orders(), b.live_orders());
  for (uint16_t loc = 1; loc <= 5; ++loc) {
    for (auto s : {book::Side::Buy, book::Side::Sell}) {
      const auto da = a.book(loc).depth(s, 10'000);
      const auto db = b.book(loc).depth(s, 10'000);
      ASSERT_EQ(da.size(), db.size());
      for (std::size_t i = 0; i < da.size(); ++i) {
        ASSERT_EQ(da[i].price, db[i].price);
        ASSERT_EQ(da[i].qty, db[i].qty);
        ASSERT_EQ(da[i].count, db[i].count);
      }
    }
  }
}

struct FeedFixture : ::testing::Test {
  std::string pcap_path;
  std::vector<uint8_t> stream;
  std::unique_ptr<book::BookManager> expected;

  void SetUp() override {
    pcap_path = (std::filesystem::temp_directory_path() /
                 ("lle_feed_test_" + std::to_string(::getpid()) + ".pcap"))
                    .string();
    gen::ItchGenerator g(gen_cfg());
    g.write_pcap(pcap_path);
    stream = g.generate_stream();
    expected = std::make_unique<book::BookManager>(small_cfg());
    itch::parse_stream(stream.data(), stream.size(), *expected);
  }
  void TearDown() override { std::filesystem::remove(pcap_path); }
};

}  // namespace

TEST_F(FeedFixture, InlinePcapReplayRebuildsSameBooks) {
  book::BookManager books(small_cfg());
  feed::InlineFeed f(books, /*measure=*/true);
  net::PcapUdpSource src(pcap_path, 26477);
  while (src.poll([&](const uint8_t* p, std::size_t n, uint64_t ts) { f.on_packet(p, n, ts); })) {
  }
  EXPECT_TRUE(f.session().stats().end_of_session);
  EXPECT_EQ(f.session().stats().gaps, 0u);
  EXPECT_GT(f.session().stats().messages, gen_cfg().num_messages);
  EXPECT_EQ(f.histogram().count(), f.session().stats().messages);
  expect_books_equal(books, *expected);
}

TEST_F(FeedFixture, PipelineAcrossThreadsRebuildsSameBooks) {
  book::BookManager books(small_cfg());
  feed::MsgQueue q(1024);  // small queue to exercise backpressure
  feed::RxStage rx(q);
  feed::BookStage bk(books, q, true);
  std::atomic<bool> done{false};
  std::thread consumer([&] {
    while (true)
      if (bk.drain() == 0 && done.load(std::memory_order_acquire) && q.empty()) break;
  });
  net::PcapUdpSource src(pcap_path);
  while (src.poll([&](const uint8_t* p, std::size_t n, uint64_t ts) { rx.on_packet(p, n, ts); })) {
  }
  done.store(true, std::memory_order_release);
  consumer.join();
  EXPECT_EQ(bk.processed(), rx.session().stats().messages);
  EXPECT_EQ(bk.histogram().count(), bk.processed());
  expect_books_equal(books, *expected);
}

// Real kernel sockets over loopback multicast. Skipped where the environment
// does not route multicast on the loopback interface.
TEST_F(FeedFixture, LoopbackMulticastEndToEnd) {
  const uint16_t port = static_cast<uint16_t>(31000 + ::getpid() % 2000);
  std::unique_ptr<net::UdpMulticastReceiver> rx;
  try {
    net::UdpReceiverConfig rc;
    rc.group = "239.255.10.1";
    rc.port = port;
    rc.interface = "127.0.0.1";
    rx = std::make_unique<net::UdpMulticastReceiver>(rc);
  } catch (const std::exception& e) {
    GTEST_SKIP() << "multicast join failed: " << e.what();
  }

  book::BookManager books(small_cfg());
  feed::InlineFeed f(books, true);
  std::atomic<bool> sender_done{false};
  std::thread sender([&] {
    net::UdpMulticastSender tx("239.255.10.1", port, "127.0.0.1");
    net::PcapReader rd(pcap_path);
    net::PcapPacket pkt;
    int i = 0;
    while (rd.next(pkt)) {
      net::UdpView v;
      if (!net::parse_udp_frame(pkt.data, pkt.caplen, v)) continue;
      while (!tx.send(v.payload, v.len)) std::this_thread::sleep_for(std::chrono::microseconds(20));
      if (++i % 16 == 0) std::this_thread::sleep_for(std::chrono::microseconds(100));  // stay under rcvbuf
    }
    sender_done = true;
  });

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  auto last_rx = std::chrono::steady_clock::now();
  while (!f.session().stats().end_of_session && std::chrono::steady_clock::now() < deadline) {
    if (rx->poll([&](const uint8_t* p, std::size_t n, uint64_t ts) { f.on_packet(p, n, ts); }))
      last_rx = std::chrono::steady_clock::now();
    else if (sender_done && std::chrono::steady_clock::now() - last_rx > std::chrono::seconds(1))
      break;
  }
  sender.join();
  if (rx->datagrams() == 0) GTEST_SKIP() << "no multicast traffic received on loopback";
  EXPECT_TRUE(f.session().stats().end_of_session);
  EXPECT_EQ(f.session().stats().gaps, 0u);
  expect_books_equal(books, *expected);
}
