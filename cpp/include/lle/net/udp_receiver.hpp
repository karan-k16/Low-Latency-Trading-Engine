#pragma once

#include <sys/socket.h>
#if defined(__linux__)
#include <sys/types.h>
#endif

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "lle/core/clock.hpp"
#include "lle/core/compiler.hpp"

namespace lle::net {

struct UdpReceiverConfig {
  std::string group{"239.1.1.1"};   // multicast group (or unicast bind address if not multicast)
  uint16_t port{26477};
  std::string interface{"0.0.0.0"};  // local interface address used for the IGMP join
  int rcvbuf_bytes{32 << 20};
  bool busy_poll{true};              // non-blocking socket, caller spins
};

// Kernel-socket multicast receiver. On Linux it drains up to kBatch datagrams
// per syscall with recvmmsg(2); elsewhere it falls back to recvfrom in a loop.
// Payloads are delivered in place from preallocated buffers.
class UdpMulticastReceiver {
 public:
  static constexpr std::size_t kBatch = 32;
  static constexpr std::size_t kMaxDatagram = 2048;

  explicit UdpMulticastReceiver(const UdpReceiverConfig& cfg);
  ~UdpMulticastReceiver();
  UdpMulticastReceiver(const UdpMulticastReceiver&) = delete;
  UdpMulticastReceiver& operator=(const UdpMulticastReceiver&) = delete;

  // cb(const uint8_t* payload, size_t len, uint64_t rx_ticks). Returns datagrams processed.
  template <class F>
  LLE_ALWAYS_INLINE std::size_t poll(F&& cb) {
    const int n = receive_batch();
    if (n <= 0) return 0;
    const uint64_t ts = cycles();
    for (int i = 0; i < n; ++i) cb(bufs_[static_cast<std::size_t>(i)].data(), lens_[static_cast<std::size_t>(i)], ts);
    return static_cast<std::size_t>(n);
  }

  int fd() const noexcept { return fd_; }
  uint64_t datagrams() const noexcept { return datagrams_; }

 private:
  int receive_batch();

  int fd_{-1};
  uint64_t datagrams_{0};
  std::array<std::array<uint8_t, kMaxDatagram>, kBatch> bufs_{};
  std::array<std::size_t, kBatch> lens_{};
#if defined(__linux__)
  std::array<struct mmsghdr, kBatch> msgs_{};
  std::array<struct iovec, kBatch> iovs_{};
#endif
};

// Sends datagrams to a multicast group (used by the publisher tool and tests).
class UdpMulticastSender {
 public:
  UdpMulticastSender(const std::string& group, uint16_t port, const std::string& interface = "0.0.0.0",
                     int ttl = 1, bool loopback = true);
  ~UdpMulticastSender();
  UdpMulticastSender(const UdpMulticastSender&) = delete;
  UdpMulticastSender& operator=(const UdpMulticastSender&) = delete;

  bool send(const void* data, std::size_t len);

 private:
  int fd_{-1};
  std::array<uint8_t, 16> addr_{};  // sockaddr_in storage
};

}  // namespace lle::net
