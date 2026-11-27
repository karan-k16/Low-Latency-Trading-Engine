#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "lle/core/clock.hpp"
#include "lle/core/compiler.hpp"
#include "lle/net/packet.hpp"
#include "lle/net/pcap.hpp"

namespace lle::net {

// Replays UDP payloads from a pcap file through the same poll() interface as
// the live receivers, so the feed handler is agnostic to its packet source.
class PcapUdpSource {
 public:
  explicit PcapUdpSource(const std::string& path, uint16_t dst_port_filter = 0)
      : reader_(path), port_filter_(dst_port_filter) {}

  template <class F>
  LLE_ALWAYS_INLINE std::size_t poll(F&& cb, std::size_t max_packets = 32) {
    std::size_t n = 0;
    PcapPacket pkt;
    while (n < max_packets && reader_.next(pkt)) {
      UdpView v;
      if (!parse_udp_frame(pkt.data, pkt.caplen, v)) continue;
      if (port_filter_ && v.dst_port != port_filter_) continue;
      cb(v.payload, v.len, cycles());
      ++n;
    }
    if (n == 0) done_ = true;
    return n;
  }

  bool done() const noexcept { return done_; }
  void rewind() noexcept {
    reader_.rewind();
    done_ = false;
  }

 private:
  PcapReader reader_;
  uint16_t port_filter_;
  bool done_{false};
};

}  // namespace lle::net
