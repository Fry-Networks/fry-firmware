// RED->GREEN regression tests for R1, R2, R3 (ESP32 touchscreen homescreen relay toggles & mining state).
// Proves:
// - R1: Enabling Olostep shows Olostep enabled on Home::Status and persists across 500ms setBle0AStatus polls
//       and production builds (FRY_HAS_OLOSTEP=0).
// - R2: Disabling Fry dVPN shows Fry dVPN disabled on Home::Status & Home::Network, survives 500ms polls,
//       persists across reboot, and gates fry_vpn::setEnabled(false).
// - R3: Disabling BOTH Fry dVPN and Olostep transitions Home::Status to NOT MINING (DisplayMode::Idle),
//       never showing MINING when (dvpn=0, olostep=0), across all 4 (dvpn, olostep) states.
// - Preserves steady-state zero-flicker guarantee (full_clears_delta == 0) and sizeof(TouchUIv2) <= 2048.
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
  const std::string tail = "test/test_ui_r1_r3_homescreen_toggles/test_main.cpp";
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

class ToggleSpyCanvas : public disp::Canvas {
 public:
  int16_t w_, h_;
  bool smooth_;
  uint32_t clears = 0;
  uint32_t regionsBegun = 0;
  uint32_t regionsEnded = 0;
  uint32_t regionOversized = 0;
  bool inRegion = false;

  bool sawMiningWord = false;
  bool sawNotMiningWord = false;
  bool sawDvpnOffPill = false;
  bool sawDvpnOnlinePill = false;

  bool dvpnPillSeen = false;
  bool dvpnPillActive = false;
  bool oloPillSeen = false;
  bool oloPillActive = false;

  ToggleSpyCanvas(int16_t w = 320, int16_t h = 240, bool smooth = true) : w_(w), h_(h), smooth_(smooth) {}

  void resetFrameCapture() {
    sawMiningWord = false;
    sawNotMiningWord = false;
    sawDvpnOffPill = false;
    sawDvpnOnlinePill = false;
    dvpnPillSeen = false;
    dvpnPillActive = false;
    oloPillSeen = false;
    oloPillActive = false;
  }

  uint16_t width() const override { return (uint16_t)w_; }
  uint16_t height() const override { return (uint16_t)h_; }
  bool mono() const override { return false; }
  bool hasSmooth() const override { return smooth_; }

  void clear(uint16_t) override { clears++; }
  void fillRect(int16_t, int16_t, int16_t, int16_t, uint16_t) override {}
  void drawPixel(int16_t, int16_t, uint16_t) override {}
  void drawBitmap1(int16_t, int16_t, const uint8_t*, int16_t, int16_t, uint16_t) override {}
  void flush() override {}

  void beginBatch() override {}
  void endBatch() override {}
  bool beginRegion(int16_t, int16_t, int16_t w, int16_t h, uint16_t) override {
    if (w <= 0 || h <= 0) return false;
    if (w > 128 || h > 128) {
      regionOversized++;
      return false;
    }
    inRegion = true;
    regionsBegun++;
    return true;
  }
  void endRegion() override {
    if (!inRegion) return;
    inRegion = false;
    regionsEnded++;
  }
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

  void recordText(const char* s, uint16_t fg, bool isSmooth) {
    if (!s) return;
    const Pal p = palette(false);
    if (strcmp(s, "MINING") == 0) sawMiningWord = true;
    if (strcmp(s, "NOT MINING") == 0) sawNotMiningWord = true;
    if (strcmp(s, "dVPN Off") == 0 || strstr(s, "dVPN: Off") != nullptr) sawDvpnOffPill = true;
    if (strcmp(s, "dVPN Online") == 0 || strstr(s, "dVPN: Connected") != nullptr) sawDvpnOnlinePill = true;
    if (strcmp(s, "Fry dVPN") == 0) {
      dvpnPillSeen = true;
      dvpnPillActive = isSmooth ? (fg == p.fg) : (fg == p.accent);
    }
    if (strcmp(s, "Olostep") == 0) {
      oloPillSeen = true;
      oloPillActive = isSmooth ? (fg == p.fg) : (fg == p.accent);
    }
  }

  void drawText(int16_t, int16_t, const char* s, uint8_t, uint16_t fg, uint16_t) override {
    recordText(s, fg, false);
  }
  void drawStyledText(int16_t, int16_t, const char* s, disp::FontRole, uint16_t fg, uint16_t, disp::TextAlign,
                      int16_t) override {
    recordText(s, fg, true);
  }
  int16_t measureStyledText(const char* s, disp::FontRole) const override {
    return s ? (int16_t)(strlen(s) * 6) : 0;
  }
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
    strncpy(snap.ssid, "FRY-Lab", sizeof(snap.ssid) - 1);
    memcpy(snap.minerKeyLast4, "ABCD", 4);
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
    strncpy(st.ssid, "FRY-Lab", sizeof(st.ssid) - 1);
    strncpy(st.ip, "192.168.1.42", sizeof(st.ip) - 1);
    st.rssi = -52;
    st.uptimeS = 3600;
    st.lastHeartbeatOk = true;
    strncpy(st.boardName, "FRY-ESP32-2C41AA", sizeof(st.boardName) - 1);
    strncpy(st.fwVersion, "0.4.36", sizeof(st.fwVersion) - 1);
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

class PersistingActions : public Actions {
 public:
  bool dvpnPersisted = true;
  bool oloPersisted = false;
  int setCount = 0;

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
    setCount++;
  }
};

Ble0AStatus makeLiveEsp32Ble0A(int8_t vpn, int8_t olo) {
  Ble0AStatus ble;
  memset(&ble, 0, sizeof(ble));
  ble.boot = false;
  ble.upd = -1;
  ble.s = 3;
  ble.k = true;
  ble.kc = true;
  ble.reg = 200;
  ble.hb = 2;
  ble.vpn = vpn;
  ble.olo = olo;
  ble.rssi = -52;
  ble.hasRssi = true;
  ble.up = 3600;
  ble.relayed = 102400;
  ble.p50 = 38;
  ble.p95 = 92;
  ble.retry = -1;
  ble.epochS = 1733184000ULL;
  strncpy(ble.name, "FRY-ESP32-2C41AA", sizeof(ble.name) - 1);
  strncpy(ble.chip, "ESP32", sizeof(ble.chip) - 1);
  strncpy(ble.fw, "0.4.36", sizeof(ble.fw) - 1);
  strncpy(ble.ota, "valid", sizeof(ble.ota) - 1);
  strncpy(ble.ssid, "FRY-Lab", sizeof(ble.ssid) - 1);
  strncpy(ble.ip, "192.168.1.42", sizeof(ble.ip) - 1);
  return ble;
}

}  // namespace

void setUp() {}
void tearDown() {}

// R1: Enabling Olostep on touchscreen must show Olostep enabled on Home::Status
// AND survive 500ms setBle0AStatus() polls (even if backend telemetry still sends olo=0).
void test_r1_enabling_olostep_shows_enabled_on_homescreen_across_500ms_polls() {
  ToggleSpyCanvas c(320, 240, true);
  MockStore store;
  MockStatus status;
  IdleTouch touch;
  PersistingActions actions;
  TouchUIv2 ui;

  ui.begin(c, touch, store, status, actions);
  Ble0AStatus live = makeLiveEsp32Ble0A(/*vpn=*/1, /*olo=*/0);
  ui.setBle0AStatus(live);

  uint32_t now = 1000;
  ui.tick(now);

  // Switch to Miner tab and enable Olostep via consent flow
  ui.selectTab(HomeTab::Miner);
  now += 50;
  ui.tick(now);
  ui.requestToggleOlostep(now);
  TEST_ASSERT_TRUE(ui.consentModalOpen());
  ui.acceptOlostepConsent(now);
  TEST_ASSERT_TRUE(ui.olostepEnabled());
  TEST_ASSERT_TRUE(actions.oloPersisted);

  // Simulate 500ms ui_glue poll arriving with stale olo=0 (the production FRY_HAS_OLOSTEP=0 case)
  live.up++;
  live.olo = 0;
  ui.setBle0AStatus(live);

  // Return to Home::Status and verify Olostep pill is ACTIVE
  ui.selectTab(HomeTab::Status);
  c.resetFrameCapture();
  now += 50;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_TRUE_MESSAGE(c.sawMiningWord, "R1: Home::Status should show MINING when (dvpn=1, olo=1)");
  TEST_ASSERT_TRUE_MESSAGE(c.dvpnPillSeen && c.dvpnPillActive, "R1: Fry dVPN pill must be active");
  TEST_ASSERT_TRUE_MESSAGE(c.oloPillSeen && c.oloPillActive,
                           "R1: Olostep pill MUST show enabled on Home::Status after opt-in");

  // Another 500ms poll with olo=0 must NOT clobber Olostep back to OFF
  live.up++;
  live.olo = 0;
  ui.setBle0AStatus(live);
  c.resetFrameCapture();
  now += 500;
  ui.tick(now);
  TEST_ASSERT_TRUE_MESSAGE(c.oloPillSeen && c.oloPillActive,
                           "R1: 500ms setBle0AStatus poll must NOT revert Olostep pill to disabled");
}

// R2: Disabling Fry dVPN on touchscreen must show Fry dVPN disabled on Home::Status & Home::Network
// AND survive 500ms setBle0AStatus() polls (even if backend telemetry still sends vpn=1).
void test_r2_disabling_dvpn_shows_disabled_on_homescreen_across_500ms_polls() {
  ToggleSpyCanvas c(320, 240, true);
  MockStore store;
  MockStatus status;
  IdleTouch touch;
  PersistingActions actions;
  TouchUIv2 ui;

  ui.begin(c, touch, store, status, actions);
  Ble0AStatus live = makeLiveEsp32Ble0A(/*vpn=*/1, /*olo=*/0);
  ui.setBle0AStatus(live);

  uint32_t now = 1000;
  ui.tick(now);

  // Enable Olostep first so we stay in Mining when dVPN is disabled -> (dvpn=0, olo=1)
  ui.selectTab(HomeTab::Miner);
  ui.requestToggleOlostep(now);
  ui.acceptOlostepConsent(now);
  TEST_ASSERT_TRUE(ui.olostepEnabled());

  // Now disable Fry dVPN
  ui.requestToggleDvpn(now);
  TEST_ASSERT_FALSE(ui.dvpnEnabled());
  TEST_ASSERT_FALSE(actions.dvpnPersisted);

  // Simulate 500ms ui_glue poll arriving with stale vpn=1
  live.up++;
  live.vpn = 1;
  live.olo = 1;
  ui.setBle0AStatus(live);

  // Return to Home::Status: must show MINING, Fry dVPN INACTIVE, Olostep ACTIVE
  ui.selectTab(HomeTab::Status);
  c.resetFrameCapture();
  now += 50;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_TRUE_MESSAGE(c.sawMiningWord, "R2: Home::Status should still mine with Olostep=1 when dVPN=0");
  TEST_ASSERT_TRUE_MESSAGE(c.dvpnPillSeen, "R2: Fry dVPN pill must be drawn");
  TEST_ASSERT_FALSE_MESSAGE(c.dvpnPillActive, "R2: Fry dVPN pill MUST show disabled on Home::Status");
  TEST_ASSERT_TRUE_MESSAGE(c.oloPillSeen && c.oloPillActive, "R2: Olostep pill must remain active");

  // Home::Network must show "dVPN Off" (never "dVPN Online")
  ui.selectTab(HomeTab::Network);
  c.resetFrameCapture();
  now += 50;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_TRUE_MESSAGE(c.sawDvpnOffPill, "R2: Home::Network must show dVPN Off");
  TEST_ASSERT_FALSE_MESSAGE(c.sawDvpnOnlinePill, "R2: Home::Network must NOT show dVPN Online when disabled");
}

// R3: When BOTH Olostep and Fry dVPN are disabled (0,0), Home::Status MUST show NOT MINING
// (never MINING), surviving 500ms polls on both smooth and legacy renderers.
void test_r3_both_disabled_shows_not_mining_on_homescreen() {
  for (int smoothMode = 0; smoothMode < 2; smoothMode++) {
    ToggleSpyCanvas c(320, 240, smoothMode != 0);
    MockStore store;
    MockStatus status;
    IdleTouch touch;
    PersistingActions actions;
    TouchUIv2 ui;

    ui.begin(c, touch, store, status, actions);
    Ble0AStatus live = makeLiveEsp32Ble0A(/*vpn=*/1, /*olo=*/0);
    ui.setBle0AStatus(live);

    uint32_t now = 1000;
    ui.tick(now);

    // Disable dVPN while Olostep is already OFF -> (0, 0)
    ui.selectTab(HomeTab::Miner);
    ui.requestToggleDvpn(now);
    TEST_ASSERT_FALSE(ui.dvpnEnabled());
    TEST_ASSERT_FALSE(ui.olostepEnabled());

    // Simulate 500ms poll with worst-case stale vpn=1
    live.up++;
    live.vpn = 1;
    live.olo = 0;
    ui.setBle0AStatus(live);

    ui.selectTab(HomeTab::Status);
    c.resetFrameCapture();
    now += 50;
    TEST_ASSERT_TRUE(ui.tick(now));
    TEST_ASSERT_TRUE_MESSAGE(c.sawNotMiningWord, "R3: Home::Status MUST say NOT MINING when both relays are disabled");
    TEST_ASSERT_FALSE_MESSAGE(c.sawMiningWord, "R3: Home::Status MUST NOT say MINING when both relays are disabled");
    TEST_ASSERT_TRUE_MESSAGE(c.dvpnPillSeen && !c.dvpnPillActive,
                             "R3/L2: Both smooth and legacy Idle must show disabled Fry dVPN pill");
    TEST_ASSERT_TRUE_MESSAGE(c.oloPillSeen && !c.oloPillActive,
                             "R3/L2: Both smooth and legacy Idle must show disabled Olostep pill");

    // Re-poll 500ms later with vpn=0, olo=0 and then stale vpn=1 -> must stay NOT MINING
    live.up++;
    live.vpn = 0;
    live.olo = 0;
    ui.setBle0AStatus(live);
    now += 500;
    ui.tick(now);

    live.up++;
    live.vpn = 1;
    live.olo = 0;
    ui.setBle0AStatus(live);
    ui.selectTab(HomeTab::Miner);
    now += 50;
    ui.tick(now);
    ui.selectTab(HomeTab::Status);
    c.resetFrameCapture();
    now += 50;
    ui.tick(now);
    TEST_ASSERT_TRUE_MESSAGE(c.sawNotMiningWord, "R3: Must stay NOT MINING across 500ms polls");
    TEST_ASSERT_FALSE_MESSAGE(c.sawMiningWord, "R3: Must never revert to MINING across 500ms polls");
  }
}

// Matrix test covering ALL 4 (dvpn, olostep) states: (1,0) -> (1,1) -> (0,1) -> (0,0) -> (1,0)
// plus steady-state zero-flicker check (full_clears_delta == 0) in each state.
void test_all_four_dvpn_olostep_states_and_zero_steady_state_flicker() {
  ToggleSpyCanvas c(320, 240, true);
  MockStore store;
  MockStatus status;
  IdleTouch touch;
  PersistingActions actions;
  TouchUIv2 ui;

  ui.begin(c, touch, store, status, actions);
  Ble0AStatus live = makeLiveEsp32Ble0A(/*vpn=*/1, /*olo=*/0);
  ui.setBle0AStatus(live);

  uint32_t now = 1000;
  c.resetFrameCapture();
  ui.tick(now);

  // State (1, 0): MINING, dVPN ON, Olostep OFF
  TEST_ASSERT_TRUE(c.sawMiningWord);
  TEST_ASSERT_FALSE(c.sawNotMiningWord);
  TEST_ASSERT_TRUE(c.dvpnPillSeen && c.dvpnPillActive);
  TEST_ASSERT_TRUE(c.oloPillSeen && !c.oloPillActive);

  // Transition -> (1, 1): enable Olostep
  ui.selectTab(HomeTab::Miner);
  ui.requestToggleOlostep(now);
  ui.acceptOlostepConsent(now);
  ui.selectTab(HomeTab::Status);
  live.up++;
  live.vpn = 1;
  live.olo = 0;  // stale poll
  ui.setBle0AStatus(live);
  c.resetFrameCapture();
  now += 50;
  ui.tick(now);
  TEST_ASSERT_TRUE(c.sawMiningWord);
  TEST_ASSERT_TRUE(c.dvpnPillSeen && c.dvpnPillActive);
  TEST_ASSERT_TRUE(c.oloPillSeen && c.oloPillActive);

  // Steady-state 10 ticks in (1,1) must have full_clears_delta == 0
  uint32_t fc0 = ui.fullClearCount();
  for (int i = 0; i < 10; i++) {
    now += 100;
    if (i % 5 == 0) {
      live.up++;
      ui.setBle0AStatus(live);
    }
    ui.tick(now);
  }
  TEST_ASSERT_EQUAL_UINT32(0u, ui.fullClearCount() - fc0);

  // Transition -> (0, 1): disable dVPN while Olostep stays ON
  ui.selectTab(HomeTab::Miner);
  ui.requestToggleDvpn(now);
  ui.selectTab(HomeTab::Status);
  live.up++;
  live.vpn = 1;  // stale poll
  live.olo = 0;  // stale poll
  ui.setBle0AStatus(live);
  c.resetFrameCapture();
  now += 50;
  ui.tick(now);
  TEST_ASSERT_TRUE(c.sawMiningWord);
  TEST_ASSERT_TRUE(c.dvpnPillSeen && !c.dvpnPillActive);
  TEST_ASSERT_TRUE(c.oloPillSeen && c.oloPillActive);

  // Steady-state 10 ticks in (0,1) must have full_clears_delta == 0
  fc0 = ui.fullClearCount();
  for (int i = 0; i < 10; i++) {
    now += 100;
    if (i % 5 == 0) {
      live.up++;
      ui.setBle0AStatus(live);
    }
    ui.tick(now);
  }
  TEST_ASSERT_EQUAL_UINT32(0u, ui.fullClearCount() - fc0);

  // Transition -> (0, 0): disable Olostep too -> NOT MINING
  ui.selectTab(HomeTab::Miner);
  ui.requestToggleOlostep(now);
  ui.selectTab(HomeTab::Status);
  live.up++;
  live.vpn = 1;  // stale poll
  live.olo = 1;  // stale poll
  ui.setBle0AStatus(live);
  c.resetFrameCapture();
  now += 50;
  ui.tick(now);
  TEST_ASSERT_TRUE(c.sawNotMiningWord);
  TEST_ASSERT_FALSE(c.sawMiningWord);

  // Steady-state 10 ticks in (0,0) must have full_clears_delta == 0
  fc0 = ui.fullClearCount();
  for (int i = 0; i < 10; i++) {
    now += 100;
    if (i % 5 == 0) {
      live.up++;
      ui.setBle0AStatus(live);
    }
    ui.tick(now);
  }
  TEST_ASSERT_EQUAL_UINT32(0u, ui.fullClearCount() - fc0);

  // Transition -> (1, 0): re-enable dVPN -> MINING, dVPN ON, Olostep OFF
  ui.selectTab(HomeTab::Miner);
  ui.requestToggleDvpn(now);
  ui.selectTab(HomeTab::Status);
  live.up++;
  live.vpn = 1;
  live.olo = 0;
  ui.setBle0AStatus(live);
  c.resetFrameCapture();
  now += 50;
  ui.tick(now);
  TEST_ASSERT_TRUE(c.sawMiningWord);
  TEST_ASSERT_FALSE(c.sawNotMiningWord);
  TEST_ASSERT_TRUE(c.dvpnPillSeen && c.dvpnPillActive);
  TEST_ASSERT_TRUE(c.oloPillSeen && !c.oloPillActive);
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
}

// Verify device-layer wiring in ui_glue.cpp & vpn_wireguard.cpp (persists dVPN & Olostep,
// never discards dvpn or olostep on production touchscreen builds).
void test_device_wiring_ui_glue_and_vpn_wireguard_persist_both_toggles() {
  std::string glue, wg;
  TEST_ASSERT_TRUE(loadSource("src/ui/ui_glue.cpp", glue));
  TEST_ASSERT_TRUE(loadSource("src/esp32/vpn_wireguard.cpp", wg));

  // ui_glue.cpp must NOT discard dvpn with `(void)dvpn;` inside setIntegrations
  const size_t setIntPos = glue.find("void setIntegrations(bool dvpn, bool olostep) override");
  TEST_ASSERT_TRUE_MESSAGE(setIntPos != std::string::npos, "setIntegrations missing in ui_glue.cpp");
  const std::string setIntBody = glue.substr(setIntPos, 600);
  TEST_ASSERT_TRUE_MESSAGE(setIntBody.find("(void)dvpn;") == std::string::npos,
                           "R2: ui_glue::setIntegrations must NOT ignore dvpn");
  TEST_ASSERT_TRUE_MESSAGE(setIntBody.find("(void)olostep;") == std::string::npos,
                           "R1: ui_glue::setIntegrations must NOT ignore olostep when FRY_HAS_OLOSTEP=0");
  TEST_ASSERT_TRUE_MESSAGE(
      setIntBody.find("fry_vpn::setEnabled") != std::string::npos ||
          (setIntBody.find("persistIntegrations(dvpn, olostep)") != std::string::npos &&
           glue.find("fry_vpn::setEnabled(dvpn)") != std::string::npos),
      "R2: ui_glue::setIntegrations must propagate dvpn to fry_vpn::setEnabled");

  // ui_glue.cpp must persist & read Olostep opt-in even without FRY_HAS_OLOSTEP=1
  TEST_ASSERT_TRUE_MESSAGE(glue.find("\"fry_olostep\"") != std::string::npos,
                           "R1: ui_glue.cpp must persist Olostep opt-in in fry_olostep NVS namespace");

  // vpn_wireguard.cpp must implement setEnabled / isEnabled and gate isUp() on enabled state
  TEST_ASSERT_TRUE_MESSAGE(wg.find("void setEnabled(bool enabled)") != std::string::npos,
                           "R2: vpn_wireguard.cpp must implement fry_vpn::setEnabled");
  TEST_ASSERT_TRUE_MESSAGE(wg.find("bool isEnabled()") != std::string::npos,
                           "R2: vpn_wireguard.cpp must implement fry_vpn::isEnabled");

  // Regression C1: WireGuard setEnabled() OFF->ON safety:
  // - single relay task guard (s_relayTaskStarted)
  // - setEnabled(false) clears s_initialized = false and guards s_wgCtx.netif != nullptr
  // - setEnabled(true) MUST NOT call esp_wireguard_connect synchronously (let tick() drive bringUp())
  // - relayTaskFn closes active client slots when !s_enabled
  TEST_ASSERT_TRUE_MESSAGE(wg.find("s_relayTaskStarted") != std::string::npos,
                           "C1: vpn_wireguard.cpp must guard relay xTaskCreate with s_relayTaskStarted");
  const size_t setEnPos = wg.find("void setEnabled(bool enabled)");
  TEST_ASSERT_TRUE(setEnPos != std::string::npos);
  const std::string setEnBody = wg.substr(setEnPos, 700);
  TEST_ASSERT_TRUE_MESSAGE(setEnBody.find("s_wgCtx.netif != nullptr") != std::string::npos,
                           "C1: setEnabled(false) must guard s_wgCtx.netif != nullptr before disconnect");
  TEST_ASSERT_TRUE_MESSAGE(setEnBody.find("s_initialized = false;") != std::string::npos,
                           "C1: setEnabled(false) must set s_initialized = false so tick() never derefs NULL netif");
  TEST_ASSERT_TRUE_MESSAGE(setEnBody.find("esp_wireguard_connect") == std::string::npos,
                           "C1: setEnabled(true) must NOT call esp_wireguard_connect synchronously");
  TEST_ASSERT_TRUE_MESSAGE(wg.find("if (!s_enabled || !s_initialized)") != std::string::npos,
                           "C1: relayTaskFn must close active client slots when !s_enabled");

  // Regression H1: physical BOOT button, serial factory_reset, and FRY_HAS_OLOSTEP consent/running wiring
  TEST_ASSERT_TRUE_MESSAGE(glue.find("fry_olostep_optin_changed()") != std::string::npos,
                           "H1: ui_glue::persistIntegrations must invoke fry_olostep_optin_changed()");
  TEST_ASSERT_TRUE_MESSAGE(glue.find("fry_olostep_running()") != std::string::npos,
                           "H1: ui_glue::readBle0A must check fry_olostep_running() under FRY_HAS_OLOSTEP");
  TEST_ASSERT_TRUE_MESSAGE(glue.find("extern \"C\" void fry_ui_on_factory_reset(void)") != std::string::npos,
                           "H1: ui_glue.cpp must define fry_ui_on_factory_reset()");
  const size_t frPos = glue.find("bool factoryReset() override");
  TEST_ASSERT_TRUE(frPos != std::string::npos);
  const std::string frBody = glue.substr(frPos, 220);
  TEST_ASSERT_TRUE_MESSAGE(frBody.find("persistIntegrations") == std::string::npos,
                           "C1: DevStore::factoryReset() must NOT call persistIntegrations / reconnect WireGuard");

  std::string mainCpp, serialCpp;
  TEST_ASSERT_TRUE(loadSource("src/main.cpp", mainCpp));
  TEST_ASSERT_TRUE(loadSource("src/core/serial_commands.cpp", serialCpp));
  TEST_ASSERT_TRUE_MESSAGE(mainCpp.find("fry_ui_on_factory_reset();") != std::string::npos,
                           "H1: main.cpp pollFactoryResetButton must invoke fry_ui_on_factory_reset()");
  TEST_ASSERT_TRUE_MESSAGE(serialCpp.find("fry_ui_on_factory_reset();") != std::string::npos,
                           "H1: serial_commands.cpp cmdFactoryReset must invoke fry_ui_on_factory_reset()");
}

// Regression H1: External BLE opt-in change (e.g. BLE 4652590b on FRY_HAS_OLOSTEP=1) must not
// be permanently masked by TouchUIv2::oloLocal_.
void test_external_ble_olostep_change_syncs_after_local_toggle() {
  ToggleSpyCanvas c(320, 240, true);
  MockStore store;
  MockStatus status;
  IdleTouch touch;
  PersistingActions actions;
  TouchUIv2 ui;

  ui.begin(c, touch, store, status, actions);
  Ble0AStatus live = makeLiveEsp32Ble0A(/*vpn=*/1, /*olo=*/0);
  ui.setBle0AStatus(live);
  ui.tick(1000);

  // User enables Olostep locally via touchscreen
  ui.selectTab(HomeTab::Miner);
  ui.requestToggleOlostep(1050);
  ui.acceptOlostepConsent(1060);
  TEST_ASSERT_TRUE(ui.olostepEnabled());
  TEST_ASSERT_TRUE(actions.oloPersisted);

  // External BLE write revokes Olostep opt-in in NVS & stops relay
  actions.oloPersisted = false;
  live.up++;
  live.olo = 0;
  ui.setBle0AStatus(live);
  TEST_ASSERT_FALSE_MESSAGE(ui.olostepEnabled(),
                            "H1: External BLE opt-in revoke must clear TouchUIv2::olostepEnabled()");

  ui.selectTab(HomeTab::Status);
  c.resetFrameCapture();
  ui.tick(1100);
  TEST_ASSERT_TRUE(c.oloPillSeen && !c.oloPillActive);

  // External BLE write re-enables Olostep opt-in in NVS & starts relay
  actions.oloPersisted = true;
  live.up++;
  live.olo = 1;
  ui.setBle0AStatus(live);
  TEST_ASSERT_TRUE_MESSAGE(ui.olostepEnabled(),
                           "H1: External BLE opt-in enable must set TouchUIv2::olostepEnabled()");
  c.resetFrameCapture();
  ui.tick(1600);
  TEST_ASSERT_TRUE(c.oloPillSeen && c.oloPillActive);
}

void test_boot_hydration_preserves_disabled_dvpn_and_enabled_olostep() {
  // Reboot with persisted (dvpn=0, olostep=1) -> must render dVPN OFF + Olostep ON even if poll reports (1,0)
  {
    ToggleSpyCanvas c(320, 240, true);
    MockStore store;
    MockStatus status;
    IdleTouch touch;
    PersistingActions actions;
    actions.dvpnPersisted = false;
    actions.oloPersisted = true;
    TouchUIv2 ui;
    ui.begin(c, touch, store, status, actions);
    TEST_ASSERT_FALSE(ui.dvpnEnabled());
    TEST_ASSERT_TRUE(ui.olostepEnabled());
    Ble0AStatus live = makeLiveEsp32Ble0A(/*vpn=*/1, /*olo=*/0);
    ui.setBle0AStatus(live);
    c.resetFrameCapture();
    ui.tick(1000);
    TEST_ASSERT_TRUE(c.sawMiningWord);
    TEST_ASSERT_TRUE(c.dvpnPillSeen && !c.dvpnPillActive);
    TEST_ASSERT_TRUE(c.oloPillSeen && c.oloPillActive);
  }
  // Reboot with persisted (dvpn=0, olostep=0) -> must render NOT MINING even if poll reports (1,0)
  {
    ToggleSpyCanvas c(320, 240, true);
    MockStore store;
    MockStatus status;
    IdleTouch touch;
    PersistingActions actions;
    actions.dvpnPersisted = false;
    actions.oloPersisted = false;
    TouchUIv2 ui;
    ui.begin(c, touch, store, status, actions);
    TEST_ASSERT_FALSE(ui.dvpnEnabled());
    TEST_ASSERT_FALSE(ui.olostepEnabled());
    Ble0AStatus live = makeLiveEsp32Ble0A(/*vpn=*/1, /*olo=*/0);
    ui.setBle0AStatus(live);
    c.resetFrameCapture();
    ui.tick(1000);
    TEST_ASSERT_TRUE(c.sawNotMiningWord);
    TEST_ASSERT_FALSE(c.sawMiningWord);
  }
}

void test_touch_ui_v2_size_still_within_2048() {
  TEST_ASSERT_LESS_OR_EQUAL_UINT(2048u, (unsigned)sizeof(TouchUIv2));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_r1_enabling_olostep_shows_enabled_on_homescreen_across_500ms_polls);
  RUN_TEST(test_r2_disabling_dvpn_shows_disabled_on_homescreen_across_500ms_polls);
  RUN_TEST(test_r3_both_disabled_shows_not_mining_on_homescreen);
  RUN_TEST(test_all_four_dvpn_olostep_states_and_zero_steady_state_flicker);
  RUN_TEST(test_device_wiring_ui_glue_and_vpn_wireguard_persist_both_toggles);
  RUN_TEST(test_external_ble_olostep_change_syncs_after_local_toggle);
  RUN_TEST(test_boot_hydration_preserves_disabled_dvpn_and_enabled_olostep);
  RUN_TEST(test_touch_ui_v2_size_still_within_2048);
  return UNITY_END();
}
