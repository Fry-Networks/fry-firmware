#pragma once
// esp_wireguard.c includes this and uses mbedtls_base64_decode() for the key strings it is given (44 characters, standard alphabet,
// '=' padded). A small strict decoder with mbedtls' return codes: 0 on success, -0x002A buffer too small, -0x002C bad character.
#include <stddef.h>

#define MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL -0x002A
#define MBEDTLS_ERR_BASE64_INVALID_CHARACTER -0x002C

static inline int fry_b64_val(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

static inline int mbedtls_base64_decode(unsigned char* dst, size_t dlen, size_t* olen, const unsigned char* src, size_t slen) {
  size_t n = 0;
  unsigned acc = 0;
  int bits = 0;
  size_t i = 0;
  if (olen) *olen = 0;
  for (; i < slen; i++) {
    if (src[i] == '=') break;
    const int v = fry_b64_val(src[i]);
    if (v < 0) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
    acc = (acc << 6) | (unsigned)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (n >= dlen) {
        if (olen) *olen = n + 1;
        return MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL;
      }
      dst[n++] = (unsigned char)((acc >> bits) & 0xFF);
    }
  }
  for (; i < slen; i++) {
    if (src[i] != '=') return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
  }
  if (olen) *olen = n;
  return 0;
}
