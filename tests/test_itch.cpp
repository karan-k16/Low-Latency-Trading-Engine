#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <tuple>
#include <vector>

#include "lle/core/endian.hpp"
#include "lle/gen/itch_generator.hpp"
#include "lle/itch/codec.hpp"
#include "lle/itch/parser.hpp"

using namespace lle;
using namespace lle::itch;

using AllMessages =
    std::tuple<SystemEvent, StockDirectory, StockTradingAction, RegShoRestriction, MarketParticipantPosition,
               MwcbDeclineLevel, MwcbStatus, IpoQuotingPeriodUpdate, LuldAuctionCollar, OperationalHalt, AddOrder,
               AddOrderMpid, OrderExecuted, OrderExecutedWithPrice, OrderCancel, OrderDelete, OrderReplace, Trade,
               CrossTrade, BrokenTrade, Noii, RetailPriceImprovement, DirectListingPriceDiscovery>;

template <class F, class... Ts>
void for_each_type(std::tuple<Ts...>*, F&& f) {
  (f(static_cast<Ts*>(nullptr)), ...);
}

TEST(Itch, FieldListsMatchSpecSizes) {
  for_each_type(static_cast<AllMessages*>(nullptr), [](auto* tag) {
    using M = std::remove_pointer_t<decltype(tag)>;
    EXPECT_EQ(wire_size<M>(), M::kSize) << "type " << M::kType;
    EXPECT_EQ(message_size(M::kType), M::kSize);
    EXPECT_LE(M::kSize, kMaxMessageSize);
  });
}

// Fills every byte of the wire form with a pattern, decodes, re-encodes, and
// checks the bytes survive unchanged. Exercises every field of every type.
TEST(Itch, EncodeDecodeRoundTripAllTypes) {
  for_each_type(static_cast<AllMessages*>(nullptr), [](auto* tag) {
    using M = std::remove_pointer_t<decltype(tag)>;
    uint8_t wire[64];
    wire[0] = static_cast<uint8_t>(M::kType);
    for (std::size_t i = 1; i < M::kSize; ++i) wire[i] = static_cast<uint8_t>(i * 37 + 11);
    M m = decode<M>(wire);
    uint8_t out[64] = {};
    ASSERT_EQ(encode(m, out), M::kSize);
    EXPECT_EQ(std::memcmp(wire, out, M::kSize), 0) << "type " << M::kType;
  });
}

TEST(Itch, DecodesHandBuiltAddOrder) {
  const uint8_t wire[] = {'A',
                          0x00, 0x01,                                      // locate
                          0x00, 0x02,                                      // tracking
                          0x00, 0x00, 0x00, 0x00, 0x01, 0x00,              // timestamp 256
                          0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0A,  // order ref 10
                          'B',
                          0x00, 0x00, 0x00, 0x64,                          // 100 shares
                          'A', 'A', 'P', 'L', ' ', ' ', ' ', ' ',
                          0x00, 0x16, 0xE3, 0x60};                         // 1,500,000 = $150.0000
  static_assert(sizeof(wire) == AddOrder::kSize);
  const AddOrder m = decode<AddOrder>(wire);
  EXPECT_EQ(m.stock_locate, 1);
  EXPECT_EQ(m.tracking_number, 2);
  EXPECT_EQ(m.timestamp, 256u);
  EXPECT_EQ(m.order_ref, 10u);
  EXPECT_EQ(m.side, 'B');
  EXPECT_EQ(m.shares, 100u);
  EXPECT_EQ(symbol_view(m.stock), "AAPL");
  EXPECT_EQ(m.price, 1'500'000u);
}

TEST(Itch, FortyEightBitTimestamp) {
  OrderDelete d;
  d.timestamp = (16ull * 3600 * 1'000'000'000ull) - 1;  // 15:59:59.999999999
  d.order_ref = 0xDEADBEEFCAFEull;
  uint8_t buf[OrderDelete::kSize];
  encode(d, buf);
  EXPECT_EQ(load_be48(buf + 5), d.timestamp);
  const auto back = decode<OrderDelete>(buf);
  EXPECT_EQ(back.timestamp, d.timestamp);
  EXPECT_EQ(back.order_ref, d.order_ref);
}

namespace {
struct CountingHandler {
  std::vector<char> seen;
  uint64_t add_shares = 0;
  void on(const AddOrder& m) {
    seen.push_back('A');
    add_shares += m.shares;
  }
  void on(const OrderExecuted&) { seen.push_back('E'); }
  void on(const SystemEvent& m) { seen.push_back(m.event_code); }
};

struct EverythingHandler {
  int count[128] = {};
  template <class M>
  void on(const M&) {
    ++count[static_cast<unsigned char>(M::kType)];
  }
};
}  // namespace

TEST(Parser, DispatchesOnlyHandledTypesAndBaseOverloads) {
  CountingHandler h;
  uint8_t buf[64];
  AddOrder a;
  a.shares = 300;
  encode(a, buf);
  EXPECT_TRUE(parse_message(buf, AddOrder::kSize, h));
  AddOrderMpid f;
  f.shares = 200;
  encode(f, buf);
  EXPECT_TRUE(parse_message(buf, AddOrderMpid::kSize, h));  // routed to on(const AddOrder&)
  OrderDelete d;
  encode(d, buf);
  EXPECT_TRUE(parse_message(buf, OrderDelete::kSize, h));  // known but unhandled: skipped
  EXPECT_EQ(h.seen, (std::vector<char>{'A', 'A'}));
  EXPECT_EQ(h.add_shares, 500u);
}

TEST(Parser, RejectsTruncatedAndUnknown) {
  CountingHandler h;
  uint8_t buf[64] = {};
  AddOrder a;
  encode(a, buf);
  EXPECT_FALSE(parse_message(buf, AddOrder::kSize - 1, h));
  buf[0] = 'z';
  EXPECT_FALSE(parse_message(buf, 40, h));
  EXPECT_FALSE(parse_message(buf, 0, h));
  EXPECT_TRUE(h.seen.empty());
}

TEST(Parser, StreamStopsAtPartialTrailingMessage) {
  std::vector<uint8_t> s;
  auto push = [&](auto m) {
    uint8_t buf[64];
    const std::size_t n = encode(m, buf);
    s.push_back(static_cast<uint8_t>(n >> 8));
    s.push_back(static_cast<uint8_t>(n));
    s.insert(s.end(), buf, buf + n);
  };
  SystemEvent se;
  se.event_code = 'O';
  push(se);
  push(AddOrder{});
  push(OrderExecuted{});
  const std::size_t full = s.size();
  push(AddOrder{});
  s.resize(s.size() - 5);  // chop the last message

  CountingHandler h;
  ParseStats st;
  EXPECT_EQ(parse_stream(s.data(), s.size(), h, &st), full);
  EXPECT_EQ(st.messages, 3u);
  EXPECT_EQ(st.truncated, 1u);
  EXPECT_EQ(h.seen, (std::vector<char>{'O', 'A', 'E'}));
}

TEST(Parser, GeneratedSessionContainsEveryMessageType) {
  gen::GeneratorConfig cfg;
  cfg.num_messages = 200'000;
  gen::ItchGenerator g(cfg);
  const auto stream = g.generate_stream();
  EverythingHandler h;
  ParseStats st;
  EXPECT_EQ(parse_stream(stream.data(), stream.size(), h, &st), stream.size());
  EXPECT_EQ(st.unknown, 0u);
  EXPECT_EQ(st.messages, g.stats().total);
  for (char t : std::string("SRHYLVWKJhAFECXDUPQBINO")) EXPECT_GT(h.count[static_cast<unsigned char>(t)], 0) << t;
}

TEST(Generator, IsDeterministicForSeed) {
  gen::GeneratorConfig cfg;
  cfg.num_messages = 20'000;
  gen::ItchGenerator a(cfg), b(cfg);
  EXPECT_EQ(a.generate_stream(), b.generate_stream());
  cfg.seed = 43;
  gen::ItchGenerator c(cfg);
  EXPECT_NE(a.generate_stream(), c.generate_stream());
}
