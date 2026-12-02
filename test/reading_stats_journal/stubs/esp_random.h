#pragma once
#include <cstddef>
#include <cstdint>
inline void esp_fill_random(void* ptr, size_t bytes) {
  static uint32_t counter = 0;
  ++counter;
  auto* out = static_cast<uint8_t*>(ptr);
  for (size_t i = 0; i < bytes; ++i) out[i] = 1 + (counter >> (8 * (i % 4))) % 253;
}
