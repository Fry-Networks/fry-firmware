#pragma once
// Radio gate of the Pico W boards (D5). The firmware owns the CYW43 bring-up (src/hal/radio_rp2040.cpp __wrap_init_cyw43_wifi) and keeps the
// return code of cyw43_arch_init_with_country(): the arduino-pico core ignores it (cyw43_wrappers.cpp:162), and when the init did not run or did
// not finish, cyw43_async_context stays NULL and the first WiFi call jumps through it (D4R2 bench: isPicoW=0 ctx=0 rc=-99 -> HardFault).
// Every WiFi / cyw43 entry asks fry::board::radioReady() first; this header is its pure state machine, pinned by test/test_boards_radio_gate.
//   ready          rc == 0 AND the async context is non-NULL (a flag alone is never enough: the context is what the driver dereferences)
//   not ready      log "[wifi] cyw43 init failed rc=<rc>" ONCE, skip; after kRadioRetryDelayMs from the first failure retry the init ONCE;
//                  after that stay without a radio (USB / improv / BOOTSEL keep working)
#include <stdint.h>

namespace fry {

constexpr int kRadioRcNeverCalled = -99;       // cyw43_arch_init_with_country() was not reached (also what the tripped-guard boot reports)
constexpr uint32_t kRadioRetryDelayMs = 2000;  // one retry, this long after the first failure was seen

struct RadioGate {
  int rc = kRadioRcNeverCalled;
  bool ready = false;
  bool haveFail = false;
  bool logged = false;
  bool retried = false;
  uint32_t firstFailMs = 0;
  void initDone(int r) {
    rc = r;
    ready = (r == 0);
  }
};

enum class RadioAct : uint8_t {
  Proceed,     // the radio is up: go ahead
  Skip,        // not up, nothing to say, nothing to do now
  LogAndSkip,  // not up, first sighting: the caller logs "[wifi] cyw43 init failed rc=<rc>"
  RetryNow,    // not up, 2 s since the first failure, no retry yet: the caller re-runs the init (then initDone(rc))
};

// `ctxUp` = cyw43_arch_async_context() != NULL. Wrap-safe on the millis() difference.
inline RadioAct radioGateCheck(RadioGate& g, uint32_t nowMs, bool ctxUp) {
  if (g.ready && ctxUp) return RadioAct::Proceed;
  if (!g.haveFail) {
    g.haveFail = true;
    g.firstFailMs = nowMs;
  }
  if (!g.logged) {
    g.logged = true;
    return RadioAct::LogAndSkip;
  }
  if (!g.retried && static_cast<uint32_t>(nowMs - g.firstFailMs) >= kRadioRetryDelayMs) {
    g.retried = true;
    return RadioAct::RetryNow;
  }
  return RadioAct::Skip;
}

}  // namespace fry
