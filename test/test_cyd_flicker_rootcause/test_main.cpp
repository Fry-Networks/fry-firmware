// RED->GREEN regression tests for R38 (Empirical Delayed-Onset CYD Touchscreen Flicker Root Cause)
// and R27 (Preferences.cpp:464 getString(): not enough space in value: 8 < 16).
//
// Proves:
// 1. Delayed non-structural flaps on Home::Status (kc, olo/vpn within Mining, WG1 403 retry backoff
//    while s==3, DHCP IP change, 60s OTA confirm ota="valid", SSID while Mining, lastHeartbeatOk)
//    produce 0 full-screen clears and 0 unbuffered direct-LCD fills.
// 2. VPN & IP flaps on Home::Network produce 0 full-screen clears and 0 unbuffered fills.
// 3. 60s idle transition into Saver + 30+ Saver ticks under live WG1/VPN/retry/heartbeat/IP/OTA
//    flaps produce 0 full-screen clears after initial Saver entry and 0 unbuffered direct-LCD wipes.
// 4. Tier 2b horizontal strip sprite (128x64) tiles core & telemetry regions cleanly with 0
//    unbuffered direct-LCD fallbacks and 0 oversized beginRegion calls.
// 5. R27 readWifiCreds(ssid, ssidLen, nullptr, 0) never calls store.getString("pass", ...) and
//    incurs 0 truncation errors against a strict ESP-IDF Preferences mock.
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "../../include/fry_display_hal.h"
#include "../../include/fry_touch_ui.h"
#include "../../lib/fry_core/wifi_config_read.h"
#include "../../lib/fry_ui/display_model.h"
#include "../../lib/fry_ui/display_renderer_v2.h"
#include "../../lib/fry_ui/touch_layout.h"
#include "../../lib/fry_ui/touch_ui_v2.h"
#include "../../lib/fry_ui/ui_widgets.h"

namespace {

class RootCauseSpyCanvas : public fry::disp::Canvas {
 public:
  int16_t w_, h_;
  int16_t capW_, capH_;

  uint32_t clears = 0;
  uint32_t unbufferedFills = 0;
  uint32_t fullFills = 0;
  uint32_t batchesBegun = 0;
  uint32_t batchesEnded = 0;
  uint32_t regionsBegun = 0;
  uint32_t regionsEnded = 0;
  uint32_t regionOversized = 0;
  uint32_t spriteFallbacks = 0;
  uint32_t flushes = 0;
  bool inRegion = false;

  RootCauseSpyCanvas(int16_t w = 320, int16_t h = 240, int16_t capW = 128, int16_t capH = 128)
      : w_(w), h_(h), capW_(capW), capH_(capH) {}

  uint16_t width() const override { return (uint16_t)w_; }
  uint16_t height() const override { return (uint16_t)h_; }
  bool mono() const override { return false; }
  bool hasSmooth() const override { return true; }

  int16_t maxRegionW() const { return capW_; }
  int16_t maxRegionH() const { return capH_; }
  uint32_t spriteFallbackCount() const { return spriteFallbacks; }

  void clear(uint16_t) override { clears++; }

  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t) override {
    if (!inRegion) {
      unbufferedFills++;
      if (x <= 0 && y <= 0 && w >= w_ && h >= (int16_t)(h_ - 40)) {
        fullFills++;
      }
    }
  }

  void drawPixel(int16_t, int16_t, uint16_t) override {}
  void drawText(int16_t, int16_t, const char*, uint8_t, uint16_t, uint16_t) override {}
  void drawBitmap1(int16_t, int16_t, const uint8_t*, int16_t, int16_t, uint16_t) override {}
  void flush() override { flushes++; }

  void beginBatch() override { batchesBegun++; }
  void endBatch() override { batchesEnded++; }

  bool beginRegion(int16_t, int16_t, int16_t w, int16_t h, uint16_t) override {
    if (w <= 0 || h <= 0) {
      spriteFallbacks++;
      return false;
    }
    if (w > capW_ || h > capH_) {
      regionOversized++;
      spriteFallbacks++;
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
  void drawStyledText(int16_t, int16_t, const char*, fry::disp::FontRole, uint16_t, uint16_t, fry::disp::TextAlign,
                      int16_t) override {}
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
    memcpy(snap.minerKeyLast4, "1Lss", 4);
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
    strncpy(st.ip, "192.168.5.2", sizeof(st.ip) - 1);
    st.rssi = -33;
    st.uptimeS = 30;
    st.lastHeartbeatOk = false;
    strncpy(st.boardName, "FRY-ESP32-4FEBF0", sizeof(st.boardName) - 1);
    strncpy(st.fwVersion, "0.4.35", sizeof(st.fwVersion) - 1);
    memcpy(st.minerKeyLast4, "1Lss", 4);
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

fry::ui::Ble0AStatus makeLiveCydBle0A() {
  fry::ui::Ble0AStatus ble;
  memset(&ble, 0, sizeof(ble));
  ble.boot = false;
  ble.upd = -1;
  ble.s = 3;
  ble.k = true;
  ble.kc = false;
  ble.reg = 200;
  ble.hb = 2;
  ble.vpn = 1;
  ble.olo = 1;
  ble.rssi = -33;
  ble.hasRssi = true;
  ble.up = 30;
  ble.relayed = 0;
  ble.p50 = 42;
  ble.p95 = 95;
  ble.retry = -1;
  ble.retryOf = 0;
  ble.epochS = 1733184000ULL;
  strncpy(ble.name, "FRY-ESP32-4FEBF0", sizeof(ble.name) - 1);
  strncpy(ble.chip, "ESP32", sizeof(ble.chip) - 1);
  strncpy(ble.fw, "0.4.35", sizeof(ble.fw) - 1);
  strncpy(ble.ota, "pending", sizeof(ble.ota) - 1);
  strncpy(ble.ssid, "FRY-Lab", sizeof(ble.ssid) - 1);
  strncpy(ble.ip, "192.168.5.2", sizeof(ble.ip) - 1);
  strncpy(ble.updTo, "0.4.36", sizeof(ble.updTo) - 1);
  return ble;
}

// Strict mock modeling ESP-IDF Preferences::getString(key, buf, maxLen) (Preferences.cpp:464):
// logs truncation error if maxLen < storedLen + 1 OR if called with buf==nullptr / maxLen==0.
class StrictPrefsMock {
 public:
  const char* storedSsid = "FRY-Lab-2G";
  const char* storedPass = "SuperSecret15Ch";  // 15 chars -> needs 16 bytes (reproduces 8 < 16!)
  uint32_t ssidCalls = 0;
  uint32_t passCalls = 0;
  uint32_t truncationErrors = 0;
  uint32_t nullBufErrors = 0;

  bool isKey(const char* key) const {
    return (strcmp(key, "ssid") == 0 && storedSsid != nullptr) ||
           (strcmp(key, "pass") == 0 && storedPass != nullptr);
  }

  size_t getString(const char* key, char* value, size_t maxLen) {
    const char* src = nullptr;
    if (strcmp(key, "ssid") == 0) {
      ssidCalls++;
      src = storedSsid;
    } else if (strcmp(key, "pass") == 0) {
      passCalls++;
      src = storedPass;
    } else {
      return 0;
    }
    if (!value || maxLen == 0) {
      nullBufErrors++;
      return 0;
    }
    const size_t needed = strlen(src) + 1;
    if (maxLen < needed) {
      truncationErrors++;
      value[0] = '\0';
      return 0;
    }
    memcpy(value, src, needed);
    return needed - 1;
  }
};

}  // namespace

void setUp() {}
void tearDown() {}

void test_r38_home_status_non_structural_flaps_zero_full_clear() {
  RootCauseSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeLiveCydBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  const uint32_t fc0 = ui.fullClearCount();
  const uint32_t clears0 = c.clears;
  const uint32_t uf0 = c.unbufferedFills;

  // 1. Delayed API key confirmation (kc: false -> true)
  ble.kc = true;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  // 2. Relay toggle while remaining in Mining (olo: 1 -> 0 while vpn == 1; then olo=1, vpn=0; then vpn=1)
  ble.olo = 0;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  ble.olo = 1;
  ble.vpn = 0;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  ble.vpn = 1;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  // 3. WG1 403 retry backoff starts/stops while s==3 (non-Retry mode)
  ble.retry = 600;
  ble.retryOf = 600;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  ble.retry = -1;
  ble.retryOf = 0;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  // 4. DHCP IP renewal + 60s OTA confirm ("pending" -> "valid") + SSID change while Mining
  strncpy(ble.ip, "192.168.5.42", sizeof(ble.ip) - 1);
  strncpy(ble.ota, "valid", sizeof(ble.ota) - 1);
  strncpy(ble.ssid, "FRY-Lab-Alt", sizeof(ble.ssid) - 1);
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  // 5. Background statusChangeImpact flaps (lastHeartbeatOk, ip, ssid) across poll() intervals
  status.st.lastHeartbeatOk = true;
  strncpy(status.st.ip, "192.168.5.42", sizeof(status.st.ip) - 1);
  strncpy(status.st.ssid, "FRY-Lab-Alt", sizeof(status.st.ssid) - 1);
  now += 1000;
  ui.tick(now);

  status.st.lastHeartbeatOk = false;
  now += 1000;
  ui.tick(now);

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, ui.fullClearCount() - fc0,
                                   "Non-structural delayed flaps on Home::Status must produce full_clears_delta == 0");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(clears0, c.clears,
                                   "Non-structural delayed flaps on Home::Status must not call clear()");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(uf0, c.unbufferedFills,
                                   "Non-structural delayed flaps on Home::Status must not do unbuffered fills");
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);
}

void test_r38_home_network_vpn_and_ip_flaps_zero_full_clear() {
  RootCauseSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeLiveCydBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));

  ui.selectTab(fry::ui::HomeTab::Network);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));

  const uint32_t fc0 = ui.fullClearCount();
  const uint32_t clears0 = c.clears;
  const uint32_t uf0 = c.unbufferedFills;

  // VPN flap 1 -> 0 -> 1 and IP change on Network tab
  ble.vpn = 0;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  ble.vpn = 1;
  ui.setBle0AStatus(ble);
  strncpy(status.st.ip, "192.168.5.99", sizeof(status.st.ip) - 1);
  now += 1000;
  ui.tick(now);

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, ui.fullClearCount() - fc0,
                                   "VPN/IP flaps on Home::Network must produce full_clears_delta == 0");
  TEST_ASSERT_EQUAL_UINT32(clears0, c.clears);
  TEST_ASSERT_EQUAL_UINT32(uf0, c.unbufferedFills);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
}

void test_r38_60s_idle_saver_activation_and_delayed_flaps_zero_full_clear() {
  RootCauseSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeLiveCydBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_FALSE(ui.saverActive());
  TEST_ASSERT_EQUAL_UINT16(60u, ui.saverTimeoutS());

  // Advance 60s idle without touch -> Saver activates cleanly on the 60s boundary
  for (int sec = 1; sec <= 60; sec++) {
    now += 1000;
    ble.up++;
    ble.epochS++;
    status.st.uptimeS++;
    ui.setBle0AStatus(ble);
    ui.tick(now);
  }
  TEST_ASSERT_TRUE_MESSAGE(ui.saverActive(), "Saver must activate after 60s idle on Home");

  const uint32_t sfc0 = ui.fullClearCount();
  const uint32_t sclears0 = c.clears;
  const uint32_t suf0 = c.unbufferedFills;
  const uint32_t spr0 = ui.partialRedrawCount();

  // Run 30+ Saver ticks while injecting live CYD delayed-onset flaps:
  // WG1 403 / VPN drop (Mining->Idle), Retry (Idle->Retry), countdown, recovery (Retry->Mining),
  // heartbeat flip, kc flip, IP change, OTA confirm.
  for (int i = 1; i <= 35; i++) {
    now += 100;
    if (i == 5) {
      ble.vpn = 0;
      ble.olo = 0;  // Mining -> Idle during Saver
      ui.setBle0AStatus(ble);
    } else if (i == 10) {
      ble.s = 4;
      ble.d = 13;
      ble.retry = 600;
      ble.retryOf = 600;  // Idle -> Retry during Saver
      ui.setBle0AStatus(ble);
    } else if (i == 15) {
      ble.retry = 599;
      ui.setBle0AStatus(ble);
    } else if (i == 20) {
      ble.s = 3;
      ble.d = 0;
      ble.retry = -1;
      ble.retryOf = 0;
      ble.vpn = 1;
      ble.kc = true;
      strncpy(ble.ip, "192.168.5.77", sizeof(ble.ip) - 1);
      strncpy(ble.ota, "valid", sizeof(ble.ota) - 1);
      ui.setBle0AStatus(ble);
    } else if (i == 25) {
      status.st.lastHeartbeatOk = !status.st.lastHeartbeatOk;
      strncpy(status.st.ip, "192.168.5.77", sizeof(status.st.ip) - 1);
    } else if (i % 10 == 0) {
      ble.up++;
      ble.epochS++;
      ble.hb++;
      ui.setBle0AStatus(ble);
    }
    ui.tick(now);
  }

  TEST_ASSERT_TRUE(ui.saverActive());
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, ui.fullClearCount() - sfc0,
                                   "Saver delayed flaps must produce full_clears_delta == 0 after initial entry");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(sclears0, c.clears, "Saver delayed flaps must perform 0 clear() calls");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(suf0, c.unbufferedFills,
                                   "Saver delayed flaps must perform 0 unbuffered direct-LCD fillRect wipes");
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(30u, ui.partialRedrawCount() - spr0);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(0u, c.spriteFallbacks);
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);
}

void test_r38_tier2b_strip_sprite_tiling_zero_unbuffered_fallback() {
  // Simulate Tier 2b horizontal strip sprite (128x64) under heavy ESP32 heap fragmentation
  RootCauseSpyCanvas strip(320, 240, /*capW=*/128, /*capH=*/64);
  const fry::ui::Ble0AStatus ble = makeLiveCydBle0A();

  // 1. Home::Status / Saver full=true core (109x109) must tile into <=128x64 strips with 0 unbuffered fills
  fry::ui::DisplayRendererV2::drawCoreRegion(strip, ble, 7u, 0, 0, 320, 240, /*full=*/true);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, strip.unbufferedFills,
                                   "Tier 2b 128x64 strip sprite must tile 109x109 core with 0 unbuffered fills");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, strip.spriteFallbacks,
                                   "Tier 2b 128x64 strip sprite must report 0 sprite fallbacks");
  TEST_ASSERT_EQUAL_UINT32(0u, strip.regionOversized);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2u, strip.regionsBegun);
  TEST_ASSERT_EQUAL_UINT32(strip.regionsBegun, strip.regionsEnded);

  // 2. Compact 219x219 core (full=false) must also tile into <=128x64 strips with 0 unbuffered fills
  fry::ui::DisplayRendererV2::drawCoreRegion(strip, ble, 8u, 0, 0, 320, 240, /*full=*/false);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, strip.unbufferedFills,
                                   "Tier 2b 128x64 strip sprite must tile 219x219 core with 0 unbuffered fills");
  TEST_ASSERT_EQUAL_UINT32(0u, strip.spriteFallbacks);
  TEST_ASSERT_EQUAL_UINT32(0u, strip.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(strip.regionsBegun, strip.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(strip.batchesBegun, strip.batchesEnded);

  // 3. Telemetry region must also incur 0 fallbacks on a 128x64 strip sprite
  fry::ui::DisplayRendererV2::drawTelemetryRegion(strip, ble, 8u, 0, 0, 320, 240, /*full=*/true);
  TEST_ASSERT_EQUAL_UINT32(0u, strip.unbufferedFills);
  TEST_ASSERT_EQUAL_UINT32(0u, strip.spriteFallbacks);
  TEST_ASSERT_EQUAL_UINT32(0u, strip.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(strip.regionsBegun, strip.regionsEnded);
}

void test_r27_wifi_config_read_nullptr_pass_zero_truncation_error() {
  StrictPrefsMock store;
  char ssid[33] = {0};

  // Call matching fixed src/ui/ui_glue.cpp:271: fry_config::getWifi(o.ssid, sizeof(o.ssid), nullptr, 0)
  const bool has = fry::readWifiCreds(store, ssid, sizeof(ssid), nullptr, 0);
  TEST_ASSERT_TRUE(has);
  TEST_ASSERT_EQUAL_STRING("FRY-Lab-2G", ssid);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(1u, store.ssidCalls, "ssid must be read once");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, store.passCalls,
                                   "pass must NEVER be read from Preferences when pass==nullptr or passLen==0");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, store.truncationErrors,
                                   "Preferences::getString must incur 0 truncation errors");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, store.nullBufErrors,
                                   "Preferences::getString must never be invoked with nullptr/0 buffer");

  // Full buffer call still reads both ssid and pass cleanly
  char ssid2[33] = {0};
  char pass2[65] = {0};
  const bool has2 = fry::readWifiCreds(store, ssid2, sizeof(ssid2), pass2, sizeof(pass2));
  TEST_ASSERT_TRUE(has2);
  TEST_ASSERT_EQUAL_STRING("FRY-Lab-2G", ssid2);
  TEST_ASSERT_EQUAL_STRING("SuperSecret15Ch", pass2);
  TEST_ASSERT_EQUAL_UINT32(0u, store.truncationErrors);
  TEST_ASSERT_EQUAL_UINT32(0u, store.nullBufErrors);

  // Null ssid / valid pass only reads pass
  char pass3[65] = {0};
  const uint32_t ssidCallsBefore = store.ssidCalls;
  TEST_ASSERT_TRUE(fry::readWifiCreds(store, nullptr, 0, pass3, sizeof(pass3)));
  TEST_ASSERT_EQUAL_STRING("SuperSecret15Ch", pass3);
  TEST_ASSERT_EQUAL_UINT32(ssidCallsBefore, store.ssidCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, store.nullBufErrors);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_r38_home_status_non_structural_flaps_zero_full_clear);
  RUN_TEST(test_r38_home_network_vpn_and_ip_flaps_zero_full_clear);
  RUN_TEST(test_r38_60s_idle_saver_activation_and_delayed_flaps_zero_full_clear);
  RUN_TEST(test_r38_tier2b_strip_sprite_tiling_zero_unbuffered_fallback);
  RUN_TEST(test_r27_wifi_config_read_nullptr_pass_zero_truncation_error);
  return UNITY_END();
}
