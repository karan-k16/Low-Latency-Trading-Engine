#pragma once

// Kernel-bypass receive path using DPDK poll-mode drivers. Compiled only with
// -DLLE_WITH_DPDK=ON (Linux). Works with physical NICs or virtual devices,
// e.g. --vdev=net_pcap0,rx_pcap=feed.pcap for replay or net_af_packet0,iface=eth0.

#if defined(LLE_HAS_DPDK)

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#pragma GCC diagnostic pop

#include "lle/core/clock.hpp"
#include "lle/core/compiler.hpp"
#include "lle/net/packet.hpp"

namespace lle::net {

struct DpdkConfig {
  std::vector<std::string> eal_args;  // e.g. {"-l","2","--no-huge","--vdev=net_pcap0,rx_pcap=x.pcap"}
  uint16_t port_id{0};
  uint16_t rx_queue{0};
  uint16_t rx_ring_size{1024};
  uint32_t mbufs{8191};
  uint16_t dst_port_filter{0};  // 0 = accept every UDP datagram
};

class DpdkReceiver {
 public:
  static constexpr uint16_t kBurst = 32;

  explicit DpdkReceiver(const DpdkConfig& cfg);
  ~DpdkReceiver();
  DpdkReceiver(const DpdkReceiver&) = delete;
  DpdkReceiver& operator=(const DpdkReceiver&) = delete;

  // cb(const uint8_t* udp_payload, size_t len, uint64_t rx_ticks). Returns frames received.
  // Payloads point straight into the mbufs (zero copy) and are only valid inside cb.
  // rx_ticks is taken per packet as it is dequeued from the burst (as the pcap
  // source does), so a backlogged burst does not charge each packet for the ones
  // processed before it.
  template <class F>
  LLE_ALWAYS_INLINE std::size_t poll(F&& cb) {
    rte_mbuf* bufs[kBurst];
    const uint16_t n = rte_eth_rx_burst(cfg_.port_id, cfg_.rx_queue, bufs, kBurst);
    if (n == 0) return 0;
    for (uint16_t i = 0; i < n; ++i) {
      if (i + 1 < n) LLE_PREFETCH(rte_pktmbuf_mtod(bufs[i + 1], const uint8_t*));
      const uint64_t ts = cycles();
      UdpView v;
      const uint8_t* frame = rte_pktmbuf_mtod(bufs[i], const uint8_t*);
      if (parse_udp_frame(frame, rte_pktmbuf_data_len(bufs[i]), v) &&
          (cfg_.dst_port_filter == 0 || v.dst_port == cfg_.dst_port_filter)) {
        cb(v.payload, v.len, ts);
      }
    }
    rte_pktmbuf_free_bulk(bufs, n);
    frames_ += n;
    return n;
  }

  uint64_t frames() const noexcept { return frames_; }
  std::string port_name() const;
  void print_stats() const;

 private:
  DpdkConfig cfg_;
  rte_mempool* pool_{nullptr};
  uint64_t frames_{0};
};

}  // namespace lle::net

#endif  // LLE_HAS_DPDK
