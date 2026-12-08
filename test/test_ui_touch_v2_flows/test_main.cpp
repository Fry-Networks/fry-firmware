// NEW test suite (Stream 2): TouchUI v2 end-to-end flows ported from Fry Miner Touchscreen.html:
// - Exact Olostep disclosure text + opt-in consent gate + reversible OFF
// - 5-stage connect progression + contextual error recovery targets
// - 4-tab Home dashboard (Status / Network / Miner / Settings)
// - Brightness clamping [10, 100]
// - Screensaver idle transition + wake-tap consumption
// - 3000 ms continuous hold-to-reset (abort at 2999 ms, execute at 3000 ms preserving minerKey)
// - Opt-in TouchUI::beginV2(...) entry point + strict onboarding validation
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "../../include/fry_touch_ui.h"
#include "../../lib/fry_ui/algo_address.h"
#include "../../lib/fry_ui/fry_validators.h"
#include "../../lib/fry_ui/touch_ui_v2.h"
#include "../support/ui_fakes.h"

using namespace fry;
using namespace fry::ui;
using namespace fry::uitest;

static const char* kValidKey = "FEM-" "0123456789abcdef" "ABCDEF0123456789";
static const char* kLegacyKey = "IOT-" "0123456789abcdef" "ABCDEF0123456789";
static const char* kValidWallet = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAY5HFKQ";

struct V2Rig {
  disp::MemCanvas canvas;
  FakeTouch touch;
  FakeStore store;
  FakeStatus status;
  FakeActions act;
  TouchUI ui;
  uint32_t now = 1000;
  int W, H;

  explicit V2Rig(uint16_t w = 320, uint16_t h = 240) : canvas(w, h, false), W(w), H(h) {}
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

void test_olostep_exact_disclosure_and_optin_consent_gate_reversible() {
  const char* expected =
      "When enabled, this device relays third-party web requests through your IP, including authenticated partner sessions. "
      "It is opt-in and reversible. It never uses your own accounts, sessions, or stored credentials.";
  TEST_ASSERT_EQUAL_STRING(expected, kOlostepDisclosure);

  V2Rig r;
  r.store.externalWrite("HomeNet", "correct-horse", kValidKey);
  r.store.saveWallet(kValidWallet);
  r.status.s.state = MinerState::Mining;
  r.beginV2();
  r.step();

  TouchUIv2* v2 = r.ui.v2();
  TEST_ASSERT_NOT_NULL(v2);
  // Defaults: dVPN on, Olostep strictly opt-in (false)
  TEST_ASSERT_TRUE(v2->dvpnEnabled());
  TEST_ASSERT_FALSE(v2->olostepEnabled());

  // Requesting Olostep ON must open consent modal rather than enabling immediately
  v2->requestToggleOlostep(r.now);
  TEST_ASSERT_FALSE(v2->olostepEnabled());
  TEST_ASSERT_TRUE(v2->consentModalOpen());
  r.step();
  // Flatten wrapped lines (\n -> ' ') and verify the ENTIRE verbatim Olostep disclosure is rendered!
  char flat[2048];
  strncpy(flat, r.canvas.text(), sizeof(flat) - 1);
  flat[sizeof(flat) - 1] = 0;
  for (size_t i = 0; flat[i]; i++) {
    if (flat[i] == '\n') flat[i] = ' ';
  }
  TEST_ASSERT_NOT_NULL_MESSAGE(strstr(flat, expected), flat);

  // Cancelling consent keeps Olostep OFF
  v2->declineOlostepConsent(r.now);
  TEST_ASSERT_FALSE(v2->consentModalOpen());
  TEST_ASSERT_FALSE(v2->olostepEnabled());

  // Re-opening and explicitly accepting enables Olostep
  v2->requestToggleOlostep(r.now);
  TEST_ASSERT_TRUE(v2->consentModalOpen());
  v2->acceptOlostepConsent(r.now);
  TEST_ASSERT_FALSE(v2->consentModalOpen());
  TEST_ASSERT_TRUE(v2->olostepEnabled());

  // Reversible OFF without needing consent modal
  v2->requestToggleOlostep(r.now);
  TEST_ASSERT_FALSE(v2->consentModalOpen());
  TEST_ASSERT_FALSE(v2->olostepEnabled());
}

void test_onboarding_enforces_validators_and_5_stage_connect_with_fix_targets() {
  V2Rig r;
  r.act.addAp("HomeNet", -48, true);
  r.beginV2();
  r.step();

  TouchUIv2* v2 = r.ui.v2();
  TEST_ASSERT_NOT_NULL(v2);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());

  // 1. Key validation: reject legacy IOT- and short keys; accept valid FEM-
  TEST_ASSERT_FALSE(v2->submitMinerKey(kLegacyKey, r.now));
  TEST_ASSERT_TRUE(v2->lastKeyWasLegacy());
  TEST_ASSERT_FALSE(v2->submitMinerKey("FEM-SHORT", r.now));
  TEST_ASSERT_TRUE(v2->submitMinerKey(kValidKey, r.now));

  // 2. Wi-Fi validation: reject empty SSID, >32B SSID, <8B secured pass; accept valid
  TEST_ASSERT_FALSE(v2->submitWifi("", "12345678", false, r.now));
  TEST_ASSERT_FALSE(v2->submitWifi("HomeNet", "short", false, r.now));
  TEST_ASSERT_TRUE(v2->submitWifi("OpenCafe", "", true, r.now));
  TEST_ASSERT_TRUE(v2->submitWifi("HomeNet", "correct-horse", false, r.now));

  // 3. Wallet validation: reject corrupted checksum; accept valid 58-char Algorand address
  char badWallet[59];
  strcpy(badWallet, kValidWallet);
  badWallet[57] = 'A';
  TEST_ASSERT_FALSE(v2->submitWallet(badWallet, r.now));
  TEST_ASSERT_TRUE(v2->submitWallet(kValidWallet, r.now));

  // 4. Commit -> 5-stage connect screen
  TEST_ASSERT_TRUE(v2->commitSetup(r.now));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Connect, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_STRING("HomeNet", r.store.ssid);
  TEST_ASSERT_EQUAL_STRING("correct-horse", r.store.pass);
  TEST_ASSERT_EQUAL_STRING(kValidKey, r.store.key);
  TEST_ASSERT_EQUAL_STRING(kValidWallet, r.store.wallet);
  TEST_ASSERT_EQUAL_INT(1, r.act.connects);

  // Advance through all 5 stages: Save -> Wifi -> Ip -> Register -> Relay
  for (uint8_t stg = 0; stg < 5; stg++) {
    v2->setConnectStage((ConnectStage)stg, StageState::Active);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)StageState::Active, (uint8_t)v2->connectStageState((ConnectStage)stg));
    v2->setConnectStage((ConnectStage)stg, StageState::Done);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)StageState::Done, (uint8_t)v2->connectStageState((ConnectStage)stg));
  }

  // Simulate error d=2 (wrong password) -> FixTarget::Pass -> jump back to WifiPass
  v2->setConnectError(ConnectStage::Wifi, 2, false);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Pass, (uint8_t)v2->connectFixTarget());
  v2->jumpToFixTarget(r.now);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiPass, (uint8_t)v2->v2Screen());

  // Simulate error d=11 (key in use) -> FixTarget::Key -> jump back to Key
  v2->setConnectError(ConnectStage::Register, 11, false);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Key, (uint8_t)v2->connectFixTarget());
  v2->jumpToFixTarget(r.now);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Key, (uint8_t)v2->v2Screen());

  // Simulate error d=5 (bad wallet) -> FixTarget::Wallet -> jump back to Wallet
  v2->setConnectError(ConnectStage::Save, 5, false);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Wallet, (uint8_t)v2->connectFixTarget());
  v2->jumpToFixTarget(r.now);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Wallet, (uint8_t)v2->v2Screen());
}

void test_4_tab_home_switching_and_brightness_clamping() {
  V2Rig r;
  r.store.externalWrite("HomeNet", "correct-horse", kValidKey);
  r.store.saveWallet(kValidWallet);
  r.status.s.state = MinerState::Mining;
  strcpy(r.status.s.ssid, "HomeNet");
  strcpy(r.status.s.ip, "192.168.1.47");
  r.beginV2();
  r.step();

  TouchUIv2* v2 = r.ui.v2();
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Status, (uint8_t)v2->homeTab());

  // Tap all 4 bottom tabs: Network -> Miner -> Settings -> Status
  r.tapRect(v2TabRect(HomeTab::Network, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Network, (uint8_t)v2->homeTab());
  TEST_ASSERT_TRUE(r.canvas.hasText("HomeNet"));

  r.tapRect(v2TabRect(HomeTab::Miner, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Miner, (uint8_t)v2->homeTab());
  TEST_ASSERT_TRUE(r.canvas.hasText("Olostep"));

  r.tapRect(v2TabRect(HomeTab::Settings, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Settings, (uint8_t)v2->homeTab());
  TEST_ASSERT_TRUE(r.canvas.hasText("Brightness"));

  r.tapRect(v2TabRect(HomeTab::Status, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Status, (uint8_t)v2->homeTab());

  // Brightness clamping [10, 100]
  v2->setBrightnessPct(0);
  TEST_ASSERT_EQUAL_UINT8(10, v2->brightnessPct());
  TEST_ASSERT_EQUAL_UINT8(10, r.act.brightness);

  v2->setBrightnessPct(55);
  TEST_ASSERT_EQUAL_UINT8(55, v2->brightnessPct());
  TEST_ASSERT_EQUAL_UINT8(55, r.act.brightness);

  v2->setBrightnessPct(250);
  TEST_ASSERT_EQUAL_UINT8(100, v2->brightnessPct());
  TEST_ASSERT_EQUAL_UINT8(100, r.act.brightness);
}

void test_screensaver_idle_transition_and_wake_tap_consumed() {
  V2Rig r;
  r.store.externalWrite("HomeNet", "correct-horse", kValidKey);
  r.status.s.state = MinerState::Mining;
  r.beginV2();
  r.step();

  TouchUIv2* v2 = r.ui.v2();
  v2->setSaverTimeoutS(30);
  TEST_ASSERT_FALSE(v2->saverActive());
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Status, (uint8_t)v2->homeTab());

  // 29 s idle -> still NOT in saver
  r.now += 29000;
  r.ui.tick(r.now);
  TEST_ASSERT_FALSE(v2->saverActive());

  // Past 30 s idle -> enters saver
  r.now += 2000;
  r.ui.tick(r.now);
  TEST_ASSERT_TRUE(v2->saverActive());

  // Tap directly over the Settings tab while in saver: MUST wake saver AND NOT switch tab!
  r.tapRect(v2TabRect(HomeTab::Settings, r.W, r.H));
  TEST_ASSERT_FALSE(v2->saverActive());
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Status, (uint8_t)v2->homeTab());

  // Subsequent tap now switches tab normally
  r.tapRect(v2TabRect(HomeTab::Settings, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Settings, (uint8_t)v2->homeTab());

  // Timeout = 0 disables idle saver
  v2->setSaverTimeoutS(0);
  r.now += 120000;
  r.ui.tick(r.now);
  TEST_ASSERT_FALSE(v2->saverActive());
}

void test_3s_hold_to_reset_aborts_at_2999ms_and_fires_at_3000ms_preserving_key() {
  V2Rig r;
  r.store.externalWrite("HomeNet", "correct-horse", kValidKey);
  r.store.saveWallet(kValidWallet);
  r.status.s.state = MinerState::Mining;
  r.beginV2();
  r.step();

  TouchUIv2* v2 = r.ui.v2();
  // Enable Olostep so we can verify reset clears integrations back to defaults too
  v2->requestToggleOlostep(r.now);
  v2->acceptOlostepConsent(r.now);
  TEST_ASSERT_TRUE(v2->olostepEnabled());

  // Enter hold-to-reset sheet
  v2->openHoldResetSheet(r.now);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::ResetHold, (uint8_t)v2->v2Screen());
  r.step();
  TEST_ASSERT_TRUE(r.canvas.hasText("miner key stays"));

  const Rect holdBtn = v2HoldResetBtnRect(r.W, r.H);

  // Hold for 2999 ms then release -> MUST ABORT with zero reset!
  r.touch.push(holdBtn.cx(), holdBtn.cy(), true);
  r.now += 20;
  r.ui.tick(r.now);
  TEST_ASSERT_TRUE(v2->holdResetState().holding);

  r.now += 2999;  // 2999 ms after hold start (< 3000 ms)
  r.ui.tick(r.now);
  TEST_ASSERT_EQUAL_INT(0, r.store.resets);
  TEST_ASSERT_TRUE(v2->holdResetState().progressPct < 100);

  // Release early (two released samples for release debounce)
  r.touch.push(0, 0, false);
  r.touch.push(0, 0, false);
  r.step(3);
  TEST_ASSERT_FALSE(v2->holdResetState().holding);
  TEST_ASSERT_EQUAL_UINT8(0, v2->holdResetState().progressPct);
  TEST_ASSERT_EQUAL_INT(0, r.store.resets);
  TEST_ASSERT_EQUAL_STRING("HomeNet", r.store.ssid);

  // Hold continuously for >= 3000 ms -> MUST FIRE reset preserving minerKey!
  r.touch.push(holdBtn.cx(), holdBtn.cy(), true);
  r.now += 20;
  r.ui.tick(r.now);
  TEST_ASSERT_TRUE(v2->holdResetState().holding);

  r.now += 1500;
  r.ui.tick(r.now);
  TEST_ASSERT_EQUAL_INT(0, r.store.resets);
  TEST_ASSERT_EQUAL_UINT8(50, v2->holdResetState().progressPct);

  r.now += 1500;  // total 3000 ms
  r.ui.tick(r.now);
  TEST_ASSERT_EQUAL_INT(1, r.store.resets);
  TEST_ASSERT_EQUAL_INT(1, r.act.reboots);
  // Wi-Fi, wallet, and Olostep cleared; minerKey PRESERVED!
  TEST_ASSERT_EQUAL_STRING("", r.store.ssid);
  TEST_ASSERT_EQUAL_STRING("", r.store.pass);
  TEST_ASSERT_EQUAL_STRING("", r.store.wallet);
  TEST_ASSERT_FALSE(r.store.provDone);
  TEST_ASSERT_FALSE(v2->olostepEnabled());
  TEST_ASSERT_TRUE(v2->dvpnEnabled());
  TEST_ASSERT_EQUAL_STRING(kValidKey, r.store.key);
}

// The FRY_TEST bench runner (tests/track-b/fry_test_bench.py, run on the CYD bench board) turns these rects into TAP_RAW coordinates through a
// Python mirror of the geometry. Both sides pin the same numbers (320x240), so a layout change fails here before it makes the bench report
// dead buttons, and a wrong mirror fails there.
static void expectRect(const char* name, Rect r, int x, int y, int w, int h) {
  char msg[96];
  snprintf(msg, sizeof(msg), "%s is (%d,%d,%d,%d), pinned (%d,%d,%d,%d)", name, r.x, r.y, r.w, r.h, x, y, w, h);
  TEST_ASSERT_TRUE_MESSAGE(r.x == x && r.y == y && r.w == w && r.h == h, msg);
}

void test_v2_button_rects_at_320x240_match_the_bench_runner_pin_table() {
  const int W = 320, H = 240;
  expectRect("welcome.screen", gridBtn(kChoiceScreen, 1, 3, W, H), 6, 34, 302, 60);
  expectRect("welcome.app", gridBtn(kChoiceApp, 1, 3, W, H), 6, 100, 302, 60);
  expectRect("app_qr.back", backBtn(W, H), 6, 206, 84, 28);
  expectRect("app_qr.use", v2AppQrUseScreenRect(W, H), 98, 206, 216, 28);
  expectRect("tab0", v2TabRect(HomeTab::Status, W, H), 0, 206, 80, 34);
  expectRect("tab3", v2TabRect(HomeTab::Settings, W, H), 240, 206, 80, 34);
  expectRect("settings.dim", v2SettingsDimRect(W, H), 8, 30, 148, 24);
  expectRect("settings.reset", v2SettingsResetRect(W, H), 164, 142, 148, 24);
  expectRect("hold", v2HoldResetBtnRect(W, H), 164, 194, 148, 38);
  expectRect("hold_cancel", v2HoldCancelBtnRect(W, H), 8, 194, 148, 38);
  expectRect("consent_accept", v2ConsentAcceptRect(W, H), 164, 198, 148, 34);
  expectRect("keep_key", v2KeepKeyRect(W, H), 8, 156, 304, 34);
  // the Home sub-screen rows are literals in touch_ui_v2.cpp (tapped at rect centres by the bench runner)
  expectRect("net_change", Rect{8, (int16_t)(H - 72), (int16_t)(W - 16), 28}, 8, 168, 304, 28);
  expectRect("miner_olo", Rect{8, (int16_t)(H - 70), (int16_t)(W - 16), 26}, 8, 170, 304, 26);
  // keyboard geometry the runner mirrors: key (row 1, col 0 of 10) and function keys
  expectRect("kb.key.r1c0", kbKey(1, 0, 10, W, H), 0, 74, 30, 36);
  expectRect("kb.fn.ok", kbFn(kFnOk, W, H), 270, 188, 43, 36);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_olostep_exact_disclosure_and_optin_consent_gate_reversible);
  RUN_TEST(test_onboarding_enforces_validators_and_5_stage_connect_with_fix_targets);
  RUN_TEST(test_4_tab_home_switching_and_brightness_clamping);
  RUN_TEST(test_screensaver_idle_transition_and_wake_tap_consumed);
  RUN_TEST(test_3s_hold_to_reset_aborts_at_2999ms_and_fires_at_3000ms_preserving_key);
  RUN_TEST(test_v2_button_rects_at_320x240_match_the_bench_runner_pin_table);
  return UNITY_END();
}
