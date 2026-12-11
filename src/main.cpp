// Fry device firmware — entry point and boot sequence.
// load config -> if no credentials, start provisioning -> else connect WiFi -> start VPN ->
// begin the report loop. See PROTOCOL.md sections 1-3 for the two provisioning transports.
#include <Arduino.h>
#if defined(ARDUINO_ARCH_ESP8266)
#include <ESP8266WiFi.h>
#else
#include <WiFi.h>
#endif
#include "boot_policy.h"
#include "config.h"
#include "core/fry_config.h"
#include "core/flash_print.h"
#include "core/hardwareapi_client.h"
#include "core/improv_serial_glue.h"
#include "core/miner_key.h"
#include "core/ota_client.h"
#include "core/provisioning_transport.h"
#include "core/serial_commands.h"
#include "core/trigger_hooks.h"
#include "core/vpn_relay.h"
#include "fry_touch_ui.h"
#include "core/wifi_station.h"
#if defined(ARDUINO_ARCH_ESP8266)
#include "esp8266/prefs_store.h"
#else
#include "wifi_retry.h"
#endif
#include "heap_gate.h"
#include "flash_fmt.h"
#include "key_policy.h"
#include "reset_button.h"
#if defined(FRY_UI_TEST_CMD)
#include "ui/ui_fb_dump.h"
#include "ui/ui_test_cmd.h"
#endif

#ifndef FRY_FIRMWARE_VERSION
#define FRY_FIRMWARE_VERSION "0.0.0-dev"
#endif
#ifndef FRY_CHIP
#define FRY_CHIP "UNKNOWN"
#endif

namespace {

using fry::BootPhase;

BootPhase s_phase = BootPhase::AwaitingProvisioning;
fry::BootPolicy s_bootPolicy;
fry::ResetButton s_resetButton;
unsigned long s_lastResetHintMs = 0;
char s_minerKey[40] = "FEM-PENDING";
char s_deviceName[32] = {0};
unsigned long s_lastHealthLogMs = 0;
#if !defined(ARDUINO_ARCH_ESP8266)
fry::JoinRetry s_joinRetry;  // background retry of the stored network (ESP32 family only)
#endif

// The only way to change phase. Routing every transition through the policy means no call site
// can forget to bring the provisioning transport up — which is precisely how a board whose stored
// WiFi credentials had gone stale used to land in AwaitingProvisioning with no radio running, and
// so become permanently invisible to the app. See lib/fry_core/boot_policy.h.
void setPhase(BootPhase phase) {
  s_phase = phase;
  if (s_bootPolicy.onPhaseEntry(phase)) {
    fry_provisioning::init(s_deviceName, s_minerKey);
  }
}

// Recovery of last resort, polled in every phase. Clears stored WiFi credentials and wallet so
// the board comes back up advertising for provisioning. fry_config::factoryReset() deliberately
// preserves the salt and miner key, so the device keeps its server identity across the reset.
void pollFactoryResetButton() {
  unsigned long now = millis();
  bool pressed = digitalRead(FRY_RESET_BUTTON_PIN) == LOW;

  if (s_resetButton.update(pressed, static_cast<uint32_t>(now))) {
    FRY_PRINTLN("[reset] factory reset - clearing wifi + wallet, identity preserved");
    Serial.flush();
    fry_config::factoryReset();
    fry_ui_on_factory_reset();
#if defined(ARDUINO_ARCH_ESP8266)
    PrefsStore::flushAndUnmount();
#endif
    ESP.restart();
    return;
  }

  // Progress feedback, so a user holding the button can tell it is being seen.
  uint32_t held = s_resetButton.heldMs(static_cast<uint32_t>(now));
  if (held >= 1000 && now - s_lastResetHintMs >= 1000) {
    s_lastResetHintMs = now;
    FRY_PRINTF("[reset] hold %lus/%lus\n", (unsigned long)(held / 1000),
                  (unsigned long)(fry::kFactoryResetHoldMs / 1000));
  }
}

void print_mac(char* out, size_t outLen) {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  FRY_SNPRINTF(out, outLen, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4],
               mac[5]);
}

// PROTOCOL.md section 9: `[health] up=<s> heap=<free> blk=<maxblock> rssi=<dbm> vpn=<up|down>
// relayed=<bytes> temp=<c|na>`. No temperature sensor in scope, so temp is always "na".
void emitHealthLogIfDue() {
  unsigned long now = millis();
  if (now - s_lastHealthLogMs < HEALTH_LOG_MS) return;
  s_lastHealthLogMs = now;
  // blk must be the largest CONTIGUOUS block, not total free. On ESP32 this printed getFreeHeap()
  // for both, so the field that the OTA gate actually decides on was invisible in every log we
  // have — a board could report blk=149668 while refusing an update for want of a 36 KB block.
  // fry::queryMaxFreeBlock() is the same source the gate reads.
  FRY_PRINTF("[health] up=%lus heap=%u blk=%u rssi=%d vpn=%s relayed=%u temp=na\n",
                now / 1000, static_cast<unsigned>(ESP.getFreeHeap()),
                static_cast<unsigned>(fry::queryMaxFreeBlock()),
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
  if (fry_wifi::connect(ssid, pass, WIFI_CONNECT_TIMEOUT_MS, &err)) {
    fry_provisioning::notifyWifiUp();
#if !defined(ARDUINO_ARCH_ESP8266)
    if (s_joinRetry.failures() > 0) {
      FRY_PRINTF("wifi: stored network reachable again after %u failed joins\n", static_cast<unsigned>(s_joinRetry.failures()));
    }
    s_joinRetry.onSuccess();
#endif
    // registerInstallation() (T5's strong override) reports its own real outcome via
    // notifyApiOk()/notifyApiFail() — it must NOT be assumed to succeed here. Registration is
    // one optional subsystem, not a boot gate: VPN and the Ready-phase report loop start
    // unconditionally below regardless of whether it succeeds, so a hardwareapi outage or a
    // rejected miner code never stops WiFi, the relay endpoint, health logging, or OTA.
#if defined(ARDUINO_ARCH_ESP8266)
    // The relay's two persistent 40 B blocks (the WiFiServer object and its listening pcb) are allocated BEFORE the registration: umm_malloc is
    // best-fit, and the registration's TLS POST leaves an island of lwIP blocks (a 104 B hole among them) for up to 120 s. Started after it, the
    // first block went into that hole whenever the neighbouring pbuf was not freed yet, which split the contiguous tail the image download needs.
    // Started first, both land in the boot heap's lowest fitting hole, the same way on every boot. Nothing waits: the relay only runs in Ready.
    fry_trigger_start_vpn();  // T6 overrides
#endif
    fry_trigger_register_now();  // T5 overrides; weak default just logs and returns
#if !defined(ARDUINO_ARCH_ESP8266)
    fry_trigger_start_vpn();  // T6 overrides
    fry_ota::noteStartupDone();  // the tunnel bring-up attempt is over: a pending image may confirm itself now
#endif
    FRY_OLOSTEP_ON_READY()
    setPhase(BootPhase::Ready);
  } else {
    // Back to provisioning so the transport can surface the error and accept a retry. On a board
    // that booted WITH credentials this is also where the transport starts for the first time —
    // notifyWifiAuthFail() below would otherwise be shouting down a radio that was never on.
    setPhase(BootPhase::AwaitingProvisioning);
#if !defined(ARDUINO_ARCH_ESP8266)
    s_joinRetry.onFailure(static_cast<uint32_t>(millis()), err);
    FRY_PRINTF("wifi: stored network not reachable - retry %u in %us\n", static_cast<unsigned>(s_joinRetry.failures()),
               static_cast<unsigned>(s_joinRetry.lastDelayMs() / 1000UL));
#endif
    if (err == fry::ProvErr::NoIp) {
      fry_provisioning::notifyWifiNoIp();
    } else if (err == fry::ProvErr::BadSsid) {
      fry_provisioning::notifyWifiNoAp();
    } else {
      fry_provisioning::notifyWifiAuthFail();
    }
  }
}

#if !defined(ARDUINO_ARCH_ESP8266)
// True when the stored network should be joined again now (see lib/fry_core/wifi_retry.h). The stored
// settings are read only when a retry is due.
bool storedNetworkRetryNow() {
  const uint32_t now = static_cast<uint32_t>(millis());
  if (!s_joinRetry.due(now)) return false;
  const bool usable = fry::hasBootCredentials(fry_config::hasWifi(), fry_config::hasWallet(), fry_config::hasProvDone()) &&
                      fry::keyAllowsJoin(fry::kBuildKeyModel, s_minerKey[0] != 0);
  // decide() applies the deferrals itself. A client that connects DURING a join is not seen until the join
  // ends, and a commit landing mid-join is joined with the old settings first; both are harmless.
  return s_joinRetry.decide(now, fry_provisioning::sessionState(), usable) == fry::RetryAction::Join;
}
#endif

// A 0xF0 write over USB stored a different key. A board still provisioning simply registers with
// it after the join; one that is already Ready restarts so every subsystem (registration, lease,
// PoC, WireGuard) starts over under the new identity.
void restartToApply(FryText why) {
  Serial.println(why);
  // Not a failure: if this image is still pending, the bootloader rolls it back on this restart,
  // and the previous image must not count that as a strike against it (PROTOCOL.md 11.8).
  fry_ota::notePlannedRestart();
#if defined(ARDUINO_ARCH_ESP8266)
  PrefsStore::flushAndUnmount();
#endif
  Serial.flush();
  delay(300);
  ESP.restart();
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
  restartToApply(FRY_TEXT("[prov] miner key changed - restarting to register with the new key"));
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(200);

  pinMode(FRY_RESET_BUTTON_PIN, INPUT_PULLUP);  // BOOT button, active-low
#if !defined(ARDUINO_ARCH_ESP8266)
  fry_wifi::setWaitHook(pollFactoryResetButton);  // a hold is also seen during a (background) join
#endif

  char mac[18] = "00:00:00:00:00:00";
  print_mac(mac, sizeof(mac));

  fry_identity::ensureMinerKey(s_minerKey, sizeof(s_minerKey));
  fry_identity::getDeviceName(s_deviceName, sizeof(s_deviceName));

  // The log only ever shows FEM-<U+2026>last4 (key_policy.h); NONE and the compiled-in FEM-PENDING
  // placeholder stay readable.
  char keyMasked[12];
  const char* keyForLog = "NONE";
  if (strcmp(s_minerKey, "FEM-PENDING") == 0) {
    keyForLog = "FEM-PENDING";
  } else if (s_minerKey[0]) {
    fry::maskMinerKeyLast4(s_minerKey, keyMasked, sizeof(keyMasked));
    keyForLog = keyMasked;
  }
  FRY_PRINTF("FRY boot v%s chip=%s mac=%s minerkey=%s\n", FRY_FIRMWARE_VERSION, FRY_CHIP, mac,
                keyForLog);
  FRY_PRINTF("[boot] reset_reason=%u\n", static_cast<unsigned>(fry_hwapi::resetReason()));

#if defined(FRY_TEST_FAULT) && FRY_TEST_FAULT == 1
  // Test channel only (src/core/ota_client.h #errors otherwise): an image that dies before it can
  // prove itself, so the bootloader must roll it back.
  FRY_PRINTLN("[fault] FRY_TEST_FAULT=1 - aborting in setup() after the banner");
  Serial.flush();
  abort();
#endif

  fry_ota::init();  // may restart the device (manual rollback) — call before anything stateful

#ifdef FRY_SERIAL_PROVISION
  fry_serial_init();
#endif
  fry_improv::init(s_deviceName, s_minerKey);  // no-op unless FRY_HAS_IMPROV

  // Previously provisioned boards skip straight to the join; the transport is started lazily by
  // setPhase() if and when that join fails. Starting it here unconditionally is NOT an option on
  // ESP8266, where the transport is a softAP and bringing it up switches the radio to WIFI_AP.
  //
  // A USER_SUPPLIED board without a miner key stays provisionable even with Wi-Fi credentials
  // stored: joining would get it nowhere, and the transport is how the owner writes the key.
  const bool hasCredentials = fry::hasBootCredentials(
      fry_config::hasWifi(), fry_config::hasWallet(), fry_config::hasProvDone());
  const bool keyOk = fry::keyAllowsJoin(fry::kBuildKeyModel, s_minerKey[0] != 0);
  if (hasCredentials && !keyOk) {
    FRY_PRINTLN("[boot] wifi credentials stored but no miner key - staying provisionable");
  }
  setPhase(fry::initialBootPhase(hasCredentials && keyOk));

  fry_ui_setup();

  FRY_PRINTLN("[boot] ready");
}

void loop() {
  fry_ota::loopGuard();  // every phase: a pending image that never reaches hardwareapi rolls back
  fry_ui_loop();

#ifdef FRY_SERIAL_PROVISION
  fry_serial_poll();
#endif
  // Improv Serial answers its read-only commands and the 0xF0 key write in every phase; Wi-Fi
  // settings only while the provisioning transport is up — the same predicate the boot policy
  // uses to decide the board is reachable for provisioning at all.
#if defined(FRY_UI_TEST_CMD)
  bool frytestOwnsSerial = fry_ui_fb::tap(s_bootPolicy.transportStarted());  // bench image only: consumes `BENCH_FB ...` lines, leaves non-'B' bytes untouched
  if (!frytestOwnsSerial) {
    if (Serial.available() > 0 && Serial.peek() == 'F') fry_ui_fb::unfreeze();  // FRY_TEST resumes normal TouchUI loop (e.g. SOAK)
    frytestOwnsSerial = fry_ui_test::tap(s_bootPolicy.transportStarted());  // bench image only (esp32-cyd-touch_hwtest): consumes `FRY_TEST ...` lines, leaves every other byte to Improv
  }
#else
  // `FRY+DISPLAY=<name>` (web flasher screen chooser; esp32 / esp32s3 only, weak no-op elsewhere). Never reads a byte that does not
  // start such a line, so Improv keeps its own frames.
  const bool frytestOwnsSerial = fry_ui_serial_tap(s_bootPolicy.transportStarted());
#endif
  if (!frytestOwnsSerial) fry_improv::poll(s_bootPolicy.transportStarted());
  if (fry_improv::consumeKeyChanged()) onOwnerKeyChanged();

  pollFactoryResetButton();  // every phase — a wedged board must still be recoverable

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
#if !defined(ARDUINO_ARCH_ESP8266)
          FRY_PRINTLN("[prov] wifi committed without miner key - staying provisionable");
#endif
        }
      }
#if !defined(ARDUINO_ARCH_ESP8266)
      // Valid stored settings whose network was unreachable at boot: keep joining it in the background.
      if (s_phase == BootPhase::AwaitingProvisioning && storedNetworkRetryNow()) {
        setPhase(BootPhase::ConnectingWifi);
      }
#endif
      break;

    case BootPhase::ConnectingWifi:
      attemptWifiConnect();
      break;

    case BootPhase::Ready:
      fry_wifi::maintain();
      fry_provisioning::loop();  // keep serving /status (ESP8266) until AP teardown fires
      fry_provisioning::tick();
      // A transport committed new settings (and possibly a key) while the board was already
      // running, e.g. the app after a Wi-Fi-only Improv setup. They are persisted; nothing in this
      // phase would ever act on them, so boot into them.
      if (fry_provisioning::readyToConnect()) {
        restartToApply(FRY_TEXT("[prov] new settings committed while running - restarting to join with them"));
      }
      fry_vpn::tick();  // ESP8266: pumps the SOCKS5 relay; ESP32: polls the WG handshake state
      fry_trigger_report_loop_tick(); FRY_OLOSTEP_TICK()  // T5 overrides; weak default is a no-op
      emitHealthLogIfDue();
      break;
  }

  // Sleep one RTOS tick at the end of every pass, whatever the phase. Arduino's loopTask calls
  // loop() back to back and never blocks, so on the ESP32 family it spins its core and keeps the
  // flash bus busy; the Wi-Fi/lwIP code on the other core then stalls on instruction fetches.
  // Measured on an ESP32 without the yield: core-1 idle hook ~15 runs/30 s, LAN ping 540-846 ms,
  // relay median 7-10 s; with it: idle hook at 1 kHz, ping 28-43 ms, relay median 0.5-0.7 s.
  // vTaskDelay(1), not delay(1): delay(1) is vTaskDelay(1 / portTICK_PERIOD_MS), a bare yield if
  // the tick rate ever drops below 1 kHz. The ESP8266 has no RTOS, so its loop() is unchanged.
  // test/test_loop_yield pins this to the end of loop().
#if !defined(ARDUINO_ARCH_ESP8266)
  vTaskDelay(1);
#endif
}
