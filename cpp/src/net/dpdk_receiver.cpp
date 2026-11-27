#include "lle/net/dpdk_receiver.hpp"

#include <cstdio>
#include <stdexcept>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_lcore.h>
#pragma GCC diagnostic pop

namespace lle::net {

namespace {
[[noreturn]] void dpdk_fail(const std::string& what, int rc) {
  throw std::runtime_error("dpdk " + what + " failed: " + rte_strerror(rc < 0 ? -rc : rc));
}
}  // namespace

DpdkReceiver::DpdkReceiver(const DpdkConfig& cfg) : cfg_(cfg) {
  std::vector<std::string> args = cfg_.eal_args;
  args.insert(args.begin(), "lle");
  std::vector<char*> argv;
  for (auto& a : args) argv.push_back(a.data());
  if (rte_eal_init(static_cast<int>(argv.size()), argv.data()) < 0) dpdk_fail("rte_eal_init", rte_errno);

  if (rte_eth_dev_count_avail() == 0) throw std::runtime_error("dpdk: no ethernet ports available");
  if (!rte_eth_dev_is_valid_port(cfg_.port_id)) throw std::runtime_error("dpdk: invalid port id");

  pool_ = rte_pktmbuf_pool_create("lle_rx_pool", cfg_.mbufs, 256, 0, RTE_MBUF_DEFAULT_BUF_SIZE,
                                  static_cast<int>(rte_socket_id()));
  if (!pool_) dpdk_fail("rte_pktmbuf_pool_create", rte_errno);

  rte_eth_conf conf{};
  // One RX queue; one TX queue because some PMDs refuse a zero-queue TX config.
  int rc = rte_eth_dev_configure(cfg_.port_id, 1, 1, &conf);
  if (rc < 0) dpdk_fail("rte_eth_dev_configure", rc);

  uint16_t nb_rx = cfg_.rx_ring_size, nb_tx = 512;
  rte_eth_dev_adjust_nb_rx_tx_desc(cfg_.port_id, &nb_rx, &nb_tx);
  const int socket = rte_eth_dev_socket_id(cfg_.port_id);
  rc = rte_eth_rx_queue_setup(cfg_.port_id, cfg_.rx_queue, nb_rx, static_cast<unsigned>(socket < 0 ? 0 : socket),
                              nullptr, pool_);
  if (rc < 0) dpdk_fail("rte_eth_rx_queue_setup", rc);
  rc = rte_eth_tx_queue_setup(cfg_.port_id, 0, nb_tx, static_cast<unsigned>(socket < 0 ? 0 : socket), nullptr);
  if (rc < 0) dpdk_fail("rte_eth_tx_queue_setup", rc);

  rc = rte_eth_dev_start(cfg_.port_id);
  if (rc < 0) dpdk_fail("rte_eth_dev_start", rc);
  rte_eth_promiscuous_enable(cfg_.port_id);
  rte_eth_allmulticast_enable(cfg_.port_id);
}

DpdkReceiver::~DpdkReceiver() {
  rte_eth_dev_stop(cfg_.port_id);
  rte_eth_dev_close(cfg_.port_id);
  rte_eal_cleanup();
}

std::string DpdkReceiver::port_name() const {
  char name[RTE_ETH_NAME_MAX_LEN] = {};
  rte_eth_dev_get_name_by_port(cfg_.port_id, name);
  return name;
}

void DpdkReceiver::print_stats() const {
  rte_eth_stats st{};
  if (rte_eth_stats_get(cfg_.port_id, &st) == 0) {
    std::printf("dpdk port %u (%s): ipackets=%llu imissed=%llu ierrors=%llu rx_nombuf=%llu\n", cfg_.port_id,
                port_name().c_str(), static_cast<unsigned long long>(st.ipackets),
                static_cast<unsigned long long>(st.imissed), static_cast<unsigned long long>(st.ierrors),
                static_cast<unsigned long long>(st.rx_nombuf));
  }
}

}  // namespace lle::net
