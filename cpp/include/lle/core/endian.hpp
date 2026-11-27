#pragma once

#include <cstdint>
#include <cstring>

#include "lle/core/compiler.hpp"

namespace lle {

LLE_ALWAYS_INLINE uint16_t load_be16(const uint8_t* p) {
  uint16_t v;
  std::memcpy(&v, p, sizeof(v));
  return __builtin_bswap16(v);
}

LLE_ALWAYS_INLINE uint32_t load_be32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, sizeof(v));
  return __builtin_bswap32(v);
}

LLE_ALWAYS_INLINE uint64_t load_be64(const uint8_t* p) {
  uint64_t v;
  std::memcpy(&v, p, sizeof(v));
  return __builtin_bswap64(v);
}

LLE_ALWAYS_INLINE uint64_t load_be48(const uint8_t* p) {
  return (static_cast<uint64_t>(load_be16(p)) << 32) | load_be32(p + 2);
}

LLE_ALWAYS_INLINE void store_be16(uint8_t* p, uint16_t v) {
  v = __builtin_bswap16(v);
  std::memcpy(p, &v, sizeof(v));
}

LLE_ALWAYS_INLINE void store_be32(uint8_t* p, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, sizeof(v));
}

LLE_ALWAYS_INLINE void store_be64(uint8_t* p, uint64_t v) {
  v = __builtin_bswap64(v);
  std::memcpy(p, &v, sizeof(v));
}

LLE_ALWAYS_INLINE void store_be48(uint8_t* p, uint64_t v) {
  store_be16(p, static_cast<uint16_t>(v >> 32));
  store_be32(p + 2, static_cast<uint32_t>(v));
}

}  // namespace lle
