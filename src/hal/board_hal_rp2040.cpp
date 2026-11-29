// Built only by the Pico / BK7231N envs (platformio.boards.ini defines FRY_BOARDS_PORT); the ESP envs compile all of src/.
#if defined(FRY_BOARDS_PORT)
// fry::board::BoardHal for the Raspberry Pi Pico W (RP2040) and Pico 2 W (RP2350) on arduino-pico.
#if defined(FRY_BOARD_PICO)
#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <hardware/watchdog.h>
#include <lwip_wrap.h>  // LWIPMutex: arduino-pico's recursive lwIP / CYW43 async-context lock
#include <pico/time.h>

#include "breadcrumb.h"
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
bool s_haveCrumb = false;
uint8_t s_crumbId = 0;
uint32_t s_crumbMs = 0;
bool s_haveFault = false;
uint32_t s_faultPc = 0;
uint32_t s_faultLr = 0;
repeating_timer_t s_feedTimer;

// watchdog scratch[0..3] are free for the application (the SDK keeps scratch[4..7]); they survive a watchdog reset, not a power cycle.
constexpr int kMarkWordReg = 0;
constexpr int kMarkUpReg = 1;
constexpr int kCrumbReg = 2;    // breadcrumb word (lib/fry_core/breadcrumb.h); scratch[3] = its millis, or the fault lr
constexpr int kCrumbMsReg = 3;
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
  if (s_haveMarker && fry::faultWordIsHardfault(watchdog_hw->scratch[kMarkWordReg])) {
    s_haveFault = true;
    s_faultPc = watchdog_hw->scratch[kMarkUpReg];
    s_faultLr = watchdog_hw->scratch[kCrumbMsReg];
  }
  uint8_t crumb = 0;
  if (fry::crumbDecode(watchdog_hw->scratch[kCrumbReg], &crumb)) {
    s_haveCrumb = true;
    s_crumbId = crumb;
    s_crumbMs = watchdog_hw->scratch[kCrumbMsReg];
  }
  watchdog_hw->scratch[kMarkWordReg] = 0;  // consumed: a later clean reboot must not report it again
  watchdog_hw->scratch[kMarkUpReg] = 0;
  watchdog_hw->scratch[kCrumbReg] = 0;
  watchdog_hw->scratch[kCrumbMsReg] = 0;
}

// Fills everything between the stack limit and just under the live stack pointer, so stackFree() can later see how deep the main
// stack really went (the high-water mark), not just where it is right now.
void paintStack() {
  const uint32_t sp = rp2040.getStackPointer();
  uint32_t* p = reinterpret_cast<uint32_t*>(&__StackLimit);
  uint32_t* end = reinterpret_cast<uint32_t*>(sp - 256);
  while (p < end) *p++ = kStackPaint;
}

// Fed from a 1 s repeating timer (IRQ context), not from delay()/yield() overrides: the round-1 image replaced the core's weak
// delay() and yield() with strong versions, which put code of ours under EVERY blocking call of the core and its libraries (USB CDC,
// CYW43, LittleFS, lwIP). The timer needs no hook in any wait, still stops feeding when the main loop makes no progress for
// kWdtMaxBlockMs (lib/fry_core/wdt_policy.h), and, being an interrupt, also stops when the CPU is wedged with interrupts masked or
// in a fault.
bool feedTimerCb(repeating_timer_t*) {
  if (s_armed && fry::wdtShouldFeed(millis(), s_lastProgressMs)) watchdog_update();
  return true;
}

#if defined(FRY_BOARD_RPIPICOW)
// The scratch registers are written from the assembly below with literal addresses.
static_assert(WATCHDOG_BASE == 0x40058000u, "RP2040 watchdog block moved: update the HardFault handler");
#endif

}  // namespace

#if defined(FRY_BOARD_RPIPICOW)
// HardFault: the SDK default spins in a bkpt loop at fault priority, which masks every interrupt - including the USB task, so the
// board looks like it "stopped answering USB" with no clue. Instead record the faulting pc and lr in the watchdog scratch registers
// (marker step 0xFE "hardfault") and reboot through watchdog_reboot(); the next boot prints "[boot] hardfault pc=0x.. lr=0x..".
// Pure assembly until the registers are written, so a corrupt stack cannot stop the record. RP2040 only (Cortex-M0+ Thumb-1).
extern "C" __attribute__((naked, used)) void isr_hardfault(void) {
  __asm volatile(
      "mov r0, lr\n"
      "movs r1, #4\n"
      "tst r0, r1\n"
      "bne 1f\n"
      "mrs r0, msp\n"
      "b 2f\n"
      "1: mrs r0, psp\n"
      "2: ldr r1, [r0, #24]\n"   // stacked pc
      "ldr r2, [r0, #20]\n"      // stacked lr
      "ldr r3, =0x4005800c\n"    // watchdog scratch[0]
      "ldr r0, =0xFA1100FE\n"    // fry::kHardfaultWord
      "str r0, [r3, #0]\n"
      "str r1, [r3, #4]\n"       // scratch[1] = pc
      "str r2, [r3, #12]\n"      // scratch[3] = lr
      "movs r0, #0\n"
      "str r0, [r3, #8]\n"       // scratch[2]: no breadcrumb word (the fault replaces it)
      "movs r0, #0\n"
      "movs r1, #0\n"
      "movs r2, #1\n"
      "ldr r3, =watchdog_reboot\n"
      "bx r3\n"
      ".ltorg\n");
}
#endif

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
  // WiFi.macAddress() before any WiFi.begin() runs cyw43_wifi_set_up() (core libraries/WiFi/src/WiFiClass.cpp), i.e. loads the
  // CYW43 firmware over SPI/PIO and brings the interface up. The CYW43 driver is serviced by the async-context worker from an IRQ;
  // the call does not take the context lock itself, so it races that worker. Hold the core's own lock (the same one WiFi.begin()
  // callers and the WireGuard bring-up use) across it.
  LWIPMutex lock;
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

// Prints "[bc] <id> <name> t=<ms>" and flushes, so the line is on the wire BEFORE the step runs; the id also goes to scratch[2]/[3].
void crumb(uint8_t id) {
  captureBootState();  // the previous run's registers are read (then cleared) before this one overwrites them
  const uint32_t ms = millis();
  watchdog_hw->scratch[kCrumbReg] = fry::crumbWord(id);
  watchdog_hw->scratch[kCrumbMsReg] = ms;
  char line[48];
  fry::formatCrumbLine(line, sizeof(line), id, ms);
  Serial.println(line);
  Serial.flush();
}

bool takeCrumb(uint8_t* id, uint32_t* ms) {
  captureBootState();
  if (!s_haveCrumb) return false;
  if (id) *id = s_crumbId;
  if (ms) *ms = s_crumbMs;
  return true;
}

bool takeFault(uint32_t* pc, uint32_t* lr) {
  captureBootState();
  if (!s_haveFault) return false;
  if (pc) *pc = s_faultPc;
  if (lr) *lr = s_faultLr;
  return true;
}

void markStep(uint8_t step) {
  captureBootState();
  watchdog_hw->scratch[kMarkWordReg] = fry::crashMarkWord(static_cast<fry::CrashStep>(step));
  watchdog_hw->scratch[kMarkUpReg] = millis() / 1000UL;
  // Live trail of the later steps too (provisioning alloc / scan / AP / server, join, register, vpn): same "[bc]" shape.
  Serial.print("[bc] step ");
  Serial.print(fry::crashStepName(step));
  Serial.print(" t=");
  Serial.println(static_cast<unsigned long>(millis()));
  Serial.flush();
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
  add_repeating_timer_ms(1000, feedTimerCb, nullptr, &s_feedTimer);  // see feedTimerCb: no delay()/yield() overrides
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
