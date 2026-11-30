#pragma once
// Crash marker kept in a watchdog scratch register across a reset. Every boot step and every phase change stamps the step it is
// entering; the next boot's banner prints the step a hang or panic was in ("[boot] crash_marker step=prov_scan up=3s").
// A cleared or foreign register value never decodes. Pure; the register access is in src/hal/board_hal_rp2040.cpp.
#include <stdint.h>

namespace fry {

enum class CrashStep : uint8_t {
  SetupEnter = 1,
  SerialUp = 2,
  Identity = 3,
  BannerDone = 4,
  OtaInit = 5,
  ImprovInit = 6,
  PhaseAwaiting = 10,
  PhaseConnecting = 11,
  PhaseReady = 12,
  ProvAlloc = 20,
  ProvScan = 21,
  ProvAp = 22,
  ProvServer = 23,
  WifiJoin = 30,
  Register = 31,
  VpnStart = 32,
  OtaCheck = 33,
  Stall = 0xFC,      // written by the timer-interrupt backstop (src/hal/board_hal_rp2040.cpp) when the hardware dog did not fire
  Panic = 0xFD,      // written by the panic()/_exit() wrap (src/hal/board_hal_rp2040.cpp): the SDK default spins forever
  Hardfault = 0xFE,  // written by the HardFault handler (src/hal/board_hal_rp2040.cpp); scratch[1] = pc, scratch[2] = lr
};

constexpr uint32_t kCrashMarkMagic = 0xFA110000u;  // upper 16 bits

inline uint32_t crashMarkWord(CrashStep s) { return kCrashMarkMagic | static_cast<uint32_t>(static_cast<uint8_t>(s)); }

inline bool crashMarkDecode(uint32_t word, uint8_t* step) {
  if ((word & 0xFFFF0000u) != kCrashMarkMagic) return false;
  const uint8_t s = static_cast<uint8_t>(word & 0xFFu);
  if (s == 0) return false;
  if (step) *step = s;
  return true;
}

inline const char* crashStepName(uint8_t s) {
  switch (static_cast<CrashStep>(s)) {
    case CrashStep::SetupEnter: return "setup_enter";
    case CrashStep::SerialUp: return "serial_up";
    case CrashStep::Identity: return "identity";
    case CrashStep::BannerDone: return "banner_done";
    case CrashStep::OtaInit: return "ota_init";
    case CrashStep::ImprovInit: return "improv_init";
    case CrashStep::PhaseAwaiting: return "phase_awaiting";
    case CrashStep::PhaseConnecting: return "phase_connecting";
    case CrashStep::PhaseReady: return "phase_ready";
    case CrashStep::ProvAlloc: return "prov_alloc";
    case CrashStep::ProvScan: return "prov_scan";
    case CrashStep::ProvAp: return "prov_ap";
    case CrashStep::ProvServer: return "prov_server";
    case CrashStep::WifiJoin: return "wifi_join";
    case CrashStep::Register: return "register";
    case CrashStep::VpnStart: return "vpn_start";
    case CrashStep::OtaCheck: return "ota_check";
    case CrashStep::Stall: return "stall_backstop";
    case CrashStep::Panic: return "panic";
    case CrashStep::Hardfault: return "hardfault";
  }
  return "unknown";
}

}  // namespace fry
