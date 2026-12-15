// Strong fry_ui_setup()/fry_ui_loop(): boot-time display probe + resolve, then either the touch UI,
// the screen animation, or nothing. Compiled to an empty unit unless -DFRY_HAS_DISPLAY=1.
//
// NONE mode (nothing found, or display_mode=none) leaves s_mode at FRY_DISP_NONE: fry_ui_loop() is a
// single compare and return - no bus access, no timers, nothing that can hang or touch the WDT.
#include "../../include/fry_touch_ui.h"

#if defined(FRY_HAS_DISPLAY)

#include <Arduino.h>
#include <string.h>
#include <time.h>

#if !defined(FRY_UI_BARE)
#if defined(ARDUINO_ARCH_ESP8266)
#include <ESP8266WiFi.h>
#include <Updater.h>
#elif defined(FRY_BOARDS_PORT)
#include <WiFi.h>
#if defined(FRY_BOARD_PICO)
#include <Updater.h>
#else
#include <Update.h>
#endif
#include "../../include/fry_board_hal.h"
#else
#include <Update.h>
#include <WiFi.h>
#endif

#include "../core/flash_print.h"
#include "../core/fry_config.h"
#include "../core/kv_store.h"
#include "../core/miner_key.h"
#include "../core/olostep_consent.h"
#include "../core/olostep_exec.h"
#include "../core/ota_client.h"
#include "../core/provisioning_transport.h"
#include "../core/status_snapshot.h"
#include "../core/trigger_hooks.h"
#include "../core/vpn_relay.h"
#include "../core/wifi_station.h"
#else
// FRY_UI_BARE: display bring-up image for boards whose firmware core is not ported (rpipicow-oled until
// the boards track lands its HAL). Same probe / resolve / animator, status is a looping demo.
#define FRY_PRINTF(fmt, ...) Serial.printf(fmt, ##__VA_ARGS__)
#define FRY_PRINTLN(text) Serial.println(text)
#endif
#include "../display/display_dev.h"
#include FRY_INC_LIB(display_boot_policy.h)
#include FRY_INC_LIB(display_cmd.h)
#include FRY_INC_LIB(display_model.h)
#include FRY_INC_LIB(touch_ui_v2.h)
#if !defined(FRY_UI_BARE)
#include "../core/improv_serial_glue.h"
#endif
#if defined(FRY_UI_TEST_CMD)
#include "ui_fb_dump.h"
#endif

// The chip class the stored board preset and the `FRY+DISPLAY=` command are validated against (Other = no per-chip table).
#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define FRY_UI_CHIP fry::disp::Chip::Esp32S3
#elif defined(ARDUINO_ARCH_ESP32) && !defined(CONFIG_IDF_TARGET_ESP32C3) && !defined(FRY_BOARDS_PORT)
#define FRY_UI_CHIP fry::disp::Chip::Esp32
#else
#define FRY_UI_CHIP fry::disp::Chip::Other
#endif

#if defined(ARDUINO_ARCH_ESP8266)
#define WIFI_AUTH_OPEN_VALUE ENC_TYPE_NONE
#elif defined(FRY_BOARDS_PORT)
#define WIFI_AUTH_OPEN_VALUE 0
#else
#define WIFI_AUTH_OPEN_VALUE WIFI_AUTH_OPEN
#endif
// fry::cfg::deviceStore() has exactly ONE owner per env: this file on the ESP envs, src/hal/config_store_boards.cpp on the board
// ports (FRY_BOARDS_PORT; it guards its definition with FRY_UI_PROVIDES_DEVICE_STORE, which an env sets when it wants this
// file's store instead). The bring-up image (FRY_UI_BARE) has no Store at all.
#if !defined(FRY_UI_BARE) && (!defined(FRY_BOARDS_PORT) || defined(FRY_UI_PROVIDES_DEVICE_STORE))
#define FRY_UI_OWNS_DEVICE_STORE 1
#endif
#if defined(FRY_BOARDS_PORT)
#define FRY_UI_RESTART() fry::board::restart()
#else
#define FRY_UI_RESTART() ESP.restart()
#endif
#ifndef FRY_FIRMWARE_VERSION
#define FRY_FIRMWARE_VERSION "0"
#endif
#ifndef FRY_UI_PRESET
#define FRY_UI_PRESET 0  // compile-time default board preset; 0 = autodetect
#endif

namespace {

using namespace fry;

// ---- persisted display settings (namespace "fry_ui": NEW keys only) -----------------------------
struct UiPrefs {
  cfg::DisplayMode mode = cfg::DisplayMode::Auto;
  uint8_t preset = 0;
  bool i2cNone = false;    // dispI2cNone: kI2cMissLimit consecutive boots found nothing on an idle I2C bus (disp::runBootProbe)
  uint8_t i2cMisses = 0;   // dispI2cMiss: the streak so far
  uint8_t spiTries = 0;    // dispSpiTried: explicit-mode SPI candidate sweeps started so far (at most kSpiSweepLimit)
};

#if defined(FRY_UI_BARE)
UiPrefs loadPrefs() { return UiPrefs(); }

// The bring-up image has no config store: nothing is remembered between boots.
class KvProbeStore : public disp::ProbeStore {
 public:
  bool markI2cNone() override { return false; }
  bool setI2cMisses(uint8_t) override { return false; }
  bool setSpiTries(uint8_t) override { return false; }  // fail closed: this image never sweeps SPI candidates
  bool writePresetOnce(uint8_t) override { return false; }
};

class DevStatus : public ui::StatusSource {
 public:
  void read(ui::MinerStatus& o) override {
    memset(&o, 0, sizeof(o));
    const uint32_t s = millis() / 1000;
    o.state = (ui::MinerState)((s / 4) % 7);
    o.uptimeS = s;
    strcpy(o.ssid, "demo-net");
    strcpy(o.ip, "10.0.0.2");
    strcpy(o.apSsid, "FRY-Setup-demo");
    strcpy(o.apIp, "192.168.4.1");
    strcpy(o.boardName, "FRY-RP2040-demo");
    strcpy(o.fwVersion, FRY_FIRMWARE_VERSION);
    strcpy(o.otaStage, "flash");
    o.otaPct = (uint8_t)((s * 7) % 100);
    o.rssi = -58;
    o.errCode = 3;
  }
  void readBle0A(ui::Ble0AStatus& out) {
    ui::MinerStatus ms;
    read(ms);
    out = ui::ble0AFromMinerStatus(ms);
  }
};
DevStatus s_status;
#else
UiPrefs loadPrefs() {
  UiPrefs p;
  KvStore kv;
  kv.begin("fry_ui", true);
  const disp::BootPrefs b = disp::readBootPrefs(kv);
  kv.end();
  p.mode = (cfg::DisplayMode)b.mode;
  p.preset = b.preset;
  p.i2cNone = b.i2cNone;
  p.i2cMisses = b.i2cMisses;
  p.spiTries = b.spiTries;
  return p;
}

// Persistence of the probe memory (namespace "fry_ui": the NEW keys dispI2cNone / dispI2cMiss / dispSpiTried, and the write-once
// dispPreset). Every method returns false when the value was not persisted; the policy treats a failed dispSpiTried write as "do not sweep".
class KvProbeStore : public disp::ProbeStore {
 public:
  bool markI2cNone() override { return put(FRY_UI_KEY_I2C_NONE, 1); }
  bool setI2cMisses(uint8_t n) override { return put(FRY_UI_KEY_I2C_MISS, n); }
  bool setSpiTries(uint8_t n) override { return put(FRY_UI_KEY_SPI_TRIED, n); }
  bool writePresetOnce(uint8_t preset) override {
    KvStore kv;
    if (!kv.begin("fry_ui", false)) return false;
    const bool ok = disp::writePresetOnceKv(kv, preset);  // refuses while a non-zero preset is stored
    kv.end();
    return ok;
  }

 private:
  static bool put(const char* key, uint8_t value) {
    KvStore kv;
    if (!kv.begin("fry_ui", false)) return false;
    const bool ok = disp::putProbeByte(kv, key, value);
    kv.end();
    return ok;
  }
};

void persistIntegrations(bool dvpn, bool olostep);
void resetIntegrationsForFactoryReset(bool deferReboot);
void refreshBle0ACacheNow();

#if defined(FRY_UI_OWNS_DEVICE_STORE)
class DevStore : public cfg::Store {
 public:
  bool load(cfg::Snapshot& o) override {
    memset(&o, 0, sizeof(o));
    char pass[65] = {0};
    const bool has = fry_config::getWifi(o.ssid, sizeof(o.ssid), pass, sizeof(pass));
    o.hasWifi = has && o.ssid[0];
    o.hasPass = pass[0] != 0;
    memset(pass, 0, sizeof(pass));
    char key[40] = {0};
    o.hasMinerKey = fry_config::getMinerKey(key, sizeof(key)) && key[0];
    const size_t kl = strlen(key);
    if (o.hasMinerKey && kl >= 4) memcpy(o.minerKeyLast4, key + kl - 4, 4);
    memset(key, 0, sizeof(key));
    String w = fry_config::getWallet();
    strncpy(o.wallet, w.c_str(), sizeof(o.wallet) - 1);
    o.provDone = fry_config::hasProvDone();
    const UiPrefs p = loadPrefs();
    o.displayMode = p.mode;
    o.boardPreset = p.preset;
    o.generation = cfg::snapshotGeneration(o);
    return true;
  }
  bool saveWifi(const char* ssid, const char* pass) override {
    // Same two writes as provisioning commitWifiOnlyCredentials; the board restarts to apply them.
    fry_config::setWifi(ssid, pass ? pass : "");
    fry_config::setProvDone();
    return fry_config::hasWifi();
  }
  bool saveMinerKey(const char* key) override {
    if (!cfg::validMinerKey(key)) return false;
    bool changed = false;
    // Typed on the device itself: physical access, the same trust as the USB (Improv 0xF0) write.
    const KeyWriteVerdict v = fry_identity::setOwnerKey(key, KeyTransport::Usb, &changed);
    return v == KeyWriteVerdict::Accept;
  }
  bool saveWallet(const char* wallet) override {
    fry_config::setWallet(wallet);
    return true;
  }
  bool saveDisplayMode(cfg::DisplayMode m, uint8_t preset) override {
    KvStore kv;
    if (!kv.begin("fry_ui", false)) return false;
    // also re-arms the probe memory (dispI2cNone / dispI2cMiss / dispSpiTried). The result is the answer: a failed put must never be acknowledged
    // with FRY+OK (applyDisplayCommand -> formatDisplayReply), the owner would believe the choice was stored.
    const bool ok = disp::storeDisplaySetting(kv, (uint8_t)m, preset);
    kv.end();
    return ok;
  }
  bool saveTouchCal(const int16_t cal[8]) override {
    KvStore kv;
    if (!kv.begin("fry_ui", false)) return false;
    const bool ok = kv.putBytes("tcal", cal, 16) == 16;
    kv.end();
    fry_dispdev::driverApplyCal(cal);
    return ok;
  }
  bool loadTouchCal(int16_t cal[8]) override {
    KvStore kv;
    kv.begin("fry_ui", true);
    const bool ok = kv.getBytesLength("tcal") == 16 && kv.getBytes("tcal", cal, 16) == 16;
    kv.end();
    if (!ok) memset(cal, 0, 16);
    return ok;
  }
  bool factoryReset() override {
    fry_config::factoryReset();
    resetIntegrationsForFactoryReset(/*deferReboot=*/true);
    return true;
  }
};

#endif  // FRY_UI_OWNS_DEVICE_STORE

bool s_dvpnEnabled = true;
bool s_olostepEnabled = false;
bool s_integrationsLoaded = false;
bool s_factoryResetPending = false;

void loadIntegrationsOnce() {
  if (s_integrationsLoaded) return;
  s_integrationsLoaded = true;
  {
    KvStore kv;
    if (kv.begin("fry_ui", true)) {
      s_dvpnEnabled = kv.isKey("dvpnEn") ? kv.getBool("dvpnEn", true) : true;
      kv.end();
    }
  }
#if FRY_HAS_OLOSTEP
  s_olostepEnabled = ::getOlostepOptIn();
#else
  {
    KvStore kv;
    if (kv.begin("fry_olostep", true)) {
      s_olostepEnabled = kv.isKey("optIn") ? kv.getBool("optIn", false) : false;
      kv.end();
    }
  }
#endif
#if defined(ARDUINO_ARCH_ESP32) && !defined(FRY_BOARDS_PORT)
  fry_vpn::setEnabled(s_dvpnEnabled);
#endif
}

void resetIntegrationsForFactoryReset(bool deferReboot) {
  // Persist default integration flags (dvpnEn=true, optIn=false) WITHOUT reconnecting WireGuard
  // on wiped/stale RAM credentials right before reboot.
  if (deferReboot) s_factoryResetPending = true;
  s_integrationsLoaded = true;
  s_dvpnEnabled = true;
  s_olostepEnabled = false;
  {
    KvStore kv;
    if (kv.begin("fry_ui", false)) {
      kv.putBool("dvpnEn", true);
      kv.end();
    }
  }
#if !FRY_HAS_OLOSTEP
  {
    KvStore kv;
    if (kv.begin("fry_olostep", false)) {
      kv.putBool("optIn", false);
      kv.end();
    }
  }
#endif
}

void persistIntegrations(bool dvpn, bool olostep) {
  if (s_factoryResetPending) return;
  s_integrationsLoaded = true;
  s_dvpnEnabled = dvpn;
  {
    KvStore kv;
    if (kv.begin("fry_ui", false)) {
      kv.putBool("dvpnEn", dvpn);
      kv.end();
    }
  }
#if defined(ARDUINO_ARCH_ESP32) && !defined(FRY_BOARDS_PORT)
  fry_vpn::setEnabled(dvpn);
#endif
#if FRY_HAS_OLOSTEP
  const bool ok = setOlostepOptIn(olostep);
  fry_olostep_optin_changed();
  if (!olostep) fry_olostep_stop();
  s_olostepEnabled = ok ? olostep : ::getOlostepOptIn();
#else
  bool ok = false;
  {
    KvStore kv;
    if (kv.begin("fry_olostep", false)) {
      ok = kv.putBool("optIn", olostep) > 0;
      kv.end();
    }
  }
  if (ok) {
    s_olostepEnabled = olostep;
  }
#endif
  refreshBle0ACacheNow();
}

class DevStatus : public ui::StatusSource {
 public:
  void read(ui::MinerStatus& o) override {
    memset(&o, 0, sizeof(o));
    const uint32_t up = millis() / 1000;
    o.uptimeS = up;
    const bool up_ = fry_wifi::isConnected();
    if (up_) {
      strncpy(o.ssid, WiFi.SSID().c_str(), sizeof(o.ssid) - 1);
      strncpy(o.ip, fry_wifi::localIp().c_str(), sizeof(o.ip) - 1);
      o.rssi = fry_wifi::rssi();
    } else {
      fry_config::getWifi(o.ssid, sizeof(o.ssid), nullptr, 0);
    }
    const int32_t hb = fry_ota::heartbeatAgeS();
    o.lastHeartbeatOk = hb >= 0;
    char key[40] = {0};
    if (fry_config::getMinerKey(key, sizeof(key)) && strlen(key) >= 4) memcpy(o.minerKeyLast4, key + strlen(key) - 4, 4);
    memset(key, 0, sizeof(key));
    fry_identity::getDeviceName(o.boardName, sizeof(o.boardName));
    strncpy(o.fwVersion, FRY_FIRMWARE_VERSION, sizeof(o.fwVersion) - 1);
#if defined(ARDUINO_ARCH_ESP8266)
    if (WiFi.getMode() & WIFI_AP) {
      strncpy(o.apSsid, WiFi.softAPSSID().c_str(), sizeof(o.apSsid) - 1);
      strncpy(o.apIp, WiFi.softAPIP().toString().c_str(), sizeof(o.apIp) - 1);
    }
#endif
    if (Update.isRunning()) {
      o.state = ui::MinerState::OtaUpdating;
      const uint32_t sz = Update.size();
      o.otaPct = sz ? (uint8_t)((uint64_t)Update.progress() * 100 / sz) : 0;
      strncpy(o.otaStage, "flash", sizeof(o.otaStage) - 1);
    } else if (fry_provisioning::state() == ProvState::Error) {
      o.state = ui::MinerState::Error;
      o.errCode = (uint16_t)fry_provisioning::lastError();
    } else if (up_) {
      o.state = (hb >= 0 && hb <= 3) ? ui::MinerState::HeartbeatOk : ui::MinerState::Mining;
    } else if (up < 3) {
      o.state = ui::MinerState::Boot;
    } else if (fry_config::hasWifi()) {
      o.state = ui::MinerState::WifiConnecting;
    } else {
      o.state = ui::MinerState::SetupAP;
    }
  }

  void readBle0A(ui::Ble0AStatus& out) {
    ui::MinerStatus ms;
    read(ms);
    out = ui::ble0AFromMinerStatus(ms);
    fry::DeviceStatus ds;
    fry_status::snapshot(ds);
    out.s = (uint8_t)ds.state;
    out.e = fry::statusLegacyErr(ds);
    out.d = fry::statusDetailErr(ds);
    out.k = ds.keySet;
    out.kc = ds.keyConfirmed;
    out.reg = (int16_t)ds.regHttp;
    out.hb = ds.hbAgeS;
    if (ds.fw && ds.fw[0]) strncpy(out.fw, ds.fw, sizeof(out.fw) - 1);
    if (ds.ota && ds.ota[0]) strncpy(out.ota, ds.ota, sizeof(out.ota) - 1);
#if defined(FRY_CHIP)
    strncpy(out.chip, FRY_CHIP, sizeof(out.chip) - 1);
#endif
    const bool wifiUp = fry_wifi::isConnected();
    if (wifiUp && out.s == 0 && fry_config::hasWifi()) out.s = 3;
    out.boot = (out.up < 3 && !wifiUp && out.s == 0);
    out.upd = Update.isRunning() ? (int8_t)ms.otaPct : -1;
    loadIntegrationsOnce();
    out.vpn = (s_dvpnEnabled && fry_vpn::isUp()) ? 1 : 0;
    out.relayed = fry_vpn::relayedBytes();
#if defined(ARDUINO_ARCH_ESP32) && !defined(FRY_BOARDS_PORT)
    if (s_dvpnEnabled) {
      const fry_vpn::RelayLatency lat = fry_vpn::relayLatency();
      out.p50 = (uint16_t)(lat.p50Ms > 65535u ? 65535u : lat.p50Ms);
      out.p95 = (uint16_t)(lat.p95Ms > 65535u ? 65535u : lat.p95Ms);
    } else {
      out.p50 = 0;
      out.p95 = 0;
    }
#endif
#if FRY_HAS_OLOSTEP
    s_olostepEnabled = ::getOlostepOptIn();
    out.olo = (out.s == 3 && s_olostepEnabled && fry_olostep_running()) ? 1 : 0;
#else
    out.olo = (out.s == 3 && s_olostepEnabled) ? 1 : 0;
#endif
    const time_t nowEpoch = time(nullptr);
    out.epochS = nowEpoch > 100000 ? (uint64_t)nowEpoch : (uint64_t)out.up;
  }
};

uint8_t s_bootRot = 0;  // rotation canvas_lgfx.cpp put the panel in at boot (set once the display is resolved)

class DevActions : public ui::Actions {
 public:
#if defined(FRY_BOARDS_PORT)
  // Board ports (Pico W / BK7231N) are screen-only: no touch setup UI, so no on-device Wi-Fi scan. Provisioning is the SoftAP portal / Improv.
  bool startWifiScan() override { return false; }
  int scanResults(char[][33], int8_t*, bool*, int) override { return 0; }
#else
  bool startWifiScan() override {
    if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);
    WiFi.scanDelete();
    const int r = WiFi.scanNetworks(true /* async */, false);
    return r == WIFI_SCAN_RUNNING || r >= 0;
  }
  int scanResults(char ssids[][33], int8_t* rssi, bool* secured, int max) override {
    const int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return -1;
    if (n < 0) return 0;  // failed: an empty list the user can rescan from
    int out = 0;
    for (int i = 0; i < n && out < max; i++) {
      String s = WiFi.SSID(i);
      if (s.length() == 0 || s.length() > 32) continue;
      bool dup = false;
      for (int k = 0; k < out; k++) dup = dup || strcmp(ssids[k], s.c_str()) == 0;
      if (dup) continue;
      strncpy(ssids[out], s.c_str(), 32);
      ssids[out][32] = 0;
      rssi[out] = (int8_t)WiFi.RSSI(i);
      secured[out] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN_VALUE;
      out++;
    }
    WiFi.scanDelete();
    return out;
  }
#endif  // FRY_BOARDS_PORT
  void requestConnect() override { scheduleRestart(2000); }
  void requestOtaCheck() override { fry_trigger_ota_now(); }
  void reboot() override { scheduleRestart(1500); }
  void setBrightness(uint8_t pct) override { fry_dispdev::driverSetBrightness(pct); }
  void setRotation(uint8_t r) override { fry_dispdev::driverSetRotation(r); }
  // canvas_lgfx.cpp boots a portrait-native panel (height > width) in rotation 1 (landscape); the cycle must start from there
  uint8_t bootRotation() override { return s_bootRot; }
  void applyTouchCal(const int16_t cal[8]) override { fry_dispdev::driverApplyCal(cal); }
  bool getDvpnEnabled() override {
    loadIntegrationsOnce();
    return s_dvpnEnabled;
  }
  bool getOlostepOptIn() override {
    loadIntegrationsOnce();
#if FRY_HAS_OLOSTEP
    s_olostepEnabled = ::getOlostepOptIn();
#endif
    return s_olostepEnabled;
  }
  void setIntegrations(bool dvpn, bool olostep) override {
    persistIntegrations(dvpn, olostep);
  }

  void serviceRestart() {
    if (restartAt_ && (int32_t)(millis() - restartAt_) >= 0) {
      FRY_PRINTLN("[ui] planned restart to apply new settings");
      fry_ota::notePlannedRestart();  // not a failure: a pending image must not take a strike
      Serial.flush();
      FRY_UI_RESTART();
    }
  }

 private:
  void scheduleRestart(uint32_t inMs) {
    restartAt_ = millis() + inMs;
    if (restartAt_ == 0) restartAt_ = 1;
  }
  uint32_t restartAt_ = 0;
};

#if defined(FRY_UI_OWNS_DEVICE_STORE)
DevStore s_store;
#endif
DevStatus s_status;
DevActions s_actions;
#endif  // !FRY_UI_BARE
ui::TouchUI* s_touchUi = nullptr;
ui::ScreenAnimator* s_anim = nullptr;
disp::Mode s_mode = disp::FRY_DISP_NONE;
uint32_t s_lastTickMs = 0;
uint32_t s_lastStatusMs = 0;
ui::MinerStatus s_cached;
ui::Ble0AStatus s_cachedBle0A;
#if !defined(FRY_UI_BARE)
void refreshBle0ACacheNow() {
  s_status.readBle0A(s_cachedBle0A);
  s_lastStatusMs = 0;
}
#endif
#if defined(ARDUINO_ARCH_ESP32) && !defined(FRY_UI_BARE) && !defined(FRY_BOARDS_PORT)
uint32_t s_heapLogStartMs = 0;
uint32_t s_lastHeapLogMs = 0;
uint8_t s_heapLogCount = 0;
#endif
#if defined(FRY_UI_TEST_CMD)
disp::Info s_resolved;
uint32_t s_tickCount = 0;
uint32_t s_redrawCount = 0;
uint64_t s_tickTotalUs = 0;
uint32_t s_tickMaxUs = 0;
#endif

void logLine(const char* line) { FRY_PRINTF("%s\n", line); }

}  // namespace

#if defined(FRY_UI_OWNS_DEVICE_STORE)
namespace fry {
namespace cfg {
Store& deviceStore() { return s_store; }
}  // namespace cfg
}  // namespace fry
#endif

#if !defined(FRY_UI_BARE)
extern "C" void fry_ui_on_factory_reset(void) {
  resetIntegrationsForFactoryReset(/*deferReboot=*/false);
}
#endif

extern "C" void fry_ui_setup(void) {
  const UiPrefs prefs = loadPrefs();
  if (prefs.mode == cfg::DisplayMode::None) {
    FRY_PRINTLN("[ui] mode=NONE (display_mode=none) - no probe, no polling");
    return;
  }

  fry_dispdev::Bus bus;
  disp::Info probed;
  memset(&probed, 0, sizeof(probed));
  // A stored preset another chip would drive the wrong pins for (a CYD value left in an S3's NVS) is ignored for this boot.
  uint8_t preset = disp::effectivePreset(prefs.preset, (uint8_t)FRY_UI_PRESET, FRY_UI_CHIP);
  if (prefs.preset && !disp::presetValidForChip(prefs.preset, FRY_UI_CHIP))
    FRY_PRINTF("[ui] stored preset %u is not valid on this chip - ignored\n", (unsigned)prefs.preset);
  KvProbeStore probeStore;
#if !defined(FRY_UI_BARE)
  if (const uint8_t remember = disp::compiledPresetToStore(prefs.preset, (uint8_t)FRY_UI_PRESET)) {
    // A preset image (esp32-cyd-touch ...) remembers its board in the config store, so an OTA to the unified default image
    // (which has no compiled-in preset) keeps probing this board's pins and the UI survives the update. Write-once: only while
    // nothing is stored; a stored preset (valid for this chip or not) is never replaced.
    probeStore.writePresetOnce(remember);
  }
#endif
  disp::BoardPins pins;
  bool havePins = false;

  const uint32_t t0 = millis();
  // Fleet safety (lib/fry_ui bootProbe + probeScope): with no board preset and display_mode=Auto only the bounded I2C probe on
  // the chip's default I2C pins runs. SPI / TFT / XPT2046 pins are driven only for a preset (config store or compiled in) or an
  // explicit display_mode=screen/touch.
#if defined(CONFIG_IDF_TARGET_ESP32S3)
  static const uint8_t kCands[] = {disp::PRESET_ESP32S3_CAPTOUCH, disp::PRESET_ESP32S3_TFT, disp::PRESET_ESP32S3_OLED};
  const uint8_t defaultI2c = disp::PRESET_ESP32S3_OLED;
#elif defined(ARDUINO_ARCH_ESP32)
  static const uint8_t kCands[] = {disp::PRESET_ESP32_OLED, disp::PRESET_ESP32_CYD};
  const uint8_t defaultI2c = disp::PRESET_ESP32_OLED;
#else
  static const uint8_t kCands[] = {disp::PRESET_ESP8266_OLED};
  const uint8_t defaultI2c = disp::PRESET_ESP8266_OLED;
#endif
  struct Hook : disp::BusHook {
    fry_dispdev::Bus* b;
    void select(uint8_t pr, const disp::BoardPins& p) override {
      b->setSpi(p.spiSck, p.spiMosi, p.spiMiso);
      b->setXpt(fry_dispdev::devPinsFor(pr));
    }
    void release(const disp::BoardPins& p) override { b->release(p); }
  } hook;
  hook.b = &bus;
  const uint8_t configuredPreset = preset;
  // disp::runBootProbe = bootProbe + the memory rules (lib/fry_ui/display_boot_policy.h): the I2C negative cache (3 consecutive idle
  // empty boots), the SPI sweep (at most 3, fail-closed counter) and the write-once preset pin. A stored non-zero dispPreset is never
  // cleared or replaced by any of it.
  disp::BootPrefs bp;
  bp.mode = (uint8_t)prefs.mode;
  bp.preset = prefs.preset;
  bp.i2cNone = prefs.i2cNone;
  bp.i2cMisses = prefs.i2cMisses;
  bp.spiTries = prefs.spiTries;
  disp::BootPlan plan;
  plan.effPreset = configuredPreset;
  plan.defaultI2c = defaultI2c;
  plan.cands = kCands;
  plan.nCands = sizeof(kCands) / sizeof(kCands[0]);
  plan.budgetMs = 400;
  disp::BootOutcome outcome;
  const uint8_t chosen = disp::runBootProbe(bp, plan, bus, &hook, probeStore, outcome);
  probed = outcome.best;
  pins = outcome.pins;
  havePins = outcome.havePins;
  const uint8_t driverPreset = chosen ? chosen : configuredPreset;

  char line[200];
  char scopeTail[112];
  disp::formatScopeSuffix(scopeTail, sizeof(scopeTail), outcome);  // " scope=I2cDefault pins=21,22 idle=1 recover=0"
  FRY_PRINTF("[ui] probe stored_preset=%u mode=%u preset=%s panel=%s id=0x%06X touch=%s taddr=0x%02X ms=%u%s\n",
             (unsigned)prefs.preset, (unsigned)prefs.mode, disp::presetName(driverPreset),
             disp::panelName(probed.panel), (unsigned)(probed.panelId & 0xFFFFFFu), disp::touchName(probed.touch),
             (unsigned)probed.touchAddr, (unsigned)(millis() - t0), scopeTail);
  if (probed.raw.nD3 || probed.raw.n04 || probed.raw.nXpt) {  // raw probe bytes, so a failed detection can be diagnosed from serial alone
    char rawLine[192];
    disp::formatProbeRaw(rawLine, sizeof(rawLine), probed);
    FRY_PRINTF("%s\n", rawLine);
  }

  const disp::Info res = disp::resolve(probed, (uint8_t)prefs.mode, configuredPreset);
  s_bootRot = res.height > res.width ? 1 : 0;
#if defined(FRY_UI_TEST_CMD)
  s_resolved = res;
#endif
  if (!havePins) {
    disp::BoardPins none;
    memset(&none, 0xFF, sizeof(none));  // every pin -1
    none.forbidden = nullptr;
    none.nForbidden = 0;
    pins = none;
  }
  if (res.mode == disp::FRY_DISP_NONE) {
    disp::formatBootLine(line, sizeof(line), res, "-", pins);
    logLine(line);
    FRY_PRINTLN("[ui] no display - UI off, zero polling");
    if (havePins) bus.release(pins);
    return;
  }

  bus.release(pins);
  if (!fry_dispdev::driverInit(res, pins, driverPreset)) {
    FRY_PRINTLN("[ui] display driver init failed - UI off");
    return;
  }
  disp::formatBootLine(line, sizeof(line), res, fry_dispdev::driverName(), pins);
  logLine(line);

  disp::Canvas* canvas = fry_dispdev::driverCanvas();
  if (res.mode == disp::FRY_DISP_TOUCHSCREEN && fry_dispdev::driverTouch()) {
#if !defined(FRY_UI_BARE)
    loadIntegrationsOnce();
    int16_t cal[8];
    if (cfg::deviceStore().loadTouchCal(cal)) fry_dispdev::driverApplyCal(cal);
    s_touchUi = new ui::TouchUI();
    // Both production and esp32-cyd-touch_hwtest boot live TouchUIv2 so bench tests exercise production V2 code.
    s_touchUi->beginV2(*canvas, *fry_dispdev::driverTouch(), cfg::deviceStore(), s_status, s_actions);
    s_mode = disp::FRY_DISP_TOUCHSCREEN;
    FRY_PRINTF("[ui] TouchUIv2 init screen=%u controller=%s\n", (unsigned)s_touchUi->screenId(), disp::touchName(res.touch));
#endif
  } else {
    s_anim = new ui::ScreenAnimator();
    s_anim->begin(*canvas, canvas->mono() ? 15 : 20);  // colour panels 20 fps (50 ms); the I2C OLED keeps 15 (flush cost)
    s_mode = disp::FRY_DISP_SCREEN_ONLY;
    FRY_PRINTLN("[ui] ScreenAnimator init");
  }
#if defined(ARDUINO_ARCH_ESP32) && !defined(FRY_UI_BARE) && !defined(FRY_BOARDS_PORT)
  s_heapLogStartMs = millis();
  s_lastHeapLogMs = s_heapLogStartMs;
  s_heapLogCount = 0;
  FRY_PRINTF("[ui] boot_heap free=%u min=%u max_alloc=%u\n", (unsigned)ESP.getFreeHeap(),
             (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
#endif
}

extern "C" void fry_ui_loop(void) {
  if (s_mode == disp::FRY_DISP_NONE) return;  // zero polling
#if !defined(FRY_UI_BARE)
  s_actions.serviceRestart();
#endif
  const uint32_t now = millis();
  if ((uint32_t)(now - s_lastTickMs) < disp::loopIntervalMs(s_mode)) return;
  s_lastTickMs = now;
#if defined(ARDUINO_ARCH_ESP32) && !defined(FRY_UI_BARE) && !defined(FRY_BOARDS_PORT)
  if (s_heapLogCount < 4u && (uint32_t)(now - s_heapLogStartMs) <= 20000u &&
      (uint32_t)(now - s_lastHeapLogMs) >= 5000u) {
    s_lastHeapLogMs = now;
    s_heapLogCount++;
    FRY_PRINTF("[ui] telemetry free_heap=%u min_free_heap=%u max_alloc=%u\n", (unsigned)ESP.getFreeHeap(),
               (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  }
#endif
  if (s_touchUi) {
#if defined(FRY_UI_TEST_CMD)
    if (fry_ui_fb::isFrozen()) return;  // bench V2_* frame pinned for FB_DUMP
#endif
    if (s_touchUi->v2() && (s_lastStatusMs == 0 || (uint32_t)(now - s_lastStatusMs) >= 500)) {
      s_lastStatusMs = now ? now : 1;
      s_status.readBle0A(s_cachedBle0A);
      s_touchUi->v2()->setBle0AStatus(s_cachedBle0A);
    }
#if defined(FRY_UI_TEST_CMD)
    const uint32_t tickStartUs = micros();
    const bool redrew = s_touchUi->tick(now);
    const uint32_t tickDurUs = (uint32_t)(micros() - tickStartUs);
    s_tickCount++;
    s_tickTotalUs += tickDurUs;
    if (tickDurUs > s_tickMaxUs) s_tickMaxUs = tickDurUs;
    if (redrew) s_redrawCount++;
#else
    s_touchUi->tick(now);
#endif
  } else if (s_anim) {
    if (s_lastStatusMs == 0 || (uint32_t)(now - s_lastStatusMs) >= 500) {
      s_lastStatusMs = now ? now : 1;
      s_status.readBle0A(s_cachedBle0A);
    }
    s_anim->tickBle0A(now, s_cachedBle0A);
  }
}

// `FRY+DISPLAY=<none|oled|cyd|s3tft|s3cap>` over USB serial (the web flasher's screen chooser): validates the name for THIS chip, stores
// the preset through the config store, answers `FRY+OK DISPLAY=<name>` / `FRY+ERR <reason>` and restarts ~400 ms later. USB serial is
// physical access (the trust Improv 0xF0 already has); nothing here is reachable from the network. Not in the FRY_TEST bench image,
// whose own tap is the sole serial reader.
#if defined(ARDUINO_ARCH_ESP32) && !defined(FRY_UI_BARE) && !defined(FRY_BOARDS_PORT) && !defined(FRY_UI_TEST_CMD) && defined(FRY_UI_OWNS_DEVICE_STORE)
namespace {
struct CmdSerial {
  int available() { return Serial.available(); }
  int peek() { return Serial.peek(); }
  int read() { return Serial.read(); }
};
fry::disp::DisplayLineAssembler<CmdSerial> s_cmdLines;
uint32_t s_cmdRestartAt = 0;

void onDisplayLine(char* line) {
  const fry::disp::DisplayCmd c = fry::disp::parseDisplayCommand(line, FRY_UI_CHIP);
  const bool stored = c.ok && fry::disp::applyDisplayCommand(c, fry::cfg::deviceStore());
  char out[48];
  fry::disp::formatDisplayReply(out, sizeof(out), c, stored);
  Serial.println(out);
  Serial.flush();
  if (stored) {
    s_cmdRestartAt = millis() + 400;
    if (s_cmdRestartAt == 0) s_cmdRestartAt = 1;
  }
}
}  // namespace

extern "C" bool fry_ui_serial_tap(bool improvTransportRunning) {
  if (s_cmdRestartAt && (int32_t)(millis() - s_cmdRestartAt) >= 0) {  // own timer: the UI loop is idle on a headless board
    FRY_PRINTLN("[ui] display preset stored - restarting");
    fry_ota::notePlannedRestart();
    Serial.flush();
    ESP.restart();
  }
  CmdSerial io;
  return s_cmdLines.step(io, millis(), onDisplayLine,
                         [improvTransportRunning](uint8_t b) { fry_improv::feedByte(b, improvTransportRunning); });
}
#endif

#if defined(FRY_UI_TEST_CMD)  // bench image only: read access for src/ui/ui_test_cmd.cpp & src/ui/ui_fb_dump.cpp
namespace fry_uitest_hooks {
fry::ui::TouchUI* touchUi() { return s_touchUi; }
const fry::disp::Info& resolved() { return s_resolved; }
fry::disp::Canvas* canvas() { return fry_dispdev::driverCanvas(); }
fry::ui::TouchHal* touchHal() { return fry_dispdev::driverTouch(); }
uint32_t tickCount() { return s_tickCount; }
uint32_t avgTickUs() { return s_tickCount ? (uint32_t)(s_tickTotalUs / s_tickCount) : 0u; }
uint32_t maxTickUs() { return s_tickMaxUs; }
void resetTickStats() {
  s_tickCount = 0;
  s_redrawCount = 0;
  s_tickTotalUs = 0;
  s_tickMaxUs = 0;
}
}  // namespace fry_uitest_hooks
#endif

#endif  // FRY_HAS_DISPLAY
