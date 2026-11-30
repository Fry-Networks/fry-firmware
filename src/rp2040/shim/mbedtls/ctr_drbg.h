#pragma once
#include "mbedtls/entropy.h"

// There is deliberately no deterministic generator behind this: random_bytes() asks the hardware source every time, so there is no
// seed state to leak and none to reuse after a reset.
typedef struct mbedtls_ctr_drbg_context {
  mbedtls_entropy_context* entropy;
} mbedtls_ctr_drbg_context;

static inline void mbedtls_ctr_drbg_init(mbedtls_ctr_drbg_context* c) { c->entropy = 0; }

static inline int mbedtls_ctr_drbg_seed(mbedtls_ctr_drbg_context* c, int (*f)(void*, unsigned char*, size_t), void* e,
                                        const unsigned char* custom, size_t len) {
  (void)f;
  (void)custom;
  (void)len;
  c->entropy = (mbedtls_entropy_context*)e;
  return 0;
}

static inline int mbedtls_ctr_drbg_random(void* p, unsigned char* output, size_t len) {
  (void)p;
  return mbedtls_entropy_func(0, output, len);
}
