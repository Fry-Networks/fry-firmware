#pragma once
// The "[alive]" heartbeat line of the Pico / BK7231N boards, as pure logic (no Arduino): a 5 s cadence that survives the millis()
// wrap and never bursts after a stall, the phase names, and the line format. src/boards/main_boards.cpp prints it in EVERY phase,
// including AwaitingProvisioning, which had no periodic log at all: a board that hangs after boot used to look identical to a
// board that is merely idle. Pinned by test/test_boards_alive_logic and test/test_boards_wdt_alive.
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "boot_policy.h"

namespace fry {

constexpr uint32_t kAliveIntervalMs = 5000;

inline const char* alivePhaseName(BootPhase p) {
  switch (p) {
    case BootPhase::AwaitingProvisioning:
      return "awaiting_provisioning";
    case BootPhase::ConnectingWifi:
      return "connecting_wifi";
    case BootPhase::Ready:
      return "ready";
  }
  return "unknown";
}

// due() is true on the first call, then once kAliveIntervalMs after the last true. A stall longer than the interval yields one
// line, not a burst: the next one is a full interval after the late one.
class AliveCadence {
 public:
  bool due(uint32_t nowMs) {
    if (started_ && static_cast<uint32_t>(nowMs - last_) < kAliveIntervalMs) return false;
    started_ = true;
    last_ = nowMs;
    return true;
  }

 private:
  bool started_ = false;
  uint32_t last_ = 0;
};

// "[alive] phase=<name> up=<s> heap=<free> stack_free=<n|na>". stackFree < 0 means "not measurable on this board".
// Returns snprintf's value; the buffer is always NUL-terminated.
inline int formatAliveLine(char* out, size_t cap, const char* phase, uint32_t upMs, uint32_t heap, int32_t stackFree) {
  if (!out || cap == 0) return 0;
  if (stackFree < 0) {
    return snprintf(out, cap, "[alive] phase=%s up=%lus heap=%lu stack_free=na", phase, static_cast<unsigned long>(upMs / 1000UL),
                    static_cast<unsigned long>(heap));
  }
  return snprintf(out, cap, "[alive] phase=%s up=%lus heap=%lu stack_free=%ld", phase, static_cast<unsigned long>(upMs / 1000UL),
                  static_cast<unsigned long>(heap), static_cast<long>(stackFree));
}

}  // namespace fry
