#include <gtest/gtest.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "lle/core/endian.hpp"
#include "lle/net/moldudp64.hpp"
#include "lle/net/packet.hpp"
#include "lle/net/pcap.hpp"

using namespace lle;

namespace {
std::vector<uint8_t> packet(uint64_t seq, const std::vector<std::string>& msgs, uint16_t count_override = 0) {
  std::vector<uint8_t> p(mold::kHeaderSize, 0);
  std::memcpy(p.data(), "SESSION001", 10);
  store_be64(p.data() + 10, seq);
  store_be16(p.data() + 18, count_override ? count_override : static_cast<uint16_t>(msgs.size()));
  for (const auto& m : msgs) {
    const std::size_t off = p.size();
    p.resize(off + 2 + m.size());
    store_be16(p.data() + off, static_cast<uint16_t>(m.size()));
    std::memcpy(p.data() + off + 2, m.data(), m.size());
  }
  return p;
}

struct Collector {
  std::vector<std::pair<uint64_t, std::string>> got;
  void operator()(const uint8_t* m, uint16_t len, uint64_t seq) {
    got.emplace_back(seq, std::string(reinterpret_cast<const char*>(m), len));
  }
};
}  // namespace

TEST(MoldSession, InOrderDelivery) {
  mold::Session s;
  Collector c;
  auto p1 = packet(1, {"a", "bb"});
  auto p2 = packet(3, {"ccc"});
  s.on_packet(p1.data(), p1.size(), std::ref(c));
  s.on_packet(p2.data(), p2.size(), std::ref(c));
  ASSERT_EQ(c.got.size(), 3u);
  EXPECT_EQ(c.got[0], (std::pair<uint64_t, std::string>{1, "a"}));
  EXPECT_EQ(c.got[2], (std::pair<uint64_t, std::string>{3, "ccc"}));
  EXPECT_EQ(s.expected(), 4u);
  EXPECT_EQ(s.stats().gaps, 0u);
  EXPECT_EQ(s.session(), "SESSION001");
}

TEST(MoldSession, DetectsGapAndSkipsAhead) {
  mold::Session s;
  Collector c;
  auto p1 = packet(1, {"a"});
  auto p2 = packet(5, {"e", "f"});
  s.on_packet(p1.data(), p1.size(), std::ref(c));
  s.on_packet(p2.data(), p2.size(), std::ref(c));
  EXPECT_EQ(s.stats().gaps, 1u);
  EXPECT_EQ(s.stats().missed, 3u);
  EXPECT_EQ(c.got.size(), 3u);
  EXPECT_EQ(s.expected(), 7u);
}

TEST(MoldSession, DropsDuplicatesAndPartialOverlap) {
  mold::Session s;
  Collector c;
  auto p1 = packet(1, {"a", "b", "c"});
  auto dup = packet(1, {"a", "b", "c"});
  auto overlap = packet(3, {"c", "d"});
  s.on_packet(p1.data(), p1.size(), std::ref(c));
  s.on_packet(dup.data(), dup.size(), std::ref(c));
  s.on_packet(overlap.data(), overlap.size(), std::ref(c));
  ASSERT_EQ(c.got.size(), 4u);
  EXPECT_EQ(c.got.back(), (std::pair<uint64_t, std::string>{4, "d"}));
  EXPECT_EQ(s.stats().duplicates, 4u);
}

TEST(MoldSession, HeartbeatRevealsGapAndEndOfSession) {
  mold::Session s;
  Collector c;
  auto p1 = packet(1, {"a"});
  auto hb = packet(4, {});
  auto eos = packet(4, {}, mold::kEndOfSession);
  s.on_packet(p1.data(), p1.size(), std::ref(c));
  s.on_packet(hb.data(), hb.size(), std::ref(c));
  EXPECT_EQ(s.stats().heartbeats, 1u);
  EXPECT_EQ(s.stats().missed, 2u);
  EXPECT_FALSE(s.stats().end_of_session);
  s.on_packet(eos.data(), eos.size(), std::ref(c));
  EXPECT_TRUE(s.stats().end_of_session);
}

TEST(MoldSession, MalformedPacketsAreCounted) {
  mold::Session s;
  Collector c;
  auto p = packet(1, {"abcdef"});
  s.on_packet(p.data(), 10, std::ref(c));            // shorter than the header
  s.on_packet(p.data(), p.size() - 2, std::ref(c));  // message runs past the end
  EXPECT_EQ(s.stats().malformed, 2u);
  EXPECT_TRUE(c.got.empty());
}

TEST(MoldBuilder, PacksUpToMaxPayloadAndSequences) {
  mold::PacketBuilder b("TEST", 10, 64);
  const uint8_t msg[20] = {};
  int packets = 0;
  mold::Session s;
  Collector c;
  for (int i = 0; i < 7; ++i) {
    if (!b.fits(sizeof(msg))) {
      auto p = b.flush();
      s.on_packet(reinterpret_cast<const uint8_t*>(p.data()), p.size(), std::ref(c));
      ++packets;
    }
    b.add(msg, sizeof(msg));
  }
  auto p = b.flush();
  s.on_packet(reinterpret_cast<const uint8_t*>(p.data()), p.size(), std::ref(c));
  ++packets;
  EXPECT_EQ(c.got.size(), 7u);
  EXPECT_EQ(c.got.front().first, 10u);
  EXPECT_EQ(c.got.back().first, 16u);
  EXPECT_EQ(packets, 4);  // max payload is clamped to 84 bytes: header + two 22-byte blocks
  EXPECT_EQ(s.stats().gaps, 0u);
}

TEST(Packet, BuildAndParseUdpFrame) {
  const std::string payload = "hello mold";
  uint8_t frame[128];
  const uint32_t dst = net::parse_ipv4("233.54.12.111");
  ASSERT_NE(dst, 0u);
  const std::size_t n = net::build_udp_frame(frame, sizeof(frame), reinterpret_cast<const uint8_t*>(payload.data()),
                                             payload.size(), net::parse_ipv4("10.0.0.1"), dst, 1234, 26477);
  ASSERT_EQ(n, net::kFrameOverhead + payload.size());
  EXPECT_EQ(frame[0], 0x01);  // multicast MAC
  EXPECT_EQ(frame[2], 0x5e);
  EXPECT_EQ(net::ipv4_checksum(frame + net::kEthHeader, 20), 0);  // valid header sums to 0
  net::UdpView v;
  ASSERT_TRUE(net::parse_udp_frame(frame, n, v));
  EXPECT_EQ(std::string(reinterpret_cast<const char*>(v.payload), v.len), payload);
  EXPECT_EQ(v.dst_port, 26477);
  EXPECT_EQ(v.dst_ip, dst);
  EXPECT_FALSE(net::parse_udp_frame(frame, n - 1, v));
  EXPECT_EQ(net::parse_ipv4("1.2.3"), 0u);
  EXPECT_EQ(net::parse_ipv4("256.1.1.1"), 0u);
}

TEST(Pcap, WriteReadRoundTrip) {
  const auto path = (std::filesystem::temp_directory_path() / "lle_test_roundtrip.pcap").string();
  {
    net::PcapWriter w(path, true);
    const uint8_t p1[] = {1, 2, 3};
    const uint8_t p2[] = {4, 5, 6, 7};
    w.write_udp(1'000'000'123ull, p1, sizeof(p1), 0x0A000001, 0xE9360C6F, 1, 2);
    w.write_udp(2'000'000'456ull, p2, sizeof(p2), 0x0A000001, 0xE9360C6F, 1, 2);
  }
  net::PcapReader r(path);
  EXPECT_TRUE(r.nanosecond());
  EXPECT_EQ(r.linktype(), 1u);
  net::PcapPacket pkt;
  ASSERT_TRUE(r.next(pkt));
  EXPECT_EQ(pkt.ts_ns, 1'000'000'123ull);
  net::UdpView v;
  ASSERT_TRUE(net::parse_udp_frame(pkt.data, pkt.caplen, v));
  EXPECT_EQ(v.len, 3u);
  ASSERT_TRUE(r.next(pkt));
  EXPECT_EQ(pkt.ts_ns, 2'000'000'456ull);
  EXPECT_FALSE(r.next(pkt));
  std::filesystem::remove(path);
}
