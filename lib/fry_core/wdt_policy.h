#pragma once
// Hardware-watchdog policy of the Pico boards. The watchdog is armed for kWdtTimeoutMs and is petted from ONE place only: a repeating
// hardware-timer callback (src/hal/board_hal_rp2040.cpp), and that callback pets only while a main-loop PROGRESS COUNTER has advanced
// within the last kWdtMaxBlockMs (15 s, a hard cap). Nothing is petted from delay()/yield() or from any wait loop: the round-1 image fed
// from delay()/yield(), which the CYW43 driver's own wait loops call, so a stall inside the driver kept the dog fed and the board LATCHED
// (no reset, USB dead). Progress marks (the counter) are: the end of every loop() pass, an OTA chunk, a scan, the 250 ms hook of the WiFi
// join, and every breadcrumb / crash-marker step. A stall of more than ~kWdtMaxBlockMs in any phase therefore stops the feed and the
// chip resets kWdtTimeoutMs later; a HardFault, a masked IRQ or a dead timer resets in kWdtTimeoutMs.
// Pure and wrap-safe; pinned by test/test_boards_alive_logic.
#include <stdint.h>

namespace fry {

constexpr uint32_t kWdtTimeoutMs = 8000;    // RP2040 hardware maximum is ~8388 ms
constexpr uint32_t kWdtMaxBlockMs = 15000;  // hard cap on how long the counter may stand still while the dog is still being petted

// Software backstop, evaluated by the same timer interrupt: the hardware watchdog should have reset the chip kWdtTimeoutMs after the
// last pet, so a stall that has outlived kWdtMaxBlockMs + kWdtTimeoutMs + a grace second means the hardware dog did NOT fire (D3 on
// the bench: no reset ever came). The timer then forces the reset itself (trigger bit, then a core reset request) instead of
// waiting for hardware that is not delivering.
constexpr uint32_t kWdtBackstopGraceMs = 1000;
inline bool wdtBackstopDue(uint32_t nowMs, uint32_t lastAdvanceMs) {
  return static_cast<uint32_t>(nowMs - lastAdvanceMs) >= kWdtMaxBlockMs + kWdtTimeoutMs + kWdtBackstopGraceMs;
}

// Age check only (kept for the existing callers/tests).
inline bool wdtShouldFeed(uint32_t nowMs, uint32_t lastProgressMs) {
  return static_cast<uint32_t>(nowMs - lastProgressMs) < kWdtMaxBlockMs;
}

// The feed governor: called from the timer with the current progress counter; true = pet the watchdog.
struct WdtGovernor {
  uint32_t lastCounter = 0;
  uint32_t lastAdvanceMs = 0;
  void start(uint32_t nowMs, uint32_t counter) {
    lastCounter = counter;
    lastAdvanceMs = nowMs;
  }
  bool shouldFeed(uint32_t nowMs, uint32_t counter) {
    if (counter != lastCounter) {
      lastCounter = counter;
      lastAdvanceMs = nowMs;
    }
    return wdtShouldFeed(nowMs, lastAdvanceMs);
  }
};

}  // namespace fry
