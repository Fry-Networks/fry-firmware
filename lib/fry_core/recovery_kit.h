#pragma once
// Recovery kit of the Pico boards: the pieces that keep a board with a stuck image reflashable without touching it (D4).
//
// WATCHDOG SCRATCH MAP. The RP2040 watchdog block has 8 scratch registers that survive a watchdog reset (not a power cycle).
// The boot ROM and the pico-sdk own scratch[4..7] (reboot-to-address magic + pc/sp); this firmware NEVER reads or writes them
// itself (pinned by test/test_boards_wdt_alive: no watchdog_enable()/watchdog_reboot() in the HAL, no "scratch[4".."scratch[7]").
//   scratch[0]  crash marker word     0xFA11 0000 | step           (lib/fry_core/crash_marker.h)
//   scratch[1]  crash marker uptime in seconds, or the HardFault pc
//   scratch[2]  breadcrumb word       0xB7C0 0000 | ms/256 << 8 | id (lib/fry_core/breadcrumb.h), or the HardFault lr
//   scratch[3]  boot-attempt word     0xB0A7 0000 | count           (this file; the HardFault handler never touches it)
//
// BOOT-ATTEMPT COUNTER. Incremented by an early static constructor (before main(), i.e. before the CYW43 bring-up in the core's
// startup, before flash/LittleFS and before any watchdog work) and cleared only when the boot reaches its "boot ok" point (first
// loop() pass). When the counter already shows kBootAttemptLimit unfinished boots in a row, the next boot enters the ROM USB
// bootloader at once instead of running the image: two reset-or-touch reboots of a stuck image always end in BOOTSEL.
// The counter is cleared on the way INTO the bootloader, so the freshly flashed image does not bounce back into it.
//
// EARLY WATCHDOG. The firmware (not the bench probes) also arms the hardware watchdog for kEarlyWdtMs in the same early constructor, right
// after the counter check, so a hang BEFORE setup() (the core's CYW43 / USB start-up in main()) resets the chip instead of latching it;
// each such reset counts as an unfinished boot, so the third boot lands in the bootloader. Fed by the FRY-BOOTSEL window loop until
// armWatchdog() takes over; switched off by every bootloader entry.
//
// FRY-BOOTSEL WINDOW. Right after Serial.begin the firmware listens for the line FRY-BOOTSEL for kBootselWindowMs and reboots
// into the bootloader when it arrives. Pure; pinned by test/test_boards_alive_logic.
#include <stdint.h>

namespace fry {

constexpr uint32_t kBootAttemptMagic = 0xB0A70000u;  // upper 16 bits of scratch[3]
constexpr uint32_t kBootAttemptLimit = 2;            // unfinished boots in a row that trigger the bootloader
constexpr uint32_t kEarlyWdtMs = 8000;               // hardware watchdog armed by the early constructor (firmware builds only)

inline uint32_t bootAttemptWord(uint32_t count) { return kBootAttemptMagic | (count > 0xFFFFu ? 0xFFFFu : count); }

// Count held in a scratch[3] value; 0 for a cleared, foreign (old crumb-ms, a power-on value) or corrupt word.
inline uint32_t bootAttemptDecode(uint32_t word) {
  if ((word & 0xFFFF0000u) != kBootAttemptMagic) return 0;
  return word & 0xFFFFu;
}

// The early-constructor step: `word` is what scratch[3] holds now. Returns true when this boot must enter the bootloader (the
// caller clears the counter and does so); otherwise `*next` is the word to store (previous count + 1).
inline bool bootAttemptEnter(uint32_t word, uint32_t* next) {
  const uint32_t prev = bootAttemptDecode(word);
  if (prev >= kBootAttemptLimit) {
    if (next) *next = bootAttemptWord(0);
    return true;
  }
  if (next) *next = bootAttemptWord(prev + 1);
  return false;
}

// "boot ok" reached: the word that clears the counter.
inline uint32_t bootAttemptOkWord() { return bootAttemptWord(0); }

// FRY-BOOTSEL window. Open for kBootselWindowMs after Serial.begin; when the host opens the port (DTR) inside it the window is
// kept open for kBootselDtrGraceMs after that, never past kBootselWindowMaxMs in total, so a host that opens late still gets to type.
constexpr uint32_t kBootselWindowMs = 2500;
constexpr uint32_t kBootselDtrGraceMs = 1500;
constexpr uint32_t kBootselWindowMaxMs = 4000;

// `dtrAtMs` = millis() when the host first had DTR (0 = not seen). All times are millis(); wrap-safe on the differences.
inline bool bootselWindowOpen(uint32_t nowMs, uint32_t beginMs, uint32_t dtrAtMs) {
  const uint32_t age = nowMs - beginMs;
  if (age >= kBootselWindowMaxMs) return false;
  if (age < kBootselWindowMs) return true;
  return dtrAtMs != 0 && static_cast<uint32_t>(nowMs - dtrAtMs) < kBootselDtrGraceMs;
}

}  // namespace fry
