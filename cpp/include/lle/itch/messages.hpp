#pragma once

// NASDAQ TotalView-ITCH 5.0 message definitions.
//
// Each message is a plain host-order struct plus a `visit` function that lists
// its wire fields in order. The same field list drives both decoding (Reader)
// and encoding (Writer) in codec.hpp, so the two can never disagree. Sizes
// (kSize) exclude the 2-byte length prefix used by files and MoldUDP64.
//
// Prices are fixed-point: Price(4) fields carry 4 implied decimals, Price(8)
// fields (MWCB levels) carry 8. Timestamps are nanoseconds since midnight.

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace lle::itch {

using Price = uint32_t;  // 4 implied decimals
inline constexpr Price kPriceScale = 10'000;

using Symbol = char[8];  // space-padded, not NUL-terminated

inline std::string_view symbol_view(const char (&s)[8]) {
  std::size_t n = 8;
  while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\0')) --n;
  return {s, n};
}

struct Header {
  uint16_t stock_locate{0};
  uint16_t tracking_number{0};
  uint64_t timestamp{0};  // 48-bit on the wire

  template <class V>
  void visit_header(V& v) {
    v.u16(stock_locate);
    v.u16(tracking_number);
    v.u48(timestamp);
  }
};

struct SystemEvent : Header {
  static constexpr char kType = 'S';
  static constexpr std::size_t kSize = 12;
  char event_code{'O'};  // O,S,Q,M,E,C
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.ch(event_code);
  }
};

struct StockDirectory : Header {
  static constexpr char kType = 'R';
  static constexpr std::size_t kSize = 39;
  Symbol stock{};
  char market_category{'Q'};
  char financial_status{'N'};
  uint32_t round_lot_size{100};
  char round_lots_only{'N'};
  char issue_classification{'C'};
  char issue_sub_type[2]{'Z', ' '};
  char authenticity{'P'};
  char short_sale_threshold{'N'};
  char ipo_flag{'N'};
  char luld_ref_price_tier{'1'};
  char etp_flag{'N'};
  uint32_t etp_leverage_factor{0};
  char inverse_indicator{'N'};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.bytes(stock);
    v.ch(market_category);
    v.ch(financial_status);
    v.u32(round_lot_size);
    v.ch(round_lots_only);
    v.ch(issue_classification);
    v.bytes(issue_sub_type);
    v.ch(authenticity);
    v.ch(short_sale_threshold);
    v.ch(ipo_flag);
    v.ch(luld_ref_price_tier);
    v.ch(etp_flag);
    v.u32(etp_leverage_factor);
    v.ch(inverse_indicator);
  }
};

struct StockTradingAction : Header {
  static constexpr char kType = 'H';
  static constexpr std::size_t kSize = 25;
  Symbol stock{};
  char trading_state{'T'};  // H,P,Q,T
  char reserved{' '};
  char reason[4]{' ', ' ', ' ', ' '};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.bytes(stock);
    v.ch(trading_state);
    v.ch(reserved);
    v.bytes(reason);
  }
};

struct RegShoRestriction : Header {
  static constexpr char kType = 'Y';
  static constexpr std::size_t kSize = 20;
  Symbol stock{};
  char reg_sho_action{'0'};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.bytes(stock);
    v.ch(reg_sho_action);
  }
};

struct MarketParticipantPosition : Header {
  static constexpr char kType = 'L';
  static constexpr std::size_t kSize = 26;
  char mpid[4]{};
  Symbol stock{};
  char primary_market_maker{'N'};
  char market_maker_mode{'N'};
  char market_participant_state{'A'};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.bytes(mpid);
    v.bytes(stock);
    v.ch(primary_market_maker);
    v.ch(market_maker_mode);
    v.ch(market_participant_state);
  }
};

struct MwcbDeclineLevel : Header {
  static constexpr char kType = 'V';
  static constexpr std::size_t kSize = 35;
  uint64_t level1{0};  // Price(8)
  uint64_t level2{0};
  uint64_t level3{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.u64(level1);
    v.u64(level2);
    v.u64(level3);
  }
};

struct MwcbStatus : Header {
  static constexpr char kType = 'W';
  static constexpr std::size_t kSize = 12;
  char breached_level{'1'};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.ch(breached_level);
  }
};

struct IpoQuotingPeriodUpdate : Header {
  static constexpr char kType = 'K';
  static constexpr std::size_t kSize = 28;
  Symbol stock{};
  uint32_t ipo_release_time{0};  // seconds since midnight
  char ipo_release_qualifier{'A'};
  Price ipo_price{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.bytes(stock);
    v.u32(ipo_release_time);
    v.ch(ipo_release_qualifier);
    v.u32(ipo_price);
  }
};

struct LuldAuctionCollar : Header {
  static constexpr char kType = 'J';
  static constexpr std::size_t kSize = 35;
  Symbol stock{};
  Price reference_price{0};
  Price upper_price{0};
  Price lower_price{0};
  uint32_t extension{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.bytes(stock);
    v.u32(reference_price);
    v.u32(upper_price);
    v.u32(lower_price);
    v.u32(extension);
  }
};

struct OperationalHalt : Header {
  static constexpr char kType = 'h';
  static constexpr std::size_t kSize = 21;
  Symbol stock{};
  char market_code{'Q'};
  char halt_action{'H'};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.bytes(stock);
    v.ch(market_code);
    v.ch(halt_action);
  }
};

struct AddOrder : Header {
  static constexpr char kType = 'A';
  static constexpr std::size_t kSize = 36;
  uint64_t order_ref{0};
  char side{'B'};  // B or S
  uint32_t shares{0};
  Symbol stock{};
  Price price{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.u64(order_ref);
    v.ch(side);
    v.u32(shares);
    v.bytes(stock);
    v.u32(price);
  }
};

struct AddOrderMpid : AddOrder {
  static constexpr char kType = 'F';
  static constexpr std::size_t kSize = 40;
  char attribution[4]{};
  template <class V>
  void visit(V& v) {
    AddOrder::visit(v);
    v.bytes(attribution);
  }
};

struct OrderExecuted : Header {
  static constexpr char kType = 'E';
  static constexpr std::size_t kSize = 31;
  uint64_t order_ref{0};
  uint32_t executed_shares{0};
  uint64_t match_number{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.u64(order_ref);
    v.u32(executed_shares);
    v.u64(match_number);
  }
};

struct OrderExecutedWithPrice : Header {
  static constexpr char kType = 'C';
  static constexpr std::size_t kSize = 36;
  uint64_t order_ref{0};
  uint32_t executed_shares{0};
  uint64_t match_number{0};
  char printable{'Y'};
  Price execution_price{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.u64(order_ref);
    v.u32(executed_shares);
    v.u64(match_number);
    v.ch(printable);
    v.u32(execution_price);
  }
};

struct OrderCancel : Header {
  static constexpr char kType = 'X';
  static constexpr std::size_t kSize = 23;
  uint64_t order_ref{0};
  uint32_t cancelled_shares{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.u64(order_ref);
    v.u32(cancelled_shares);
  }
};

struct OrderDelete : Header {
  static constexpr char kType = 'D';
  static constexpr std::size_t kSize = 19;
  uint64_t order_ref{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.u64(order_ref);
  }
};

struct OrderReplace : Header {
  static constexpr char kType = 'U';
  static constexpr std::size_t kSize = 35;
  uint64_t original_order_ref{0};
  uint64_t new_order_ref{0};
  uint32_t shares{0};
  Price price{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.u64(original_order_ref);
    v.u64(new_order_ref);
    v.u32(shares);
    v.u32(price);
  }
};

struct Trade : Header {
  static constexpr char kType = 'P';
  static constexpr std::size_t kSize = 44;
  uint64_t order_ref{0};
  char side{'B'};
  uint32_t shares{0};
  Symbol stock{};
  Price price{0};
  uint64_t match_number{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.u64(order_ref);
    v.ch(side);
    v.u32(shares);
    v.bytes(stock);
    v.u32(price);
    v.u64(match_number);
  }
};

struct CrossTrade : Header {
  static constexpr char kType = 'Q';
  static constexpr std::size_t kSize = 40;
  uint64_t shares{0};
  Symbol stock{};
  Price cross_price{0};
  uint64_t match_number{0};
  char cross_type{'O'};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.u64(shares);
    v.bytes(stock);
    v.u32(cross_price);
    v.u64(match_number);
    v.ch(cross_type);
  }
};

struct BrokenTrade : Header {
  static constexpr char kType = 'B';
  static constexpr std::size_t kSize = 19;
  uint64_t match_number{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.u64(match_number);
  }
};

struct Noii : Header {
  static constexpr char kType = 'I';
  static constexpr std::size_t kSize = 50;
  uint64_t paired_shares{0};
  uint64_t imbalance_shares{0};
  char imbalance_direction{'N'};
  Symbol stock{};
  Price far_price{0};
  Price near_price{0};
  Price current_reference_price{0};
  char cross_type{'O'};
  char price_variation_indicator{'L'};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.u64(paired_shares);
    v.u64(imbalance_shares);
    v.ch(imbalance_direction);
    v.bytes(stock);
    v.u32(far_price);
    v.u32(near_price);
    v.u32(current_reference_price);
    v.ch(cross_type);
    v.ch(price_variation_indicator);
  }
};

struct RetailPriceImprovement : Header {
  static constexpr char kType = 'N';
  static constexpr std::size_t kSize = 20;
  Symbol stock{};
  char interest_flag{'N'};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.bytes(stock);
    v.ch(interest_flag);
  }
};

struct DirectListingPriceDiscovery : Header {
  static constexpr char kType = 'O';
  static constexpr std::size_t kSize = 48;
  Symbol stock{};
  char open_eligibility_status{'N'};
  Price min_allowable_price{0};
  Price max_allowable_price{0};
  Price near_execution_price{0};
  uint64_t near_execution_time{0};
  Price lower_price_range_collar{0};
  Price upper_price_range_collar{0};
  template <class V>
  void visit(V& v) {
    visit_header(v);
    v.bytes(stock);
    v.ch(open_eligibility_status);
    v.u32(min_allowable_price);
    v.u32(max_allowable_price);
    v.u32(near_execution_price);
    v.u64(near_execution_time);
    v.u32(lower_price_range_collar);
    v.u32(upper_price_range_collar);
  }
};

// Largest ITCH 5.0 message body (NOII).
inline constexpr std::size_t kMaxMessageSize = 50;

// Expected body size per type byte, 0 if unknown.
constexpr std::size_t message_size(char type) {
  switch (type) {
    case 'S': return SystemEvent::kSize;
    case 'R': return StockDirectory::kSize;
    case 'H': return StockTradingAction::kSize;
    case 'Y': return RegShoRestriction::kSize;
    case 'L': return MarketParticipantPosition::kSize;
    case 'V': return MwcbDeclineLevel::kSize;
    case 'W': return MwcbStatus::kSize;
    case 'K': return IpoQuotingPeriodUpdate::kSize;
    case 'J': return LuldAuctionCollar::kSize;
    case 'h': return OperationalHalt::kSize;
    case 'A': return AddOrder::kSize;
    case 'F': return AddOrderMpid::kSize;
    case 'E': return OrderExecuted::kSize;
    case 'C': return OrderExecutedWithPrice::kSize;
    case 'X': return OrderCancel::kSize;
    case 'D': return OrderDelete::kSize;
    case 'U': return OrderReplace::kSize;
    case 'P': return Trade::kSize;
    case 'Q': return CrossTrade::kSize;
    case 'B': return BrokenTrade::kSize;
    case 'I': return Noii::kSize;
    case 'N': return RetailPriceImprovement::kSize;
    case 'O': return DirectListingPriceDiscovery::kSize;
    default: return 0;
  }
}

}  // namespace lle::itch
