#pragma once
// droscy/esp_wireguard's wireguard-platform.c wants mbedtls only for a seeded DRBG (entropy + ctr_drbg) and base64. arduino-pico ships
// BearSSL, not mbedtls, so these headers provide the small API surface that file uses, backed by the RP2040/RP2350 hardware random
// source (pico-sdk get_rand_32: the ROSC on the RP2040, the TRNG on the RP2350). Version 2.28 selects the library's non-PSA path.
#define MBEDTLS_VERSION_NUMBER 0x021C0000
