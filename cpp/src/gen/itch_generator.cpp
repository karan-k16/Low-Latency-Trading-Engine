#include "lle/gen/itch_generator.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include "lle/core/endian.hpp"
#include "lle/itch/codec.hpp"
#include "lle/net/moldudp64.hpp"
#include "lle/net/packet.hpp"
#include "lle/net/pcap.hpp"

namespace lle::gen {

using itch::Price;

namespace {
constexpr const char* kNames[] = {"AAPL", "MSFT", "NVDA", "AMZN", "GOOGL", "META", "TSLA", "AMD",
                                  "NFLX", "INTC", "CSCO", "ADBE", "PEP",   "COST", "AVGO", "QCOM"};
constexpr uint64_t kSec = 1'000'000'000ull;
constexpr uint64_t kSystemOpen = 3 * 3600 * kSec;
constexpr uint64_t kMarketOpen = (9 * 3600 + 30 * 60) * kSec;
constexpr uint64_t kMarketClose = 16 * 3600 * kSec;
}  // namespace

ItchGenerator::ItchGenerator(GeneratorConfig cfg) : cfg_(cfg), rng_(cfg.seed) {
  if (cfg_.num_symbols == 0 || cfg_.num_symbols > 60000) throw std::invalid_argument("num_symbols out of range");
  if (cfg_.tick == 0) throw std::invalid_argument("tick must be > 0");
}

void ItchGenerator::reset() {
  rng_.seed(cfg_.seed);
  stats_ = {};
  symbols_.clear();
  state_.assign(cfg_.num_symbols + 1, SymbolState{});
  symbol_weights_.clear();
  orders_.clear();
  live_index_.clear();
  next_order_ref_ = 1;
  next_match_ = 1;
  tracking_ = 0;
  ts_ = kSystemOpen;

  std::uniform_int_distribution<int> dollars(20, 400);
  double cum = 0;
  for (std::size_t i = 0; i < cfg_.num_symbols; ++i) {
    symbols_.push_back(i < std::size(kNames) ? std::string(kNames[i]) : "SYM" + std::to_string(i));
    const Price p = static_cast<Price>(dollars(rng_)) * itch::kPriceScale;
    state_[i + 1].ref_price = p - p % cfg_.tick;
    cum += 1.0 / std::pow(static_cast<double>(i + 1), 0.8);  // Zipf-like activity skew
    symbol_weights_.push_back(cum);
  }
}

template <class M>
void ItchGenerator::emit(M& m) {
  m.tracking_number = tracking_;
  m.timestamp = ts_;
  uint8_t buf[64];
  const std::size_t n = itch::encode(m, buf);
  ++stats_.by_type[static_cast<unsigned char>(M::kType)];
  if (stats_.total == 0) stats_.first_ts = ts_;
  ++stats_.total;
  stats_.bytes += n + 2;
  stats_.last_ts = ts_;
  (*sink_)(buf, n, ts_);
}

uint64_t ItchGenerator::next_ts() {
  const double mean = 1e9 / std::max(cfg_.msgs_per_sec, 1.0);
  std::exponential_distribution<double> d(1.0 / mean);
  ts_ += std::max<uint64_t>(1, static_cast<uint64_t>(d(rng_)));
  return ts_;
}

uint16_t ItchGenerator::pick_symbol() {
  std::uniform_real_distribution<double> u(0.0, symbol_weights_.back());
  const auto it = std::upper_bound(symbol_weights_.begin(), symbol_weights_.end(), u(rng_));
  return static_cast<uint16_t>(std::min<std::size_t>(it - symbol_weights_.begin(), cfg_.num_symbols - 1) + 1);
}

uint32_t ItchGenerator::pick_qty() {
  std::uniform_real_distribution<double> u(0.0, 1.0);
  const double r = u(rng_);
  if (r < 0.70) return 100u * static_cast<uint32_t>(1 + std::min(4.0, std::floor(-std::log(1.0 - u(rng_)) * 1.2)));
  if (r < 0.90) return 1u + static_cast<uint32_t>(u(rng_) * 99.0);
  return 100u * static_cast<uint32_t>(5 + u(rng_) * 45.0);
}

bool ItchGenerator::best_bid(const SymbolState& s, Price& p) const {
  if (s.bids.empty()) return false;
  p = s.bids.rbegin()->first;
  return true;
}

bool ItchGenerator::best_ask(const SymbolState& s, Price& p) const {
  if (s.asks.empty()) return false;
  p = s.asks.begin()->first;
  return true;
}

void ItchGenerator::insert_live(uint64_t id, const GenOrder& o) {
  orders_.emplace(id, o);
  SymbolState& s = state_[o.locate];
  live_index_[id] = s.live_ids.size();
  s.live_ids.push_back(id);
  (o.side == 'B' ? s.bids : s.asks)[o.price].push_back(id);
}

void ItchGenerator::level_erase(uint64_t id, const GenOrder& o) {
  SymbolState& s = state_[o.locate];
  auto& side = o.side == 'B' ? s.bids : s.asks;
  auto it = side.find(o.price);
  if (it == side.end()) return;
  auto& q = it->second;
  q.erase(std::find(q.begin(), q.end(), id));
  if (q.empty()) side.erase(it);
}

void ItchGenerator::erase_live(uint64_t id) {
  const auto it = orders_.find(id);
  if (it == orders_.end()) return;
  auto& ids = state_[it->second.locate].live_ids;
  orders_.erase(it);
  const std::size_t i = live_index_[id];
  const uint64_t last = ids.back();
  ids[i] = last;
  live_index_[last] = i;
  ids.pop_back();
  live_index_.erase(id);
}

uint64_t ItchGenerator::pick_live_order(uint16_t locate) {
  const auto& ids = state_[locate].live_ids;
  if (ids.empty()) return 0;
  std::uniform_int_distribution<std::size_t> d(0, ids.size() - 1);
  return ids[d(rng_)];
}

void ItchGenerator::do_add(uint16_t locate, bool mpid) {
  SymbolState& s = state_[locate];
  std::uniform_real_distribution<double> u(0.0, 1.0);
  std::geometric_distribution<int> depth(0.30);
  const uint32_t tick = cfg_.tick;

  // Keep both sides populated: lean toward the thinner side.
  const double imbalance = static_cast<double>(s.bids.size()) - static_cast<double>(s.asks.size());
  const double p_buy = std::clamp(0.5 - 0.02 * imbalance, 0.15, 0.85);
  const char side = u(rng_) < p_buy ? 'B' : 'S';
  const Price offset = static_cast<Price>(std::min(depth(rng_), 60)) * tick;

  Price bid = 0, ask = 0;
  const bool hb = best_bid(s, bid), ha = best_ask(s, ask);
  Price price;
  if (side == 'B') {
    const Price anchor = ha ? ask - tick : (hb ? bid : s.ref_price - tick);
    price = anchor > offset + tick ? anchor - offset : tick;
    if (ha && price >= ask) price = ask - tick;
  } else {
    const Price anchor = hb ? bid + tick : (ha ? ask : s.ref_price + tick);
    price = anchor + offset;
    if (hb && price <= bid) price = bid + tick;
  }
  if (price == 0) price = tick;

  const uint64_t id = next_order_ref_++;
  const uint32_t qty = pick_qty();
  next_ts();
  if (mpid) {
    itch::AddOrderMpid m;
    m.stock_locate = locate;
    m.order_ref = id;
    m.side = side;
    m.shares = qty;
    itch::set_symbol(m.stock, symbols_[locate - 1].c_str());
    m.price = price;
    std::memcpy(m.attribution, "LLEX", 4);
    emit(m);
  } else {
    itch::AddOrder m;
    m.stock_locate = locate;
    m.order_ref = id;
    m.side = side;
    m.shares = qty;
    itch::set_symbol(m.stock, symbols_[locate - 1].c_str());
    m.price = price;
    emit(m);
  }
  insert_live(id, GenOrder{locate, side, price, qty});
}

void ItchGenerator::do_delete(uint16_t locate) {
  const uint64_t id = pick_live_order(locate);
  if (!id) return;
  const GenOrder o = orders_.at(id);
  next_ts();
  itch::OrderDelete m;
  m.stock_locate = o.locate;
  m.order_ref = id;
  emit(m);
  level_erase(id, o);
  erase_live(id);
}

void ItchGenerator::do_cancel(uint16_t locate) {
  const uint64_t id = pick_live_order(locate);
  if (!id) return;
  GenOrder& o = orders_.at(id);
  if (o.qty < 2) return do_delete(locate);
  const uint32_t cxl = std::max<uint32_t>(1, o.qty / 2);
  next_ts();
  itch::OrderCancel m;
  m.stock_locate = o.locate;
  m.order_ref = id;
  m.cancelled_shares = cxl;
  emit(m);
  o.qty -= cxl;
}

void ItchGenerator::do_replace(uint16_t locate) {
  const uint64_t id = pick_live_order(locate);
  if (!id) return;
  const GenOrder o = orders_.at(id);
  SymbolState& s = state_[o.locate];
  level_erase(id, o);  // so the new price is computed against the book without this order

  std::uniform_int_distribution<int> move(-2, 2);
  const uint32_t tick = cfg_.tick;
  Price bid = 0, ask = 0;
  const bool hb = best_bid(s, bid), ha = best_ask(s, ask);
  int64_t np = static_cast<int64_t>(o.price) + static_cast<int64_t>(move(rng_)) * tick;
  if (o.side == 'B' && ha && np >= static_cast<int64_t>(ask)) np = static_cast<int64_t>(ask) - tick;
  if (o.side == 'S' && hb && np <= static_cast<int64_t>(bid)) np = static_cast<int64_t>(bid) + tick;
  if (np < static_cast<int64_t>(tick)) np = tick;

  const uint64_t new_id = next_order_ref_++;
  const uint32_t qty = pick_qty();
  next_ts();
  itch::OrderReplace m;
  m.stock_locate = o.locate;
  m.original_order_ref = id;
  m.new_order_ref = new_id;
  m.shares = qty;
  m.price = static_cast<Price>(np);
  emit(m);
  erase_live(id);
  insert_live(new_id, GenOrder{o.locate, o.side, static_cast<Price>(np), qty});
}

void ItchGenerator::do_execute(uint16_t locate, bool with_price) {
  SymbolState& s = state_[locate];
  std::uniform_real_distribution<double> u(0.0, 1.0);
  const bool buy_aggressor = u(rng_) < 0.5 + s.bias / 2.0;
  auto& resting = buy_aggressor ? s.asks : s.bids;
  if (resting.empty()) return;

  uint32_t remaining = pick_qty() * (1 + static_cast<uint32_t>(u(rng_) * 2.0));
  while (remaining > 0 && !resting.empty()) {
    auto lvl = buy_aggressor ? resting.begin() : std::prev(resting.end());
    auto& q = lvl->second;
    const uint64_t id = q.front();
    GenOrder& o = orders_.at(id);
    const uint32_t exec = std::min(remaining, o.qty);
    next_ts();
    if (with_price) {
      itch::OrderExecutedWithPrice m;
      m.stock_locate = locate;
      m.order_ref = id;
      m.executed_shares = exec;
      m.match_number = next_match_++;
      m.printable = 'Y';
      m.execution_price = o.price;
      emit(m);
    } else {
      itch::OrderExecuted m;
      m.stock_locate = locate;
      m.order_ref = id;
      m.executed_shares = exec;
      m.match_number = next_match_++;
      emit(m);
    }
    s.ref_price = o.price;
    remaining -= exec;
    o.qty -= exec;
    if (o.qty == 0) {
      const bool last_in_level = q.size() == 1;
      level_erase(id, o);
      erase_live(id);
      // Sweep into the next level only sometimes, as aggressive orders usually stop at the touch.
      if (last_in_level && u(rng_) > 0.3) break;
    }
  }
}

void ItchGenerator::do_hidden_trade(uint16_t locate) {
  SymbolState& s = state_[locate];
  Price bid = 0, ask = 0;
  if (!best_bid(s, bid) || !best_ask(s, ask)) return;
  std::uniform_real_distribution<double> u(0.0, 1.0);
  const char side = u(rng_) < 0.5 ? 'B' : 'S';
  Price px = bid + ((ask - bid) / 2 / cfg_.tick) * cfg_.tick;
  if (px <= bid || px >= ask) px = side == 'B' ? bid : ask;
  next_ts();
  itch::Trade m;
  m.stock_locate = locate;
  m.order_ref = 0;  // NASDAQ zeroes this for non-displayed executions
  m.side = side;
  m.shares = pick_qty();
  itch::set_symbol(m.stock, symbols_[locate - 1].c_str());
  m.price = px;
  m.match_number = next_match_++;
  emit(m);
}

void ItchGenerator::do_noii(uint16_t locate) {
  const SymbolState& s = state_[locate];
  next_ts();
  itch::Noii m;
  m.stock_locate = locate;
  m.paired_shares = 10'000 + pick_qty() * 10ull;
  m.imbalance_shares = pick_qty();
  m.imbalance_direction = (m.imbalance_shares % 2) ? 'B' : 'S';
  itch::set_symbol(m.stock, symbols_[locate - 1].c_str());
  m.far_price = s.ref_price;
  m.near_price = s.ref_price;
  m.current_reference_price = s.ref_price;
  m.cross_type = 'C';
  m.price_variation_indicator = 'L';
  emit(m);
}

void ItchGenerator::step() {
  const uint16_t locate = pick_symbol();
  SymbolState& s = state_[locate];
  std::normal_distribution<double> n(0.0, 0.03);
  s.bias = std::clamp(0.995 * s.bias + n(rng_), -0.8, 0.8);

  // Base mix roughly matching a real TotalView session; the add weight is
  // scaled so each symbol hovers around its target number of resting orders.
  const double target = static_cast<double>(cfg_.target_orders_per_symbol);
  const double fill = static_cast<double>(s.live_ids.size()) / std::max(target, 1.0);
  const double w_add = 0.44 * std::clamp(2.0 - fill, 0.3, 3.0);
  const double w[] = {w_add, 0.36 * std::min(fill, 1.5), 0.09, 0.03, 0.045, 0.003, 0.015, 0.0005, 0.0003};
  double total = 0;
  for (double x : w) total += x;
  std::uniform_real_distribution<double> u(0.0, total);
  double r = u(rng_);
  int choice = 0;
  for (; choice < static_cast<int>(std::size(w)) - 1; ++choice) {
    if (r < w[choice]) break;
    r -= w[choice];
  }
  if (s.live_ids.size() < 4) choice = 0;
  switch (choice) {
    case 0: return do_add(locate, std::uniform_real_distribution<double>(0, 1)(rng_) < 0.02);
    case 1: return do_delete(locate);
    case 2: return do_replace(locate);
    case 3: return do_cancel(locate);
    case 4: return do_execute(locate, false);
    case 5: return do_execute(locate, true);
    case 6: return do_hidden_trade(locate);
    case 7: return do_noii(locate);
    default: {
      if (next_match_ <= 1) return;
      next_ts();
      itch::BrokenTrade m;
      m.match_number = next_match_ - 1;
      return emit(m);
    }
  }
}

void ItchGenerator::admin_open() {
  ts_ = kSystemOpen;
  itch::SystemEvent se;
  se.event_code = 'O';
  emit(se);

  itch::MwcbDeclineLevel v;
  v.level1 = 3'500ull * 100'000'000ull;
  v.level2 = 3'300ull * 100'000'000ull;
  v.level3 = 2'900ull * 100'000'000ull;
  ts_ += 1000;
  emit(v);

  for (std::size_t i = 0; i < cfg_.num_symbols; ++i) {
    const uint16_t locate = static_cast<uint16_t>(i + 1);
    const char* sym = symbols_[i].c_str();
    ts_ += 1000;
    itch::StockDirectory r;
    r.stock_locate = locate;
    itch::set_symbol(r.stock, sym);
    emit(r);
    itch::StockTradingAction h;
    h.stock_locate = locate;
    itch::set_symbol(h.stock, sym);
    h.trading_state = 'T';
    emit(h);
    itch::RegShoRestriction y;
    y.stock_locate = locate;
    itch::set_symbol(y.stock, sym);
    emit(y);
    itch::MarketParticipantPosition l;
    l.stock_locate = locate;
    std::memcpy(l.mpid, "LLEX", 4);
    itch::set_symbol(l.stock, sym);
    l.primary_market_maker = 'Y';
    emit(l);
  }

  // One of each remaining reference-data message so every ITCH type appears in the stream.
  const char* sym = symbols_[0].c_str();
  ts_ += 1000;
  itch::IpoQuotingPeriodUpdate k;
  k.stock_locate = 1;
  itch::set_symbol(k.stock, sym);
  k.ipo_release_time = 9 * 3600 + 30 * 60;
  k.ipo_price = state_[1].ref_price;
  emit(k);
  itch::LuldAuctionCollar j;
  j.stock_locate = 1;
  itch::set_symbol(j.stock, sym);
  j.reference_price = state_[1].ref_price;
  j.upper_price = state_[1].ref_price + state_[1].ref_price / 10;
  j.lower_price = state_[1].ref_price - state_[1].ref_price / 10;
  emit(j);
  itch::OperationalHalt oh;
  oh.stock_locate = 1;
  itch::set_symbol(oh.stock, sym);
  oh.halt_action = 'T';
  emit(oh);
  itch::RetailPriceImprovement n;
  n.stock_locate = 1;
  itch::set_symbol(n.stock, sym);
  emit(n);
  itch::DirectListingPriceDiscovery o;
  o.stock_locate = 1;
  itch::set_symbol(o.stock, sym);
  o.min_allowable_price = state_[1].ref_price / 2;
  o.max_allowable_price = state_[1].ref_price * 2;
  o.near_execution_price = state_[1].ref_price;
  emit(o);
  itch::MwcbStatus w;
  w.breached_level = '1';
  emit(w);

  ts_ = 4 * 3600 * kSec;
  se.event_code = 'S';
  emit(se);
  ts_ = kMarketOpen;
  se.event_code = 'Q';
  emit(se);

  for (std::size_t i = 0; i < cfg_.num_symbols; ++i) {
    itch::CrossTrade q;
    q.stock_locate = static_cast<uint16_t>(i + 1);
    q.shares = 50'000;
    itch::set_symbol(q.stock, symbols_[i].c_str());
    q.cross_price = state_[i + 1].ref_price;
    q.match_number = next_match_++;
    q.cross_type = 'O';
    ts_ += 100;
    emit(q);
  }
}

void ItchGenerator::admin_close() {
  itch::SystemEvent se;
  ts_ = std::max(ts_ + 1, kMarketClose);
  se.event_code = 'M';
  emit(se);
  for (std::size_t i = 0; i < cfg_.num_symbols; ++i) {
    itch::CrossTrade q;
    q.stock_locate = static_cast<uint16_t>(i + 1);
    q.shares = 80'000;
    itch::set_symbol(q.stock, symbols_[i].c_str());
    q.cross_price = state_[i + 1].ref_price;
    q.match_number = next_match_++;
    q.cross_type = 'C';
    ts_ += 100;
    emit(q);
  }
  ts_ = std::max(ts_ + 1, 20 * 3600 * kSec);
  se.event_code = 'E';
  emit(se);
  ts_ += kSec;
  se.event_code = 'C';
  emit(se);
}

void ItchGenerator::generate(const Sink& sink) {
  reset();
  sink_ = &sink;
  if (cfg_.include_admin) {
    admin_open();
  } else {
    ts_ = kMarketOpen;
  }
  const uint64_t start = stats_.total;
  while (stats_.total - start < cfg_.num_messages) step();
  if (cfg_.include_admin) admin_close();
  sink_ = nullptr;
}

std::vector<uint8_t> ItchGenerator::generate_stream() {
  std::vector<uint8_t> out;
  out.reserve(cfg_.num_messages * 36);
  generate([&](const uint8_t* msg, std::size_t len, uint64_t) {
    const std::size_t off = out.size();
    out.resize(off + 2 + len);
    store_be16(out.data() + off, static_cast<uint16_t>(len));
    std::memcpy(out.data() + off + 2, msg, len);
  });
  return out;
}

void ItchGenerator::write_file(const std::string& path) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) throw std::runtime_error("cannot open " + path);
  std::vector<char> iobuf(1 << 20);
  std::setvbuf(f, iobuf.data(), _IOFBF, iobuf.size());
  generate([&](const uint8_t* msg, std::size_t len, uint64_t) {
    uint8_t prefix[2];
    store_be16(prefix, static_cast<uint16_t>(len));
    std::fwrite(prefix, 1, 2, f);
    std::fwrite(msg, 1, len, f);
  });
  std::fclose(f);
}

void ItchGenerator::write_pcap(const std::string& path, const PcapOptions& opts) {
  net::PcapWriter w(path, /*nanosecond=*/true);
  mold::PacketBuilder pb(opts.session, 1, opts.max_payload);
  const uint32_t src = net::parse_ipv4(opts.src_ip.c_str());
  const uint32_t dst = net::parse_ipv4(opts.dst_ip.c_str());
  if (!src || !dst) throw std::invalid_argument("bad IP address in PcapOptions");
  uint64_t last_ts = 0;
  auto flush = [&] {
    const std::string_view pkt = pb.flush();
    w.write_udp(opts.epoch_base_ns + last_ts, reinterpret_cast<const uint8_t*>(pkt.data()), pkt.size(), src, dst,
                opts.src_port, opts.dst_port);
  };
  generate([&](const uint8_t* msg, std::size_t len, uint64_t ts) {
    const bool full = !pb.fits(len) || (opts.max_messages_per_packet && pb.count() >= opts.max_messages_per_packet);
    if (full && !pb.empty()) flush();
    pb.add(msg, static_cast<uint16_t>(len));
    last_ts = ts;
  });
  if (!pb.empty()) flush();
  const std::string_view eos = pb.end_of_session();
  w.write_udp(opts.epoch_base_ns + last_ts + 1, reinterpret_cast<const uint8_t*>(eos.data()), eos.size(), src, dst,
              opts.src_port, opts.dst_port);
}

}  // namespace lle::gen
