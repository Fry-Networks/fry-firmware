// Built only by the Pico / BK7231N envs (platformio.boards.ini defines FRY_BOARDS_PORT); the ESP envs compile all of src/.
#if defined(FRY_BOARDS_PORT)
// Entry point and boot sequence of the Pico and BK7231N boards: the same state machine as src/main.cpp (load config -> provisioning
// when there are no credentials -> join WiFi -> register/heartbeat/lease/PoC/OTA), over the board HAL. src/main.cpp is pinned by ~35
// source tests and is ESP-coupled (ESP.restart, vTaskDelay, the UI hooks), so the new boards carry their own copy of the sequence;
// the serial lines the QA gates grep for (PROTOCOL.md sections 9 and 11.7) are the same.
#include <Arduino.h>
#include <WiFi.h>

#include "../core/flash_print.h"
#include "../core/fry_config.h"
#include "../core/hardwareapi_client.h"
#include "../core/improv_serial_glue.h"
#include "../core/miner_key.h"
#include "../core/ota_client.h"
#include "../core/provisioning_transport.h"
#include "../core/trigger_hooks.h"
#include "../core/vpn_relay.h"
#include "../core/wifi_station.h"
#include "alive_line.h"
#include "board_presets.h"
#include "boot_policy.h"
#include "breadcrumb.h"
#include "crash_marker.h"
#include "flash_fmt.h"
#include "fry_board_hal.h"
#include "heap_gate.h"
#include "key_policy.h"
#include "reset_button.h"
#include "vpn_status.h"
#include "wifi_retry.h"

#ifdef FRY_RESET_BUTTON_PIN
#define FRY_BOARD_BUTTON_OVERRIDE 1
#endif
#include "config.h"
#if defined(FRY_HAS_DISPLAY)
#include "../../include/fry_touch_ui.h"  // fry_ui_setup / fry_ui_loop (strong in src/ui/ui_glue.cpp)
#endif

#ifndef FRY_FIRMWARE_VERSION
#define FRY_FIRMWARE_VERSION "0.0.0-dev"
#endif
#ifndef FRY_CHIP
#define FRY_CHIP "UNKNOWN"
#endif
#ifndef FRY_BUILD_ENV
#define FRY_BUILD_ENV "unknown"
#endif

namespace {

using fry::BootPhase;

BootPhase s_phase = BootPhase::AwaitingProvisioning;
fry::BootPolicy s_bootPolicy;
fry::ResetButton s_resetButton;
fry::JoinRetry s_joinRetry;  // background retry of the stored network
unsigned long s_lastResetHintMs = 0;
unsigned long s_lastHealthLogMs = 0;
fry::AliveCadence s_alive;  // "[alive]" every 5 s in every phase (lib/fry_core/alive_line.h)
char s_minerKey[40] = "FEM-PENDING";
char s_deviceName[32] = {0};
int s_buttonPin = -1;

// "[alive] phase=<name> up=<s> heap=<free> stack_free=<n>" every 5 s, whatever the phase. AwaitingProvisioning used to log nothing
// periodic at all, so a board that stopped there was indistinguishable from an idle one. Also called from the wait hook, so a join
// or a scan that blocks for seconds keeps the line coming.
void emitAliveIfDue() {
  const uint32_t now = static_cast<uint32_t>(millis());
  if (!s_alive.due(now)) return;
  char line[112];
  fry::formatAliveLine(line, sizeof(line), fry::alivePhaseName(s_phase), now, fry::board::freeHeap(), fry::board::stackFree());
  Serial.println(line);
}

// The only way to change phase: routing every transition through the policy means no call site can forget to bring the
// provisioning transport up (lib/fry_core/boot_policy.h).
void setPhase(BootPhase phase) {
  s_phase = phase;
  fry::board::markStep(static_cast<uint8_t>(phase == BootPhase::Ready        ? fry::CrashStep::PhaseReady
                                            : phase == BootPhase::ConnectingWifi ? fry::CrashStep::PhaseConnecting
                                                                                 : fry::CrashStep::PhaseAwaiting));
  if (s_bootPolicy.onPhaseEntry(phase)) fry_provisioning::init(s_deviceName, s_minerKey);
}

// Recovery of last resort, polled in every phase. Clears stored WiFi credentials and wallet so the board comes back up advertising
// for provisioning; fry_config::factoryReset() keeps the salt and miner key, so the server identity survives.
void pollFactoryResetButton() {
  emitAliveIfDue();  // this is also the wait hook of the (up to 20 s) WiFi join
  fry::board::feedWatchdog();  // progress mark: the join loop is alive (a join that never returns here stops being fed after 15 s)
  if (s_buttonPin < 0) return;
  const unsigned long now = millis();
  const bool pressed = fry::board::readButton(s_buttonPin);
  if (s_resetButton.update(pressed, static_cast<uint32_t>(now))) {
    FRY_PRINTLN("[reset] factory reset - clearing wifi + wallet, identity preserved");
    Serial.flush();
    fry_config::factoryReset();
    fry::board::restart();
    return;
  }
  const uint32_t held = s_resetButton.heldMs(static_cast<uint32_t>(now));
  if (held >= 1000 && now - s_lastResetHintMs >= 1000) {
    s_lastResetHintMs = now;
    FRY_PRINTF("[reset] hold %lus/%lus\n", static_cast<unsigned long>(held / 1000), static_cast<unsigned long>(fry::kFactoryResetHoldMs / 1000));
  }
}

// PROTOCOL.md section 9: `[health] up=<s> heap=<free> blk=<maxblock> rssi=<dbm> vpn=<up|down> relayed=<bytes> temp=<c|na>`.
void emitHealthLogIfDue() {
  const unsigned long now = millis();
  if (now - s_lastHealthLogMs < HEALTH_LOG_MS) return;
  s_lastHealthLogMs = now;
  FRY_PRINTF("[health] up=%lus heap=%u blk=%u rssi=%d vpn=%s relayed=%u temp=na\n", now / 1000,
             static_cast<unsigned>(fry::board::freeHeap()), static_cast<unsigned>(fry::queryMaxFreeBlock()),
             fry_wifi::isConnected() ? fry_wifi::rssi() : 0, fry_vpn::isUp() ? "up" : "down",
             static_cast<unsigned>(fry_vpn::relayedBytes()));
}

void attemptWifiConnect() {
  fry_identity::ensureMinerKey(s_minerKey, sizeof(s_minerKey));
  if (!fry::keyAllowsJoin(fry::kBuildKeyModel, s_minerKey[0] != 0)) {
    setPhase(BootPhase::AwaitingProvisioning);
    fry_provisioning::notifyKeyMissing();
    return;
  }
  char ssid[33] = {0};
  char pass[65] = {0};
  fry_config::getWifi(ssid, sizeof(ssid), pass, sizeof(pass));

  fry::ProvErr err = fry::ProvErr::None;
  fry::board::markStep(static_cast<uint8_t>(fry::CrashStep::WifiJoin));
  if (fry_wifi::connect(ssid, pass, WIFI_CONNECT_TIMEOUT_MS, &err)) {
    fry_provisioning::notifyWifiUp();
    if (s_joinRetry.failures() > 0) {
      FRY_PRINTF("wifi: stored network reachable again after %u failed joins\n", static_cast<unsigned>(s_joinRetry.failures()));
    }
    s_joinRetry.onSuccess();
    // Registration is one optional subsystem, not a boot gate: it reports its own outcome via notifyApiOk()/notifyApiFail(), and
    // the relay hook and the Ready-phase report loop start whether or not it succeeds.
    fry::board::markStep(static_cast<uint8_t>(fry::CrashStep::Register));
    fry_trigger_register_now();
    fry::board::markStep(static_cast<uint8_t>(fry::CrashStep::VpnStart));
    fry_trigger_start_vpn();
    fry::board::guardClear();  // WG_INIT (markStep VpnStart) is over
    fry_ota::noteStartupDone();
    setPhase(BootPhase::Ready);
  } else {
    // Back to provisioning so the transport can surface the error and accept a retry.
    setPhase(BootPhase::AwaitingProvisioning);
    s_joinRetry.onFailure(static_cast<uint32_t>(millis()), err);
    FRY_PRINTF("wifi: stored network not reachable - retry %u in %us\n", static_cast<unsigned>(s_joinRetry.failures()),
               static_cast<unsigned>(s_joinRetry.lastDelayMs() / 1000UL));
    if (err == fry::ProvErr::NoIp) {
      fry_provisioning::notifyWifiNoIp();
    } else if (err == fry::ProvErr::BadSsid) {
      fry_provisioning::notifyWifiNoAp();
    } else {
      fry_provisioning::notifyWifiAuthFail();
    }
  }
}

// True when the stored network should be joined again now (lib/fry_core/wifi_retry.h).
bool storedNetworkRetryNow() {
  const uint32_t now = static_cast<uint32_t>(millis());
  if (!s_joinRetry.due(now)) return false;
  const bool usable = fry::hasBootCredentials(fry_config::hasWifi(), fry_config::hasWallet(), fry_config::hasProvDone()) &&
                      fry::keyAllowsJoin(fry::kBuildKeyModel, s_minerKey[0] != 0);
  return s_joinRetry.decide(now, fry_provisioning::sessionState(), usable) == fry::RetryAction::Join;
}

void restartToApply(const char* why) {
  Serial.println(why);
  // Not a failure: a restart that is not a failure must not count against an image that is still pending (PROTOCOL.md 11.8).
  fry_ota::notePlannedRestart();
  Serial.flush();
  delay(300);
  fry::board::restart();
}

void onOwnerKeyChanged() {
  fry_identity::ensureMinerKey(s_minerKey, sizeof(s_minerKey));
  if (s_phase == BootPhase::AwaitingProvisioning &&
      fry::hasBootCredentials(fry_config::hasWifi(), fry_config::hasWallet(), fry_config::hasProvDone()) &&
      fry::keyAllowsJoin(fry::kBuildKeyModel, s_minerKey[0] != 0)) {
    setPhase(BootPhase::ConnectingWifi);
    return;
  }
  if (s_phase != BootPhase::Ready) return;
  restartToApply("[prov] miner key changed - restarting to register with the new key");
}

// Reset cause + previous breadcrumb + HardFault pc/lr. Lines printed before the host has the port open (DTR) are lost, so this runs
// after the FRY-BOOTSEL window (which waits for the host) and, if the host still was not there, again from loop() once DTR rises.
bool s_diagSeen = false;
void printBootDiag() {
  s_diagSeen = fry::board::hostConnected();
  FRY_PRINTF("[boot] early reset_cause=%s attempts=%lu\n", fry::board::resetCause(),
             static_cast<unsigned long>(fry::board::bootAttemptsAtEntry()));
  uint8_t crumbId = 0;
  uint32_t crumbMs = 0;
  if (fry::board::takeCrumb(&crumbId, &crumbMs)) {
    FRY_PRINTF("[boot] prev_breadcrumb=%u name=%s at=%lums\n", static_cast<unsigned>(crumbId), fry::crumbName(crumbId),
               static_cast<unsigned long>(crumbMs));
  }
  uint32_t faultPc = 0, faultLr = 0;
  if (fry::board::takeFault(&faultPc, &faultLr)) {
    FRY_PRINTF("[boot] hardfault pc=0x%08lx lr=0x%08lx\n", static_cast<unsigned long>(faultPc), static_cast<unsigned long>(faultLr));
  }
}

}  // namespace

void setup() {
  // Recovery first (lib/fry_core/recovery_kit.h): the boot-attempt counter was already incremented by an early static constructor
  // (two unfinished boots in a row never get here: they entered the ROM bootloader). Right after Serial.begin the FRY-BOOTSEL window
  // listens for ~2.5 s, before any radio / flash / watchdog work, so a stuck image can always be reflashed from the host.
  Serial.begin(115200);  // no-op where the core already did it
  fry::board::bootselWindow();
  // Anti-lockout guard (lib/fry_core/boot_guard.h): when the previous run died inside a guarded init stage (CYW43_INIT, LITTLEFS, WIFI_SCAN, SOFTAP,
  // WEBSERVER, WG_INIT) this prints the stage for 2 s (dog fed), switches the dog off and enters the USB bootloader. Before any radio / flash step.
  fry::board::guardBoot();
  // Then the first print and a flush, before ANY init step; the reset cause is captured and the 8 s watchdog is armed straight after
  // (before the CYW43 bring-up and the LittleFS mount), so a stall anywhere in setup() ends in a reset. The dog is petted only by the
  // progress governor (lib/fry_core/wdt_policy.h), never from delay()/yield().
  Serial.println("[boot] t0");
  Serial.flush();
  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::SetupEntry));
  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::BootCapture));
  printBootDiag();
  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::WdtArm));
  fry::board::armWatchdog();
  fry::board::markStep(static_cast<uint8_t>(fry::CrashStep::SetupEnter));
  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::SerialWait));
  // The host wait is the FRY-BOOTSEL window above (2.5 s, longer while a host is opening the port).
  FRY_PRINTF("[boot] serial up t=%lu\n", static_cast<unsigned long>(millis()));
  fry::board::markStep(static_cast<uint8_t>(fry::CrashStep::SerialUp));

#ifdef FRY_BOARD_BUTTON_OVERRIDE
  s_buttonPin = FRY_RESET_BUTTON_PIN;
#else
  const fry::boards::Preset* preset = fry::boards::presetForOs(FRY_BUILD_ENV);
  s_buttonPin = preset ? preset->resetButtonPin : -1;
#endif
  if (s_buttonPin >= 0) pinMode(s_buttonPin, INPUT_PULLUP);  // active low
  fry_wifi::setWaitHook(pollFactoryResetButton);             // a hold is also seen during a (background) join

  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::MacAddress));
  uint8_t macb[6] = {0};
  fry::board::macAddress(macb);  // a provisional MAC (RP2040 board id) after a failed bring-up is logged by the HAL as "[mac] ..."
  char mac[18];
  FRY_SNPRINTF(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", macb[0], macb[1], macb[2], macb[3], macb[4], macb[5]);

  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::KvIdentity));
  fry_identity::ensureMinerKey(s_minerKey, sizeof(s_minerKey));
  fry_identity::getDeviceName(s_deviceName, sizeof(s_deviceName));
  fry::board::markStep(static_cast<uint8_t>(fry::CrashStep::Identity));

  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::Banner));
  // The log only ever shows FEM-<U+2026>last4 (key_policy.h); NONE and the compiled-in FEM-PENDING placeholder stay readable.
  char keyMasked[12];
  const char* keyForLog = "NONE";
  if (strcmp(s_minerKey, "FEM-PENDING") == 0) {
    keyForLog = "FEM-PENDING";
  } else if (s_minerKey[0]) {
    fry::maskMinerKeyLast4(s_minerKey, keyMasked, sizeof(keyMasked));
    keyForLog = keyMasked;
  }
  FRY_PRINTF("FRY boot v%s chip=%s mac=%s minerkey=%s\n", FRY_FIRMWARE_VERSION, FRY_CHIP, mac, keyForLog);
  FRY_PRINTF("[boot] reset_reason=%u os=%s\n", static_cast<unsigned>(fry_hwapi::resetReason()), FRY_BUILD_ENV);
  FRY_PRINTF("[boot] reset_cause=%s\n", fry::board::resetCause());
  FRY_PRINTF("[boot] watchdog_caused_reboot=%d guard_stage=%s radio_rc=%d\n", fry::board::watchdogCausedReboot() ? 1 : 0, fry::board::guardPrevStage(),
             fry::board::radioInitRc());
#ifdef FRY_GIT_COMMIT
  FRY_PRINTF("[boot] build version=%s commit=%s\n", FRY_FIRMWARE_VERSION, FRY_GIT_COMMIT);
#endif
  {
    // What the previous run was doing when it died (a watchdog scratch register survives a watchdog reset, not a power cycle).
    uint8_t lastStep = 0;
    uint32_t markUpS = 0;
    if (fry::board::takeCrashMarker(&lastStep, &markUpS)) {
      FRY_PRINTF("[boot] crash_marker step=%s up=%lus\n", fry::crashStepName(lastStep), static_cast<unsigned long>(markUpS));
    }
  }
  fry::board::markStep(static_cast<uint8_t>(fry::CrashStep::BannerDone));

  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::OtaInit));
  fry::board::markStep(static_cast<uint8_t>(fry::CrashStep::OtaInit));
  fry_ota::init();
  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::ImprovInit));
  fry::board::markStep(static_cast<uint8_t>(fry::CrashStep::ImprovInit));
  fry_improv::init(s_deviceName, s_minerKey);  // no-op unless FRY_HAS_IMPROV

  // A board with stored credentials skips straight to the join; the transport starts lazily if that join fails. A USER_SUPPLIED
  // board without a miner key stays provisionable even with credentials stored: the transport is how the owner writes the key.
  const bool hasCredentials = fry::hasBootCredentials(fry_config::hasWifi(), fry_config::hasWallet(), fry_config::hasProvDone());
  const bool keyOk = fry::keyAllowsJoin(fry::kBuildKeyModel, s_minerKey[0] != 0);
  if (hasCredentials && !keyOk) FRY_PRINTLN("[boot] wifi credentials stored but no miner key - staying provisionable");
  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::PhaseInit));
  setPhase(fry::initialBootPhase(hasCredentials && keyOk));

#if defined(FRY_HAS_DISPLAY)
  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::UiSetup));
  fry_ui_setup();
#endif

  fry::board::crumb(static_cast<uint8_t>(fry::Crumb::SetupDone));
  fry_vpn::printStatus();  // the WireGuard endpoint's one-shot boot status line from persisted config only (no radio, no tunnel start)
  fry::board::guardReady();  // the boot got through every guarded stage: wipes the magic and the boot-loop count, runtime stages are exempt from here on
  FRY_PRINTLN("[boot] ready");
}

void loop() {
  static bool s_firstPass = true;
  if (s_firstPass) {
    s_firstPass = false;
    fry::board::crumb(static_cast<uint8_t>(fry::Crumb::LoopFirst));
    fry::board::bootOk();  // the boot reached its first loop() pass: clears the boot-attempt counter
  }
  if (!s_diagSeen && fry::board::hostConnected()) printBootDiag();  // the host opened the port late: show what it missed
  emitAliveIfDue();  // every phase: the switch below must not be able to skip it
  fry_ota::loopGuard();
#if defined(FRY_HAS_DISPLAY)
  fry_ui_loop();
#endif

  // Improv Serial answers its read-only commands and the 0xF0 key write in every phase; Wi-Fi settings only while the provisioning
  // transport is up.
  fry_improv::poll(s_bootPolicy.transportStarted());
  if (fry_improv::consumeKeyChanged()) onOwnerKeyChanged();

  pollFactoryResetButton();  // every phase: a wedged board must still be recoverable

  switch (s_phase) {
    case BootPhase::AwaitingProvisioning:
      fry_provisioning::loop();
      fry_provisioning::tick();
      if (fry_provisioning::readyToConnect()) {
        fry_identity::ensureMinerKey(s_minerKey, sizeof(s_minerKey));
        if (fry::keyAllowsJoin(fry::kBuildKeyModel, s_minerKey[0] != 0)) {
          setPhase(BootPhase::ConnectingWifi);
        } else {
          fry_provisioning::notifyKeyMissing();
          FRY_PRINTLN("[prov] wifi committed without miner key - staying provisionable");
        }
      }
      // Valid stored settings whose network was unreachable at boot: keep joining it in the background.
      if (s_phase == BootPhase::AwaitingProvisioning && storedNetworkRetryNow()) setPhase(BootPhase::ConnectingWifi);
      break;

    case BootPhase::ConnectingWifi:
      attemptWifiConnect();
      break;

    case BootPhase::Ready:
      fry_wifi::maintain();
      fry_provisioning::loop();
      fry_provisioning::tick();
      // A transport committed new settings while the board was already running: boot into them.
      if (fry_provisioning::readyToConnect()) {
        restartToApply("[prov] new settings committed while running - restarting to join with them");
      }
      fry_vpn::tick();
      fry_trigger_report_loop_tick();
      emitHealthLogIfDue();
      break;
  }

  fry::board::feedWatchdog();
  delay(1);  // yield to the radio / network stack at the end of every pass
}
#endif  // FRY_BOARDS_PORT
