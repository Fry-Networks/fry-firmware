#pragma once
// MAC bring-up policy of the Pico W boards. The station MAC only exists once the CYW43 chip is up (firmware load over PIO SPI,
// cyw43_ctrl.c cyw43_ensure_up -> cyw43_ll_bus_init -> cyw43_ll_wifi_get_mac), and that first bring-up is the step the D1 board hung in.
// So the bring-up runs under a SHORT hardware-watchdog window (kMacProbeTimeoutMs): a bring-up that does not return resets the board
// and the next boot, seeing breadcrumb "mac_address" + a watchdog_timeout reset, does NOT touch the radio before the banner: it uses a
// provisional MAC derived from the RP2040 unique board id (the same derivation the CYW43 driver itself uses when the OTP has no MAC,
// cyw43_hal_generate_laa_mac) and keeps booting. Pure; pinned by test/test_boards_alive_logic.
#include <stdint.h>
#include <string.h>

#include "key_policy.h"

namespace fry {

constexpr uint32_t kMacProbeTimeoutMs = 3000;
constexpr uint8_t kCrumbMacAddressId = 5;  // fry::Crumb::MacAddress

// The same software backstop for the short MAC window: the hardware dog is armed for kMacProbeTimeoutMs, so a window that has been
// open for that plus a grace second without closing means the hardware did not reset the chip; the timer interrupt forces it.
constexpr uint32_t kMacProbeBackstopGraceMs = 1000;
inline bool macWindowBackstopDue(uint32_t nowMs, uint32_t windowStartMs) {
  return static_cast<uint32_t>(nowMs - windowStartMs) >= kMacProbeTimeoutMs + kMacProbeBackstopGraceMs;
}

// Skip the radio read this boot? True when the previous run died (watchdog, not a power cycle or a deliberate reboot) inside the
// mac_address step.
inline bool macProbeShouldSkip(bool haveCrumb, uint8_t crumbId, const char* resetCause) {
  return haveCrumb && crumbId == kCrumbMacAddressId && resetCause && strcmp(resetCause, "watchdog_timeout") == 0;
}

// 6-byte provisional MAC from the 8-byte unique board id: bytes 2..7, unicast, locally administered (cyw43_hal_generate_laa_mac).
inline void provisionalMacFromBoardId(const uint8_t id[8], uint8_t out[6]) {
  memcpy(out, id + 2, 6);
  out[0] = static_cast<uint8_t>(out[0] & ~0x01u);
  out[0] = static_cast<uint8_t>(out[0] | 0x02u);
}

inline bool macIsZero(const uint8_t m[6]) {
  for (int i = 0; i < 6; i++)
    if (m[i]) return false;
  return true;
}

// How the station MAC was obtained on a Pico W board.
enum class MacRead : uint8_t {
  RealFromRadio,  // the CYW43 reported a non-zero MAC
  ZeroFromRadio,  // the CYW43 ran and reported 00:00:00:00:00:00
  Skipped,        // the radio was not touched this boot (macProbeShouldSkip)
  NoRadio,        // the radio is not up
};

// Writes the MAC to use into out[6] and returns true when it is STABLE, i.e. safe to mint or recover a miner key from.
// A zero read-back is replaced by the board-id LAA MAC (the CYW43 driver's own fallback) and counts as stable ONLY under DEVICE_KEEPS,
// which must mint on first boot; under USER_SUPPLIED (every shipped env) it stays provisional exactly as before. Skipped and NoRadio are
// provisional in every model.
inline bool macForKeyMint(MacRead how, KeyModel model, const uint8_t radio[6], const uint8_t boardId[8], uint8_t out[6]) {
  if (how == MacRead::RealFromRadio) {
    memcpy(out, radio, 6);
    return true;
  }
  provisionalMacFromBoardId(boardId, out);
  return how == MacRead::ZeroFromRadio && model == KeyModel::DeviceKeeps;
}

}  // namespace fry
