#pragma once
// Board-side helpers of server-driven WireGuard provisioning for the non-ESP boards (rpipicow, rpipico2w, bk7231n): everything that is
// not "talk to HTTPS" or "talk to lwIP", so `pio test -e native_boards` covers it. The ESP32 family keeps its own copy of this
// logic inline in src/esp32/wg_provision_client.cpp (not touched here); these helpers sit beside lib/fry_core/wg_provision.h and use
// its validators, key encoder and route planner unchanged.
#include <stddef.h>
#include <stdint.h>

#include "wg_provision.h"

namespace fry {

// The `chip` field of POST /vpn/v1/wireguard/{minerKey}/peer for a board: the lowercase build-env name the installation heartbeat
// already sends as `os` ("rp2040", "rp2350", "bk7231n"). nullptr for anything else, which makes the caller refuse to provision rather
// than send a value the backend has no contract for.
const char* wgBoardChip(const char* buildEnv);

// ---- key generation ---------------------------------------------------------------------------------------------------------

typedef void (*WgFillRandomFn)(uint8_t* buf, size_t len);
// crypto_scalarmult_curve25519_base() of libsodium: pub = X25519(priv, 9). Returns 0 on success. It clamps priv itself.
typedef int (*WgX25519BaseFn)(uint8_t* pub, const uint8_t* priv);

struct WgKeypair {
  uint8_t priv[32];  // RFC 7748 clamped
  uint8_t pub[32];
  char privB64[45];  // WireGuard base64 (44 chars + NUL)
  char pubB64[45];
};

// Draws 32 bytes from `rnd`, applies the RFC 7748 clamp (so the persisted bytes are exactly what libsodium multiplies), derives the
// public key through `base` and encodes both halves. False (with *out wiped) for null arguments, an all-zero draw (a dead RNG), a
// failing multiplication or an all-zero public key.
bool wgGenerateKeypair(WgFillRandomFn rnd, WgX25519BaseFn base, WgKeypair* out);

// Zeroes every byte of the private half (raw and encoded) in a way the compiler may not elide.
void wgWipeKeypair(WgKeypair* kp);

// ---- provisioning response --------------------------------------------------------------------------------------------------

// Parses the 2xx body of the peer route and validates it with validateWgProvision(): server.public_key, endpoint_host, endpoint_port,
// peer.tunnel_address, peer.preshared_key (null/absent = none), peer.persistent_keepalive (absent = 25, 0 = rejected) and
// peer.allowed_ips (at most kWgMaxAllowedIps read). Returns cfg->ok. A body that is not JSON sets rejectReason "bad_json"; the
// secrets in the body are never logged or echoed by this function.
bool parseWgProvisionJson(const char* json, size_t len, WgProvisionConfig* cfg);

}  // namespace fry
