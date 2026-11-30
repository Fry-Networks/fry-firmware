// Board HAL: the platform services new-chip code needs, declared once and implemented per platform in
// src/hal/board_hal_<plat>.cpp. Declarations only; no Arduino include (host-compilable).
#ifndef FRY_BOARD_HAL_H
#define FRY_BOARD_HAL_H

#include <stdint.h>

namespace fry {
namespace board {

const char* chipTag();   // "ESP8266","ESP32","ESP32-S3","ESP32-C3","RP2040","RP2350","BK7231N"
const char* buildEnv();  // FRY_BUILD_ENV string (the heartbeat os value)
uint32_t uptimeMs();
void restart();  // never returns
uint32_t freeHeap();
uint32_t maxFreeBlock();
// Always fills `out`. Returns true for the real station MAC; false when only a provisional one (RP2040 unique board id, Pico W after a
// CYW43 bring-up that did not finish in 3 s) could be given. Cached after the first call.
bool macAddress(uint8_t out[6]);
bool macIsProvisional();  // true once macAddress() had to fall back
uint32_t random32();  // hardware RNG
const char* resetReason();  // short token

struct FlashInfo {
  uint32_t realSize, ideSize, otaFreeBytes, sketchSize;
};
FlashInfo flashInfo();

// Arms the hardware watchdog (Pico: 8 s, lib/fry_core/wdt_policy.h). Call first in setup(); a no-op where it is armed elsewhere.
void armWatchdog();
// Records PROGRESS (lib/fry_core/wdt_policy.h): the end of a loop() pass, an OTA chunk, a scan. On the Pico it does not pet the dog
// itself: a timer does, only while this keeps being called (a 15 s stall stops the pet and the 8 s watchdog resets the chip).
void feedWatchdog();
// Short token for the boot banner: "power_on", "watchdog_timeout" (the armed watchdog fired), "watchdog_reboot" (a deliberate
// restart() / OTA reboot) or "unknown".
const char* resetCause();
// Crash marker (lib/fry_core/crash_marker.h): stamp the step being entered; at the next boot read and clear what the last run left.
void markStep(uint8_t step);
bool takeCrashMarker(uint8_t* step, uint32_t* upS);
// Boot breadcrumb (lib/fry_core/breadcrumb.h): prints "[bc] <id> <name> t=<ms>" (flushed) and stores the id in a watchdog scratch
// register; takeCrumb() returns the previous run's last one, takeFault() the pc / lr of the HardFault that ended it.
void crumb(uint8_t id);
bool takeCrumb(uint8_t* id, uint32_t* ms);
bool takeFault(uint32_t* pc, uint32_t* lr);
// Worst-case headroom of the main stack in bytes (high-water, painted at armWatchdog()), or -1 when not measurable.
int32_t stackFree();
// Reboots into the USB bootloader (BOOTSEL). Never returns; boards without one just restart.
void rebootToBootloader();
// Recovery kit (lib/fry_core/recovery_kit.h; Pico only, inert elsewhere). bootselWindow(): right after Serial.begin, listens ~2.5 s for the
// line FRY-BOOTSEL and prints "[boot] bootsel-window open". bootOk(): the boot reached its first loop() pass, clears the boot-attempt
// counter that an early constructor incremented (two unfinished boots in a row enter the ROM bootloader before anything else runs).
// bootAttemptsAtEntry(): what that counter showed at the start of this boot. hostConnected(): the USB host has the port open (DTR).
void bootselWindow();
void bootOk();
uint32_t bootAttemptsAtEntry();
bool hostConnected();
bool readButton(int pin);  // active-low reset button helper

// Radio gate (lib/fry_core/radio_gate.h, src/hal/radio_rp2040.cpp). Every path that reaches WiFi / cyw43 asks radioReady() FIRST: true only when the
// CYW43 bring-up returned 0 AND the driver's async context exists. When it is not up it logs "[wifi] cyw43 init failed rc=<rc>" once, retries the init
// once after 2 s and otherwise returns false (the board keeps running without a radio, serviceable over USB). radioInitRc(): the stored return code of
// cyw43_arch_init_with_country (-99 = never called). Boards without this problem return true / 0.
bool radioReady();
int radioInitRc();
// Anti-lockout boot guard (lib/fry_core/boot_guard.h; Pico only, inert elsewhere). guardStage(id): the init stage about to run (0 = none, clears the
// record); guardClear(): "[boot] ready"; guardBoot(): in setup() after the FRY-BOOTSEL window - when the previous run died inside a guarded stage it
// prints the crash stage for 2 s (dog fed), clears the record, turns the dog off and enters the USB bootloader. watchdogCausedReboot() / guardPrevStage():
// the banner fields.
void guardStage(uint8_t stage);
void guardClear();
// guardReady(): "[boot] ready" - wipes the stage AND the boot-loop count and ends the guarded phase: stages entered afterwards (runtime) never arm the magic, so a
// field board that crashes at runtime reboots into the app instead of BOOTSEL. Before ready, only kGuardBootLoopCap (3) consecutive boots that each died inside
// a stage end in BOOTSEL.
void guardReady();
void guardBoot();
bool watchdogCausedReboot();
const char* guardPrevStage();

}  // namespace board
}  // namespace fry

#endif  // FRY_BOARD_HAL_H
