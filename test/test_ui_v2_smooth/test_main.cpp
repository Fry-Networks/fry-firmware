// RED->GREEN regression tests for Track 1: Smooth Anti-Aliased UI V2, dirty-rect partial redraw,
// sizeof(TouchUIv2) <= 2048, all 28 BENCH_FB states, and 0 dead taps across TouchUIv2 controls.
#include <string.h>
#include <unity.h>

#include "../../include/fry_display_hal.h"
#include "../../include/fry_touch_ui.h"
#include "../../lib/fry_ui/display_model.h"
#include "../../lib/fry_ui/display_renderer_v2.h"
#include "../../lib/fry_ui/touch_layout.h"
#include "../../lib/fry_ui/touch_ui_v2.h"
#include "../../lib/fry_ui/ui_widgets.h"
#include "../../src/ui/ui_fb_dump.h"

namespace {

class SmoothSpyCanvas : public fry::disp::Canvas {
 public:
  int16_t w_, h_;
  uint32_t clears = 0;
  uint32_t flushes = 0;
  uint32_t batchesBegun = 0;
  uint32_t batchesEnded = 0;
  uint32_t roundRectFills = 0;
  uint32_t roundRectDraws = 0;
  uint32_t circleFills = 0;
  uint32_t triangleFills = 0;
  uint32_t arcs = 0;
  uint32_t wideLines = 0;
  uint32_t styledTexts = 0;
  uint32_t logoMarks = 0;
  uint32_t logoFulls = 0;

  SmoothSpyCanvas(int16_t w = 320, int16_t h = 240) : w_(w), h_(h) {}

  void resetCounts() {
    clears = flushes = batchesBegun = batchesEnded = 0;
    roundRectFills = roundRectDraws = circleFills = triangleFills = 0;
    arcs = wideLines = styledTexts = logoMarks = logoFulls = 0;
  }

  uint16_t width() const override { return (uint16_t)w_; }
  uint16_t height() const override { return (uint16_t)h_; }
  bool mono() const override { return false; }
  void clear(uint16_t) override { clears++; }
  void fillRect(int16_t, int16_t, int16_t, int16_t, uint16_t) override {}
  void drawPixel(int16_t, int16_t, uint16_t) override {}
  void drawText(int16_t, int16_t, const char*, uint8_t, uint16_t, uint16_t) override {}
  void drawBitmap1(int16_t, int16_t, const uint8_t*, int16_t, int16_t, uint16_t) override {}
  void flush() override { flushes++; }

  bool hasSmooth() const override { return true; }
  void beginBatch() override { batchesBegun++; }
  void endBatch() override { batchesEnded++; }
  void setClip(int16_t, int16_t, int16_t, int16_t) override {}
  void clearClip() override {}
  void fillRoundRect(int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override { roundRectFills++; }
  void drawRoundRect(int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override { roundRectDraws++; }
  void fillCircle(int16_t, int16_t, int16_t, uint16_t) override { circleFills++; }
  void fillTriangle(int16_t, int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override { triangleFills++; }
  void drawArc(int16_t, int16_t, int16_t, int16_t, float, float, uint16_t, uint16_t, bool) override { arcs++; }
  void drawWideLine(int16_t, int16_t, int16_t, int16_t, float, uint16_t) override { wideLines++; }
  void drawStyledText(int16_t, int16_t, const char*, fry::disp::FontRole, uint16_t, uint16_t,
                      fry::disp::TextAlign, int16_t) override {
    styledTexts++;
  }
  int16_t measureStyledText(const char* s, fry::disp::FontRole) const override {
    return s ? (int16_t)(strlen(s) * 7) : 0;
  }
  int16_t styledFontHeight(fry::disp::FontRole) const override { return 12; }
  void drawLogoMark(int16_t, int16_t, int16_t, uint16_t, uint16_t) override { logoMarks++; }
  void drawLogoFull(int16_t, int16_t, uint16_t) override { logoFulls++; }
};

class MockStore : public fry::cfg::Store {
 public:
  fry::cfg::Snapshot snap;
  bool resetCalled = false;
  MockStore() { memset(&snap, 0, sizeof(snap)); }
  bool load(fry::cfg::Snapshot& out) override {
    out = snap;
    return true;
  }
  bool saveWifi(const char* ssid, const char*) override {
    strncpy(snap.ssid, ssid, sizeof(snap.ssid) - 1);
    snap.hasWifi = true;
    snap.hasPass = true;
    snap.provDone = true;
    snap.generation++;
    return true;
  }
  bool saveMinerKey(const char* key) override {
    snap.hasMinerKey = true;
    size_t n = strlen(key);
    if (n >= 4) memcpy(snap.minerKeyLast4, key + n - 4, 4);
    snap.generation++;
    return true;
  }
  bool saveWallet(const char* w) override {
    strncpy(snap.wallet, w, sizeof(snap.wallet) - 1);
    snap.generation++;
    return true;
  }
  bool saveDisplayMode(fry::cfg::DisplayMode, uint8_t) override { return true; }
  bool saveTouchCal(const int16_t[8]) override { return true; }
  bool loadTouchCal(int16_t cal[8]) override {
    memset(cal, 0, 16);
    return false;
  }
  bool factoryReset() override {
    resetCalled = true;
    snap.hasWifi = false;
    snap.hasPass = false;
    snap.provDone = false;
    snap.wallet[0] = 0;
    snap.generation++;
    return true;
  }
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
    st.uptimeS = 3660;
    st.lastHeartbeatOk = true;
    strncpy(st.boardName, "FRY-CYD", sizeof(st.boardName) - 1);
    strncpy(st.fwVersion, "0.4.33", sizeof(st.fwVersion) - 1);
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
  int otaChecks = 0;
  int reboots = 0;
  uint8_t lastBright = 0;
  uint8_t lastRot = 0;
  bool startWifiScan() override { return true; }
  int scanResults(char ssids[][33], int8_t* rssi, bool* secured, int max) override {
    if (max < 1) return 0;
    strncpy(ssids[0], "FRY-Lab", 32);
    ssids[0][32] = 0;
    rssi[0] = -48;
    secured[0] = true;
    return 1;
  }
  void requestConnect() override {}
  void requestOtaCheck() override { otaChecks++; }
  void reboot() override { reboots++; }
  void setBrightness(uint8_t pct) override { lastBright = pct; }
  void setRotation(uint8_t r) override { lastRot = r; }
  uint8_t bootRotation() override { return 1; }
  void applyTouchCal(const int16_t[8]) override {}
};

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

void tapRect(fry::ui::TouchUIv2& ui, ScriptTouch& touch, const fry::ui::Rect& r, uint32_t& now) {
  tapPoint(ui, touch, r.cx(), r.cy(), now);
}

}  // namespace

void test_touch_ui_v2_size_within_2048() {
  TEST_ASSERT_LESS_OR_EQUAL_UINT(2048u, (unsigned)sizeof(fry::ui::TouchUIv2));
}

void test_display_renderer_v2_uses_smooth_primitives_and_batches() {
  static const char* kDispStates[10] = {"live", "setup", "connecting", "error", "ota",
                                        "boot", "pairing", "idle", "retry", "err_key"};
  SmoothSpyCanvas c(320, 240);
  for (int i = 0; i < 10; i++) {
    c.resetCounts();
    TEST_ASSERT_TRUE_MESSAGE(fry_ui_fb::renderV2Display(c, kDispStates[i]), kDispStates[i]);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(c.batchesBegun, c.batchesEnded, kDispStates[i]);
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(0u, c.batchesBegun, kDispStates[i]);
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(0u, c.styledTexts, kDispStates[i]);
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(0u, c.logoMarks + c.logoFulls, kDispStates[i]);
    if (strcmp(kDispStates[i], "boot") != 0) {
      TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(0u, c.arcs, kDispStates[i]);
      TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(0u, c.roundRectFills, kDispStates[i]);
    }
  }
}

void test_dirty_rect_partial_redraw_skips_full_clear() {
  SmoothSpyCanvas c(320, 240);
  MockStore store;
  store.snap.hasWifi = true;
  store.snap.hasMinerKey = true;
  store.snap.provDone = true;
  strncpy(store.snap.ssid, "FRY-Lab", sizeof(store.snap.ssid) - 1);
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;

  fry::ui::TouchUIv2 ui;
  ui.begin(c, touch, store, status, actions);
  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(1u, c.clears);
  const uint32_t arcsAfterFirst = c.arcs;
  const uint32_t flushesAfterFirst = c.flushes;

  // Animation frames on Home::Status must use partial dirty-rect redraw (no full clear!).
  for (int i = 0; i < 4; i++) {
    now += 110;
    TEST_ASSERT_TRUE(ui.tick(now));
  }
  TEST_ASSERT_EQUAL_UINT32(1u, c.clears);
  TEST_ASSERT_GREATER_THAN_UINT32(arcsAfterFirst, c.arcs);
  TEST_ASSERT_GREATER_THAN_UINT32(flushesAfterFirst, c.flushes);
  TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);

  // Hold-to-reset progress bar updates must also partial-redraw without full clear.
  ui.openHoldResetSheet(now);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  const uint32_t clearsOnHoldOpen = c.clears;
  const fry::ui::Rect holdBtn = fry::ui::v2HoldResetBtnRect(320, 240);
  touch.cur = {holdBtn.cx(), holdBtn.cy(), true};
  now += 20;
  ui.tick(now);
  const uint32_t clearsAfterHoldStart = c.clears;
  const uint32_t rrsBefore = c.roundRectFills;
  now += 600;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(clearsAfterHoldStart, c.clears);
  TEST_ASSERT_GREATER_THAN_UINT32(rrsBefore, c.roundRectFills);
  TEST_ASSERT_GREATER_THAN_UINT32(0u, clearsOnHoldOpen);
  touch.cur = {0, 0, false};
}

void test_all_28_bench_fb_states_render_cleanly() {
  static const char* kDisp[10] = {"live", "setup", "connecting", "error", "ota",
                                  "boot", "pairing", "idle", "retry", "err_key"};
  static const char* kTouch[18] = {"welcome",       "home_status", "home_network", "home_miner",
                                   "home_settings", "key",         "wallet",       "olostep",
                                   "reset_hold",    "app_qr",      "wifi_list",    "wifi_ssid",
                                   "wifi_pass",     "earn",        "review",       "connect",
                                   "done",          "calibrate"};
  SmoothSpyCanvas c(320, 240);
  int okCount = 0;
  for (int i = 0; i < 10; i++) {
    c.resetCounts();
    TEST_ASSERT_TRUE_MESSAGE(fry_ui_fb::renderV2Display(c, kDisp[i]), kDisp[i]);
    TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);
    okCount++;
  }
  for (int i = 0; i < 18; i++) {
    c.resetCounts();
    TEST_ASSERT_TRUE_MESSAGE(fry_ui_fb::renderV2Touch(c, kTouch[i]), kTouch[i]);
    TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(0u, c.flushes, kTouch[i]);
    okCount++;
  }
  TEST_ASSERT_EQUAL_INT(28, okCount);
}

void test_touch_v2_zero_dead_taps_and_saver_wake() {
  SmoothSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;

  fry::ui::TouchUIv2 ui;
  ui.begin(c, touch, store, status, actions);
  uint32_t now = 1000;
  ui.tick(now);
  TEST_ASSERT_EQUAL_INT((int)fry::ui::V2Screen::Welcome, (int)ui.v2Screen());

  // Verify Welcome smooth layout has zero heading/card/footer vertical overlap on 320x240
  const fry::ui::Rect screenCard = fry::ui::v2WelcomeScreenRect(320, 240, true);
  const fry::ui::Rect appCard = fry::ui::v2WelcomeAppRect(320, 240, true);
  TEST_ASSERT_GREATER_OR_EQUAL_INT16(58, screenCard.y);  // heading ends at y=53 (33+20)
  TEST_ASSERT_GREATER_OR_EQUAL_INT16(screenCard.y + screenCard.h + 8, appCard.y);
  TEST_ASSERT_LESS_OR_EQUAL_INT16(210, appCard.y + appCard.h);  // footer starts at H-22=218

  // Welcome -> AppQr -> Back -> Welcome
  tapRect(ui, touch, appCard, now);
  TEST_ASSERT_EQUAL_INT((int)fry::ui::V2Screen::AppQr, (int)ui.v2Screen());
  tapRect(ui, touch, fry::ui::backBtn(320, 240), now);
  TEST_ASSERT_EQUAL_INT((int)fry::ui::V2Screen::Welcome, (int)ui.v2Screen());

  // Welcome -> Key -> type -> switch to provisioned Home & verify all 4 tabs + Settings buttons
  tapRect(ui, touch, screenCard, now);
  TEST_ASSERT_EQUAL_INT((int)fry::ui::V2Screen::Key, (int)ui.v2Screen());

  // Provisioned Home tabs & Settings controls
  store.snap.hasWifi = true;
  store.snap.hasMinerKey = true;
  store.snap.provDone = true;
  ui.begin(c, touch, store, status, actions);
  ui.tick(now);
  TEST_ASSERT_EQUAL_INT((int)fry::ui::V2Screen::Home, (int)ui.v2Screen());
  TEST_ASSERT_EQUAL_INT((int)fry::ui::HomeTab::Status, (int)ui.homeTab());

  tapRect(ui, touch, fry::ui::v2TabRect(fry::ui::HomeTab::Network, 320, 240), now);
  TEST_ASSERT_EQUAL_INT((int)fry::ui::HomeTab::Network, (int)ui.homeTab());
  tapRect(ui, touch, fry::ui::v2TabRect(fry::ui::HomeTab::Miner, 320, 240), now);
  TEST_ASSERT_EQUAL_INT((int)fry::ui::HomeTab::Miner, (int)ui.homeTab());
  tapRect(ui, touch, fry::ui::v2TabRect(fry::ui::HomeTab::Settings, 320, 240), now);
  TEST_ASSERT_EQUAL_INT((int)fry::ui::HomeTab::Settings, (int)ui.homeTab());

  // Settings buttons: Dim, Bright, Timeout, SaverNow -> wake tap, Rotate, OTA, Calibrate, ResetHold Cancel
  const uint8_t bright0 = ui.brightnessPct();
  tapRect(ui, touch, fry::ui::v2SettingsDimRect(320, 240), now);
  TEST_ASSERT_LESS_THAN_UINT8(bright0, ui.brightnessPct());
  tapRect(ui, touch, fry::ui::v2SettingsBrightRect(320, 240), now);
  TEST_ASSERT_EQUAL_UINT8(bright0, ui.brightnessPct());

  const uint16_t to0 = ui.saverTimeoutS();
  tapRect(ui, touch, fry::ui::v2SettingsTimeoutRect(320, 240), now);
  TEST_ASSERT_NOT_EQUAL(to0, ui.saverTimeoutS());

  tapRect(ui, touch, fry::ui::v2SettingsSaverNowRect(320, 240), now);
  TEST_ASSERT_TRUE(ui.saverActive());
  // Wake tap anywhere must exit saver without leaving Settings tab
  tapPoint(ui, touch, 160, 120, now);
  TEST_ASSERT_FALSE(ui.saverActive());
  TEST_ASSERT_EQUAL_INT((int)fry::ui::HomeTab::Settings, (int)ui.homeTab());

  const uint8_t rot0 = ui.rotationState();
  tapRect(ui, touch, fry::ui::v2SettingsRotateRect(320, 240), now);
  TEST_ASSERT_NOT_EQUAL(rot0, ui.rotationState());

  tapRect(ui, touch, fry::ui::v2SettingsOtaRect(320, 240), now);
  TEST_ASSERT_EQUAL_INT(1, actions.otaChecks);

  tapRect(ui, touch, fry::ui::v2SettingsResetRect(320, 240), now);
  TEST_ASSERT_EQUAL_INT((int)fry::ui::V2Screen::ResetHold, (int)ui.v2Screen());
  tapRect(ui, touch, fry::ui::v2HoldCancelBtnRect(320, 240), now);
  TEST_ASSERT_EQUAL_INT((int)fry::ui::V2Screen::Home, (int)ui.v2Screen());
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_touch_ui_v2_size_within_2048);
  RUN_TEST(test_display_renderer_v2_uses_smooth_primitives_and_batches);
  RUN_TEST(test_dirty_rect_partial_redraw_skips_full_clear);
  RUN_TEST(test_all_28_bench_fb_states_render_cleanly);
  RUN_TEST(test_touch_v2_zero_dead_taps_and_saver_wake);
  return UNITY_END();
}
