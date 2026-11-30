// Built only by the Pico envs (platformio.boards.ini defines FRY_BOARDS_PORT; the BK7231N env compiles src/hal/ too and gets its inert twin in
// board_hal_bk7231n.cpp). Two jobs, both born from the D4R / D4R2 bench runs:
//
//  A. THE RADIO INIT IS OURS (root cause of the post-boot HardFault).
//     The arduino-pico core's init_cyw43_wifi() (cores/rp2040/cyw43_wrappers.cpp:150-165) decides "is this a Pico W?" with CheckPicoW()
//     (:116-145: GP25 high -> yes, else ADC29 < 200 -> yes, else NO). On the bench Pico W: gp25=f31/d0/l0 adc29=664 -> isPicoW=0 -> the core
//     skipped cyw43_arch_init entirely, cyw43_async_context stayed NULL, and the first WiFi call (WiFi.macAddress -> cyw43_wifi_set_up ->
//     cyw43_thread_enter, cyw43_driver.c:249) called through a NULL context: HardFault at pc 0x2004xxxx. The core also ignores the init's return
//     value (:162). -Wl,--wrap=init_cyw43_wifi (platformio.boards.ini, the rpipicow / rpipico2w envs only) routes the core's call here:
//       - __isPicoW is forced true (these builds only ever run on a Pico W / Pico 2 W; the RP2350 path of CheckPicoW is "return true" anyway,
//         cyw43_wrappers.cpp:140-142). The other users of __isPicoW (LED pin swap :173/:186/:199, rp2040.isPicoW(), RP2040Support.h:735-740) now
//         see the truth.
//       - the >= 250 MHz PIO clock divisor is kept exactly as the core has it (cyw43_wrappers.cpp:155-159);
//       - cyw43_arch_init_with_country(WIFICC) is called with WIFICC = CYW43_COUNTRY_WORLDWIDE, the core's own default (:111-113), and its
//         return code is STORED (radioInitRc()).
//     radioReady() is the gate every WiFi / cyw43 entry asks first: rc == 0 AND cyw43_arch_async_context() != NULL. When it is not ready it
//     logs "[wifi] cyw43 init failed rc=<rc>" once, retries the init once after 2 s, and otherwise lets the board run without a radio
//     (lib/fry_core/radio_gate.h is the pure state machine).
//
//  B. THE ANTI-LOCKOUT BOOT GUARD (operator binding rule; lib/fry_core/boot_guard.h is the pure logic).
//     Before each init stage the HAL stores magic 0x46525942 + the stage id; the magic is cleared when the stage ends and at "[boot] ready".
//     A boot that finds the magic set after a watchdog-style reset prints the crash stage (2 s, dog fed), clears the magic, turns the dog off
//     and enters the ROM USB bootloader. The 8 s dog is armed by D4's constructor(101) (src/hal/rp2040_recovery.h) before initVariant.
//
//     WHY NOT SCRATCH (the operator's example named scratch registers 6 and 7): the bench shows the ROM reset_usb_boot / UF2 path overwrites scratch s0, s1 and
//     s4..s7 (only s2 / s3 survive), while a plain watchdog reset keeps all eight. s4..s7 belong to the ROM / pico-sdk (reboot-to-address magic,
//     SDK watchdog_enable() magic) and D4 pins that they are never touched; s0..s3 are D4's (crash marker, marker uptime / fault pc, breadcrumb
//     / fault lr, boot-attempt counter). So the guard record is three words of NOINIT SRAM (.uninitialized_data: crt0 does not zero it, no
//     other code uses it), validated by magic + a check word. SRAM survives the one path the guard needs: a watchdog / forced reset (D4R proved
//     it on the bench, also across reset_usb_boot). Power cycles and pin resets leave it undefined, so a trip additionally requires a
//     watchdog reason bit (watchdog_hw->reason), never SRAM garbage alone. Every bootloader entry of ours clears the record first.
#if defined(FRY_BOARDS_PORT) && defined(FRY_BOARD_PICO)
#include <Arduino.h>
#include <cyw43_country.h>
#include <hardware/clocks.h>
#include <hardware/structs/watchdog.h>
#include <hardware/watchdog.h>
#include <pico/bootrom.h>
#include <pico/cyw43_driver.h>

#include "boot_guard.h"
#include "fry_board_hal.h"
#include "radio_gate.h"

extern "C" int cyw43_arch_init_with_country(uint32_t country);
extern "C" void* cyw43_arch_async_context(void);
extern bool __isPicoW;  // cores/rp2040/cyw43_wrappers.cpp:149

#ifndef WIFICC
#define WIFICC CYW43_COUNTRY_WORLDWIDE  // cores/rp2040/cyw43_wrappers.cpp:111-113
#endif

namespace {

fry::RadioGate g_gate;
bool g_tripped = false;  // kGuardBootLoopCap consecutive stage deaths: the radio is not touched, setup() reports and enters BOOTSEL
bool g_continued = false;  // the previous run died inside a stage but the loop cap is not reached: boot normally, log it
bool g_ready = false;      // "[boot] ready" reached: runtime stages (a later WG_INIT, SOFTAP restart, reconnect) never arm the magic
uint32_t g_fails = 0;
uint8_t g_prevStage = 0;
uint32_t g_reason = 0;

fry::GuardRec g_rec __attribute__((section(".uninitialized_data")));  // NOINIT: survives a watchdog reset, see WHY NOT SCRATCH above

void clearRec() { fry::guardClear(&g_rec); }

// constructor(102): after D4's constructor(101) (boot-attempt counter + early 8 s dog), before main() and so before initVariant -> the radio init.
__attribute__((constructor(102), used)) void guardSnapshot() {
  g_reason = watchdog_hw->reason;
  const fry::GuardDecision d = fry::guardBootDecision(g_rec, g_reason);
  if (d.verdict != fry::GuardVerdict::Clean) g_prevStage = fry::guardStageOf(g_rec);
  g_tripped = d.verdict == fry::GuardVerdict::Bootsel;
  g_continued = d.verdict == fry::GuardVerdict::Continue;
  g_fails = d.fails;
  clearRec();  // this run starts with no stage; the death is remembered in g_prevStage / g_fails
  fry::guardSetFails(&g_rec, d.fails);  // the loop count survives every stage end until guardReady()
}

// The one retry (radioReady(), 2 s after the first failure): the same init call, same stage mark, same stored rc.
void retryInit() {
  fry::board::guardStage(fry::GS_CYW43_INIT);
  g_gate.initDone(cyw43_arch_init_with_country(WIFICC));
  fry::board::guardStage(fry::GS_NONE);
}

}  // namespace

// cores/rp2040/cyw43_wrappers.cpp:150-165, minus CheckPicoW() (the __FREERTOS lwIP-thread start at :154 does not apply: no FreeRTOS here).
extern "C" void __wrap_init_cyw43_wifi(void) {
  __isPicoW = true;
  if (g_tripped) return;  // the previous run died inside a stage: leave the radio alone so USB + setup() come up for the guard report
  // cores/rp2040/cyw43_wrappers.cpp:155-159: SPI breaks down with the default "div by 2" at >= 250 MHz, so divide by 4.
  if (clock_get_hz(clk_sys) >= 250000000) {
    cyw43_set_pio_clock_divisor(4, 0);
  }
  fry::board::guardStage(fry::GS_CYW43_INIT);
  const int rc = cyw43_arch_init_with_country(WIFICC);  // cores/rp2040/cyw43_wrappers.cpp:162 (there the rc is dropped)
  g_gate.initDone(rc);
  fry::board::guardStage(fry::GS_NONE);
}

namespace fry {
namespace board {

bool radioReady() {
  const bool ctxUp = cyw43_arch_async_context() != nullptr;
  for (;;) {
    switch (fry::radioGateCheck(g_gate, millis(), ctxUp)) {
      case fry::RadioAct::Proceed:
        return true;
      case fry::RadioAct::LogAndSkip:
        Serial.printf("[wifi] cyw43 init failed rc=%d\n", g_gate.rc);
        Serial.flush();
        return false;
      case fry::RadioAct::RetryNow:
        Serial.printf("[wifi] cyw43 init retry (once) after rc=%d\n", g_gate.rc);
        Serial.flush();
        retryInit();
        return g_gate.ready && cyw43_arch_async_context() != nullptr;
      case fry::RadioAct::Skip:
      default:
        return false;
    }
  }
}

int radioInitRc() { return g_gate.rc; }

void guardStage(uint8_t stage) {
  if (stage == fry::GS_NONE || g_ready) {  // after [boot] ready a "stage" only ends the (already ended) previous one: never arms the magic
    clearRec();
  } else {
    fry::guardSet(&g_rec, stage);
  }
}

void guardClear() { clearRec(); }

// "[boot] ready": every boot stage got through. Wipes the stage and the loop count; from here on guardStage() cannot arm the magic.
void guardReady() {
  g_ready = true;
  fry::guardReadyRec(&g_rec);
}

bool watchdogCausedReboot() { return (g_reason & (fry::kGuardReasonTimer | fry::kGuardReasonForce)) != 0; }

const char* guardPrevStage() { return fry::guardStageName(g_prevStage); }

// setup(), right after the FRY-BOOTSEL window and before any radio / flash step.
void guardBoot() {
  if (g_continued) {
    Serial.printf("[guard] previous run died in stage %s (%u), watchdog_caused_reboot=%d: boot %lu of %lu, booting normally\n", fry::guardStageName(g_prevStage),
                  static_cast<unsigned>(g_prevStage), watchdogCausedReboot() ? 1 : 0, static_cast<unsigned long>(g_fails),
                  static_cast<unsigned long>(fry::kGuardBootLoopCap));
    Serial.flush();
    return;
  }
  if (!g_tripped) return;
  uint32_t pc = 0, lr = 0;
  const bool fault = takeFault(&pc, &lr);
  Serial.printf("[guard] TRIPPED: %lu boots in a row died in a guarded stage, last in %s (%u) watchdog_caused_reboot=%d reason=0x%lx%s\n", static_cast<unsigned long>(g_fails), fry::guardStageName(g_prevStage),
                static_cast<unsigned>(g_prevStage), watchdogCausedReboot() ? 1 : 0, static_cast<unsigned long>(g_reason), fault ? " (HardFault)" : "");
  if (fault) Serial.printf("[guard] fault pc=0x%08lx lr=0x%08lx\n", static_cast<unsigned long>(pc), static_cast<unsigned long>(lr));
  Serial.println("[guard] entering the USB bootloader in 2 s (reflash the board)");
  Serial.flush();
  for (uint32_t waited = 0; waited < fry::kGuardReportMs; waited += 50) {
    watchdog_update();  // the early 8 s dog stays fed for this bounded report
    delay(50);
  }
  clearRec();
  fry::guardReadyRec(&g_rec);  // the next image starts with no stage and no loop count
  hw_clear_bits(&watchdog_hw->ctrl, WATCHDOG_CTRL_ENABLE_BITS);  // dog off: the ROM leaves a running dog running (D3 symptom)
  reset_usb_boot(0, 0);  // -> D4's ROM-entry link wrap (src/hal/rp2040_recovery.h): dog off again, boot-attempt counter cleared, then the ROM
  for (;;) {
  }
}

}  // namespace board
}  // namespace fry
#endif  // FRY_BOARDS_PORT && FRY_BOARD_PICO
