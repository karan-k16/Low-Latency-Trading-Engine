#include "lle/net/pcap.hpp"

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace lle::net {

namespace {
constexpr uint32_t kMagicMicro = 0xa1b2c3d4;
constexpr uint32_t kMagicNano = 0xa1b23c4d;

uint32_t read_le32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}
}  // namespace

PcapReader::PcapReader(const std::string& path) : file_(path) {
  if (file_.size() < 24) throw std::runtime_error("pcap too small: " + path);
  const uint32_t magic = read_le32(file_.data());
  if (magic == kMagicMicro || magic == kMagicNano) {
    swapped_ = false;
    nano_ = magic == kMagicNano;
  } else if (__builtin_bswap32(magic) == kMagicMicro || __builtin_bswap32(magic) == kMagicNano) {
    swapped_ = true;
    nano_ = __builtin_bswap32(magic) == kMagicNano;
  } else {
    throw std::runtime_error("not a pcap file (pcapng is not supported): " + path);
  }
  linktype_ = rd32(file_.data() + 20);
}

uint32_t PcapReader::rd32(const uint8_t* p) const noexcept {
  const uint32_t v = read_le32(p);
  return swapped_ ? __builtin_bswap32(v) : v;
}

bool PcapReader::next(PcapPacket& pkt) {
  if (off_ + 16 > file_.size()) return false;
  const uint8_t* h = file_.data() + off_;
  const uint32_t sec = rd32(h);
  const uint32_t frac = rd32(h + 4);
  const uint32_t caplen = rd32(h + 8);
  const uint32_t origlen = rd32(h + 12);
  if (off_ + 16 + caplen > file_.size()) return false;
  pkt.ts_ns = static_cast<uint64_t>(sec) * 1'000'000'000ull + (nano_ ? frac : static_cast<uint64_t>(frac) * 1000ull);
  pkt.data = h + 16;
  pkt.caplen = caplen;
  pkt.origlen = origlen;
  off_ += 16 + caplen;
  return true;
}

PcapWriter::PcapWriter(const std::string& path, bool nanosecond, uint32_t linktype) : nano_(nanosecond) {
  f_ = std::fopen(path.c_str(), "wb");
  if (!f_) throw std::runtime_error("open " + path + ": " + std::strerror(errno));
  struct {
    uint32_t magic;
    uint16_t major, minor;
    int32_t thiszone;
    uint32_t sigfigs, snaplen, linktype;
  } hdr{nano_ ? kMagicNano : kMagicMicro, 2, 4, 0, 0, 65535, linktype};
  std::fwrite(&hdr, sizeof(hdr), 1, f_);
}

PcapWriter::~PcapWriter() {
  if (f_) std::fclose(f_);
}

void PcapWriter::write(uint64_t ts_ns, const uint8_t* data, uint32_t len) {
  const uint32_t rec[4] = {static_cast<uint32_t>(ts_ns / 1'000'000'000ull),
                           static_cast<uint32_t>(nano_ ? ts_ns % 1'000'000'000ull : (ts_ns % 1'000'000'000ull) / 1000),
                           len, len};
  std::fwrite(rec, sizeof(rec), 1, f_);
  std::fwrite(data, 1, len, f_);
  ++packets_;
}

void PcapWriter::write_udp(uint64_t ts_ns, const uint8_t* payload, std::size_t len, uint32_t src_ip,
                           uint32_t dst_ip, uint16_t src_port, uint16_t dst_port) {
  std::vector<uint8_t> frame(kFrameOverhead + len);
  const std::size_t n =
      build_udp_frame(frame.data(), frame.size(), payload, len, src_ip, dst_ip, src_port, dst_port);
  if (n == 0) throw std::runtime_error("udp payload too large");
  write(ts_ns, frame.data(), static_cast<uint32_t>(n));
}

}  // namespace lle::net
