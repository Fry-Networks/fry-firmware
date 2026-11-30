// Built only by the Pico / BK7231N envs (platformio.boards.ini defines FRY_BOARDS_PORT); the ESP envs compile all of src/.
#if defined(FRY_BOARDS_PORT)
// fry::board::BoardHal for the Raspberry Pi Pico W (RP2040) and Pico 2 W (RP2350) on arduino-pico.
#if defined(FRY_BOARD_PICO)
#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <hardware/watchdog.h>
#include <pico/time.h>
#include <pico/unique_id.h>

#include "boot_guard.h"
#include "breadcrumb.h"
#include "crash_marker.h"
#include "fry_board_hal.h"
#include "mac_policy.h"
#define FRY_RECOVERY_EARLY_WDT 1  // the firmware arms the dog in the early constructor too (bench probes do not)
#include "rp2040_recovery.h"  // recovery kit: boot-attempt constructor, BOOTSEL wraps, FRY-BOOTSEL window (defines the --wrap targets)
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
volatile uint32_t s_progress = 0;       // main-loop progress counter: bumped by feedWatchdog() / crumb() / markStep(), read by the feed timer
volatile bool s_feedHold = false;       // true during the 3 s MAC bring-up window: the timer must not stretch the short deadline
volatile uint32_t s_macWindowStartMs = 0;  // millis() when the MAC window opened (for the interrupt backstop)
fry::WdtGovernor s_gov;                 // touched only by feedTimerCb
uint8_t s_mac[6] = {0};
bool s_macDone = false;
bool s_macReal = false;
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

// watchdog scratch[0..3] are free for the application (the ROM / SDK own scratch[4..7]: never touched here); they survive a watchdog
// reset, not a power cycle. Full map in lib/fry_core/recovery_kit.h; scratch[3] is the boot-attempt counter (src/hal/rp2040_recovery.h).
constexpr int kMarkWordReg = 0;
constexpr int kMarkUpReg = 1;   // marker uptime in seconds, or the HardFault pc
constexpr int kCrumbReg = 2;    // breadcrumb word + its time (lib/fry_core/breadcrumb.h), or the HardFault lr
constexpr uint32_t kStackPaint = 0xA5A5A5A5u;

const char* causeFromHardware() {
  // The reason bits, not the SDK's watchdog_enable_caused_reboot() (that one reads scratch[4], which this firmware never touches).
  const uint32_t reason = watchdog_hw->reason;
  if (reason & WATCHDOG_REASON_TIMER_BITS) return "watchdog_timeout";
  if (reason & WATCHDOG_REASON_FORCE_BITS) return "watchdog_reboot";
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
    s_faultLr = watchdog_hw->scratch[kCrumbReg];  // the HardFault handler leaves the lr here instead of a breadcrumb
  }
  uint8_t crumb = 0;
  if (!s_haveFault && fry::crumbDecode(watchdog_hw->scratch[kCrumbReg], &crumb)) {
    s_haveCrumb = true;
    s_crumbId = crumb;
    s_crumbMs = fry::crumbWordMsOf(watchdog_hw->scratch[kCrumbReg]);
  }
  watchdog_hw->scratch[kMarkWordReg] = 0;  // consumed: a later clean reboot must not report it again
  watchdog_hw->scratch[kMarkUpReg] = 0;
  watchdog_hw->scratch[kCrumbReg] = 0;     // scratch[3] (boot-attempt counter) is NOT consumed here: only boot-ok clears it
}

// Fills everything between the stack limit and just under the live stack pointer, so stackFree() can later see how deep the main
// stack really went (the high-water mark), not just where it is right now.
void paintStack() {
  const uint32_t sp = rp2040.getStackPointer();
  uint32_t* p = reinterpret_cast<uint32_t*>(&__StackLimit);
  uint32_t* end = reinterpret_cast<uint32_t*>(sp - 256);
  while (p < end) *p++ = kStackPaint;
}

// The ONLY place the watchdog is petted: a 500 ms repeating timer (IRQ context). There is no delay()/yield() override and no pet in any
// wait loop: the round-1 image petted from delay()/yield(), which the CYW43 driver's own wait loops call, so a stall inside the driver
// kept the dog fed and the board latched with USB dead. The governor (lib/fry_core/wdt_policy.h) pets only while the main-loop progress
// counter has advanced within the last kWdtMaxBlockMs (15 s); otherwise the 8 s hardware watchdog fires. Being an interrupt, the timer
// also stops when the CPU is wedged with interrupts masked or in a fault.
//
// The same interrupt is the SOFTWARE BACKSTOP of the hardware dog: if a stall (or the 3 s MAC window) has outlived the point where the
// hardware watchdog must already have reset the chip, the timer records a marker and forces the reset itself through the trigger bit.
// That makes "the dog never fires" (D3 on the bench) impossible as long as timer interrupts still run, and the bench probes' 1 Hz
// interrupt tick shows whether they do.
void backstopReset() {
  watchdog_hw->scratch[kMarkWordReg] = fry::crashMarkWord(fry::CrashStep::Stall);
  watchdog_hw->scratch[kMarkUpReg] = millis() / 1000UL;
  fry::recovery::wdtForceReset();
}

bool feedTimerCb(repeating_timer_t*) {
  if (!s_armed) return true;
  const uint32_t now = millis();
  if (s_feedHold) {
    if (fry::macWindowBackstopDue(now, s_macWindowStartMs)) backstopReset();
    return true;
  }
  if (s_gov.shouldFeed(now, s_progress)) {
    watchdog_update();
  } else if (fry::wdtBackstopDue(now, s_gov.lastAdvanceMs)) {
    backstopReset();
  }
  return true;
}

inline void noteProgress() { s_progress = s_progress + 1; }

// Last-gasp reset for panic() / _exit(): record the marker, then force a reset through the watchdog (never spin).
void crashReset(fry::CrashStep step) {
  watchdog_hw->scratch[kMarkWordReg] = fry::crashMarkWord(step);
  watchdog_hw->scratch[kMarkUpReg] = millis() / 1000UL;
  watchdog_hw->scratch[kCrumbReg] = 0;
  fry::recovery::wdtForceReset();
}

#if defined(FRY_BOARD_RPIPICOW) || defined(FRY_BOARD_RPIPICO2W)
// The scratch registers are written from the assembly below with literal addresses (watchdog scratch[0] = WATCHDOG_BASE + 0xc).
#if defined(FRY_BOARD_RPIPICO2W)
static_assert(WATCHDOG_BASE == 0x400d8000u, "RP2350 watchdog block moved: update the HardFault handler");
#define FRY_WDT_SCRATCH0_ADDR "0x400d800c"
#else
static_assert(WATCHDOG_BASE == 0x40058000u, "RP2040 watchdog block moved: update the HardFault handler");
#define FRY_WDT_SCRATCH0_ADDR "0x4005800c"
#endif
#endif

}  // namespace

// panic() / hard_assert / abort() / exit() end in the SDK's _exit(), which spins forever with the timer still petting the dog, i.e. a
// latch. Linked in through -Wl,--wrap=panic and -Wl,--wrap=_exit (platformio.boards.ini [pico_common]): record the marker and reset at once.
extern "C" __attribute__((noreturn)) void __wrap_panic(const char*, ...) { crashReset(fry::CrashStep::Panic); }
extern "C" __attribute__((noreturn)) void __wrap__exit(int) { crashReset(fry::CrashStep::Panic); }

#if defined(FRY_BOARD_RPIPICOW) || defined(FRY_BOARD_RPIPICO2W)
// Tail of the HardFault handler: the immediate watchdog reset through the trigger bit (no scratch[4] store, see rp2040_recovery.h).
extern "C" __attribute__((used, noreturn)) void fry_hardfault_reset(void) { fry::recovery::wdtForceReset(); }

// HardFault: the SDK default spins in a bkpt loop at fault priority, which masks every interrupt - including the USB task, so the
// board looks like it "stopped answering USB" with no clue. Instead record the faulting pc and lr in the watchdog scratch registers
// (marker step 0xFE "hardfault") and reset through the watchdog trigger bit; the next boot prints "[boot] hardfault pc=0x.. lr=0x..".
// Pure assembly until the registers are written, so a corrupt stack cannot stop the record. RP2040 (Cortex-M0+ Thumb-1) and RP2350
// (Cortex-M33) share this one body: the sequence is valid Thumb on both, only the scratch[0] address differs.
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
      "ldr r3, =" FRY_WDT_SCRATCH0_ADDR "\n"    // watchdog scratch[0]
      "ldr r0, =0xFA1100FE\n"    // fry::kHardfaultWord
      "str r0, [r3, #0]\n"
      "str r1, [r3, #4]\n"       // scratch[1] = pc
      "str r2, [r3, #8]\n"       // scratch[2] = lr (replaces the breadcrumb word); scratch[3], the boot-attempt counter, is left alone
      "ldr r3, =fry_hardfault_reset\n"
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
  fry::recovery::wdtForceReset();  // reason = force: next boot prints reset_cause=watchdog_reboot (rp2040.reboot() stores scratch[4])
}
uint32_t freeHeap() { return static_cast<uint32_t>(rp2040.getFreeHeap()); }
// newlib's mallinfo has no largest-free-block figure; the total free heap is the upper bound a gate can use here.
uint32_t maxFreeBlock() { return static_cast<uint32_t>(rp2040.getFreeHeap()); }

namespace {
void provisionalMac(const char* why) {
  pico_unique_board_id_t id;
  pico_get_unique_board_id(&id);
  fry::provisionalMacFromBoardId(id.id, s_mac);
  s_macReal = false;
  Serial.print("[mac] provisional ");
  Serial.print(why);
  Serial.printf(" mac=%02X:%02X:%02X:%02X:%02X:%02X (RP2040 board id, not the CYW43 OTP MAC)\n", s_mac[0], s_mac[1], s_mac[2], s_mac[3],
                s_mac[4], s_mac[5]);
  Serial.flush();
}

// The station MAC exists only once the CYW43 is up. Read it the way the core's own WiFi class does it: WiFi.mode(WIFI_STA) first (the
// stock arduino-pico bring-up order), then WiFi.macAddress(), which runs cyw43_wifi_set_up() + cyw43_wifi_get_mac() itself
// (framework-arduinopico libraries/WiFi/src/WiFiClass.cpp macAddress, libraries/lwIP_CYW43/src/lwIP_CYW43.cpp). No driver call of our own
// and no lock held across it (the D3 image held the lwIP mutex around cyw43_wifi_set_up). The call runs in a 3 s hardware-watchdog window
// (kMacProbeTimeoutMs, the feed is held, and the timer interrupt backstops the dog): a bring-up that does not return resets the board,
// and the next boot, seeing breadcrumb mac_address + a timeout reset, does not touch the radio before the banner (macProbeShouldSkip).
void resolveMac() {
  captureBootState();
  // A reset forced by the timer-interrupt backstop (marker step "stall_backstop") is a watchdog death too, whatever the reason bits say.
  const char* cause = (s_haveMarker && s_markerStep == static_cast<uint8_t>(fry::CrashStep::Stall)) ? "watchdog_timeout" : s_cause;
  if (fry::macProbeShouldSkip(s_haveCrumb, s_crumbId, cause)) {
    provisionalMac("(the CYW43 bring-up did not finish within 3 s last boot; radio not touched before the banner)");
    return;
  }
  // D5: the firmware's own CYW43 init (src/hal/radio_rp2040.cpp) may have failed or been skipped; the driver's async context is then NULL and
  // WiFi.macAddress() below would call through it (the D4R2 HardFault). No radio -> the board-id MAC, the boot continues.
  if (!radioReady()) {
    provisionalMac("(the CYW43 radio is not up; see the [wifi] line)");
    return;
  }
  uint8_t mac[6] = {0};
  s_macWindowStartMs = millis();
  s_feedHold = true;
  fry::recovery::wdtEnable(fry::kMacProbeTimeoutMs);  // 3 s window, restarts the countdown; pause_on_debug off so nothing can hold it
  WiFi.mode(WIFI_STA);
  WiFi.macAddress(mac);
  fry::recovery::wdtEnable(fry::kWdtTimeoutMs);
  noteProgress();
  s_feedHold = false;
  if (fry::macIsZero(mac)) {
    pico_unique_board_id_t id;
    pico_get_unique_board_id(&id);
    if (fry::macForKeyMint(fry::MacRead::ZeroFromRadio, fry::kBuildKeyModel, mac, id.id, s_mac)) {
      // DEVICE_KEEPS must mint: the board-id LAA MAC (the CYW43 driver's own fallback) is deterministic, so it is stable for the key.
      s_macReal = true;
      Serial.printf("[mac] the CYW43 returned an all-zero MAC; using the board-id LAA mac=%02X:%02X:%02X:%02X:%02X:%02X\n", s_mac[0], s_mac[1],
                    s_mac[2], s_mac[3], s_mac[4], s_mac[5]);
      Serial.flush();
      return;
    }
    provisionalMac("(the CYW43 returned an all-zero MAC)");
    return;
  }
  memcpy(s_mac, mac, 6);
  s_macReal = true;
}
}  // namespace

// Fills `out` always; returns true for the real CYW43 MAC, false for the provisional board-id one (already logged as "[mac] ...").
// Cached: later callers (setup identity, provisioning AP name) never touch the radio through this path again.
bool macAddress(uint8_t out[6]) {
  if (!out) return false;
  if (!s_macDone) {
    s_macDone = true;
    resolveMac();
  }
  memcpy(out, s_mac, 6);
  return s_macReal;
}

bool macIsProvisional() { return s_macDone && !s_macReal; }

uint32_t random32() { return rp2040.hwrand32(); }

// The ROM latches whether the last reset came from the watchdog (also what rp2040.reboot() uses); everything else is a power-on.
const char* resetReason() { return watchdog_caused_reboot() ? "wdt" : "poweron"; }

const char* resetCause() {
  captureBootState();
  return s_cause;
}

// Prints "[bc] <id> <name> t=<ms>" and flushes, so the line is on the wire BEFORE the step runs; the id and its time go to scratch[2].
void crumb(uint8_t id) {
  captureBootState();  // the previous run's registers are read (then cleared) before this one overwrites them
  noteProgress();
  guardStage(fry::guardStageForCrumb(id));  // anti-lockout guard (src/hal/radio_rp2040.cpp): the stage about to run, 0 ends the previous one
  const uint32_t ms = millis();
  watchdog_hw->scratch[kCrumbReg] = fry::crumbWordMs(id, ms);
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
  noteProgress();
  guardStage(fry::guardStageForStep(step));  // WIFI_SCAN / SOFTAP / WEBSERVER / WG_INIT; every other step ends the previous stage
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
  static_assert(fry::kWdtTimeoutMs == 8000, "wdt_policy.h and the armed timeout must agree");
  s_gov.start(millis(), s_progress);
  fry::recovery::wdtEnable(fry::kWdtTimeoutMs);  // pause_on_debug = false: a debugger / probe attached to SWD can never hold the dog
  s_armed = true;
  add_repeating_timer_ms(500, feedTimerCb, nullptr, &s_feedTimer);  // see feedTimerCb: the only pet; no delay()/yield() overrides
  paintStack();  // after the arm: the 24 KB paint is quick, but nothing may precede the dog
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

void rebootToBootloader() { fry::recovery::enterBootsel(); }

void bootOk() { fry::recovery::bootOk(); }
void bootselWindow() { fry::recovery::bootselWindow(); }
uint32_t bootAttemptsAtEntry() { return fry::recovery::attemptsAtEntry(); }
bool hostConnected() { return static_cast<bool>(Serial); }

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

// Progress mark only: bumps the counter the feed timer watches (end of every loop() pass, an OTA chunk, a scan, the join hook). The
// watchdog itself is petted by feedTimerCb alone, and only while this counter keeps advancing (lib/fry_core/wdt_policy.h).
void feedWatchdog() { noteProgress(); }

bool readButton(int pin) {
  if (pin < 0) return false;
  return digitalRead(pin) == LOW;
}

}  // namespace board
}  // namespace fry
#endif  // FRY_BOARD_PICO
#endif  // FRY_BOARDS_PORT
