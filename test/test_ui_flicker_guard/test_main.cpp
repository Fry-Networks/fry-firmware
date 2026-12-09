// RED->GREEN regression tests for Track 1: ESP32 CYD Touchscreen Rapid Flicker Fix.
// Verifies:
// - 10s steady-state Home::Status and Saver zero full-screen clears / zero full-screen fills
// - Balanced <= 128x128 beginRegion/endRegion calls for both hex core and live telemetry
// - Simultaneous kDirtyCore | kDirtyTelemetry collision zero-clear guard (+ Home::Network telemetry)
// - Non-interactive touch press/release zero-clear guard
// - Screensaver wake-tap (kDirtyAll) & hold-to-reset early release cancel (kDirtyHoldBar)
// - Genuine mode/tab transitions still clear cleanly; Idle/Retry/Updating numeric ticks do not clear
// - Header telemetry fixed-width clear box never clips st.name on shrinking RSSI (-100 dBm -> -52 dBm)
// - sizeof(TouchUIv2) <= 2048
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "../../include/fry_display_hal.h"
#include "../../include/fry_touch_ui.h"
#include "../../lib/fry_ui/display_model.h"
#include "../../lib/fry_ui/display_renderer_v2.h"
#include "../../lib/fry_ui/touch_layout.h"
#include "../../lib/fry_ui/touch_ui_v2.h"
#include "../../lib/fry_ui/ui_widgets.h"

namespace {

class FlickerSpyCanvas : public fry::disp::Canvas {
 public:
  int16_t w_, h_;
  uint32_t clears = 0;
  uint32_t fullFills = 0;
  uint32_t flushes = 0;
  uint32_t batchesBegun = 0;
  uint32_t batchesEnded = 0;
  uint32_t regionsBegun = 0;
  uint32_t regionsEnded = 0;
  uint32_t coreRegions = 0;
  uint32_t telemetryRegions = 0;
  uint32_t regionOversized = 0;
  uint32_t arcs = 0;
  uint32_t styledTexts = 0;

  bool inRegion = false;
  int16_t curRegX = 0, curRegY = 0, curRegW = 0, curRegH = 0;
  bool curRegSawCore = false;
  bool curRegSawTelemetry = false;

  // Header geometry tracking for st.name vs telemetry clear box overlap proof
  int16_t lastNameRightX = -1;
  int16_t lastHdrRegX = 32767;
  int16_t lastHdrRegW = 0;
  bool sawHoldResetPrompt = false;
  bool sawDbm52InRegion = false;

  FlickerSpyCanvas(int16_t w = 320, int16_t h = 240) : w_(w), h_(h) {}

  void resetRegionStats() {
    coreRegions = 0;
    telemetryRegions = 0;
    regionOversized = 0;
  }

  uint16_t width() const override { return (uint16_t)w_; }
  uint16_t height() const override { return (uint16_t)h_; }
  bool mono() const override { return false; }

  void clear(uint16_t) override { clears++; }

  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t) override {
    if (!inRegion && x <= 0 && y <= 0 && w >= w_ && h >= (int16_t)(h_ - 40)) {
      fullFills++;
    }
  }

  void drawPixel(int16_t, int16_t, uint16_t) override {}
  void drawText(int16_t, int16_t, const char*, uint8_t, uint16_t, uint16_t) override {}
  void drawBitmap1(int16_t, int16_t, const uint8_t*, int16_t, int16_t, uint16_t) override {}
  void flush() override { flushes++; }

  bool hasSmooth() const override { return true; }
  void beginBatch() override { batchesBegun++; }
  void endBatch() override { batchesEnded++; }

  bool beginRegion(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t) override {
    if (w <= 0 || h <= 0) return false;
    if (w > 128 || h > 128) {
      regionOversized++;
      return false;
    }
    inRegion = true;
    curRegX = x;
    curRegY = y;
    curRegW = w;
    curRegH = h;
    curRegSawCore = false;
    curRegSawTelemetry = false;
    regionsBegun++;
    if (y <= 4 && x > w_ / 2) {
      if (x < lastHdrRegX) lastHdrRegX = x;
      if (w > lastHdrRegW) lastHdrRegW = w;
    }
    return true;
  }

  void endRegion() override {
    if (!inRegion) return;
    inRegion = false;
    regionsEnded++;
    if (curRegSawCore) coreRegions++;
    else if (curRegSawTelemetry) telemetryRegions++;
  }

  void setClip(int16_t, int16_t, int16_t, int16_t) override {}
  void clearClip() override {}
  void fillRoundRect(int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override {
    if (inRegion) curRegSawTelemetry = true;
  }
  void drawRoundRect(int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override {}
  void fillCircle(int16_t, int16_t, int16_t, uint16_t) override {}
  void fillTriangle(int16_t, int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override {
    if (inRegion) curRegSawCore = true;
  }
  void drawArc(int16_t, int16_t, int16_t, int16_t, float, float, uint16_t, uint16_t, bool) override {
    arcs++;
    if (inRegion) curRegSawCore = true;
  }
  void drawWideLine(int16_t, int16_t, int16_t, int16_t, float, uint16_t) override {}

  void drawStyledText(int16_t x, int16_t y, const char* s, fry::disp::FontRole role, uint16_t, uint16_t,
                      fry::disp::TextAlign align, int16_t) override {
    styledTexts++;
    if (inRegion) curRegSawTelemetry = true;
    if (!s) return;
    if (strstr(s, "Hold 3s to reset")) sawHoldResetPrompt = true;
    if (inRegion && strstr(s, "-52 dBm")) sawDbm52InRegion = true;
    if (!inRegion && y <= 10 && strstr(s, "FRY-ESP32") && align == fry::disp::TextAlign::Left) {
      const int16_t endX = (int16_t)(x + measureStyledText(s, role));
      if (endX > lastNameRightX) lastNameRightX = endX;
    }
  }

  int16_t measureStyledText(const char* s, fry::disp::FontRole) const override {
    return s ? (int16_t)(strlen(s) * 7) : 0;
  }
  int16_t styledFontHeight(fry::disp::FontRole) const override { return 12; }
  void drawLogoMark(int16_t, int16_t, int16_t, uint16_t, uint16_t) override {}
  void drawLogoFull(int16_t, int16_t, uint16_t) override {}
};

class MockStore : public fry::cfg::Store {
 public:
  fry::cfg::Snapshot snap;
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
  bool load(fry::cfg::Snapshot& out) override {
    out = snap;
    return true;
  }
  bool saveWifi(const char*, const char*) override { return true; }
  bool saveMinerKey(const char*) override { return true; }
  bool saveWallet(const char*) override { return true; }
  bool saveDisplayMode(fry::cfg::DisplayMode, uint8_t) override { return true; }
  bool saveTouchCal(const int16_t[8]) override { return true; }
  bool loadTouchCal(int16_t cal[8]) override {
    memset(cal, 0, 16);
    return false;
  }
  bool factoryReset() override { return true; }
};

class MockStatus : public fry::ui::StatusSource {
 public:
  fry::ui::MinerStatus st;
  MockStatus() {
    memset(&st, 0, sizeof(st));
    st.state = fry::ui::MinerState::Mining;
    strncpy(st.ssid, "FRY-Lab", sizeof(st.ssid) - 1);
    strncpy(st.ip, "192.168.1.42", sizeof(st.ip) - 1);
    st.rssi = -52;
    st.uptimeS = 3600;
    st.lastHeartbeatOk = true;
    strncpy(st.boardName, "FRY-ESP32-2C41AA", sizeof(st.boardName) - 1);
    strncpy(st.fwVersion, "0.4.35", sizeof(st.fwVersion) - 1);
  }
  void read(fry::ui::MinerStatus& out) override { out = st; }
};

class ScriptTouch : public fry::ui::TouchHal {
 public:
  fry::ui::TouchPoint cur = {0, 0, false};
  bool read(fry::ui::TouchPoint& out) override {
    out = cur;
    return true;
  }
};

class MockActions : public fry::ui::Actions {
 public:
  bool startWifiScan() override { return true; }
  int scanResults(char[][33], int8_t*, bool*, int) override { return 0; }
  void requestConnect() override {}
  void requestOtaCheck() override {}
  void reboot() override {}
  void setBrightness(uint8_t) override {}
  void setRotation(uint8_t) override {}
  uint8_t bootRotation() override { return 1; }
  void applyTouchCal(const int16_t[8]) override {}
};

fry::ui::Ble0AStatus makeMiningBle0A() {
  fry::ui::Ble0AStatus ble;
  memset(&ble, 0, sizeof(ble));
  ble.boot = false;
  ble.upd = -1;
  ble.s = 3;
  ble.k = true;
  ble.kc = true;
  ble.reg = 200;
  ble.hb = 2;
  ble.vpn = 1;
  ble.olo = 1;
  ble.rssi = -52;
  ble.hasRssi = true;
  ble.up = 3600;
  ble.relayed = 1240000;
  ble.p50 = 38;
  ble.p95 = 92;
  ble.retry = -1;
  ble.retryOf = 0;
  ble.epochS = 1733184000ULL;
  strncpy(ble.name, "FRY-ESP32-2C41AA", sizeof(ble.name) - 1);
  strncpy(ble.chip, "ESP32", sizeof(ble.chip) - 1);
  strncpy(ble.fw, "0.4.35", sizeof(ble.fw) - 1);
  strncpy(ble.ota, "valid", sizeof(ble.ota) - 1);
  strncpy(ble.ssid, "FRY-Lab", sizeof(ble.ssid) - 1);
  strncpy(ble.ip, "192.168.1.42", sizeof(ble.ip) - 1);
  strncpy(ble.updTo, "0.4.36", sizeof(ble.updTo) - 1);
  return ble;
}

void tapPoint(fry::ui::TouchUIv2& ui, ScriptTouch& touch, int16_t x, int16_t y, uint32_t& now) {
  touch.cur = {x, y, true};
  now += 20;
  ui.tick(now);
  touch.cur = {0, 0, false};
  now += 20;
  ui.tick(now);
  now += 20;
  ui.tick(now);
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_steady_state_10s_home_status_zero_clear_and_regions() {
  FlickerSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeMiningBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(1u, c.clears);
  TEST_ASSERT_EQUAL_UINT32(1u, c.fullFills);
  TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);
  c.resetRegionStats();

  static const int8_t kRssis[4] = {-52, -100, -54, -51};
  for (int i = 1; i <= 100; i++) {
    now += 100;
    if (i % 10 == 0) {
      ble.up++;
      ble.epochS++;
      ble.hb++;
      status.st.uptimeS++;
      status.st.state = (ble.hb <= 3) ? fry::ui::MinerState::HeartbeatOk : fry::ui::MinerState::Mining;
    }
    if (i % 5 == 0) {
      const int8_t r = kRssis[(i / 5) % 4];
      ble.rssi = r;
      status.st.rssi = r;
      ble.p50 = (uint16_t)(38 + ((i / 5) % 4));
      ble.relayed += 4096u;
      ui.setBle0AStatus(ble);
    }
    ui.tick(now);
  }

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(1u, c.clears, "Home::Status steady-state 10s must perform 0 extra full clears");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(1u, c.fullFills, "Home::Status steady-state 10s must perform 0 extra full fills");
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(90u, c.coreRegions);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(10u, c.telemetryRegions);
  TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);
}

void test_steady_state_10s_saver_zero_clear_and_regions() {
  FlickerSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeMiningBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  ui.triggerSaverNow();
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_TRUE(ui.saverActive());

  const uint32_t clears0 = c.clears;
  const uint32_t fullFills0 = c.fullFills;
  c.resetRegionStats();

  static const int8_t kRssis[4] = {-52, -54, -51, -100};
  for (int i = 1; i <= 100; i++) {
    now += 100;
    if (i % 10 == 0) {
      ble.up++;
      ble.epochS++;
      ble.hb++;
      status.st.uptimeS++;
    }
    if (i % 5 == 0) {
      ble.rssi = kRssis[(i / 5) % 4];
      status.st.rssi = ble.rssi;
      ui.setBle0AStatus(ble);
    }
    ui.tick(now);
  }

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(clears0, c.clears, "Saver steady-state 10s must perform 0 extra full clears");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(fullFills0, c.fullFills, "Saver steady-state 10s must perform 0 extra full-screen fills");
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(90u, c.coreRegions);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(10u, c.telemetryRegions);
  TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);
}

void test_simultaneous_core_and_telemetry_collision_zero_clear() {
  FlickerSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeMiningBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  const uint32_t clearsBefore = c.clears;
  const uint32_t fullFillsBefore = c.fullFills;
  c.resetRegionStats();

  // Advance by 1000ms so kFrameMs (kDirtyCore) AND kPollMs + setBle0AStatus (kDirtyTelemetry) collide in one tick!
  ble.up++;
  ble.epochS++;
  ble.rssi = -60;
  status.st.uptimeS++;
  status.st.rssi = -60;
  ui.setBle0AStatus(ble);
  now += 1000;
  TEST_ASSERT_TRUE(ui.tick(now));

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(clearsBefore, c.clears, "kDirtyCore|kDirtyTelemetry collision must NOT fall back to clear()");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(fullFillsBefore, c.fullFills, "kDirtyCore|kDirtyTelemetry collision must NOT full-fill");
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1u, c.coreRegions);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1u, c.telemetryRegions);
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);

  // Also verify Home::Network live telemetry updates (relayed, p50, rssi) use bounded regions with 0 clears!
  ui.selectTab(fry::ui::HomeTab::Network);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  const uint32_t netClears = c.clears;
  const uint32_t netFullFills = c.fullFills;
  c.resetRegionStats();

  ble.relayed += 65536u;
  ble.p50 = 44;
  ble.rssi = -58;
  status.st.rssi = -58;
  ui.setBle0AStatus(ble);
  now += 1000;
  TEST_ASSERT_TRUE(ui.tick(now));

  TEST_ASSERT_EQUAL_UINT32(netClears, c.clears);
  TEST_ASSERT_EQUAL_UINT32(netFullFills, c.fullFills);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1u, c.telemetryRegions);
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
}

void test_non_interactive_touch_press_release_zero_clear() {
  FlickerSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeMiningBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  const uint32_t clearsBefore = c.clears;
  const uint32_t fullFillsBefore = c.fullFills;

  // Press and release on empty body of Home::Status (non-interactive area, above bottom tab bar)
  tapPoint(ui, touch, 160, 100, now);

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(clearsBefore, c.clears, "Non-interactive touch on Home::Status must NOT clear");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(fullFillsBefore, c.fullFills, "Non-interactive touch on Home::Status must NOT full-fill");
  TEST_ASSERT_EQUAL_INT((int)fry::ui::HomeTab::Status, (int)ui.homeTab());

  // Tapping an actual bottom tab (Settings) must still transition and clear cleanly
  const fry::ui::Rect tabR = fry::ui::v2TabRect(fry::ui::HomeTab::Settings, 320, 240);
  tapPoint(ui, touch, tabR.cx(), tabR.cy(), now);
  TEST_ASSERT_EQUAL_INT((int)fry::ui::HomeTab::Settings, (int)ui.homeTab());
  TEST_ASSERT_GREATER_THAN_UINT32(clearsBefore, c.clears);
}

void test_saver_wake_and_hold_reset_cancel_dirtying() {
  FlickerSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeMiningBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  ui.tick(now);

  // 1. Screensaver wake: press does not clear; release wakes and marks kDirtyAll
  ui.triggerSaverNow();
  now += 20;
  ui.tick(now);
  TEST_ASSERT_TRUE(ui.saverActive());
  const uint32_t saverClears = c.clears;

  touch.cur = {160, 120, true};
  now += 20;
  ui.tick(now);
  TEST_ASSERT_TRUE(ui.saverActive());
  TEST_ASSERT_EQUAL_UINT32(saverClears, c.clears);

  touch.cur = {0, 0, false};
  now += 20;
  ui.tick(now);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_FALSE(ui.saverActive());
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(saverClears + 1u, c.clears, "Saver wake tap must redraw Home cleanly via kDirtyAll");

  // 2. Hold-to-reset early release cancel: must mark kDirtyHoldBar (0 full clears, redraws back to 0% prompt)
  ui.openHoldResetSheet(now);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_INT((int)fry::ui::V2Screen::ResetHold, (int)ui.v2Screen());
  const uint32_t holdClears = c.clears;

  const fry::ui::Rect holdBtn = fry::ui::v2HoldResetBtnRect(320, 240);
  touch.cur = {holdBtn.cx(), holdBtn.cy(), true};
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_TRUE(ui.holdResetState().holding);
  TEST_ASSERT_EQUAL_UINT32(holdClears, c.clears);

  now += 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_GREATER_OR_EQUAL_UINT8(30u, ui.holdResetState().progressPct);
  TEST_ASSERT_EQUAL_UINT32(holdClears, c.clears);

  c.sawHoldResetPrompt = false;
  touch.cur = {0, 0, false};
  now += 20;
  ui.tick(now);
  now += 20;
  TEST_ASSERT_TRUE_MESSAGE(ui.tick(now), "Hold-to-reset release cancel must redraw hold bar immediately");
  TEST_ASSERT_FALSE(ui.holdResetState().holding);
  TEST_ASSERT_EQUAL_UINT8(0u, ui.holdResetState().progressPct);
  TEST_ASSERT_TRUE_MESSAGE(c.sawHoldResetPrompt, "Hold-to-reset cancel must redraw 'Hold 3s to reset' prompt");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(holdClears, c.clears, "Hold-to-reset cancel must use kDirtyHoldBar, not full clear");
}

void test_genuine_mode_and_tab_transitions_clear_cleanly() {
  FlickerSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeMiningBle0A();
  ble.s = 2;  // Connecting
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  uint32_t expectedClears = c.clears;

  // Connecting -> Mining (genuine mode transition => MUST clear)
  ble.s = 3;
  ble.vpn = 1;
  ui.setBle0AStatus(ble);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(++expectedClears, c.clears);

  // Mining -> Idle (vpn/olo drop => MUST clear)
  ble.vpn = 0;
  ble.olo = 0;
  ui.setBle0AStatus(ble);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(++expectedClears, c.clears);

  // Idle hb tick => telemetry only (0 clears)
  ble.hb = 15;
  ui.setBle0AStatus(ble);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(expectedClears, c.clears);

  // Idle -> Retry (mode change => MUST clear)
  ble.s = 4;
  ble.d = 13;
  ble.retry = 42;
  ble.retryOf = 60;
  ui.setBle0AStatus(ble);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(++expectedClears, c.clears);

  // Retry countdown tick => telemetry only (0 clears)
  ble.retry = 41;
  ui.setBle0AStatus(ble);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(expectedClears, c.clears);

  // Retry -> Updating (upd -1 -> 10 => MUST clear)
  ble.upd = 10;
  ui.setBle0AStatus(ble);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(++expectedClears, c.clears);

  // Updating % progress tick (10 -> 35) => telemetry only (0 clears)
  ble.upd = 35;
  ui.setBle0AStatus(ble);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(expectedClears, c.clears);

  // Updating -> Mining (upd 35 -> -1, s=3, vpn=1 => MUST clear)
  ble.upd = -1;
  ble.s = 3;
  ble.d = 0;
  ble.retry = -1;
  ble.vpn = 1;
  ui.setBle0AStatus(ble);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(++expectedClears, c.clears);
}

void test_header_telemetry_box_never_clips_name_and_clears_shrinking_rssi() {
  FlickerSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeMiningBle0A();
  strncpy(ble.name, "FRY-ESP32-2C41AA-LONG", sizeof(ble.name) - 1);
  ble.rssi = -100;
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_GREATER_THAN_INT16(0, c.lastNameRightX);

  // Shrink RSSI string from "-100 dBm" to "-52 dBm"
  ble.rssi = -52;
  ui.setBle0AStatus(ble);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));

  TEST_ASSERT_EQUAL_UINT32(1u, c.clears);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_TRUE_MESSAGE(c.sawDbm52InRegion, "Header telemetry region must repaint '-52 dBm'");
  TEST_ASSERT_LESS_OR_EQUAL_INT16_MESSAGE(c.lastHdrRegX, c.lastNameRightX,
                                          "st.name must stay cleanly left of fixed header telemetry clear box");
  TEST_ASSERT_GREATER_OR_EQUAL_INT16(60, c.lastHdrRegW);
  TEST_ASSERT_LESS_OR_EQUAL_INT16(84, c.lastHdrRegW);
}

void test_touch_ui_v2_size_within_2048() {
  TEST_ASSERT_LESS_OR_EQUAL_UINT(2048u, (unsigned)sizeof(fry::ui::TouchUIv2));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_steady_state_10s_home_status_zero_clear_and_regions);
  RUN_TEST(test_steady_state_10s_saver_zero_clear_and_regions);
  RUN_TEST(test_simultaneous_core_and_telemetry_collision_zero_clear);
  RUN_TEST(test_non_interactive_touch_press_release_zero_clear);
  RUN_TEST(test_saver_wake_and_hold_reset_cancel_dirtying);
  RUN_TEST(test_genuine_mode_and_tab_transitions_clear_cleanly);
  RUN_TEST(test_header_telemetry_box_never_clips_name_and_clears_shrinking_rssi);
  RUN_TEST(test_touch_ui_v2_size_within_2048);
  return UNITY_END();
}
