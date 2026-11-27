#include "lle/net/udp_receiver.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>

namespace lle::net {

namespace {
[[noreturn]] void fail(const std::string& what) {
  throw std::runtime_error(what + ": " + std::strerror(errno));
}

in_addr to_addr(const std::string& s) {
  in_addr a{};
  if (::inet_pton(AF_INET, s.c_str(), &a) != 1) throw std::runtime_error("bad IPv4 address: " + s);
  return a;
}

bool is_multicast(in_addr a) { return (ntohl(a.s_addr) >> 28) == 0xE; }
}  // namespace

UdpMulticastReceiver::UdpMulticastReceiver(const UdpReceiverConfig& cfg) {
  fd_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd_ < 0) fail("socket");
  int one = 1;
  ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
  ::setsockopt(fd_, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
  int rcvbuf = cfg.rcvbuf_bytes;
  ::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

  const in_addr group = to_addr(cfg.group);
  sockaddr_in bind_addr{};
  bind_addr.sin_family = AF_INET;
  bind_addr.sin_port = htons(cfg.port);
  // Binding to the group address filters out other groups on the same port (Linux semantics).
  bind_addr.sin_addr.s_addr = is_multicast(group) ? group.s_addr : htonl(INADDR_ANY);
  if (::bind(fd_, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) != 0) {
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) != 0) fail("bind");
  }

  if (is_multicast(group)) {
    ip_mreq mreq{};
    mreq.imr_multiaddr = group;
    mreq.imr_interface = to_addr(cfg.interface);
    if (::setsockopt(fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) fail("IP_ADD_MEMBERSHIP");
  }

  if (cfg.busy_poll) {
    const int flags = ::fcntl(fd_, F_GETFL, 0);
    ::fcntl(fd_, F_SETFL, flags | O_NONBLOCK);
  }

#if defined(__linux__)
  for (std::size_t i = 0; i < kBatch; ++i) {
    iovs_[i].iov_base = bufs_[i].data();
    iovs_[i].iov_len = kMaxDatagram;
    msgs_[i].msg_hdr.msg_iov = &iovs_[i];
    msgs_[i].msg_hdr.msg_iovlen = 1;
  }
#endif
}

UdpMulticastReceiver::~UdpMulticastReceiver() {
  if (fd_ >= 0) ::close(fd_);
}

int UdpMulticastReceiver::receive_batch() {
#if defined(__linux__)
  const int n = ::recvmmsg(fd_, msgs_.data(), kBatch, MSG_DONTWAIT, nullptr);
  if (n <= 0) return 0;
  for (int i = 0; i < n; ++i) lens_[static_cast<std::size_t>(i)] = msgs_[static_cast<std::size_t>(i)].msg_len;
  datagrams_ += static_cast<uint64_t>(n);
  return n;
#else
  int n = 0;
  while (n < static_cast<int>(kBatch)) {
    const ssize_t r = ::recv(fd_, bufs_[static_cast<std::size_t>(n)].data(), kMaxDatagram, MSG_DONTWAIT);
    if (r <= 0) break;
    lens_[static_cast<std::size_t>(n)] = static_cast<std::size_t>(r);
    ++n;
  }
  datagrams_ += static_cast<uint64_t>(n);
  return n;
#endif
}

UdpMulticastSender::UdpMulticastSender(const std::string& group, uint16_t port, const std::string& interface,
                                       int ttl, bool loopback) {
  fd_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd_ < 0) fail("socket");
  const unsigned char t = static_cast<unsigned char>(ttl);
  ::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_TTL, &t, sizeof(t));
  const unsigned char loop = loopback ? 1 : 0;
  ::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
  const in_addr ifaddr = to_addr(interface);
  if (ifaddr.s_addr != htonl(INADDR_ANY))
    ::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_IF, &ifaddr, sizeof(ifaddr));
  int sndbuf = 8 << 20;
  ::setsockopt(fd_, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  dst.sin_port = htons(port);
  dst.sin_addr = to_addr(group);
  static_assert(sizeof(dst) <= 16);
  std::memcpy(addr_.data(), &dst, sizeof(dst));
}

UdpMulticastSender::~UdpMulticastSender() {
  if (fd_ >= 0) ::close(fd_);
}

bool UdpMulticastSender::send(const void* data, std::size_t len) {
  const ssize_t r = ::sendto(fd_, data, len, 0, reinterpret_cast<const sockaddr*>(addr_.data()), sizeof(sockaddr_in));
  return r == static_cast<ssize_t>(len);
}

}  // namespace lle::net
