// Built only by the Pico / BK7231N envs (platformio.boards.ini defines FRY_BOARDS_PORT); the ESP envs compile all of src/.
#if defined(FRY_BOARDS_PORT)
// fry::board::BoardHal for the Raspberry Pi Pico W (RP2040) and Pico 2 W (RP2350) on arduino-pico.
#if defined(FRY_BOARD_PICO)
#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <hardware/watchdog.h>
#include <pico/time.h>

#include "crash_marker.h"
#include "fry_board_hal.h"
#include "wdt_policy.h"

#ifndef FRY_CHIP
#define FRY_CHIP "RP2040"
#endif
#ifndef FRY_BUILD_ENV
#define FRY_BUILD_ENV "rp2040"
#endif
#ifndef PICO_FLASH_SIZE_BYTES
#define PICO_FLASH_SIZE_BYTES (2 * 1024 * 1024)
#endif

extern "C" char __flash_binary_end;  // end of the running image in flash (pico-sdk linker script)
extern "C" char __StackLimit;        // end of RAM in the linker script = the lowest address the main stack may reach (see below)

namespace {

// Watchdog state. The hardware reports the cause of the LAST reset only until watchdog_enable() runs (the SDK clears its reboot
// magic there), so armWatchdog() captures cause + crash marker first and everything else reads the captured copy.
bool s_armed = false;
volatile uint32_t s_lastProgressMs = 0;
bool s_captured = false;
const char* s_cause = "unknown";
bool s_haveMarker = false;
uint8_t s_markerStep = 0;
uint32_t s_markerUpS = 0;

// watchdog scratch[0..3] are free for the application (the SDK keeps scratch[4..7]); they survive a watchdog reset, not a power cycle.
constexpr int kMarkWordReg = 0;
constexpr int kMarkUpReg = 1;
constexpr uint32_t kStackPaint = 0xA5A5A5A5u;

const char* causeFromHardware() {
  if (watchdog_enable_caused_reboot()) return "watchdog_timeout";
  if (watchdog_caused_reboot()) return "watchdog_reboot";
  switch (rp2040.getResetReason()) {
    case RP2040::PWRON_RESET: return "power_on";
    case RP2040::RUN_PIN_RESET: return "run_pin";
    case RP2040::DEBUG_RESET: return "debug";
    case RP2040::GLITCH_RESET:
    case RP2040::BROWNOUT_RESET: return "brownout";
    default: return "unknown";
  }
}

void captureBootState() {
  if (s_captured) return;
  s_captured = true;
  s_cause = causeFromHardware();
  uint8_t step = 0;
  if (fry::crashMarkDecode(watchdog_hw->scratch[kMarkWordReg], &step)) {
    s_haveMarker = true;
    s_markerStep = step;
    s_markerUpS = watchdog_hw->scratch[kMarkUpReg];
  }
  watchdog_hw->scratch[kMarkWordReg] = 0;  // consumed: a later clean reboot must not report it again
  watchdog_hw->scratch[kMarkUpReg] = 0;
}

// Fills everything between the stack limit and just under the live stack pointer, so stackFree() can later see how deep the main
// stack really went (the high-water mark), not just where it is right now.
void paintStack() {
  const uint32_t sp = rp2040.getStackPointer();
  uint32_t* p = reinterpret_cast<uint32_t*>(&__StackLimit);
  uint32_t* end = reinterpret_cast<uint32_t*>(sp - 256);
  while (p < end) *p++ = kStackPaint;
}

inline void feedIfAllowed() {
  if (s_armed && fry::wdtShouldFeed(millis(), s_lastProgressMs)) rp2040.wdt_reset();
}

}  // namespace

// Every blocking step of the core and of the libraries (WiFi scan/join, DNS, BearSSL handshakes, HTTP reads, LittleFS) waits in
// delay()/yield(). Overriding the core's weak versions lets those waits pet the watchdog while the main loop is making progress
// (lib/fry_core/wdt_policy.h); a wait that never returns to loop() is no longer fed and the chip resets.
extern "C" void delay(unsigned long ms) {
  while (ms) {
    const unsigned long step = ms > 50 ? 50 : ms;
    sleep_ms(static_cast<uint32_t>(step));
    ms -= step;
    feedIfAllowed();
  }
}

extern "C" void yield() { feedIfAllowed(); }

namespace fry {
namespace board {

const char* chipTag() { return FRY_CHIP; }
const char* buildEnv() { return FRY_BUILD_ENV; }
uint32_t uptimeMs() { return millis(); }
void restart() {
  rp2040.reboot();
  for (;;) {
  }
}
uint32_t freeHeap() { return static_cast<uint32_t>(rp2040.getFreeHeap()); }
// newlib's mallinfo has no largest-free-block figure; the total free heap is the upper bound a gate can use here.
uint32_t maxFreeBlock() { return static_cast<uint32_t>(rp2040.getFreeHeap()); }

bool macAddress(uint8_t out[6]) {
  if (!out) return false;
  WiFi.macAddress(out);
  return true;
}

uint32_t random32() { return rp2040.hwrand32(); }

// The ROM latches whether the last reset came from the watchdog (also what rp2040.reboot() uses); everything else is a power-on.
const char* resetReason() { return watchdog_caused_reboot() ? "wdt" : "poweron"; }

const char* resetCause() {
  captureBootState();
  return s_cause;
}

void markStep(uint8_t step) {
  watchdog_hw->scratch[kMarkWordReg] = fry::crashMarkWord(static_cast<fry::CrashStep>(step));
  watchdog_hw->scratch[kMarkUpReg] = millis() / 1000UL;
}

bool takeCrashMarker(uint8_t* step, uint32_t* upS) {
  captureBootState();
  if (!s_haveMarker) return false;
  if (step) *step = s_markerStep;
  if (upS) *upS = s_markerUpS;
  return true;
}

void armWatchdog() {
  captureBootState();
  s_lastProgressMs = millis();
  paintStack();
  static_assert(fry::kWdtTimeoutMs == 8000, "wdt_policy.h and the armed timeout must agree");
  rp2040.wdt_begin(8000);
  s_armed = true;
}

// The lowest point the main stack has reached, measured against the linker's end of RAM (board_upload.maximum_ram_size in
// platformio.boards.ini decides where that is), and where it is now: whichever is smaller.
int32_t stackFree() {
  const uint32_t limit = reinterpret_cast<uint32_t>(&__StackLimit);
  const uint32_t sp = rp2040.getStackPointer();
  int32_t now = static_cast<int32_t>(sp - limit);
  const uint32_t* p = reinterpret_cast<const uint32_t*>(limit);
  const uint32_t* top = reinterpret_cast<const uint32_t*>(sp - 256);
  while (p < top && *p == kStackPaint) p++;
  const int32_t water = static_cast<int32_t>(reinterpret_cast<uint32_t>(p) - limit);
  return water < now ? water : now;
}

void rebootToBootloader() {
  rp2040.rebootToBootloader();
  for (;;) {
  }
}

FlashInfo flashInfo() {
  static FlashInfo cached = {0, 0, 0, 0};
  static bool have = false;
  if (!have) {
    cached.realSize = PICO_FLASH_SIZE_BYTES;
    cached.ideSize = PICO_FLASH_SIZE_BYTES;
    cached.sketchSize = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&__flash_binary_end) - XIP_BASE);
    have = true;
  }
  // The next image is staged in LittleFS (arduino-pico Updater), so the room for it is the filesystem's free space. Read fresh:
  // it changes as the KV files are written.
  FlashInfo f = cached;
  FSInfo info;
  if (LittleFS.begin() && LittleFS.info(info) && info.totalBytes > info.usedBytes) {
    f.otaFreeBytes = static_cast<uint32_t>(info.totalBytes - info.usedBytes);
  }
  return f;
}

// Progress + pet. armWatchdog() arms the 8 s watchdog; this is called at the end of every loop() pass and per OTA chunk.
void feedWatchdog() {
  s_lastProgressMs = millis();
  if (s_armed) rp2040.wdt_reset();
}

bool readButton(int pin) {
  if (pin < 0) return false;
  return digitalRead(pin) == LOW;
}

}  // namespace board
}  // namespace fry
#endif  // FRY_BOARD_PICO
#endif  // FRY_BOARDS_PORT
