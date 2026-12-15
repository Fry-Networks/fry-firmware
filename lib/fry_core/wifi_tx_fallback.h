#pragma once
// ESP32-C3 reduced-TX join fallback decision. Pure C++ so the native suite pins it; the retry itself
// lives in src/esp32/wifi_connect.cpp behind CONFIG_IDF_TARGET_ESP32C3.
//
// Some C3 boards associate at the default TX power but never finish the handshake. A join that failed
// AFTER association with an auth/handshake-class disconnect reason gets exactly one retry at a lower
// TX power. A join that never associated (wrong SSID, out of range) or that failed for any other
// reason is left alone, and so is every join that succeeds, so a healthy board never reaches this.
#include <cstdint>

namespace fry {

// WIFI_REASON_AUTH_EXPIRE (2), 4WAY_HANDSHAKE_TIMEOUT (15), AUTH_FAIL (202), ASSOC_FAIL (203),
// HANDSHAKE_TIMEOUT (204).
inline bool isHandshakeClassReason(uint8_t reason) {
  return reason == 2 || reason == 15 || reason == 202 || reason == 203 || reason == 204;
}

// Each reduced-TX step gets a bounded 10 s budget (worst-case wrong-password overhead is bounded
// to kLowTxStepCount * kLowTxRetryTimeoutMs = 20 s once per boot, never repeated on later retries).
constexpr uint32_t kLowTxRetryTimeoutMs = 10000;

inline uint32_t lowTxRetryTimeoutMs(uint32_t timeoutMs) {
  return timeoutMs < kLowTxRetryTimeoutMs ? timeoutMs : kLowTxRetryTimeoutMs;
}

// Two-tier reduced-TX step-down for ESP32-C3 boards with RF/antenna impedance mismatch:
// Step 0 = 8.5 dBm (34 quarter-dBm), Step 1 = 5.0 dBm (20 quarter-dBm).
// Empirically reported in Discord #10 rescan (2026-12-07): C3 Mini boards that still fail at
// 8.5 dBm associate and run stably once stepped down to 5.0 dBm.
constexpr uint8_t kLowTxStepCount = 2;
constexpr int8_t kLowTxQuarterDbm[kLowTxStepCount] = {34, 20};  // 8.5 dBm, 5.0 dBm

// alreadyRetried: a low-TX retry was already made this boot (it joined or it failed). One per boot.
inline bool shouldRetryLowTx(uint8_t reason, bool associated, bool alreadyRetried) {
  return associated && !alreadyRetried && isHandshakeClassReason(reason);
}

// Once shouldRetryLowTx() has proven a post-association handshake failure on the default TX power,
// continue to the next reduced-TX tier unless the prior reduced-TX step ended with a terminal
// non-RF reason (201 NO_AP_FOUND or 8 ASSOC_LEAVE). A step-0 timeout (reason == 0) or failed
// re-association at 8.5 dBm MUST still advance to 5.0 dBm.
inline bool shouldContinueLowTxStep(uint8_t prevStepReason, uint8_t nextStepIndex) {
  return nextStepIndex < kLowTxStepCount && prevStepReason != 201 && prevStepReason != 8;
}

#define FRY_WIFI_TX_RETRY_LATCH_API 1

// Number of subsequent background retries that hold 5.0 dBm (20 quarter-dBm) on ESP32-C3 after
// a handshake/auth-class join failure (including pre-association reason=2 AUTH_EXPIRE) instead
// of prematurely restoring full 20 dBm (tx=80).
constexpr uint8_t kLowTxHoldRetries = 3;

inline bool shouldLatchLowTxForRetry(uint8_t reason, bool associated, bool lowTxTried) {
  (void)associated;
  if (reason == 201 || reason == 8) return false;
  return isHandshakeClassReason(reason) || lowTxTried;
}

// Returns the target quarter-dBm TX power for a C3 connect() attempt, or 0 for default TX power.
inline int8_t selectC3RetryTxQuarterDbm(bool lowTxWon, int8_t winningQuarterDbm,
                                        bool lowTxLatched, uint8_t retryIndex) {
  if (lowTxWon) return winningQuarterDbm;
  if (lowTxLatched && retryIndex >= 1 && retryIndex <= kLowTxHoldRetries) {
    return kLowTxQuarterDbm[kLowTxStepCount - 1];  // 5.0 dBm (20 quarter-dBm)
  }
  return 0;
}

}  // namespace fry
