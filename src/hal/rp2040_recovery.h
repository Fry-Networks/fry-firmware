#pragma once
// Pico (RP2040 / RP2350, arduino-pico) side of the recovery kit (lib/fry_core/recovery_kit.h): the register access, the early
// boot-attempt constructor, the BOOTSEL entry that can never be undone by the watchdog, and the FRY-BOOTSEL window. Header-only so the
// throwaway bench probes can carry the very same code as the firmware. Include it from exactly ONE translation unit (it defines the
// --wrap targets and the static constructor).
//
// Scratch registers: only scratch[0..3] are touched (map in lib/fry_core/recovery_kit.h). scratch[4..7] belong to the boot ROM / pico-sdk
// and are never written here: the watchdog is armed through the SDK helper _watchdog_enable() (the same function watchdog_enable() and
// watchdog_reboot() end in, minus their scratch[4] store) and the reset is forced through its trigger bit.
//
// Touch path (1200 baud, cores/rp2040/SerialUSB.cpp checkSerialReset): resets the USB block, waits 3 ms and calls reset_usb_boot(0,0),
// i.e. rom_reset_usb_boot(). Nothing in this firmware sits on that path except the link-time wrap below, which turns the hardware
// watchdog OFF and clears the boot-attempt counter before the real ROM call. The ROM leaves a running watchdog running, so without
// that wrap an armed dog resets the chip out of the bootloader and the board comes back in the APP (the D3 bench symptom: five touches,
// five app re-enumerations as 2e8a:f00a, never 2e8a:0003).
#include <Arduino.h>
#include <hardware/structs/watchdog.h>
#include <hardware/watchdog.h>
#include <pico/bootrom.h>

#include "bootsel_cmd.h"
#include "recovery_kit.h"

extern "C" void _watchdog_enable(uint32_t delay_ms, bool pause_on_debug);  // pico-sdk hardware_watchdog: no scratch[4] store
extern "C" __attribute__((noreturn)) void __real_rom_reset_usb_boot(uint32_t usb_activity_gpio_pin_mask, uint32_t disable_interface_mask);
extern "C" __attribute__((noreturn)) void __real_rom_reset_usb_boot_extra(int usb_activity_gpio_pin, uint32_t disable_interface_mask,
                                                                          bool usb_activity_gpio_pin_active_low);

namespace fry {
namespace recovery {

constexpr int kBootAttemptReg = 3;  // watchdog scratch[3]

// Arms the hardware watchdog for `ms` (pause_on_debug off: a probe on SWD can never hold the dog).
inline void wdtEnable(uint32_t ms) { _watchdog_enable(ms, false); }
inline void wdtDisable() { hw_clear_bits(&watchdog_hw->ctrl, WATCHDOG_CTRL_ENABLE_BITS); }
// Immediate chip reset through the watchdog trigger bit (reason = force). Never returns.
__attribute__((noreturn)) inline void wdtForceReset() {
  _watchdog_enable(0, false);
  for (;;) {
  }
}

inline void clearBootAttempts() { watchdog_hw->scratch[kBootAttemptReg] = fry::bootAttemptOkWord(); }
inline uint32_t bootAttemptsNow() { return fry::bootAttemptDecode(watchdog_hw->scratch[kBootAttemptReg]); }

// What the counter showed when this boot started (before this boot's own increment), for the boot diagnostics.
inline uint32_t& attemptsAtEntry() {
  static uint32_t v = 0;
  return v;
}

// Enter the ROM USB bootloader NOW: counter cleared (the next image starts clean), watchdog off, then the ROM call.
__attribute__((noreturn)) inline void enterBootsel() {
  clearBootAttempts();
  wdtDisable();
  reset_usb_boot(0, 0);  // static inline in pico/bootrom.h -> rom_reset_usb_boot(), which the link-time wrap below also guards
  for (;;) {
  }
}

// The very first thing the firmware does: runs as a static constructor, i.e. after the SDK clock setup but BEFORE main(), so before the
// core's CYW43 bring-up, before flash / LittleFS, before the watchdog and before USB. The counter is cleared at "boot ok" (bootOk()).
__attribute__((constructor(101), used)) static void bootAttemptBegin() {
  uint32_t next = 0;
  attemptsAtEntry() = fry::bootAttemptDecode(watchdog_hw->scratch[kBootAttemptReg]);
  if (fry::bootAttemptEnter(watchdog_hw->scratch[kBootAttemptReg], &next)) enterBootsel();
  watchdog_hw->scratch[kBootAttemptReg] = next;
#if defined(FRY_RECOVERY_EARLY_WDT)
  wdtEnable(fry::kEarlyWdtMs);  // firmware only: a hang before setup() resets and is counted (see lib/fry_core/recovery_kit.h)
#endif
}

// The boot reached its "boot ok" point (first loop() pass).
inline void bootOk() { clearBootAttempts(); }

// FRY-BOOTSEL window: right after Serial.begin, before any radio / flash / watchdog work. Reads the line FRY-BOOTSEL for
// fry::kBootselWindowMs (extended while a host has just opened the port, lib/fry_core/recovery_kit.h) and enters the bootloader.
inline void bootselWindow() {
  const uint32_t begin = millis();
  uint32_t dtrAt = 0;
  fry::BootselMatcher matcher;
  Serial.println("[boot] bootsel-window open");
  Serial.flush();
  while (fry::bootselWindowOpen(millis(), begin, dtrAt)) {
    if (dtrAt == 0 && Serial) {
      dtrAt = millis();
      if (dtrAt == 0) dtrAt = 1;
      Serial.println("[boot] bootsel-window open");  // the first line went out before the host had the port; this one is seen
      Serial.flush();
    }
    while (Serial.available() > 0) {
      const int c = Serial.read();
      if (c >= 0 && matcher.feed(static_cast<uint8_t>(c))) {
        Serial.println("[boot] FRY-BOOTSEL - rebooting into the USB bootloader");
        Serial.flush();
        enterBootsel();
      }
    }
    watchdog_update();  // keeps the early watchdog (firmware builds) alive for this bounded loop; harmless when it is off
    delay(2);
  }
}

}  // namespace recovery
}  // namespace fry

// Every way into the ROM bootloader (the core's 1200-baud touch, rp2040.rebootToBootloader(), the picotool reset interface) ends in
// one of these two ROM wrappers; -Wl,--wrap=rom_reset_usb_boot and -Wl,--wrap=rom_reset_usb_boot_extra (platformio.boards.ini) route
// them here. The watchdog goes off and the boot-attempt counter is cleared; no scratch[4..7], no feed, nothing else.
extern "C" __attribute__((noreturn)) void __wrap_rom_reset_usb_boot(uint32_t usb_activity_gpio_pin_mask, uint32_t disable_interface_mask) {
  fry::recovery::wdtDisable();
  fry::recovery::clearBootAttempts();
  __real_rom_reset_usb_boot(usb_activity_gpio_pin_mask, disable_interface_mask);
}

extern "C" __attribute__((noreturn)) void __wrap_rom_reset_usb_boot_extra(int usb_activity_gpio_pin, uint32_t disable_interface_mask,
                                                                          bool usb_activity_gpio_pin_active_low) {
  fry::recovery::wdtDisable();
  fry::recovery::clearBootAttempts();
  __real_rom_reset_usb_boot_extra(usb_activity_gpio_pin, disable_interface_mask, usb_activity_gpio_pin_active_low);
}
