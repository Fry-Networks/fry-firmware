// Compact zero-heap FIPS 180-4 SHA-512/256 and Algorand 58-char Base32 address validation.
// Pure C++ (no Arduino includes); compiles identically on host and MCU.
#ifndef FRY_UI_ALGO_ADDRESS_H
#define FRY_UI_ALGO_ADDRESS_H

#include <stddef.h>
#include <stdint.h>

namespace fry {
namespace ui {

// Computes FIPS 180-4 SHA-512/256 digest of data[0..len-1] into out[0..31].
void sha512_256(const uint8_t* data, size_t len, uint8_t out[32]);

// RFC 4648 Base32 (A-Z2-7, no padding). Returns decoded byte count, or 0 on invalid character/overflow.
size_t base32Decode(const char* src, size_t srcLen, uint8_t* out, size_t outCap);

// RFC 4648 Base32 encode (unpadded). Returns encoded length (excluding NUL), or 0 if outCap too small.
size_t base32Encode(const uint8_t* src, size_t srcLen, char* out, size_t outCap);

// Validates a 58-character Algorand address: exact 58 RFC 4648 Base32 chars (A-Z2-7),
// decoding to 32-byte public key + last 4 bytes of SHA-512/256(pubkey).
bool isValidAlgorandAddress(const char* addr);

// Encodes a 32-byte Algorand public key + 4-byte SHA-512/256 checksum into a 58-char address + NUL.
bool algorandAddressFromPubKey(const uint8_t pub[32], char out[59]);

// Formats "ABCD...WXYZ" for display (empty string if addr is null/short).
void shortAlgorandAddress(const char* addr, char* out, size_t cap);

}  // namespace ui
}  // namespace fry

#endif  // FRY_UI_ALGO_ADDRESS_H
