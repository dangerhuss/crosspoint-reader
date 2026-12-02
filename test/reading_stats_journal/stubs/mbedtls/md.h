#pragma once
#include <cstddef>
#define MBEDTLS_MD_SHA256 1
inline const void* mbedtls_md_info_from_type(int) { return "stub digest"; }
inline int mbedtls_md_hmac(const void*, const unsigned char*, size_t, const unsigned char* input, size_t size,
                           unsigned char* out) {
  unsigned accumulator = 0;
  for (size_t i = 0; i < size; ++i) accumulator += input[i];
  for (size_t i = 0; i < 32; ++i) out[i] = (accumulator + i) % 255;
  return 0;
}
inline int mbedtls_md(const void* md, const unsigned char* input, size_t size, unsigned char* out) {
  return mbedtls_md_hmac(md, nullptr, 0, input, size, out);
}
