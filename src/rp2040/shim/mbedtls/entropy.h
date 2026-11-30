#pragma once
#include <stddef.h>
#include <stdint.h>

#include "pico/rand.h"

#define MBEDTLS_ENTROPY_SOURCE_STRONG 1

typedef struct mbedtls_entropy_context {
  int unused;
} mbedtls_entropy_context;

typedef int (*mbedtls_entropy_f_source_ptr)(void* data, unsigned char* output, size_t len, size_t* olen);

static inline void mbedtls_entropy_init(mbedtls_entropy_context* c) { c->unused = 0; }

static inline int mbedtls_entropy_add_source(mbedtls_entropy_context* c, mbedtls_entropy_f_source_ptr f, void* d, size_t t, int s) {
  (void)c;
  (void)f;
  (void)d;
  (void)t;
  (void)s;
  return 0;
}

// The hardware source is used directly: every call returns fresh bits from get_rand_32().
static inline int mbedtls_entropy_func(void* data, unsigned char* output, size_t len) {
  (void)data;
  for (size_t i = 0; i < len; i += 4) {
    const uint32_t r = get_rand_32();
    for (size_t j = 0; j < 4 && i + j < len; j++) output[i + j] = (unsigned char)(r >> (8 * j));
  }
  return 0;
}
