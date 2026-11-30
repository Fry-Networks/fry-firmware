#pragma once
// Anti-lockout boot guard (D5; operator binding rule). Before each init stage the firmware stores magic 0x46525942 ("FRYB") + the stage id; the magic
// is cleared when the stage ends and at "[boot] ready". When a boot finds the magic set after a watchdog-style reset (the dog fired, or a fault /
// panic / backstop forced a reset), the previous run died inside that stage: the new boot prints the crash stage for 2 s (dog fed), clears the
// magic, switches the dog off and enters the ROM USB bootloader, so a stuck image can always be reflashed with no button press.
// SCOPE (D5 decision): the guard covers BOOT init stages only. guardReady() at "[boot] ready" ends the guarded phase for the run: later (runtime)
// stages never arm the magic, so a field board never drops to BOOTSEL because of a runtime watchdog or fault reset - it reboots into the app
// (the crash step stays in the banner via the breadcrumbs; USB, the 1200-baud touch and improv BOOTSEL stay serviceable). A stage death BEFORE ready
// only reaches the bootloader after kGuardBootLoopCap consecutive boots that each died inside a stage (a boot loop); the first ones just boot again.
// Pure logic here; the register access is src/hal/radio_rp2040.cpp. Pinned by test/test_boards_radio_gate and test/test_boards_radio_src.
#include <stdint.h>

#include "breadcrumb.h"
#include "crash_marker.h"

namespace fry {

constexpr uint32_t kGuardMagic = 0x46525942u;  // "FRYB"
constexpr uint32_t kGuardReportMs = 2000;      // the crash stage is printed this long (fed) before the bootloader

enum GuardStage : uint8_t {
  GS_NONE = 0,
  GS_CYW43_INIT = 1,
  GS_LITTLEFS = 2,
  GS_WIFI_SCAN = 3,
  GS_SOFTAP = 4,
  GS_WEBSERVER = 5,
  GS_WG_INIT = 6,
};

// RP2040 watchdog REASON register bits (hardware/regs/watchdog.h WATCHDOG_REASON_*): TIMER = the dog expired, FORCE = a forced reset (trigger bit).
constexpr uint32_t kGuardReasonTimer = 1u;
constexpr uint32_t kGuardReasonForce = 2u;

constexpr uint32_t kGuardBootLoopCap = 3;  // consecutive boots that died inside a guarded stage before the guard enters BOOTSEL

struct GuardRec {
  uint32_t magic;
  uint32_t stage;
  uint32_t check;  // magic ^ stage-dependent constant: SRAM garbage / a flipped bit never reads as a record
  uint32_t fails;       // consecutive boots that died inside a stage; survives a stage ending, wiped by guardReadyRec()
  uint32_t failsCheck;  // fails ^ kGuardFailsMask: a corrupt count reads as 0
};

constexpr uint32_t kGuardFailsMask = 0xC0FFEE11u;

inline uint32_t guardCheckWord(uint32_t magic, uint32_t stage) { return magic ^ (stage * 0x9E3779B1u) ^ 0x5A3CA55Au; }

inline void guardSet(GuardRec* r, uint8_t stage) {
  r->stage = stage;
  r->check = guardCheckWord(kGuardMagic, stage);
  r->magic = kGuardMagic;  // last: a record is never half valid
}

inline void guardClear(GuardRec* r) {
  r->magic = 0;
  r->stage = 0;
  r->check = 0;
}

inline uint32_t guardFailsOf(const GuardRec& r) { return r.failsCheck == (r.fails ^ kGuardFailsMask) ? r.fails : 0; }
inline void guardSetFails(GuardRec* r, uint32_t n) {
  r->fails = n;
  r->failsCheck = n ^ kGuardFailsMask;
}
// "[boot] ready": the boot got through every guarded stage - stage AND loop count are wiped.
inline void guardReadyRec(GuardRec* r) {
  guardClear(r);
  r->fails = 0;
  r->failsCheck = 0;
}

inline bool guardValid(const GuardRec& r) { return r.magic == kGuardMagic && r.check == guardCheckWord(r.magic, r.stage); }
inline uint8_t guardStageOf(const GuardRec& r) { return guardValid(r) ? static_cast<uint8_t>(r.stage) : 0; }

// Trip only for a set stage AND a watchdog-style reset: power-on / pin resets (reason 0) leave SRAM undefined and must never trip.
inline bool guardTrips(const GuardRec& r, uint32_t wdReason) {
  return guardValid(r) && r.stage != 0 && (wdReason & (kGuardReasonTimer | kGuardReasonForce)) != 0;
}

enum class GuardVerdict : uint8_t {
  Clean,     // the previous run did not die inside a stage (or this is a power-on): nothing to report
  Continue,  // it did, but fewer than kGuardBootLoopCap boots in a row: boot normally, the stage is logged
  Bootsel,   // kGuardBootLoopCap consecutive stage deaths: report the stage for 2 s and enter the ROM bootloader
};
struct GuardDecision {
  GuardVerdict verdict;
  uint32_t fails;  // the count to store for the NEXT boot
};
inline GuardDecision guardBootDecision(const GuardRec& r, uint32_t wdReason) {
  GuardDecision d = {GuardVerdict::Clean, 0};
  if (!guardTrips(r, wdReason)) return d;  // restarts the count: the loop has to be consecutive
  d.fails = guardFailsOf(r) + 1;
  d.verdict = d.fails >= kGuardBootLoopCap ? GuardVerdict::Bootsel : GuardVerdict::Continue;
  return d;
}

inline const char* guardStageName(uint8_t s) {
  switch (s) {
    case GS_NONE: return "none";
    case GS_CYW43_INIT: return "CYW43_INIT";
    case GS_LITTLEFS: return "LITTLEFS";
    case GS_WIFI_SCAN: return "WIFI_SCAN";
    case GS_SOFTAP: return "SOFTAP";
    case GS_WEBSERVER: return "WEBSERVER";
    case GS_WG_INIT: return "WG_INIT";
    default: return "unknown";
  }
}

// The breadcrumb / crash step that announces each stage (the HAL's crumb() / markStep() call these before the step runs); 0 = ends a stage.
inline uint8_t guardStageForCrumb(uint8_t crumbId) {
  if (crumbId == static_cast<uint8_t>(Crumb::MacAddress)) return GS_CYW43_INIT;
  if (crumbId == static_cast<uint8_t>(Crumb::KvIdentity)) return GS_LITTLEFS;
  return GS_NONE;
}
inline uint8_t guardStageForStep(uint8_t step) {
  switch (static_cast<CrashStep>(step)) {
    case CrashStep::ProvScan: return GS_WIFI_SCAN;
    case CrashStep::ProvAp: return GS_SOFTAP;
    case CrashStep::ProvServer: return GS_WEBSERVER;
    case CrashStep::VpnStart: return GS_WG_INIT;
    default: return GS_NONE;
  }
}

}  // namespace fry
