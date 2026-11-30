#pragma once
// Boot breadcrumbs of the Pico boards. Before every init step in setup() the firmware prints "[bc] <id> <name> t=<ms>" (flushed) and
// stores the id in a watchdog scratch register that survives a watchdog reset; the next boot prints it as "[boot] prev_breadcrumb=".
// The register word is separate from the crash marker (lib/fry_core/crash_marker.h, scratch[0]/[1]) so the two never overwrite each
// other. A HardFault stores its marker word (kHardfaultWord, shown by the crash-marker banner line as step=hardfault) and the faulting
// pc / lr instead of spinning with every interrupt masked. Pure; the register access is in src/hal/board_hal_rp2040.cpp. Pinned by
// test/test_boards_breadcrumb and test/test_boards_wdt_alive.
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

namespace fry {

enum class Crumb : uint8_t {
  SetupEntry = 1,   // very first statement of setup(): "[boot] t0"
  BootCapture = 2,  // reset cause + previous breadcrumb / crash marker captured (silently, before the watchdog arms)
  WdtArm = 3,       // hardware watchdog armed: right after the first print, before anything else can stall
  SerialWait = 4,   // Serial.begin + bounded wait for the host to open the port
  MacAddress = 5,   // CYW43 bring-up for the station MAC, under a 3 s watchdog window (lib/fry_core/mac_policy.h)
  KvIdentity = 6,   // LittleFS mount / format + miner key + device name
  Banner = 7,       // the "FRY boot" banner
  OtaInit = 8,
  ImprovInit = 9,
  PhaseInit = 10,   // initial phase: provisioning transport (portal, scan, WebServer) or the join
  UiSetup = 11,
  SetupDone = 12,
  LoopFirst = 13,   // first pass of loop()
};

constexpr uint32_t kCrumbMagic = 0xB7C00000u;  // upper 16 bits

inline uint32_t crumbWord(uint8_t id) { return kCrumbMagic | static_cast<uint32_t>(id); }

// Same word with the time stamp folded in (bits 15..8 = millis/256, saturating at 255 = ~65 s): the breadcrumb and its time share
// scratch[2], which frees scratch[3] for the boot-attempt counter (lib/fry_core/recovery_kit.h). crumbDecode() ignores the time.
inline uint32_t crumbWordMs(uint8_t id, uint32_t ms) {
  uint32_t t = ms >> 8;
  if (t > 0xFFu) t = 0xFFu;
  return kCrumbMagic | (t << 8) | static_cast<uint32_t>(id);
}

inline uint32_t crumbWordMsOf(uint32_t word) { return ((word >> 8) & 0xFFu) << 8; }

inline bool crumbDecode(uint32_t word, uint8_t* id) {
  if ((word & 0xFFFF0000u) != kCrumbMagic) return false;
  const uint8_t v = static_cast<uint8_t>(word & 0xFFu);
  if (v == 0) return false;
  if (id) *id = v;
  return true;
}

inline const char* crumbName(uint8_t id) {
  switch (static_cast<Crumb>(id)) {
    case Crumb::SetupEntry: return "setup_entry";
    case Crumb::BootCapture: return "boot_capture";
    case Crumb::WdtArm: return "wdt_arm";
    case Crumb::SerialWait: return "serial_wait";
    case Crumb::MacAddress: return "mac_address";
    case Crumb::KvIdentity: return "kv_identity";
    case Crumb::Banner: return "banner";
    case Crumb::OtaInit: return "ota_init";
    case Crumb::ImprovInit: return "improv_init";
    case Crumb::PhaseInit: return "phase_init";
    case Crumb::UiSetup: return "ui_setup";
    case Crumb::SetupDone: return "setup_done";
    case Crumb::LoopFirst: return "loop_first";
  }
  return "unknown";
}

inline constexpr bool operator<(Crumb a, Crumb b) { return static_cast<uint8_t>(a) < static_cast<uint8_t>(b); }

// "[bc] <id> <name> t=<ms>"
inline int formatCrumbLine(char* out, size_t cap, uint8_t id, uint32_t ms) {
  if (!out || cap == 0) return 0;
  return snprintf(out, cap, "[bc] %u %s t=%lu", static_cast<unsigned>(id), crumbName(id), static_cast<unsigned long>(ms));
}

// Crash-marker register value written by the HardFault handler: the crash-marker magic (0xFA11....) with step 0xFE. The banner maps
// it to "hardfault" and prints scratch[1] (pc) and scratch[2] (lr) as hex.
constexpr uint32_t kHardfaultWord = 0xFA1100FEu;
inline bool faultWordIsHardfault(uint32_t word) { return word == kHardfaultWord; }

}  // namespace fry
