#pragma once

// MoldUDP64 framing (NASDAQ's UDP transport for ITCH).
//
// Downstream packet:
//   Session(10, ASCII) | SequenceNumber(8, BE) | MessageCount(2, BE) |
//   { MessageLength(2, BE) | MessageData(MessageLength) } * MessageCount
// MessageCount 0 is a heartbeat; 0xFFFF marks end of session. SequenceNumber
// is the sequence of the first message in the packet (or the next expected
// one for heartbeats).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "lle/core/compiler.hpp"
#include "lle/core/endian.hpp"

namespace lle::mold {

inline constexpr std::size_t kHeaderSize = 20;
inline constexpr std::size_t kSessionSize = 10;
inline constexpr uint16_t kEndOfSession = 0xFFFF;

struct Header {
  char session[kSessionSize];
  uint64_t sequence;
  uint16_t count;
};

LLE_ALWAYS_INLINE bool read_header(const uint8_t* p, std::size_t len, Header& h) {
  if (LLE_UNLIKELY(len < kHeaderSize)) return false;
  std::memcpy(h.session, p, kSessionSize);
  h.sequence = load_be64(p + 10);
  h.count = load_be16(p + 18);
  return true;
}

struct Stats {
  uint64_t packets{0};
  uint64_t messages{0};       // delivered in-sequence messages
  uint64_t heartbeats{0};
  uint64_t gaps{0};           // gap events
  uint64_t missed{0};         // messages lost to gaps
  uint64_t duplicates{0};     // messages dropped as already seen
  uint64_t malformed{0};
  bool end_of_session{false};
};

// Sequencing state for one MoldUDP64 session. Delivers each message exactly
// once, in order; detects gaps (a production handler would request them from
// the retransmission server, here they are counted and skipped) and drops
// duplicates from A/B line arbitration or replays.
class Session {
 public:
  explicit Session(uint64_t first_expected = 0) : expected_(first_expected), started_(first_expected != 0) {}

  // on_message(const uint8_t* msg, uint16_t len, uint64_t seq)
  template <class F>
  LLE_ALWAYS_INLINE void on_packet(const uint8_t* data, std::size_t len, F&& on_message) {
    Header h;
    if (LLE_UNLIKELY(!read_header(data, len, h))) {
      ++stats_.malformed;
      return;
    }
    ++stats_.packets;
    if (LLE_UNLIKELY(h.count == kEndOfSession)) {
      stats_.end_of_session = true;
      return;
    }
    if (LLE_UNLIKELY(!started_)) {
      std::memcpy(session_, h.session, kSessionSize);
      expected_ = h.sequence;
      started_ = true;
    }
    if (LLE_UNLIKELY(h.count == 0)) {
      ++stats_.heartbeats;
      if (h.sequence > expected_) note_gap(h.sequence);
      return;
    }
    const uint64_t end_seq = h.sequence + h.count;
    if (LLE_UNLIKELY(end_seq <= expected_)) {
      stats_.duplicates += h.count;
      return;
    }
    if (LLE_UNLIKELY(h.sequence > expected_)) note_gap(h.sequence);
    const uint64_t skip = expected_ - h.sequence;  // overlap with already-seen messages
    stats_.duplicates += skip;

    std::size_t off = kHeaderSize;
    for (uint64_t i = 0; i < h.count; ++i) {
      if (LLE_UNLIKELY(off + 2 > len)) {
        ++stats_.malformed;
        break;
      }
      const uint16_t mlen = load_be16(data + off);
      if (LLE_UNLIKELY(off + 2 + mlen > len)) {
        ++stats_.malformed;
        break;
      }
      if (i >= skip) {
        on_message(data + off + 2, mlen, h.sequence + i);
        ++stats_.messages;
      }
      off += 2u + mlen;
    }
    expected_ = end_seq;
  }

  uint64_t expected() const noexcept { return expected_; }
  const Stats& stats() const noexcept { return stats_; }
  std::string_view session() const noexcept { return {session_, kSessionSize}; }

 private:
  LLE_NOINLINE void note_gap(uint64_t seq) {
    ++stats_.gaps;
    stats_.missed += seq - expected_;
    expected_ = seq;
  }

  uint64_t expected_;
  bool started_;
  char session_[kSessionSize]{};
  Stats stats_{};
};

// Packs length-prefixed messages into MoldUDP64 packets of bounded size.
class PacketBuilder {
 public:
  explicit PacketBuilder(std::string_view session, uint64_t first_seq = 1, std::size_t max_payload = 1400)
      : next_seq_(first_seq), max_payload_(std::max<std::size_t>(max_payload, kHeaderSize + 64)) {
    std::memset(session_, ' ', kSessionSize);
    std::memcpy(session_, session.data(), std::min(session.size(), kSessionSize));
    buf_.reserve(max_payload_);
    reset();
  }

  bool fits(std::size_t msg_len) const noexcept {
    return buf_.size() + 2 + msg_len <= max_payload_ && count_ < 0xFFFE;
  }

  void add(const uint8_t* msg, uint16_t len) {
    const std::size_t off = buf_.size();
    buf_.resize(off + 2 + len);
    store_be16(buf_.data() + off, len);
    std::memcpy(buf_.data() + off + 2, msg, len);
    ++count_;
  }

  uint16_t count() const noexcept { return count_; }
  bool empty() const noexcept { return count_ == 0; }
  uint64_t next_sequence() const noexcept { return next_seq_; }

  // Finalizes the pending packet and returns it; the view is valid until the next call.
  std::string_view flush() {
    write_header(next_seq_, count_);
    out_.assign(buf_.begin(), buf_.end());
    next_seq_ += count_;
    reset();
    return {reinterpret_cast<const char*>(out_.data()), out_.size()};
  }

  std::string_view heartbeat() { return control_packet(0); }
  std::string_view end_of_session() { return control_packet(kEndOfSession); }

 private:
  std::string_view control_packet(uint16_t count) {
    out_.assign(kHeaderSize, 0);
    std::memcpy(out_.data(), session_, kSessionSize);
    store_be64(out_.data() + 10, next_seq_);
    store_be16(out_.data() + 18, count);
    return {reinterpret_cast<const char*>(out_.data()), out_.size()};
  }

  void reset() {
    buf_.assign(kHeaderSize, 0);
    count_ = 0;
  }

  void write_header(uint64_t seq, uint16_t count) {
    std::memcpy(buf_.data(), session_, kSessionSize);
    store_be64(buf_.data() + 10, seq);
    store_be16(buf_.data() + 18, count);
  }

  char session_[kSessionSize];
  uint64_t next_seq_;
  std::size_t max_payload_;
  uint16_t count_{0};
  std::vector<uint8_t> buf_;
  std::vector<uint8_t> out_;
};

}  // namespace lle::mold
