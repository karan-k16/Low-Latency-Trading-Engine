// Synthetic NASDAQ ITCH 5.0 generator.
//
//   itch_gen --out data/synthetic.itch --messages 5000000
//   itch_gen --pcap data/feed.pcap --messages 1000000 --dst 233.54.12.111:26477

#include <chrono>
#include <cstdio>

#include "args.hpp"
#include "lle/gen/itch_generator.hpp"

using namespace lle;

namespace {
constexpr const char* kUsage = R"(itch_gen [--out FILE.itch] [--pcap FILE.pcap] [options]
  --messages N      order-flow messages (default 1000000)
  --symbols N       instruments (default 8)
  --seed N          RNG seed (default 42)
  --rate R          simulated feed rate in msgs/s, sets timestamp spacing (default 2000000)
  --depth N         target resting orders per symbol (default 400)
  --no-admin        omit system events / directory / crosses
pcap options:
  --dst IP:PORT     multicast destination (default 233.54.12.111:26477)
  --session NAME    MoldUDP64 session (default LLE0000001)
  --per-packet N    max messages per packet (default: fill to 1400 bytes))";
}

int main(int argc, char** argv) {
  app::Args args(argc, argv, kUsage);
  if (!args.has("out") && !args.has("pcap")) args.fail("need --out and/or --pcap");

  gen::GeneratorConfig cfg;
  cfg.num_messages = static_cast<std::size_t>(args.num("messages", 1'000'000));
  cfg.num_symbols = static_cast<std::size_t>(args.num("symbols", 8));
  cfg.seed = static_cast<uint64_t>(args.num("seed", 42));
  cfg.msgs_per_sec = args.real("rate", 2'000'000.0);
  cfg.target_orders_per_symbol = static_cast<std::size_t>(args.num("depth", 400));
  cfg.include_admin = !args.has("no-admin");

  try {
    gen::ItchGenerator g(cfg);
    const auto t0 = std::chrono::steady_clock::now();
    if (args.has("out")) {
      g.write_file(args.str("out"));
      std::printf("wrote %s\n", args.str("out").c_str());
    }
    if (args.has("pcap")) {
      gen::ItchGenerator::PcapOptions po;
      const std::string dst = args.str("dst", "233.54.12.111:26477");
      const auto colon = dst.rfind(':');
      if (colon == std::string::npos) args.fail("--dst expects IP:PORT");
      po.dst_ip = dst.substr(0, colon);
      po.dst_port = static_cast<uint16_t>(std::stoi(dst.substr(colon + 1)));
      po.session = args.str("session", po.session);
      po.max_messages_per_packet = static_cast<std::size_t>(args.num("per-packet", 0));
      g.write_pcap(args.str("pcap"), po);
      std::printf("wrote %s\n", args.str("pcap").c_str());
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const auto& s = g.stats();
    std::printf("%llu messages, %.1f MB, %d symbols, generated in %.2fs\nmix:",
                static_cast<unsigned long long>(s.total), static_cast<double>(s.bytes) / 1e6,
                static_cast<int>(cfg.num_symbols), secs);
    for (int t = 0; t < 128; ++t)
      if (s.by_type[t])
        std::printf(" %c=%.2f%%", t, 100.0 * static_cast<double>(s.by_type[t]) / static_cast<double>(s.total));
    std::printf("\n");
  } catch (const std::exception& e) {
    std::fprintf(stderr, "fatal: %s\n", e.what());
    return 1;
  }
  return 0;
}
