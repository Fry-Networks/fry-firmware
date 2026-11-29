#pragma once
// Hardware-watchdog policy of the Pico boards. The watchdog is armed for kWdtTimeoutMs and is fed from two places:
//   * feedWatchdog(): the end of every loop() pass and the OTA download chunk loop. This is PROGRESS, it also stamps the time.
//   * the core's delay()/yield(), which every blocking step (WiFi scan/join, DNS, TLS handshake, HTTP read) waits in. Those are
//     fed only while the last progress is younger than kWdtMaxBlockMs, so a legitimate multi-second block (20 s join, scan, TLS)
//     never trips the watchdog, but a wait loop that never returns to loop() stops being fed and the chip resets
//     ~kWdtMaxBlockMs + kWdtTimeoutMs later. A HardFault, a masked IRQ or a stuck loop with nobody feeding resets in kWdtTimeoutMs.
// Pure and wrap-safe; pinned by test/test_boards_alive_logic.
#include <stdint.h>

namespace fry {

constexpr uint32_t kWdtTimeoutMs = 8000;     // RP2040 hardware maximum is ~8388 ms
constexpr uint32_t kWdtMaxBlockMs = 45000;   // longer than WIFI_CONNECT_TIMEOUT_MS (20 s) and one HTTPS exchange

inline bool wdtShouldFeed(uint32_t nowMs, uint32_t lastProgressMs) {
  return static_cast<uint32_t>(nowMs - lastProgressMs) < kWdtMaxBlockMs;
}

}  // namespace fry
