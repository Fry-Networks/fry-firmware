#include "algo_address.h"

#include <string.h>

namespace fry {
namespace ui {

namespace {

static const uint64_t kSha512K[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

static const uint64_t kIv512_256[8] = {
    0x22312194fc2bf72cULL, 0x9f555fa3c84c64c2ULL, 0x2393b86b6f53b151ULL, 0x963877195940eabdULL,
    0x96283ee2a88effe3ULL, 0xbe5e1e2553863992ULL, 0x2b0199fc2c85b8aaULL, 0x0eb72ddc81c52ca2ULL,
};

static inline uint64_t rotr64(uint64_t x, unsigned n) { return (x >> n) | (x << (64u - n)); }

static void compressBlock(uint64_t H[8], const uint8_t blk[128]) {
  uint64_t W[80];
  for (int t = 0; t < 16; t++) {
    uint64_t v = 0;
    for (int j = 0; j < 8; j++) v = (v << 8) | (uint64_t)blk[t * 8 + j];
    W[t] = v;
  }
  for (int t = 16; t < 80; t++) {
    const uint64_t a = W[t - 15];
    const uint64_t b = W[t - 2];
    const uint64_t s0 = rotr64(a, 1) ^ rotr64(a, 8) ^ (a >> 7);
    const uint64_t s1 = rotr64(b, 19) ^ rotr64(b, 61) ^ (b >> 6);
    W[t] = W[t - 16] + s0 + W[t - 7] + s1;
  }
  uint64_t a = H[0], b = H[1], c = H[2], d = H[3];
  uint64_t e = H[4], f = H[5], g = H[6], h = H[7];
  for (int t = 0; t < 80; t++) {
    const uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
    const uint64_t ch = (e & f) ^ ((~e) & g);
    const uint64_t T1 = h + S1 + ch + kSha512K[t] + W[t];
    const uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
    const uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
    const uint64_t T2 = S0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + T1;
    d = c;
    c = b;
    b = a;
    a = T1 + T2;
  }
  H[0] += a;
  H[1] += b;
  H[2] += c;
  H[3] += d;
  H[4] += e;
  H[5] += f;
  H[6] += g;
  H[7] += h;
}

static const char kB32[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

static int b32Val(char ch) {
  if (ch >= 'A' && ch <= 'Z') return ch - 'A';
  if (ch >= '2' && ch <= '7') return 26 + (ch - '2');
  return -1;
}

}  // namespace

void sha512_256(const uint8_t* data, size_t len, uint8_t out[32]) {
  uint64_t H[8];
  memcpy(H, kIv512_256, sizeof(H));

  size_t off = 0;
  while (len - off >= 128) {
    compressBlock(H, data + off);
    off += 128;
  }

  uint8_t tail[128];
  memset(tail, 0, sizeof(tail));
  const size_t rem = len - off;
  if (rem > 0 && data) memcpy(tail, data + off, rem);
  tail[rem] = 0x80;

  if (rem >= 112) {
    compressBlock(H, tail);
    memset(tail, 0, sizeof(tail));
  }
  // 128-bit big-endian bit length in bytes 112..127 (high 64 bits are 0 for size_t <= 64-bit)
  const uint64_t bitLen = (uint64_t)len * 8ULL;
  for (int i = 0; i < 8; i++) tail[127 - i] = (uint8_t)((bitLen >> (8 * i)) & 0xFFu);
  compressBlock(H, tail);

  for (int i = 0; i < 4; i++) {
    for (int j = 0; j < 8; j++) out[i * 8 + j] = (uint8_t)((H[i] >> (56 - 8 * j)) & 0xFFu);
  }
}

size_t base32Decode(const char* src, size_t srcLen, uint8_t* out, size_t outCap) {
  if (!src || !out) return 0;
  const size_t expected = (srcLen * 5u) / 8u;
  if (expected > outCap) return 0;
  uint32_t buf = 0;
  int bits = 0;
  size_t o = 0;
  for (size_t i = 0; i < srcLen; i++) {
    const int v = b32Val(src[i]);
    if (v < 0) return 0;
    buf = ((buf << 5) | (uint32_t)v) & 0xFFFFu;
    bits += 5;
    if (bits >= 8) {
      bits -= 8;
      out[o++] = (uint8_t)((buf >> bits) & 0xFFu);
    }
  }
  return o;
}

size_t base32Encode(const uint8_t* src, size_t srcLen, char* out, size_t outCap) {
  if (!src || !out || outCap == 0) return 0;
  const size_t needed = (srcLen * 8u + 4u) / 5u;
  if (needed + 1u > outCap) return 0;
  uint32_t buf = 0;
  int bits = 0;
  size_t o = 0;
  for (size_t i = 0; i < srcLen; i++) {
    buf = ((buf << 8) | (uint32_t)src[i]) & 0xFFFFu;
    bits += 8;
    while (bits >= 5) {
      bits -= 5;
      out[o++] = kB32[(buf >> bits) & 31u];
    }
  }
  if (bits > 0) out[o++] = kB32[(buf << (5 - bits)) & 31u];
  out[o] = 0;
  return o;
}

bool isValidAlgorandAddress(const char* addr) {
  if (!addr) return false;
  if (strlen(addr) != 58) return false;
  uint8_t raw[36];
  if (base32Decode(addr, 58, raw, sizeof(raw)) != 36) return false;
  uint8_t digest[32];
  sha512_256(raw, 32, digest);
  return memcmp(raw + 32, digest + 28, 4) == 0;
}

bool algorandAddressFromPubKey(const uint8_t pub[32], char out[59]) {
  if (!pub || !out) return false;
  uint8_t digest[32];
  sha512_256(pub, 32, digest);
  uint8_t all[36];
  memcpy(all, pub, 32);
  memcpy(all + 32, digest + 28, 4);
  char enc[64];
  if (base32Encode(all, 36, enc, sizeof(enc)) < 58) return false;
  memcpy(out, enc, 58);
  out[58] = 0;
  return true;
}

void shortAlgorandAddress(const char* addr, char* out, size_t cap) {
  if (!out || cap == 0) return;
  if (!addr || strlen(addr) < 8 || cap < 12) {
    out[0] = 0;
    return;
  }
  const size_t n = strlen(addr);
  memcpy(out, addr, 4);
  out[4] = '.';
  out[5] = '.';
  out[6] = '.';
  memcpy(out + 7, addr + n - 4, 4);
  out[11] = 0;
}

}  // namespace ui
}  // namespace fry
