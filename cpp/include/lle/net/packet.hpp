#pragma once

// Minimal in-place Ethernet / IPv4 / UDP header handling shared by the pcap
// and DPDK paths (both hand us raw L2 frames).

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "lle/core/compiler.hpp"
#include "lle/core/endian.hpp"

namespace lle::net {

inline constexpr std::size_t kEthHeader = 14;
inline constexpr std::size_t kIpv4MinHeader = 20;
inline constexpr std::size_t kUdpHeader = 8;
inline constexpr std::size_t kFrameOverhead = kEthHeader + kIpv4MinHeader + kUdpHeader;

struct UdpView {
  const uint8_t* payload{nullptr};
  std::size_t len{0};
  uint32_t src_ip{0};
  uint32_t dst_ip{0};
  uint16_t src_port{0};
  uint16_t dst_port{0};
};

// Returns false for anything that is not a well-formed IPv4/UDP frame.
LLE_ALWAYS_INLINE bool parse_udp_frame(const uint8_t* frame, std::size_t len, UdpView& out) {
  std::size_t off = 12;
  if (LLE_UNLIKELY(len < kFrameOverhead)) return false;
  uint16_t ethertype = load_be16(frame + off);
  off += 2;
  while (ethertype == 0x8100 || ethertype == 0x88A8) {  // VLAN / QinQ tags
    if (off + 4 > len) return false;
    ethertype = load_be16(frame + off + 2);
    off += 4;
  }
  if (LLE_UNLIKELY(ethertype != 0x0800)) return false;
  const uint8_t* ip = frame + off;
  if (off + kIpv4MinHeader > len) return false;
  const std::size_t ihl = static_cast<std::size_t>(ip[0] & 0x0F) * 4;
  if (LLE_UNLIKELY((ip[0] >> 4) != 4 || ihl < kIpv4MinHeader || ip[9] != 17)) return false;
  off += ihl;
  if (off + kUdpHeader > len) return false;
  const uint8_t* udp = frame + off;
  const std::size_t udp_len = load_be16(udp + 4);
  if (LLE_UNLIKELY(udp_len < kUdpHeader || off + udp_len > len)) return false;
  out.src_ip = load_be32(ip + 12);
  out.dst_ip = load_be32(ip + 16);
  out.src_port = load_be16(udp);
  out.dst_port = load_be16(udp + 2);
  out.payload = udp + kUdpHeader;
  out.len = udp_len - kUdpHeader;
  return true;
}

inline uint16_t ipv4_checksum(const uint8_t* hdr, std::size_t len) {
  uint32_t sum = 0;
  for (std::size_t i = 0; i + 1 < len; i += 2) sum += load_be16(hdr + i);
  while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
  return static_cast<uint16_t>(~sum);
}

// Builds an Ethernet/IPv4/UDP frame around `payload`. Multicast destinations
// get the standard 01:00:5e MAC mapping. Returns frame length, 0 if `cap` is too small.
inline std::size_t build_udp_frame(uint8_t* out, std::size_t cap, const uint8_t* payload, std::size_t len,
                                   uint32_t src_ip, uint32_t dst_ip, uint16_t src_port, uint16_t dst_port) {
  const std::size_t total = kFrameOverhead + len;
  if (total > cap || len > 65507) return 0;
  uint8_t* eth = out;
  const bool mcast = (dst_ip >> 28) == 0xE;
  if (mcast) {
    const uint8_t mac[6] = {0x01, 0x00, 0x5e, static_cast<uint8_t>((dst_ip >> 16) & 0x7F),
                            static_cast<uint8_t>(dst_ip >> 8), static_cast<uint8_t>(dst_ip)};
    std::memcpy(eth, mac, 6);
  } else {
    const uint8_t mac[6] = {0x02, 0, 0, 0, 0, 0x02};
    std::memcpy(eth, mac, 6);
  }
  const uint8_t src_mac[6] = {0x02, 0, 0, 0, 0, 0x01};
  std::memcpy(eth + 6, src_mac, 6);
  store_be16(eth + 12, 0x0800);

  uint8_t* ip = out + kEthHeader;
  ip[0] = 0x45;
  ip[1] = 0;
  store_be16(ip + 2, static_cast<uint16_t>(kIpv4MinHeader + kUdpHeader + len));
  store_be16(ip + 4, 0);
  store_be16(ip + 6, 0x4000);  // DF
  ip[8] = 32;                   // TTL
  ip[9] = 17;                   // UDP
  store_be16(ip + 10, 0);
  store_be32(ip + 12, src_ip);
  store_be32(ip + 16, dst_ip);
  store_be16(ip + 10, ipv4_checksum(ip, kIpv4MinHeader));

  uint8_t* udp = ip + kIpv4MinHeader;
  store_be16(udp, src_port);
  store_be16(udp + 2, dst_port);
  store_be16(udp + 4, static_cast<uint16_t>(kUdpHeader + len));
  store_be16(udp + 6, 0);  // checksum optional for IPv4
  std::memcpy(udp + kUdpHeader, payload, len);
  return total;
}

// Parses dotted-quad into host-order uint32; returns 0 on failure.
inline uint32_t parse_ipv4(const char* s) {
  uint32_t parts[4];
  int n = 0;
  uint32_t cur = 0;
  bool digit = false;
  for (const char* p = s;; ++p) {
    if (*p >= '0' && *p <= '9') {
      cur = cur * 10 + static_cast<uint32_t>(*p - '0');
      digit = true;
      if (cur > 255) return 0;
    } else if (*p == '.' || *p == '\0') {
      if (!digit || n >= 4) return 0;
      parts[n++] = cur;
      cur = 0;
      digit = false;
      if (*p == '\0') break;
    } else {
      return 0;
    }
  }
  if (n != 4) return 0;
  return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
}

}  // namespace lle::net
