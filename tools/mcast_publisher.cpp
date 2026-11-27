// Publishes an ITCH session as MoldUDP64 over UDP multicast at a fixed message rate.
//
//   mcast_publisher --file data/synthetic.itch --group 239.1.1.1:26477 --iface 127.0.0.1 --rate 500000
//   mcast_publisher --pcap data/feed.pcap --group 239.1.1.1:26477 --iface 127.0.0.1

#include <chrono>
#include <cstdio>
#include <thread>

#include "args.hpp"
#include "lle/core/clock.hpp"
#include "lle/itch/file_source.hpp"
#include "lle/itch/parser.hpp"
#include "lle/net/moldudp64.hpp"
#include "lle/net/pcap.hpp"
#include "lle/net/udp_receiver.hpp"

using namespace lle;

namespace {
constexpr const char* kUsage = R"(mcast_publisher (--file FILE.itch | --pcap FILE.pcap) [options]
  --group IP:PORT   destination (default 239.1.1.1:26477)
  --iface ADDR      outgoing interface address (use 127.0.0.1 for local testing)
  --rate N          messages per second, 0 = as fast as possible (default 1000000)
  --session NAME    MoldUDP64 session name for --file (default LLE0000001)
  --ttl N           multicast TTL (default 1)
  --limit N         stop after N messages
  --start-delay-ms  wait before sending so receivers can join (default 500))";

// Spins until `deadline_ns`; sleeping is far too coarse at microsecond pacing.
void pace(uint64_t deadline_ns) {
  while (now_ns() < deadline_ns) {
  }
}
}  // namespace

int main(int argc, char** argv) {
  app::Args args(argc, argv, kUsage);
  const std::string group = args.str("group", "239.1.1.1:26477");
  const auto colon = group.rfind(':');
  if (colon == std::string::npos) args.fail("--group expects IP:PORT");
  const double rate = args.real("rate", 1'000'000.0);
  const auto limit = static_cast<uint64_t>(args.num("limit", 0));

  try {
    net::UdpMulticastSender tx(group.substr(0, colon), static_cast<uint16_t>(std::stoi(group.substr(colon + 1))),
                               args.str("iface", "0.0.0.0"), static_cast<int>(args.num("ttl", 1)));
    std::this_thread::sleep_for(std::chrono::milliseconds(args.num("start-delay-ms", 500)));

    const double ns_per_msg = rate > 0 ? 1e9 / rate : 0.0;
    uint64_t sent_msgs = 0, sent_pkts = 0, send_fail = 0;
    const uint64_t t0 = now_ns();
    auto send = [&](const void* p, std::size_t n, uint64_t msgs) {
      if (ns_per_msg > 0) pace(t0 + static_cast<uint64_t>(static_cast<double>(sent_msgs) * ns_per_msg));
      while (!tx.send(p, n)) {
        ++send_fail;  // ENOBUFS: back off briefly and retry
        std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
      sent_msgs += msgs;
      ++sent_pkts;
    };

    if (args.has("file")) {
      MappedFile file(args.str("file"));
      mold::PacketBuilder pb(args.str("session", "LLE0000001"));
      itch::for_each_raw(file.data(), file.size(), [&](const uint8_t* msg, std::size_t len) {
        if (limit && sent_msgs + pb.count() >= limit) return;
        if (!pb.fits(len)) {
          const uint16_t c = pb.count();
          const auto pkt = pb.flush();
          send(pkt.data(), pkt.size(), c);
        }
        pb.add(msg, static_cast<uint16_t>(len));
      });
      if (!pb.empty()) {
        const uint16_t c = pb.count();
        const auto pkt = pb.flush();
        send(pkt.data(), pkt.size(), c);
      }
      const auto eos = pb.end_of_session();
      for (int i = 0; i < 3; ++i) send(eos.data(), eos.size(), 0);
    } else if (args.has("pcap")) {
      net::PcapReader rd(args.str("pcap"));
      net::PcapPacket pkt;
      while (rd.next(pkt)) {
        net::UdpView v;
        if (!net::parse_udp_frame(pkt.data, pkt.caplen, v)) continue;
        mold::Header h{};
        const uint64_t msgs = mold::read_header(v.payload, v.len, h) && h.count != mold::kEndOfSession ? h.count : 0;
        send(v.payload, v.len, msgs);
        if (limit && sent_msgs >= limit) break;
      }
    } else {
      args.fail("need --file or --pcap");
    }

    const double secs = static_cast<double>(now_ns() - t0) / 1e9;
    std::printf("sent %llu messages in %llu packets over %.3fs (%.2fM msgs/s), send retries=%llu\n",
                static_cast<unsigned long long>(sent_msgs), static_cast<unsigned long long>(sent_pkts), secs,
                secs > 0 ? sent_msgs / secs / 1e6 : 0.0, static_cast<unsigned long long>(send_fail));
  } catch (const std::exception& e) {
    std::fprintf(stderr, "fatal: %s\n", e.what());
    return 1;
  }
  return 0;
}
