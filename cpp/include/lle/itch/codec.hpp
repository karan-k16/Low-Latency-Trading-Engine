#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "lle/core/compiler.hpp"
#include "lle/core/endian.hpp"
#include "lle/itch/messages.hpp"

namespace lle::itch {

// Decodes big-endian wire fields in declaration order. After inlining, the
// running pointer folds into constant offsets, so decode<M>() compiles to a
// handful of loads + byte swaps straight out of the packet buffer.
struct Reader {
  const uint8_t* p;
  LLE_ALWAYS_INLINE void u16(uint16_t& v) { v = load_be16(p); p += 2; }
  LLE_ALWAYS_INLINE void u32(uint32_t& v) { v = load_be32(p); p += 4; }
  LLE_ALWAYS_INLINE void u48(uint64_t& v) { v = load_be48(p); p += 6; }
  LLE_ALWAYS_INLINE void u64(uint64_t& v) { v = load_be64(p); p += 8; }
  LLE_ALWAYS_INLINE void ch(char& v) { v = static_cast<char>(*p++); }
  template <std::size_t N>
  LLE_ALWAYS_INLINE void bytes(char (&v)[N]) { std::memcpy(v, p, N); p += N; }
};

struct Writer {
  uint8_t* p;
  LLE_ALWAYS_INLINE void u16(uint16_t& v) { store_be16(p, v); p += 2; }
  LLE_ALWAYS_INLINE void u32(uint32_t& v) { store_be32(p, v); p += 4; }
  LLE_ALWAYS_INLINE void u48(uint64_t& v) { store_be48(p, v & 0xFFFF'FFFF'FFFFull); p += 6; }
  LLE_ALWAYS_INLINE void u64(uint64_t& v) { store_be64(p, v); p += 8; }
  LLE_ALWAYS_INLINE void ch(char& v) { *p++ = static_cast<uint8_t>(v); }
  template <std::size_t N>
  LLE_ALWAYS_INLINE void bytes(char (&v)[N]) { std::memcpy(p, v, N); p += N; }
};

// Counts wire bytes; used by tests to check every kSize against its field list.
struct SizeCounter {
  std::size_t n = 1;  // type byte
  void u16(uint16_t&) { n += 2; }
  void u32(uint32_t&) { n += 4; }
  void u48(uint64_t&) { n += 6; }
  void u64(uint64_t&) { n += 8; }
  void ch(char&) { n += 1; }
  template <std::size_t N>
  void bytes(char (&)[N]) { n += N; }
};

// `msg` points at the type byte; caller guarantees at least M::kSize bytes.
template <class M>
LLE_ALWAYS_INLINE void decode(const uint8_t* msg, M& out) {
  Reader r{msg + 1};
  out.visit(r);
}

template <class M>
LLE_ALWAYS_INLINE M decode(const uint8_t* msg) {
  M m;
  decode(msg, m);
  return m;
}

// Writes type byte + body into `out` (>= M::kSize bytes); returns M::kSize.
template <class M>
LLE_ALWAYS_INLINE std::size_t encode(const M& m, uint8_t* out) {
  out[0] = static_cast<uint8_t>(M::kType);
  Writer w{out + 1};
  const_cast<M&>(m).visit(w);
  return M::kSize;
}

template <class M>
std::size_t wire_size() {
  M m{};
  SizeCounter c;
  m.visit(c);
  return c.n;
}

inline void set_symbol(char (&dst)[8], const char* src) {
  std::size_t i = 0;
  for (; i < 8 && src[i]; ++i) dst[i] = src[i];
  for (; i < 8; ++i) dst[i] = ' ';
}

}  // namespace lle::itch
