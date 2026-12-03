// Comprehensive RED->GREEN unit test suite for:
// 1. DisplayRendererV2 HTML parity (D1-D6) vs Fry Miner Display.html (0 heap, <=145 ops/frame, 128x128 QR cap)
// 2. TouchUIv2 HTML parity (T1-T6) vs Fry Miner Touchscreen.html (sizeof(TouchUIv2) <= 2048, Olostep NVS hook)
// 3. 3-state boot-time auto-detect (FRY+DISPLAY=auto|screen|touch|off + configuredPreset vs driverPreset split)
// 4. Extended BENCH_FB 10 V2_DISP + 15 V2_TOUCH = 25 states
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include <new>

#include "../../include/fry_config_store.h"
#include "../../include/fry_touch_ui.h"
#include "../../lib/fry_ui/display_cmd.h"
#include "../../lib/fry_ui/display_model.h"
#include "../../lib/fry_ui/display_presets.h"
#include "../../lib/fry_ui/display_renderer_v2.h"
#include "../../lib/fry_ui/fry_validators.h"
#include "../../lib/fry_ui/mem_canvas.h"
#include "../../lib/fry_ui/qr_draw.h"
#include "../../lib/fry_ui/touch_ui_v2.h"
#include "../../lib/fry_ui/ui_widgets.h"
#include "../../src/ui/ui_fb_dump.h"
#include "../support/display_mock.h"
#include "../support/rec_canvas.h"
#include "../support/ui_fakes.h"

using namespace fry;
using namespace fry::ui;
using namespace fry::uitest;

static_assert(sizeof(TouchUIv2) <= 2048, "TouchUIv2 must fit inside TouchUI::v2Buf_[2048]");

static unsigned long g_allocs = 0;
void* operator new(size_t n) {
  g_allocs++;
  void* p = malloc(n ? n : 1);
  if (!p) abort();
  return p;
}
void* operator new[](size_t n) {
  g_allocs++;
  void* p = malloc(n ? n : 1);
  if (!p) abort();
  return p;
}
void operator delete(void* p) noexcept { free(p); }
void operator delete[](void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }
void operator delete[](void* p, size_t) noexcept { free(p); }

static const char* kValidKey = "FEM-" "0123456789abcdef" "ABCDEF0123456789";
static const char* kValidWallet = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAY5HFKQ";

static Ble0AStatus makeMiningStatus() {
  Ble0AStatus st;
  memset(&st, 0, sizeof(st));
  st.boot = false;
  st.upd = -1;
  st.s = 3;
  st.k = true;
  st.kc = true;
  st.reg = 200;
  st.hb = 18;
  st.vpn = 1;
  st.olo = 1;
  st.rssi = -52;
  st.hasRssi = true;
  st.up = 98765;
  st.relayed = 14820000;
  st.p50 = 24;
  st.p95 = 58;
  st.retry = -1;
  st.epochS = 1764720250ULL;
  strcpy(st.name, "FRY-ESP32-2C41AA");
  strcpy(st.chip, "ESP32");
  strcpy(st.fw, "0.4.33");
  strcpy(st.ota, "valid");
  strcpy(st.ssid, "HomeNet");
  strcpy(st.ip, "192.168.1.47");
  strcpy(st.updTo, "0.4.34");
  return st;
}

struct RecordingActions : FakeActions {
  int integrationCalls = 0;
  bool lastDvpn = true;
  bool lastOlostep = false;
  bool persistedOlostep = false;
  bool getOlostepOptIn() override { return persistedOlostep; }
  void setIntegrations(bool dvpn, bool olostep) override {
    integrationCalls++;
    lastDvpn = dvpn;
    lastOlostep = olostep;
    persistedOlostep = olostep;
  }
};

struct ParityRig {
  RecCanvas canvas;
  FakeTouch touch;
  FakeStore store;
  FakeStatus status;
  RecordingActions act;
  TouchUI ui;
  uint32_t now = 1000;
  int W, H;

  explicit ParityRig(uint16_t w = 320, uint16_t h = 240) : canvas(w, h, false), W(w), H(h) {}
  void beginV2() { ui.beginV2(canvas, touch, store, status, act); }
  void step(int ticks = 1, uint32_t dtMs = 20) {
    for (int i = 0; i < ticks; i++) {
      now += dtMs;
      ui.tick(now);
    }
  }
  void tapXY(int16_t x, int16_t y) {
    touch.tap(x, y);
    step(3);
  }
  void tapRect(const Rect& r) { tapXY(r.cx(), r.cy()); }
};

void setUp(void) {}
void tearDown(void) {}

void test_qr_bitmap_two_ops_and_xl_stack_cap() {
  uint8_t m[256];
  const int n = qrEncode("https://docs.frynetworks.com/docs/esp-miners.html", m, sizeof(m));
  TEST_ASSERT_TRUE(n >= 21 && n <= 45);

  // Test on both 320x240 and 480x480 (DisplayTier::Xl)
  const uint16_t sizes[2] = {100, 300};
  for (int i = 0; i < 2; i++) {
    disp::MemCanvas c(480, 480, false);
    c.resetOps();
    const unsigned long before = g_allocs;
    drawQrBitmap(c, m, n, 10, 10, (int16_t)sizes[i], (int16_t)sizes[i]);
    TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)(g_allocs - before));
    TEST_ASSERT_EQUAL_UINT32(2, c.ops());  // strictly 1 fillRect + 1 drawBitmap1
    TEST_ASSERT_TRUE(c.countNonZero() > 400);
  }
}

void test_display_v2_html_parity_d1_to_d6_and_ops_budget() {
  const Pal pal = palette(false);

  // D1: Setup mode on 320x240 renders QR (0xFFFF quiet zone) + 3 numbered steps
  {
    RecCanvas c(320, 240, false);
    Ble0AStatus st = makeMiningStatus();
    st.s = 0;
    st.k = false;
    c.resetOps();
    DisplayRendererV2::draw(c, st, 0, 0, 0, 320, 240, true);
    TEST_ASSERT_TRUE_MESSAGE(c.ops() <= 145, "Setup frame exceeded 145 ops");
    TEST_ASSERT_TRUE(c.hasText("SETUP NEEDED"));
    TEST_ASSERT_TRUE(c.hasText("1 "));
    TEST_ASSERT_TRUE(c.hasText("2 "));
    TEST_ASSERT_TRUE(c.hasText("3 "));
    bool sawWhite = false;
    for (int i = 0; i < c.nFills; i++) sawWhite = sawWhite || (c.fills[i] == 0xFFFF);
    TEST_ASSERT_TRUE_MESSAGE(sawWhite, "Setup mode on >=240px must render QR bitmap");
  }

  // D2 + D3: Mining mode has Fry red mark (0xE123), numeric dBm, 2x2 bordered cards with Check-in, and teal Olostep chip
  {
    RecCanvas c(320, 240, false);
    Ble0AStatus st = makeMiningStatus();
    c.resetOps();
    DisplayRendererV2::draw(c, st, 2, 0, 0, 320, 240, true);
    TEST_ASSERT_TRUE_MESSAGE(c.ops() <= 145, "Mining frame exceeded 145 ops");
    TEST_ASSERT_TRUE(c.hasText("Next PoC"));
    TEST_ASSERT_TRUE(c.hasText("Check-in"));
    TEST_ASSERT_TRUE(c.hasText("Signal"));
    TEST_ASSERT_TRUE(c.hasText("Relay"));
    TEST_ASSERT_TRUE(c.hasText("-52"));
    TEST_ASSERT_TRUE(c.hasText("Fry dVPN"));
    TEST_ASSERT_TRUE(c.hasText("Olostep"));
    bool sawPrimary = false, sawSurface = false, sawBorder = false, sawBlueText = false;
    for (int i = 0; i < c.nFills; i++) {
      if (c.fills[i] == pal.primary) sawPrimary = true;
      if (c.fills[i] == pal.surface) sawSurface = true;
      if (c.fills[i] == pal.border) sawBorder = true;
    }
    for (int i = 0; i < c.nText; i++) {
      if (c.textFg[i] == pal.blue) sawBlueText = true;
    }
    TEST_ASSERT_TRUE_MESSAGE(sawPrimary, "Header Fry red mark missing");
    TEST_ASSERT_TRUE_MESSAGE(sawSurface, "Stat cards surface missing");
    TEST_ASSERT_TRUE_MESSAGE(sawBorder, "Stat cards border missing");
    TEST_ASSERT_FALSE_MESSAGE(sawBlueText, "Active Olostep chip in Mining must use teal accent, not blue");
  }

  // D4: Animation frames differ (moving packets/spokes) and all 9 modes x 6 tiers stay <= 145 ops
  {
    static const uint16_t kPanels[6][3] = {
        {128, 64, 1}, {128, 128, 0}, {170, 320, 0}, {320, 240, 0}, {320, 480, 0}, {480, 480, 0},
    };
    for (int p = 0; p < 6; p++) {
      for (int m = 0; m < 9; m++) {
        Ble0AStatus st = makeMiningStatus();
        switch (m) {
          case 0: st.boot = true; break;
          case 1: st.upd = 65; break;
          case 2: st.s = 3; st.vpn = 1; st.olo = 1; break;
          case 3: st.s = 3; st.vpn = 0; st.olo = 0; break;
          case 4: st.s = 2; break;
          case 5: st.s = 1; break;
          case 6: st.s = 4; st.d = 13; st.retry = 42; st.retryOf = 60; break;
          case 7: st.s = 4; st.d = 2; break;
          case 8: st.s = 0; break;
        }
        disp::MemCanvas c(kPanels[p][0], kPanels[p][1], kPanels[p][2] != 0);
        c.resetOps();
        DisplayRendererV2::draw(c, st, 4, 0, 0, (int16_t)kPanels[p][0], (int16_t)kPanels[p][1], true);
        char msg[80];
        snprintf(msg, sizeof(msg), "panel %ux%u mode %d ops=%u", kPanels[p][0], kPanels[p][1], m, (unsigned)c.ops());
        TEST_ASSERT_TRUE_MESSAGE(c.ops() <= 145, msg);
      }
    }
    disp::MemCanvas f0(320, 240, false), f3(320, 240, false);
    Ble0AStatus st = makeMiningStatus();
    DisplayRendererV2::draw(f0, st, 0, 0, 0, 320, 240, true);
    DisplayRendererV2::draw(f3, st, 3, 0, 0, 320, 240, true);
    TEST_ASSERT_NOT_EQUAL_UINT32(f0.hash(), f3.hash());
  }

  // D5: Footer OTA non-valid suffix
  {
    disp::MemCanvas cValid(320, 240, false), cPend(320, 240, false);
    Ble0AStatus st = makeMiningStatus();
    strcpy(st.ota, "valid");
    DisplayRendererV2::draw(cValid, st, 0, 0, 0, 320, 240, true);
    TEST_ASSERT_FALSE(cValid.hasText("OTA "));

    strcpy(st.ota, "pending");
    DisplayRendererV2::draw(cPend, st, 0, 0, 0, 320, 240, true);
    TEST_ASSERT_TRUE(cPend.hasText("OTA pending"));
  }

  // D6: Error / Idle / Updating copy parity
  {
    disp::MemCanvas cErr(320, 240, false), cIdle(320, 240, false), cUpd(320, 240, false);
    Ble0AStatus st = makeMiningStatus();
    st.s = 4;
    st.d = 6;
    DisplayRendererV2::draw(cErr, st, 0, 0, 0, 320, 240, true);
    TEST_ASSERT_TRUE(cErr.hasText("Fix it in the Fry app"));
    TEST_ASSERT_TRUE(cErr.hasText("FRY-ESP32-2C41AA"));

    st = makeMiningStatus();
    st.vpn = 0;
    st.olo = 0;
    st.hb = 45;
    DisplayRendererV2::draw(cIdle, st, 0, 0, 0, 320, 240, true);
    TEST_ASSERT_TRUE(cIdle.hasText("Check-in"));

    st = makeMiningStatus();
    st.upd = 64;
    strcpy(st.updTo, "v0.4.34");
    DisplayRendererV2::draw(cUpd, st, 0, 0, 0, 320, 240, true);
    TEST_ASSERT_TRUE(cUpd.hasText("Firmware v0.4.34"));
    TEST_ASSERT_TRUE(cUpd.hasText("64%"));
  }
}

void test_touch_v2_t1_keep_key_and_t3_app_qr() {
  ParityRig r;
  // Board holds miner key from prior reset, no Wi-Fi yet
  r.store.saveMinerKey(kValidKey);
  strcpy(r.status.s.boardName, "FRY-CYD-DEMO");
  r.beginV2();
  r.step();
  TouchUIv2* v2 = r.ui.v2();
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());

  // T3: AppQr shows 3 steps, BLE status, QR, and "Set up on screen" -> Key
  r.tapRect(gridBtn(kChoiceApp, 1, 3, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::AppQr, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(r.canvas.hasText("1 "));
  TEST_ASSERT_TRUE(r.canvas.hasText("2 "));
  TEST_ASSERT_TRUE(r.canvas.hasText("3 "));
  TEST_ASSERT_TRUE(r.canvas.hasText("BLE"));
  TEST_ASSERT_TRUE(r.canvas.hasText("Set up on screen"));
  r.tapRect(v2AppQrUseScreenRect(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Key, (uint8_t)v2->v2Screen());

  // T1: Keep-key view appears instead of silently skipping Key
  TEST_ASSERT_TRUE(r.canvas.hasText("Keep this key"));
  TEST_ASSERT_TRUE(r.canvas.hasText("Use a different key"));

  // Tapping "Use a different key" enters keyboard mode
  r.tapRect(v2UseDiffKeyRect(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Key, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(r.canvas.hasText("0/32"));

  // Going back to Welcome -> On this screen shows Keep-key view again, and "Keep this key" advances to WifiList
  r.tapRect(kbFn(kFnCancel, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());
  r.tapRect(gridBtn(kChoiceScreen, 1, 3, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Key, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(r.canvas.hasText("Keep this key"));
  r.tapRect(v2KeepKeyRect(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());
}

void test_touch_v2_t2_counters_wallet_base32_and_next_style() {
  ParityRig r;
  r.beginV2();
  r.step();
  TouchUIv2* v2 = r.ui.v2();
  const Pal pal = palette(false);

  // Jump to Wallet entry screen
  v2->setConnectError(ConnectStage::Save, 5, false);
  v2->jumpToFixTarget(r.now);
  r.canvas.resetRec();
  r.step();
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Wallet, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(r.canvas.hasText("0/58"));

  // Invalid state -> Next button must NOT use p.primary (0xE123)
  bool sawPrimary = false;
  for (int i = 0; i < r.canvas.nFills; i++) sawPrimary = sawPrimary || (r.canvas.fills[i] == pal.primary);
  TEST_ASSERT_FALSE_MESSAGE(sawPrimary, "Next button must use p.btn when Wallet is invalid");

  // Tap '0', '1', '8', '9' on row 0 ("1234567890") -> must all be ignored!
  const int badCols[4] = {0, 7, 8, 9};  // '1', '8', '9', '0'
  for (int i = 0; i < 4; i++) {
    r.tapRect(kbKey(0, badCols[i], 10, r.W, r.H));
  }
  TEST_ASSERT_TRUE_MESSAGE(r.canvas.hasText("0/58"), "Wallet must ignore non-Base32 0/1/8/9");

  // Tap valid Base32 '2' (col 1) -> counter increments to 1/58
  r.tapRect(kbKey(0, 1, 10, r.W, r.H));
  TEST_ASSERT_TRUE(r.canvas.hasText("1/58"));

  // Type a full valid 58-char Algorand address via keyboard -> Next becomes p.primary (0xE123)
  r.tapRect(kbFn(kFnBack, r.W, r.H));  // clear '2'
  for (size_t i = 0; i < strlen(kValidWallet); i++) {
    const char target = kValidWallet[i];
    bool tapped = false;
    for (int row = 0; row < 4 && !tapped; row++) {
      const char* s = kbRow(kLayerUpper, row);
      const int n = (int)strlen(s);
      for (int col = 0; col < n; col++) {
        if (s[col] == target) {
          r.canvas.resetRec();
          r.tapRect(kbKey(row, col, n, r.W, r.H));
          tapped = true;
          break;
        }
      }
    }
    TEST_ASSERT_TRUE(tapped);
  }
  TEST_ASSERT_TRUE(r.canvas.hasText("58/58"));
  sawPrimary = false;
  for (int i = 0; i < r.canvas.nFills; i++) sawPrimary = sawPrimary || (r.canvas.fills[i] == pal.primary);
  TEST_ASSERT_TRUE_MESSAGE(sawPrimary, "Next button must use p.primary when Wallet checksum is valid");
}

void test_touch_v2_t4_done_t5_home_tabs_and_t6_olostep_persistence() {
  ParityRig r;
  strcpy(r.status.s.boardName, "FRY-CYD-DEMO");
  strcpy(r.status.s.fwVersion, "0.4.33");
  r.beginV2();
  r.step();
  TouchUIv2* v2 = r.ui.v2();

  // Onboarding + T6 Olostep consent calls setIntegrations
  TEST_ASSERT_TRUE(v2->submitMinerKey(kValidKey, r.now));
  TEST_ASSERT_TRUE(v2->submitWifi("HomeNet", "correct-horse", false, r.now));
  TEST_ASSERT_TRUE(v2->submitWallet(kValidWallet, r.now));
  v2->requestToggleOlostep(r.now);
  v2->acceptOlostepConsent(r.now);
  TEST_ASSERT_TRUE(r.act.integrationCalls >= 1);
  TEST_ASSERT_TRUE(r.act.lastOlostep);

  TEST_ASSERT_TRUE(v2->commitSetup(r.now));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Connect, (uint8_t)v2->v2Screen());

  // T4: Transition to Done -> subtitle + dashboard QR + Open home
  r.status.s.state = MinerState::Mining;
  r.canvas.resetRec();
  r.now += 1200;
  r.ui.tick(r.now);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Done, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(r.canvas.hasText("FRY-CYD-DEMO is online and relaying."));
  TEST_ASSERT_TRUE(r.canvas.hasText("Open home"));
  bool sawWhite = false;
  for (int i = 0; i < r.canvas.nFills; i++) sawWhite = sawWhite || (r.canvas.fills[i] == 0xFFFF);
  TEST_ASSERT_TRUE_MESSAGE(sawWhite, "Done screen must render dashboard QR");

  // Open home -> T5 Miner tab has Chip + dashboard.frynetworks.com
  r.tapRect(v2ConnectActionRect(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  r.tapRect(v2TabRect(HomeTab::Miner, r.W, r.H));
  TEST_ASSERT_TRUE(r.canvas.hasText("Chip:"));
  TEST_ASSERT_TRUE(r.canvas.hasText("dashboard.frynetworks.com"));

  // T5 Settings tab: timeout cycle, Restart, Run setup, About
  r.tapRect(v2TabRect(HomeTab::Settings, r.W, r.H));
  TEST_ASSERT_TRUE(r.canvas.hasText("docs.frynetworks.com"));
  TEST_ASSERT_EQUAL_UINT16(60, v2->saverTimeoutS());
  r.tapRect(v2SettingsTimeoutRect(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT16(300, v2->saverTimeoutS());
  r.tapRect(v2SettingsTimeoutRect(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT16(0, v2->saverTimeoutS());
  r.tapRect(v2SettingsTimeoutRect(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT16(30, v2->saverTimeoutS());
  r.tapRect(v2SettingsTimeoutRect(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT16(60, v2->saverTimeoutS());

  const int prevReboots = r.act.reboots;
  r.tapRect(v2SettingsRestartRect(r.W, r.H));
  TEST_ASSERT_EQUAL_INT(prevReboots + 1, r.act.reboots);

  r.tapRect(v2SettingsRerunSetupRect(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());

  // T6: Reversible OFF and factory reset notify setIntegrations(olostep=false)
  v2->requestToggleOlostep(r.now);
  TEST_ASSERT_FALSE(v2->olostepEnabled());
  TEST_ASSERT_FALSE(r.act.lastOlostep);
  v2->clearNetworkPreserveKey(r.now);
  TEST_ASSERT_FALSE(r.act.lastOlostep);
}

void test_unified_3state_autodetect_cmd_and_resolve_split() {
  using namespace fry::disp;
  using fry::cfg::DisplayMode;

  struct ModeCase {
    const char* cmd;
    DisplayMode expectMode;
  };
  const ModeCase cases[4] = {
      {"FRY+DISPLAY=auto", DisplayMode::Touch},
      {"FRY+DISPLAY=screen", DisplayMode::Screen},
      {"FRY+DISPLAY=touch", DisplayMode::Touch},
      {"FRY+DISPLAY=off", DisplayMode::None},
  };
  for (int i = 0; i < 4; i++) {
    for (int ci = 0; ci < 2; ci++) {
      const Chip chip = ci == 0 ? Chip::Esp32 : Chip::Esp32S3;
      const DisplayCmd c = parseDisplayCommand(cases[i].cmd, chip);
      TEST_ASSERT_TRUE_MESSAGE(c.ok, cases[i].cmd);
      TEST_ASSERT_EQUAL_UINT8(PRESET_NONE, c.preset);
      TEST_ASSERT_EQUAL_UINT8((uint8_t)cases[i].expectMode, (uint8_t)c.mode);

      FakeStore st;
      st.preset = PRESET_ESP32_CYD;
      st.mode = DisplayMode::Auto;
      TEST_ASSERT_TRUE(applyDisplayCommand(c, st));
      TEST_ASSERT_EQUAL_UINT8(PRESET_NONE, st.preset);
      TEST_ASSERT_EQUAL_UINT8((uint8_t)cases[i].expectMode, (uint8_t)st.mode);
    }
    TEST_ASSERT_FALSE(parseDisplayCommand(cases[i].cmd, Chip::Other).ok);
  }

  // Verify existing kRows presets still store DisplayMode::Auto
  {
    const DisplayCmd c = parseDisplayCommand("FRY+DISPLAY=cyd", Chip::Esp32);
    TEST_ASSERT_TRUE(c.ok);
    TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, c.preset);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Auto, (uint8_t)c.mode);
  }

  const uint8_t kEsp32Cands[2] = {PRESET_ESP32_OLED, PRESET_ESP32_CYD};

  // 1. CYD with ILI9341 + XPT2046 under FRY+DISPLAY=auto (configuredPreset=0, mode=Touch)
  {
    disptest::MockBus b;
    b.tftMode = 1;
    b.idD3[0] = 0x00; b.idD3[1] = 0x93; b.idD3[2] = 0x41;
    b.xptPresent = true;
    Info probed;
    BoardPins pins;
    bool have = false;
    const uint8_t configuredPreset = 0;
    const uint8_t chosen = bootProbe(configuredPreset, (uint8_t)DisplayMode::Touch, PRESET_ESP32_OLED, kEsp32Cands, 2,
                                     b, nullptr, 400, probed, pins, have);
    const uint8_t driverPreset = chosen ? chosen : configuredPreset;
    TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, driverPreset);
    const Info res = resolve(probed, (uint8_t)DisplayMode::Touch, configuredPreset);
    TEST_ASSERT_EQUAL_UINT8(FRY_DISP_TOUCHSCREEN, res.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)Panel::ILI9341_240x320, (uint8_t)res.panel);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)Touch::XPT2046, (uint8_t)res.touch);
  }

  // 2. Screen-only ILI9341 (NO XPT2046) under FRY+DISPLAY=auto: MUST NOT fabricate touch!
  {
    disptest::MockBus b;
    b.tftMode = 1;
    b.idD3[0] = 0x00; b.idD3[1] = 0x93; b.idD3[2] = 0x41;
    b.xptPresent = false;
    Info probed;
    BoardPins pins;
    bool have = false;
    const uint8_t configuredPreset = 0;
    const uint8_t chosen = bootProbe(configuredPreset, (uint8_t)DisplayMode::Touch, PRESET_ESP32_OLED, kEsp32Cands, 2,
                                     b, nullptr, 400, probed, pins, have);
    TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, chosen);  // pinout matched for driverInit
    const Info res = resolve(probed, (uint8_t)DisplayMode::Touch, configuredPreset);
    TEST_ASSERT_EQUAL_UINT8(FRY_DISP_SCREEN_ONLY, res.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)Touch::None, (uint8_t)res.touch);
  }

  // 3. Headless ESP32 under FRY+DISPLAY=auto: MUST resolve to FRY_DISP_NONE!
  {
    disptest::MockBus b;
    Info probed;
    BoardPins pins;
    bool have = false;
    const uint8_t configuredPreset = 0;
    const uint8_t chosen = bootProbe(configuredPreset, (uint8_t)DisplayMode::Touch, PRESET_ESP32_OLED, kEsp32Cands, 2,
                                     b, nullptr, 400, probed, pins, have);
    TEST_ASSERT_EQUAL_UINT8(0, chosen);
    const Info res = resolve(probed, (uint8_t)DisplayMode::Touch, configuredPreset);
    TEST_ASSERT_EQUAL_UINT8(FRY_DISP_NONE, res.mode);
  }
}

void test_bench_fb_all_10_disp_and_15_touch_states_distinct() {
  const char* dispStates[10] = {
      "live", "setup", "connecting", "error", "ota", "boot", "pairing", "idle", "retry", "err_key",
  };
  uint32_t dispHashes[10] = {0};
  for (int i = 0; i < 10; i++) {
    disp::MemCanvas c(320, 240, false);
    TEST_ASSERT_TRUE_MESSAGE(fry_ui_fb::renderV2Display(c, dispStates[i]), dispStates[i]);
    TEST_ASSERT_TRUE_MESSAGE(c.countNonZero() > 5000, dispStates[i]);
    dispHashes[i] = c.hash();
  }
  for (int i = 0; i < 10; i++)
    for (int j = i + 1; j < 10; j++) TEST_ASSERT_NOT_EQUAL_UINT32(dispHashes[i], dispHashes[j]);

  const char* touchScreens[15] = {
      "welcome", "home_status", "home_network", "home_miner", "home_settings", "key", "wallet", "olostep",
      "reset_hold", "app_qr", "wifi_list", "earn", "review", "connect", "done",
  };
  uint32_t touchHashes[15] = {0};
  for (int i = 0; i < 15; i++) {
    disp::MemCanvas c(320, 240, false);
    TEST_ASSERT_TRUE_MESSAGE(fry_ui_fb::renderV2Touch(c, touchScreens[i]), touchScreens[i]);
    TEST_ASSERT_TRUE_MESSAGE(c.countNonZero() > 5000, touchScreens[i]);
    touchHashes[i] = c.hash();
  }
  for (int i = 0; i < 15; i++)
    for (int j = i + 1; j < 15; j++) TEST_ASSERT_NOT_EQUAL_UINT32(touchHashes[i], touchHashes[j]);
}

void test_fix1_cyd_home_status_320x204_renders_cards_chips_and_id() {
  const Pal pal = palette(false);
  ParityRig r(320, 240);
  r.store.externalWrite("HomeNet", "correct-horse", kValidKey);
  r.store.saveWallet(kValidWallet);
  r.status.s.state = MinerState::Mining;
  strcpy(r.status.s.boardName, "FRY-CYD-DEMO");
  strcpy(r.status.s.ssid, "HomeNet");
  strcpy(r.status.s.ip, "192.168.1.47");
  r.status.s.rssi = -52;
  r.beginV2();
  TouchUIv2* v2 = r.ui.v2();
  Ble0AStatus st = makeMiningStatus();
  strcpy(st.name, "FRY-CYD-DEMO");
  v2->setBle0AStatus(st);
  r.canvas.resetRec();
  r.step();

  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Status, (uint8_t)v2->homeTab());
  TEST_ASSERT_TRUE_MESSAGE(r.canvas.hasText("FRY-CYD-DEMO"), "Header board ID missing on 320x204 Home/Status");
  TEST_ASSERT_TRUE_MESSAGE(r.canvas.hasText("Next PoC"), "Next PoC card missing on 320x204 Home/Status");
  TEST_ASSERT_TRUE_MESSAGE(r.canvas.hasText("Check-in"), "Check-in card missing on 320x204 Home/Status");
  TEST_ASSERT_TRUE_MESSAGE(r.canvas.hasText("Signal"), "Signal card missing on 320x204 Home/Status");
  TEST_ASSERT_TRUE_MESSAGE(r.canvas.hasText("Relay"), "Relay card missing on 320x204 Home/Status");
  TEST_ASSERT_TRUE_MESSAGE(r.canvas.hasText("Fry dVPN"), "Fry dVPN chip missing on 320x204 Home/Status");
  TEST_ASSERT_TRUE_MESSAGE(r.canvas.hasText("Olostep"), "Olostep chip missing on 320x204 Home/Status");

  bool sawSurface = false, sawBorder = false;
  for (int i = 0; i < r.canvas.nFills; i++) {
    if (r.canvas.fills[i] == pal.surface) sawSurface = true;
    if (r.canvas.fills[i] == pal.border) sawBorder = true;
  }
  TEST_ASSERT_TRUE_MESSAGE(sawSurface, "Stat cards surface missing on 320x204 Home/Status");
  TEST_ASSERT_TRUE_MESSAGE(sawBorder, "Stat cards border missing on 320x204 Home/Status");
}

void test_fix2_no_flicker_on_static_interactive_screens_during_telemetry_ticks() {
  ParityRig r(320, 240);
  r.store.externalWrite("HomeNet", "correct-horse", kValidKey);
  r.store.saveWallet(kValidWallet);
  r.status.s.state = MinerState::Mining;
  r.status.s.uptimeS = 100;
  r.beginV2();
  TouchUIv2* v2 = r.ui.v2();
  Ble0AStatus ble = makeMiningStatus();
  v2->setBle0AStatus(ble);
  r.step();

  // 1. On Home/Settings: 500ms setBle0AStatus and 1000ms uptimeS ticks MUST NOT trigger redraws!
  v2->selectTab(HomeTab::Settings);
  r.now += 50;
  TEST_ASSERT_TRUE(r.ui.tick(r.now));  // initial Settings render
  for (int i = 0; i < 4; i++) {
    ble.up++;
    ble.epochS++;
    r.status.s.uptimeS++;
    v2->setBle0AStatus(ble);
    r.now += 1000;
    TEST_ASSERT_FALSE_MESSAGE(r.ui.tick(r.now), "Home/Settings flickered on telemetry tick");
  }

  // OTA transition from Home/Settings MUST still fire unconditionally
  r.status.s.state = MinerState::OtaUpdating;
  r.now += 1000;
  TEST_ASSERT_TRUE(r.ui.tick(r.now));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Update, (uint8_t)v2->v2Screen());
  r.status.s.state = MinerState::Mining;
  r.now += 1000;
  TEST_ASSERT_TRUE(r.ui.tick(r.now));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());

  // 2. On Wallet keyboard: 500ms setBle0AStatus and 1000ms uptimeS ticks MUST NOT trigger redraws!
  v2->setConnectError(ConnectStage::Save, 5, false);
  v2->jumpToFixTarget(r.now);
  r.now += 50;
  TEST_ASSERT_TRUE(r.ui.tick(r.now));  // initial Wallet keyboard render
  for (int i = 0; i < 4; i++) {
    ble.up++;
    ble.epochS++;
    r.status.s.uptimeS++;
    v2->setBle0AStatus(ble);
    r.now += 1000;
    TEST_ASSERT_FALSE_MESSAGE(r.ui.tick(r.now), "Wallet keyboard flickered on telemetry tick");
  }

  // 3. On Home/Status: changed setBle0AStatus DOES redraw!
  v2->selectTab(HomeTab::Status);
  v2->setConnectError(ConnectStage::Save, 8, false);
  v2->jumpToFixTarget(r.now);  // FixTarget::None -> Home
  r.now += 50;
  TEST_ASSERT_TRUE(r.ui.tick(r.now));
  ble.up++;
  v2->setBle0AStatus(ble);
  r.now += 50;
  TEST_ASSERT_TRUE_MESSAGE(r.ui.tick(r.now), "Home/Status must redraw when telemetry changes");
}

void test_fix3_olostep_nvs_hydrates_on_begin_and_dvpn_toggle_preserves_it() {
  ParityRig r(320, 240);
  r.store.externalWrite("HomeNet", "correct-horse", kValidKey);
  r.store.saveWallet(kValidWallet);
  r.status.s.state = MinerState::Mining;
  // Simulate persisted NVS Olostep optIn == true across reboot
  r.act.persistedOlostep = true;
  r.beginV2();
  r.step();

  TouchUIv2* v2 = r.ui.v2();
  TEST_ASSERT_TRUE_MESSAGE(v2->olostepEnabled(), "TouchUIv2::begin() must hydrate olostep_ from Actions::getOlostepOptIn()");

  // Toggling dVPN must NOT clobber persisted Olostep opt-in!
  v2->requestToggleDvpn(r.now);
  TEST_ASSERT_FALSE(v2->dvpnEnabled());
  TEST_ASSERT_TRUE_MESSAGE(v2->olostepEnabled(), "Toggling dVPN must preserve olostep_");
  TEST_ASSERT_TRUE_MESSAGE(r.act.lastOlostep, "Toggling dVPN must not overwrite persisted Olostep opt-in to false");
  TEST_ASSERT_TRUE(r.act.persistedOlostep);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_qr_bitmap_two_ops_and_xl_stack_cap);
  RUN_TEST(test_display_v2_html_parity_d1_to_d6_and_ops_budget);
  RUN_TEST(test_touch_v2_t1_keep_key_and_t3_app_qr);
  RUN_TEST(test_touch_v2_t2_counters_wallet_base32_and_next_style);
  RUN_TEST(test_touch_v2_t4_done_t5_home_tabs_and_t6_olostep_persistence);
  RUN_TEST(test_unified_3state_autodetect_cmd_and_resolve_split);
  RUN_TEST(test_bench_fb_all_10_disp_and_15_touch_states_distinct);
  RUN_TEST(test_fix1_cyd_home_status_320x204_renders_cards_chips_and_id);
  RUN_TEST(test_fix2_no_flicker_on_static_interactive_screens_during_telemetry_ticks);
  RUN_TEST(test_fix3_olostep_nvs_hydrates_on_begin_and_dvpn_toggle_preserves_it);
  return UNITY_END();
}
