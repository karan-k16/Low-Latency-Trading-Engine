#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "lle/itch/messages.hpp"

namespace lle::gen {

struct GeneratorConfig {
  uint64_t seed{42};
  std::size_t num_symbols{8};
  std::size_t num_messages{1'000'000};   // order-flow messages (admin messages come on top)
  double msgs_per_sec{2'000'000.0};      // simulated feed rate; sets timestamp spacing
  std::size_t target_orders_per_symbol{400};
  uint32_t tick{100};                    // $0.01 in ITCH price units
  bool include_admin{true};              // directory, system events, crosses, NOII, ...
};

struct GeneratorStats {
  std::array<uint64_t, 128> by_type{};
  uint64_t total{0};
  uint64_t bytes{0};
  uint64_t first_ts{0};
  uint64_t last_ts{0};
};

// Deterministic synthetic NASDAQ TotalView-ITCH 5.0 session.
//
// The generator keeps its own simple reference book so every message is
// consistent with book state: adds never cross the opposite touch, executions
// consume the oldest order at the best level first (FIFO), deletes/cancels/
// replaces reference live orders, and an aggression bias that slowly random-
// walks makes prices trend and mean-revert. The message mix approximates a
// real session (mostly adds, deletes and replaces; a few percent executions).
class ItchGenerator {
 public:
  using Sink = std::function<void(const uint8_t* msg, std::size_t len, uint64_t ts)>;

  explicit ItchGenerator(GeneratorConfig cfg = {});

  void generate(const Sink& sink);

  // Length-prefixed byte stream (the NASDAQ binary file format).
  std::vector<uint8_t> generate_stream();
  void write_file(const std::string& path);

  // MoldUDP64 packets in an Ethernet/IPv4/UDP pcap, ready for tcpreplay or DPDK net_pcap.
  struct PcapOptions {
    std::string session{"LLE0000001"};
    std::string src_ip{"10.0.0.1"};
    std::string dst_ip{"233.54.12.111"};
    uint16_t src_port{30000};
    uint16_t dst_port{26477};
    std::size_t max_payload{1400};
    std::size_t max_messages_per_packet{0};  // 0 = fill to max_payload
    uint64_t epoch_base_ns{1'700'000'000ull * 1'000'000'000ull};
  };
  void write_pcap(const std::string& path, const PcapOptions& opts);
  void write_pcap(const std::string& path) { write_pcap(path, PcapOptions{}); }

  const GeneratorStats& stats() const noexcept { return stats_; }
  const std::vector<std::string>& symbols() const noexcept { return symbols_; }

 private:
  struct GenOrder {
    uint16_t locate;
    char side;
    itch::Price price;
    uint32_t qty;
  };
  struct SymbolState {
    std::map<itch::Price, std::vector<uint64_t>> bids;  // FIFO per level
    std::map<itch::Price, std::vector<uint64_t>> asks;
    itch::Price ref_price;
    double bias{0.0};  // >0: buyers more aggressive
    // Removals draw from this symbol's own orders so its add/remove feedback
    // loop stays closed and the book size tracks target_orders_per_symbol.
    std::vector<uint64_t> live_ids;
  };

  void reset();
  template <class M>
  void emit(M& m);
  void admin_open();
  void admin_close();
  void step();

  bool best_bid(const SymbolState& s, itch::Price& p) const;
  bool best_ask(const SymbolState& s, itch::Price& p) const;
  void do_add(uint16_t locate, bool mpid);
  void do_delete(uint16_t locate);
  void do_cancel(uint16_t locate);
  void do_replace(uint16_t locate);
  void do_execute(uint16_t locate, bool with_price);
  void do_hidden_trade(uint16_t locate);
  void do_noii(uint16_t locate);

  uint64_t pick_live_order(uint16_t locate);
  void insert_live(uint64_t id, const GenOrder& o);
  void erase_live(uint64_t id);
  void level_erase(uint64_t id, const GenOrder& o);
  uint16_t pick_symbol();
  uint32_t pick_qty();
  uint64_t next_ts();

  GeneratorConfig cfg_;
  std::mt19937_64 rng_;
  const Sink* sink_{nullptr};
  GeneratorStats stats_{};
  std::vector<std::string> symbols_;
  std::vector<SymbolState> state_;  // index = locate
  std::vector<double> symbol_weights_;
  std::unordered_map<uint64_t, GenOrder> orders_;
  std::unordered_map<uint64_t, std::size_t> live_index_;  // id -> slot in its symbol's live_ids
  uint64_t next_order_ref_{1};
  uint64_t next_match_{1};
  uint64_t ts_{0};
  uint16_t tracking_{0};
};

}  // namespace lle::gen
