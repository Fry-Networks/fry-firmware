// R1 RED->GREEN regression suite: ESP32 CYD touchscreen Fry dVPN & Olostep enable/disable,
// immediate s_cachedBle0A & extVpn_/extOlo_ sync, external dVPN sync, vpn_wireguard.cpp:994
// re-init on setEnabled(true), and deriveMode() across all 4 (dvpn, olostep) states with
// full_clears_delta == 0.
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "../../include/fry_display_hal.h"
#include "../../include/fry_touch_ui.h"
#include "../../lib/fry_ui/display_model.h"
#include "../../lib/fry_ui/display_renderer_v2.h"
#include "../../lib/fry_ui/touch_ui_v2.h"
#include "../../lib/fry_ui/ui_widgets.h"

namespace {

using namespace fry;
using namespace fry::ui;

bool readFile(const std::string& path, std::string& out) {
  std::ifstream f(path.c_str(), std::ios::in | std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return !out.empty();
}

bool loadSource(const std::string& rel, std::string& out) {
  const std::string self = __FILE__;
  const std::string tail = "test/test_r1_cyd_integrations/test_main.cpp";
  std::vector<std::string> prefixes;
  if (self.size() >= tail.size() && self.compare(self.size() - tail.size(), tail.size(), tail) == 0) {
    prefixes.push_back(self.substr(0, self.size() - tail.size()));
  }
  const char* ups[] = {"", "../", "../../", "../../../", "../../../../"};
  for (size_t i = 0; i < sizeof(ups) / sizeof(ups[0]); i++) prefixes.push_back(ups[i]);
  for (size_t i = 0; i < prefixes.size(); i++) {
    if (readFile(prefixes[i] + rel, out)) return true;
  }
  return false;
}

class SpyCanvas : public disp::Canvas {
 public:
  int16_t w_, h_;
  bool smooth_;
  bool sawMining = false;
  bool sawNotMining = false;
  bool sawDvpnOnline = false;
  bool sawDvpnReconnecting = false;
  bool sawDvpnOff = false;
  bool dvpnPillActive = false;
  bool oloPillActive = false;

  SpyCanvas(int16_t w = 320, int16_t h = 240, bool smooth = true) : w_(w), h_(h), smooth_(smooth) {}

  void resetCapture() {
    sawMining = false;
    sawNotMining = false;
    sawDvpnOnline = false;
    sawDvpnReconnecting = false;
    sawDvpnOff = false;
    dvpnPillActive = false;
    oloPillActive = false;
  }

  uint16_t width() const override { return (uint16_t)w_; }
  uint16_t height() const override { return (uint16_t)h_; }
  bool mono() const override { return false; }
  bool hasSmooth() const override { return smooth_; }
  void clear(uint16_t) override {}
  void fillRect(int16_t, int16_t, int16_t, int16_t, uint16_t) override {}
  void drawPixel(int16_t, int16_t, uint16_t) override {}
  void drawBitmap1(int16_t, int16_t, const uint8_t*, int16_t, int16_t, uint16_t) override {}
  void flush() override {}
  void beginBatch() override {}
  void endBatch() override {}
  bool beginRegion(int16_t, int16_t, int16_t w, int16_t h, uint16_t) override { return w > 0 && h > 0 && w <= 128 && h <= 128; }
  void endRegion() override {}
  void setClip(int16_t, int16_t, int16_t, int16_t) override {}
  void clearClip() override {}
  void fillRoundRect(int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override {}
  void drawRoundRect(int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override {}
  void fillCircle(int16_t, int16_t, int16_t, uint16_t) override {}
  void fillTriangle(int16_t, int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override {}
  void drawArc(int16_t, int16_t, int16_t, int16_t, float, float, uint16_t, uint16_t, bool) override {}
  void drawWideLine(int16_t, int16_t, int16_t, int16_t, float, uint16_t) override {}
  void drawLogoMark(int16_t, int16_t, int16_t, uint16_t, uint16_t) override {}
  void drawLogoFull(int16_t, int16_t, uint16_t) override {}

  void record(const char* s, uint16_t fg, bool smooth) {
    if (!s) return;
    const Pal p = palette(false);
    if (strcmp(s, "MINING") == 0) sawMining = true;
    if (strcmp(s, "NOT MINING") == 0) sawNotMining = true;
    if (strcmp(s, "dVPN Online") == 0 || strstr(s, "dVPN: Connected") != nullptr) sawDvpnOnline = true;
    if (strcmp(s, "Reconnecting") == 0 || strstr(s, "dVPN: Reconnecting") != nullptr) sawDvpnReconnecting = true;
    if (strcmp(s, "dVPN Off") == 0 || strstr(s, "dVPN: Off") != nullptr) sawDvpnOff = true;
    if (strcmp(s, "Fry dVPN") == 0) dvpnPillActive = smooth ? (fg == p.fg) : (fg == p.accent);
    if (strcmp(s, "Olostep") == 0) oloPillActive = smooth ? (fg == p.fg) : (fg == p.accent);
  }
  void drawText(int16_t, int16_t, const char* s, uint8_t, uint16_t fg, uint16_t) override { record(s, fg, false); }
  void drawStyledText(int16_t, int16_t, const char* s, disp::FontRole, uint16_t fg, uint16_t, disp::TextAlign,
                      int16_t) override {
    record(s, fg, true);
  }
  int16_t measureStyledText(const char* s, disp::FontRole) const override { return s ? (int16_t)(strlen(s) * 6) : 0; }
  int16_t styledFontHeight(disp::FontRole) const override { return 12; }
};

class MockStore : public cfg::Store {
 public:
  cfg::Snapshot snap;
  MockStore() {
    memset(&snap, 0, sizeof(snap));
    snap.hasWifi = true;
    snap.hasPass = true;
    snap.hasMinerKey = true;
    snap.provDone = true;
    strncpy(snap.ssid, "FRY-Test", sizeof(snap.ssid) - 1);
    memcpy(snap.minerKeyLast4, "1234", 4);
    snap.generation = 1;
  }
  bool load(cfg::Snapshot& out) override {
    out = snap;
    return true;
  }
  bool saveWifi(const char*, const char*) override { return true; }
  bool saveMinerKey(const char*) override { return true; }
  bool saveWallet(const char*) override { return true; }
  bool saveDisplayMode(cfg::DisplayMode, uint8_t) override { return true; }
  bool saveTouchCal(const int16_t[8]) override { return true; }
  bool loadTouchCal(int16_t cal[8]) override {
    memset(cal, 0, 16);
    return false;
  }
  bool factoryReset() override { return true; }
};

class MockStatus : public StatusSource {
 public:
  MinerStatus st;
  MockStatus() {
    memset(&st, 0, sizeof(st));
    st.state = MinerState::Mining;
    strncpy(st.ssid, "FRY-Test", sizeof(st.ssid) - 1);
    strncpy(st.ip, "192.168.1.55", sizeof(st.ip) - 1);
    st.rssi = -54;
    st.uptimeS = 1200;
    st.lastHeartbeatOk = true;
    strncpy(st.boardName, "FRY-ESP32-EBF0", sizeof(st.boardName) - 1);
    strncpy(st.fwVersion, "0.4.37", sizeof(st.fwVersion) - 1);
  }
  void read(MinerStatus& out) override { out = st; }
};

class IdleTouch : public TouchHal {
 public:
  bool read(TouchPoint& out) override {
    out = {0, 0, false};
    return true;
  }
};

class MockActions : public Actions {
 public:
  bool dvpnPersisted = true;
  bool oloPersisted = false;
  bool startWifiScan() override { return true; }
  int scanResults(char[][33], int8_t*, bool*, int) override { return 0; }
  void requestConnect() override {}
  void requestOtaCheck() override {}
  void reboot() override {}
  void setBrightness(uint8_t) override {}
  void setRotation(uint8_t) override {}
  uint8_t bootRotation() override { return 1; }
  void applyTouchCal(const int16_t[8]) override {}
  bool getDvpnEnabled() override { return dvpnPersisted; }
  bool getOlostepOptIn() override { return oloPersisted; }
  void setIntegrations(bool dvpn, bool olostep) override {
    dvpnPersisted = dvpn;
    oloPersisted = olostep;
  }
};

Ble0AStatus makeBle0A(int8_t vpn, int8_t olo) {
  Ble0AStatus b;
  memset(&b, 0, sizeof(b));
  b.upd = -1;
  b.s = 3;
  b.k = true;
  b.kc = true;
  b.reg = 200;
  b.hb = 1;
  b.vpn = vpn;
  b.olo = olo;
  b.rssi = -54;
  b.hasRssi = true;
  b.up = 1200;
  b.relayed = 4096;
  b.p50 = 32;
  b.p95 = 70;
  b.retry = -1;
  b.epochS = 1733184000ULL;
  strncpy(b.name, "FRY-ESP32-EBF0", sizeof(b.name) - 1);
  strncpy(b.chip, "ESP32", sizeof(b.chip) - 1);
  strncpy(b.fw, "0.4.37", sizeof(b.fw) - 1);
  strncpy(b.ota, "valid", sizeof(b.ota) - 1);
  strncpy(b.ssid, "FRY-Test", sizeof(b.ssid) - 1);
  strncpy(b.ip, "192.168.1.55", sizeof(b.ip) - 1);
  return b;
}

// 1. vpn_wireguard.cpp:994 re-init bug + setEnabled(false)/(true) lifecycle contract.
void test_r1_vpn_wireguard_reinit_and_toggle_lifecycle() {
  std::string wg;
  TEST_ASSERT_TRUE_MESSAGE(loadSource("src/esp32/vpn_wireguard.cpp", wg), "cannot read vpn_wireguard.cpp");

  const size_t bringUpPos = wg.find("bool bringUp() {");
  TEST_ASSERT_TRUE(bringUpPos != std::string::npos);
  const size_t initPos = wg.find("esp_wireguard_init(&s_wgConfig, &s_wgCtx);", bringUpPos);
  TEST_ASSERT_TRUE(initPos != std::string::npos);
  const std::string beforeInit = wg.substr(bringUpPos, initPos - bringUpPos);

  // s_initAttempted MUST NOT be latched true before esp_wireguard_init succeeds, and bringUp()
  // must check s_wgCtx.config == nullptr so a failed init can re-initialize on setEnabled(true).
  TEST_ASSERT_TRUE_MESSAGE(beforeInit.find("s_initAttempted = true;") == std::string::npos,
                           "R1 RED: s_initAttempted latched BEFORE esp_wireguard_init succeeds (blocks re-init)");
  TEST_ASSERT_TRUE_MESSAGE(beforeInit.find("s_wgCtx.config == nullptr") != std::string::npos,
                           "R1 RED: bringUp() must re-run esp_wireguard_init when s_wgCtx.config == nullptr");

  // Failed connect must clean up half-created s_wgCtx.netif so re-enable starts clean.
  const size_t connFailPos = wg.find("wg: connect failed", initPos);
  TEST_ASSERT_TRUE(connFailPos != std::string::npos);
  const std::string connFailBlock = wg.substr(connFailPos, 240);
  TEST_ASSERT_TRUE_MESSAGE(connFailBlock.find("esp_wireguard_disconnect(&s_wgCtx)") != std::string::npos,
                           "R1 RED: failed connect must tear down dangling s_wgCtx.netif before retry");

  // setEnabled(false) must disconnect any non-null s_wgCtx.netif even if !s_initialized;
  // setEnabled(true) must arm immediate bringUp() on next tick() via s_forceBringUp.
  const size_t setEnPos = wg.find("void setEnabled(bool enabled)");
  TEST_ASSERT_TRUE(setEnPos != std::string::npos);
  const std::string setEnBody = wg.substr(setEnPos, 750);
  TEST_ASSERT_TRUE_MESSAGE(setEnBody.find("if (s_initialized)") == std::string::npos,
                           "R1 RED: setEnabled(false) must disconnect non-null netif even when !s_initialized");
  TEST_ASSERT_TRUE_MESSAGE(setEnBody.find("s_forceBringUp = true;") != std::string::npos,
                           "R1 RED: setEnabled(true) must trigger immediate bringUp() on next tick()");

  // MED-6: Every openListener retry loop in relayTaskFn must check s_enabled && s_initialized
  // so setEnabled(false) exits cleanly without spinning.
  const size_t relayPos = wg.find("void relayTaskFn(");
  TEST_ASSERT_TRUE(relayPos != std::string::npos);
  const size_t relayEnd = wg.find("\n}\n", relayPos);
  TEST_ASSERT_TRUE(relayEnd != std::string::npos);
  const std::string relayBody = wg.substr(relayPos, relayEnd - relayPos);
  size_t loopHits = 0;
  size_t searchFrom = 0;
  while ((searchFrom = relayBody.find("openListener(guard.deviceIp, port)", searchFrom)) != std::string::npos) {
    const size_t lineStart = relayBody.rfind('\n', searchFrom);
    const size_t prevLineStart = (lineStart != std::string::npos && lineStart > 0)
                                     ? relayBody.rfind('\n', lineStart - 1)
                                     : 0;
    const std::string ctx = relayBody.substr(prevLineStart == std::string::npos ? 0 : prevLineStart,
                                             searchFrom - (prevLineStart == std::string::npos ? 0 : prevLineStart) + 40);
    if (ctx.find("for (") != std::string::npos || ctx.find("while (") != std::string::npos) {
      loopHits++;
      TEST_ASSERT_TRUE_MESSAGE(ctx.find("s_enabled && s_initialized") != std::string::npos,
                               "MED-6 RED: openListener retry loop in relayTaskFn must guard on s_enabled && s_initialized");
    }
    searchFrom += 34;
  }
  TEST_ASSERT_EQUAL_UINT(3u, (unsigned)loopHits);
}

// 2. ui_glue.cpp must refresh s_cachedBle0A and reset s_lastStatusMs immediately on toggle,
// and call fry_olostep_stop() when disabling Olostep on FRY_HAS_OLOSTEP=1 builds.
void test_r1_ui_glue_immediate_ble0a_cache_sync_and_olostep_stop() {
  std::string glue;
  TEST_ASSERT_TRUE_MESSAGE(loadSource("src/ui/ui_glue.cpp", glue), "cannot read ui_glue.cpp");

  const size_t pPos = glue.find("void persistIntegrations(bool dvpn, bool olostep) {");
  TEST_ASSERT_TRUE(pPos != std::string::npos);
  const size_t pEnd = glue.find("\n}\n", pPos);
  TEST_ASSERT_TRUE(pEnd != std::string::npos);
  const std::string pBody = glue.substr(pPos, pEnd - pPos);

  TEST_ASSERT_TRUE_MESSAGE(pBody.find("refreshBle0ACacheNow();") != std::string::npos,
                           "R1 RED: persistIntegrations() must immediately refresh s_cachedBle0A & invalidate s_lastStatusMs");
  TEST_ASSERT_TRUE_MESSAGE(pBody.find("fry_olostep_stop()") != std::string::npos,
                           "R1 RED: persistIntegrations() must call fry_olostep_stop() when Olostep is toggled OFF");
  TEST_ASSERT_TRUE_MESSAGE(glue.find("s_status.readBle0A(s_cachedBle0A);\n  s_lastStatusMs = 0;") != std::string::npos,
                           "R1 RED: refreshBle0ACacheNow() must update s_cachedBle0A and clear s_lastStatusMs");
}

// 3. TouchUIv2 rapid dVPN OFF->ON before 500ms poll must NOT flash stale extVpn_=1 as online,
// and external dVPN changes must sync just like external Olostep changes.
void test_r1_touch_ui_rapid_dvpn_off_on_clears_stale_ext_vpn_and_syncs_external_dvpn() {
  SpyCanvas c(320, 240, true);
  MockStore store;
  MockStatus status;
  IdleTouch touch;
  MockActions actions;
  TouchUIv2 ui;

  ui.begin(c, touch, store, status, actions);
  Ble0AStatus live = makeBle0A(/*vpn=*/1, /*olo=*/0);
  ui.setBle0AStatus(live);
  uint32_t now = 1000;
  ui.tick(now);

  // User toggles dVPN OFF on Miner tab (WireGuard tears down immediately).
  ui.selectTab(HomeTab::Miner);
  ui.requestToggleDvpn(now);
  TEST_ASSERT_FALSE(ui.dvpnEnabled());

  // User rapidly toggles dVPN back ON BEFORE the 500ms status poll arrives.
  // WireGuard has NOT handshaked yet, so Home::Network must show "Reconnecting" (NOT stale "dVPN Online")
  // and Home::Status must show NOT MINING until real vpn=1 telemetry arrives!
  ui.requestToggleDvpn(now + 50);
  TEST_ASSERT_TRUE(ui.dvpnEnabled());

  ui.selectTab(HomeTab::Network);
  c.resetCapture();
  ui.tick(now + 100);
  TEST_ASSERT_TRUE_MESSAGE(c.sawDvpnReconnecting,
                           "R1 RED: rapid OFF->ON must show Reconnecting while WireGuard brings up, not stale Online");
  TEST_ASSERT_FALSE_MESSAGE(c.sawDvpnOnline,
                            "R1 RED: stale extVpn_=1 falsely displayed dVPN Online right after OFF->ON");

  ui.selectTab(HomeTab::Status);
  c.resetCapture();
  ui.tick(now + 150);
  TEST_ASSERT_TRUE_MESSAGE(c.sawNotMining,
                           "R1 RED: rapid OFF->ON before WG handshake must show NOT MINING, not stale MINING");

  // Once WireGuard completes handshake and telemetry reports vpn=1, Home::Status becomes MINING.
  live.up++;
  live.vpn = 1;
  ui.setBle0AStatus(live);
  c.resetCapture();
  ui.tick(now + 650);
  TEST_ASSERT_TRUE(c.sawMining);
  TEST_ASSERT_TRUE(c.dvpnPillActive);

  // External persisted dVPN disable (e.g. NVS/reset) must sync ui.dvpnEnabled() on next poll.
  actions.dvpnPersisted = false;
  live.up++;
  live.vpn = 0;
  ui.setBle0AStatus(live);
  TEST_ASSERT_FALSE_MESSAGE(ui.dvpnEnabled(),
                            "R1 RED: external persisted dVPN change must sync TouchUIv2::dvpnEnabled()");

  // LOW-7: clearNetworkPreserveKey() must sync lastPersistedDvpn_ = a_->getDvpnEnabled().
  std::string uiSrc;
  TEST_ASSERT_TRUE(loadSource("lib/fry_ui/touch_ui_v2.cpp", uiSrc));
  const size_t clrPos = uiSrc.find("void TouchUIv2::clearNetworkPreserveKey(");
  TEST_ASSERT_TRUE(clrPos != std::string::npos);
  const size_t clrEnd = uiSrc.find("\n}\n", clrPos);
  TEST_ASSERT_TRUE(clrEnd != std::string::npos);
  const std::string clrBody = uiSrc.substr(clrPos, clrEnd - clrPos);
  TEST_ASSERT_TRUE_MESSAGE(clrBody.find("lastPersistedDvpn_ = a_->getDvpnEnabled();") != std::string::npos,
                           "LOW-7 RED: clearNetworkPreserveKey() must sync lastPersistedDvpn_ = a_->getDvpnEnabled()");
}

// 4. deriveMode() covers all 4 (dvpn, olostep) states + partial unknown, and TouchUIv2 maintains
// full_clears_delta == 0 in steady state across all 4 states and sizeof(TouchUIv2) <= 2048.
void test_r1_derive_mode_all_four_states_and_zero_steady_state_flicker() {
  struct Case {
    int8_t vpn;
    int8_t olo;
    DisplayMode mode;
    const char* word;
    bool mining;
  };
  const Case cases[] = {
      {0, 0, DisplayMode::Idle, "NOT MINING", false},
      {0, 1, DisplayMode::Mining, "MINING", true},
      {1, 0, DisplayMode::Mining, "MINING", true},
      {1, 1, DisplayMode::Mining, "MINING", true},
      {0, -1, DisplayMode::Idle, "NOT MINING", false},
      {-1, 0, DisplayMode::Idle, "NOT MINING", false},
      {-1, -1, DisplayMode::Mining, "MINING", true},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    Ble0AStatus st = makeBle0A(cases[i].vpn, cases[i].olo);
    const DerivedMode m = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)cases[i].mode, (uint8_t)m.mode);
    TEST_ASSERT_EQUAL_STRING(cases[i].word, m.word);
    TEST_ASSERT_EQUAL(cases[i].mining, m.mining);
  }

  SpyCanvas c(320, 240, true);
  MockStore store;
  MockStatus status;
  IdleTouch touch;
  MockActions actions;
  TouchUIv2 ui;
  ui.begin(c, touch, store, status, actions);

  const int8_t pairs[4][2] = {{1, 0}, {1, 1}, {0, 1}, {0, 0}};
  uint32_t now = 1000;
  for (int k = 0; k < 4; k++) {
    actions.dvpnPersisted = (pairs[k][0] != 0);
    actions.oloPersisted = (pairs[k][1] != 0);
    Ble0AStatus live = makeBle0A(pairs[k][0], pairs[k][1]);
    ui.setBle0AStatus(live);
    ui.tick(now);
    const uint32_t fc0 = ui.fullClearCount();
    for (int t = 0; t < 10; t++) {
      now += 100;
      live.up++;
      live.epochS++;
      ui.setBle0AStatus(live);
      ui.tick(now);
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, ui.fullClearCount() - fc0, "full_clears_delta must remain 0 in steady state");
  }
  TEST_ASSERT_LESS_OR_EQUAL_UINT(2048u, (unsigned)sizeof(TouchUIv2));
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_r1_vpn_wireguard_reinit_and_toggle_lifecycle);
  RUN_TEST(test_r1_ui_glue_immediate_ble0a_cache_sync_and_olostep_stop);
  RUN_TEST(test_r1_touch_ui_rapid_dvpn_off_on_clears_stale_ext_vpn_and_syncs_external_dvpn);
  RUN_TEST(test_r1_derive_mode_all_four_states_and_zero_steady_state_flicker);
  return UNITY_END();
}
