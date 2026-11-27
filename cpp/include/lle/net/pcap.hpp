#pragma once

// Dependency-free pcap (classic libpcap format) reader and writer.

#include <cstdint>
#include <cstdio>
#include <string>

#include "lle/itch/file_source.hpp"
#include "lle/net/packet.hpp"

namespace lle::net {

struct PcapPacket {
  uint64_t ts_ns{0};
  const uint8_t* data{nullptr};
  uint32_t caplen{0};
  uint32_t origlen{0};
};

class PcapReader {
 public:
  explicit PcapReader(const std::string& path);

  // Advances to the next packet; returns false at end of file.
  bool next(PcapPacket& pkt);
  void rewind() noexcept { off_ = 24; }

  uint32_t linktype() const noexcept { return linktype_; }
  bool nanosecond() const noexcept { return nano_; }
  const MappedFile& file() const noexcept { return file_; }

 private:
  uint32_t rd32(const uint8_t* p) const noexcept;
  MappedFile file_;
  std::size_t off_{24};
  bool swapped_{false};
  bool nano_{false};
  uint32_t linktype_{1};
};

class PcapWriter {
 public:
  explicit PcapWriter(const std::string& path, bool nanosecond = true, uint32_t linktype = 1);
  ~PcapWriter();
  PcapWriter(const PcapWriter&) = delete;
  PcapWriter& operator=(const PcapWriter&) = delete;

  void write(uint64_t ts_ns, const uint8_t* data, uint32_t len);

  // Wraps a UDP payload in Ethernet/IPv4/UDP and writes it.
  void write_udp(uint64_t ts_ns, const uint8_t* payload, std::size_t len, uint32_t src_ip, uint32_t dst_ip,
                 uint16_t src_port, uint16_t dst_port);

  uint64_t packets() const noexcept { return packets_; }

 private:
  std::FILE* f_{nullptr};
  bool nano_;
  uint64_t packets_{0};
};

}  // namespace lle::net
