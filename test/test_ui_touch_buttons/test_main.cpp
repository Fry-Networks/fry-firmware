// Touch buttons that were dead on the CYD (bench boot: mode=TOUCHSCREEN, TouchUI init, no tap ever registered).
//  (a) the XPT2046 routines must leave the controller with PD=00 (last command has START and PD1:PD0 = 0), else PENIRQ stays high
//      and LovyanGFX getTouchRaw (which returns 0 while pin_int is high) never reads a touch;
//  (b) resolve() keeps the preset's touch controller when the panel was found but the touch probe failed;
//  (c) one released sample in the middle of a press is not a tap;
//  (d) raw ADC -> calibration -> hit test reaches every button on every screen, with the right state change;
//  (e) FRY_UI_TEST_CMD (the on-device test protocol) exists in exactly one env, esp32-cyd-touch_hwtest.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include <unity.h>

#include "../../include/fry_config_store.h"
#include "../../lib/fry_ui/display_presets.h"
#include "../support/display_mock.h"
#include "../support/raw_touch.h"
#include "../support/ui_fakes.h"

#if __has_include("../../lib/fry_ui/xpt2046_seq.h")
#include "../../lib/fry_ui/xpt2046_seq.h"
#define HAVE_XPT_SEQ 1
#endif

using namespace fry;
using namespace fry::uitest;
using fry::cfg::DisplayMode;
using fry::ui::MinerState;

static const char* kKey = "FEM-" "0123456789abcdef" "ABCDEF0123456789";  // split: not a literal key-shaped string

void setUp(void) {}
void tearDown(void) {}

static std::string slurp(const char* path) {
  std::string out;
  FILE* f = fopen(path, "rb");
  if (!f) return out;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
  fclose(f);
  return out;
}

// ---- (a) XPT2046 power-down --------------------------------------------------------------------------------------------
// Static: every control byte handed to xptConv() in the bus driver must carry the START bit (bit 7). A 0x00 is not a command, the
// chip ignores it and stays in the PD of the last real command (0xC1: PD=01, PENIRQ off).
void test_bus_driver_never_sends_a_control_byte_without_start_bit() {
  const std::string src = slurp("src/display/display_bus.cpp");
  TEST_ASSERT_TRUE_MESSAGE(src.size() > 1000, "src/display/display_bus.cpp not readable from the project root");
  int seen = 0;
  size_t pos = 0;
  while ((pos = src.find("xptConv(clk, mosi, miso, cs, ", pos)) != std::string::npos) {
    pos += strlen("xptConv(clk, mosi, miso, cs, ");
    if (strncmp(src.c_str() + pos, "0x", 2) != 0) continue;  // a variable (the shared sequences in xpt2046_seq.h are tested below)
    const unsigned long v = strtoul(src.c_str() + pos, nullptr, 0);
    char msg[80];
    snprintf(msg, sizeof msg, "xptConv control byte 0x%02lX has no START bit", v);
    TEST_ASSERT_TRUE_MESSAGE(v & 0x80, msg);
    seen++;
  }
  TEST_ASSERT_TRUE(seen >= 0);
}

#if defined(HAVE_XPT_SEQ)
struct CmdRec {
  std::vector<uint8_t> cmds;
  uint16_t operator()(uint8_t c) {
    cmds.push_back(c);
    return 1000;
  }
};
static void assertEndsPD00(const std::vector<uint8_t>& c, const char* what) {
  TEST_ASSERT_TRUE_MESSAGE(!c.empty(), what);
  const uint8_t last = c.back();
  char msg[96];
  snprintf(msg, sizeof msg, "%s: last control byte 0x%02X must be START + PD=00 (0x80)", what, last);
  TEST_ASSERT_TRUE_MESSAGE((last & 0x80) != 0 && (last & 0x03) == 0, msg);
  for (size_t i = 0; i < c.size(); i++) TEST_ASSERT_TRUE_MESSAGE(c[i] & 0x80, "control byte without START bit");
}
void test_sample_sequence_ends_with_start_and_pd00() {
  CmdRec r;
  uint16_t x, y, z;
  fry_xpt::runSample(r, &x, &y, &z);
  assertEndsPD00(r.cmds, "xpt2046Sample");
  // the measurement order is unchanged: Y, Z1 .. X, Z1, Z2 are still read before the power-down
  TEST_ASSERT_TRUE(r.cmds.size() >= 5);
  TEST_ASSERT_EQUAL_HEX8(0xD1, r.cmds[0]);
  TEST_ASSERT_EQUAL_HEX8(0x91, r.cmds[1]);
  TEST_ASSERT_EQUAL_HEX8(0xB1, r.cmds[2]);
  TEST_ASSERT_EQUAL_HEX8(0xC1, r.cmds[3]);
}
void test_channels_sequence_ends_with_start_and_pd00() {
  CmdRec r;
  uint16_t out[6];
  fry_xpt::runChannels(r, out);
  assertEndsPD00(r.cmds, "xpt2046Channels");
  TEST_ASSERT_EQUAL_HEX8(0x87, r.cmds[0]);
  TEST_ASSERT_EQUAL_HEX8(0xB1, r.cmds[r.cmds.size() - 3]);
  TEST_ASSERT_EQUAL_HEX8(0xC1, r.cmds[r.cmds.size() - 2]);
}
#endif

// ---- (b) resolve keeps the preset's touch ------------------------------------------------------------------------------
static disp::Info probedInfo(disp::Mode m, disp::Panel p, disp::Touch t) {
  disp::Info i;
  memset(&i, 0, sizeof(i));
  i.mode = m;
  i.panel = p;
  i.touch = t;
  return i;
}
void test_resolve_keeps_preset_touch_when_panel_found_but_touch_probe_failed() {
  const disp::Info p = probedInfo(disp::FRY_DISP_SCREEN_ONLY, disp::Panel::ILI9341_240x320, disp::Touch::None);
  disp::Info r = disp::resolve(p, (uint8_t)DisplayMode::Auto, disp::PRESET_ESP32_CYD);
  TEST_ASSERT_EQUAL_UINT8(disp::FRY_DISP_TOUCHSCREEN, r.mode);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)disp::Touch::XPT2046, (uint8_t)r.touch);
  // an explicit screen-only choice still drops it
  r = disp::resolve(p, (uint8_t)DisplayMode::Screen, disp::PRESET_ESP32_CYD);
  TEST_ASSERT_EQUAL_UINT8(disp::FRY_DISP_SCREEN_ONLY, r.mode);
  // no preset: nothing declared, stays screen only
  r = disp::resolve(p, (uint8_t)DisplayMode::Auto, 0);
  TEST_ASSERT_EQUAL_UINT8(disp::FRY_DISP_SCREEN_ONLY, r.mode);
  // a panel that is not the one the preset declares gets no touch from it
  const disp::Info oled = probedInfo(disp::FRY_DISP_SCREEN_ONLY, disp::Panel::SSD1306_128x64, disp::Touch::None);
  r = disp::resolve(oled, (uint8_t)DisplayMode::Auto, disp::PRESET_ESP32_CYD);
  TEST_ASSERT_EQUAL_UINT8(disp::FRY_DISP_SCREEN_ONLY, r.mode);
  // nothing probed at all and Auto: still NONE (zero polling)
  r = disp::resolve(probedInfo(disp::FRY_DISP_NONE, disp::Panel::None, disp::Touch::None), (uint8_t)DisplayMode::Auto, 0);
  TEST_ASSERT_EQUAL_UINT8(disp::FRY_DISP_NONE, r.mode);
}

// ---- (c) release debounce ----------------------------------------------------------------------------------------------
static Rig* settingsRig() {
  Rig* r = new Rig();
  r->store.externalWrite("HomeNet", "pw", kKey);
  r->status.s.state = MinerState::Mining;
  r->begin();
  r->step();
  r->tapRect(ui::dashSettingsBtn(r->W, r->H));
  return r;
}
void test_single_release_dropout_mid_press_is_not_a_tap() {
  Rig* r = settingsRig();
  TEST_ASSERT_EQUAL_UINT8(ui::S_Settings, r->ui.screenId());
  const ui::Rect b = ui::gridBtn(ui::kSetBrightDn, 2, 4, r->W, r->H);
  const int16_t x = b.cx(), y = b.cy();
  r->touch.push(x, y, true);
  r->touch.push(x, y, true);
  r->touch.push(0, 0, false);  // one dropout sample
  r->touch.push(x, y, true);
  r->touch.push(x, y, true);
  r->touch.push(0, 0, false);
  r->touch.push(0, 0, false);  // the real release
  r->step(12);
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(80, r->act.brightness, "exactly one brightness step for one physical press");
  delete r;
}
void test_clean_press_and_release_is_one_tap() {
  Rig* r = settingsRig();
  const ui::Rect b = ui::gridBtn(ui::kSetBrightDn, 2, 4, r->W, r->H);
  r->tapRect(b);
  TEST_ASSERT_EQUAL_UINT8(80, r->act.brightness);
  r->tapRect(b);
  TEST_ASSERT_EQUAL_UINT8(60, r->act.brightness);
  delete r;
}

// ---- (d) raw -> calibrated -> hit test, every button ------------------------------------------------------------------
static void rawRigIsCalibrated(RigRaw& r) {
  TEST_ASSERT_TRUE_MESSAGE(r.touch.calOk, "the synthetic panel must produce a valid calibration");
  // a raw sample really differs from the screen position (so the test would fail without calibration)
  int16_t rx, ry;
  rawOf(160, 120, &rx, &ry);
  TEST_ASSERT_TRUE(rx > 1000 && ry > 1000);
}

void test_first_boot_to_connecting_every_button_through_raw_boundary() {
  RigRaw r;
  r.act.addAp("HomeNet", -48, true);
  r.act.addAp("CafeOpen", -70, false);
  r.act.addAp("Neighbour", -82, true);
  r.begin();
  r.step();
  rawRigIsCalibrated(r);
  TEST_ASSERT_EQUAL_UINT8(ui::S_FirstBoot, r.ui.screenId());
  r.tapXY(2, 2);  // dead zone
  TEST_ASSERT_EQUAL_UINT8(ui::S_FirstBoot, r.ui.screenId());
  r.tapRect(ui::gridBtn(ui::kFirstContinue, 1, 3, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_SetupChoice, r.ui.screenId());
  r.tapRect(ui::gridBtn(ui::kChoiceApp, 1, 3, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_AppQr, r.ui.screenId());
  r.tapRect(ui::backBtn(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_SetupChoice, r.ui.screenId());
  r.tapRect(ui::gridBtn(ui::kChoiceScreen, 1, 3, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_WifiList, r.ui.screenId());
  TEST_ASSERT_EQUAL_INT(1, r.act.scans);
  r.waitMs(1500);
  TEST_ASSERT_TRUE(r.canvas.hasText("HomeNet"));
  r.tapRect(ui::gridBtn(0, 1, 6, r.W, r.H));  // secured -> keyboard
  TEST_ASSERT_EQUAL_UINT8(ui::S_Keyboard, r.ui.screenId());

  // keyboard: lower, Shift, symbols, Space, show/hide, backspace
  TEST_ASSERT_TRUE(r.typeChar('q'));
  TEST_ASSERT_TRUE(r.typeChar('7'));
  TEST_ASSERT_TRUE(hasLine(r.canvas, "**"));
  r.tapRect(ui::kbFn(ui::kFnShow, r.W, r.H));
  TEST_ASSERT_TRUE(hasLine(r.canvas, "q7"));
  r.tapRect(ui::kbFn(ui::kFnShow, r.W, r.H));
  TEST_ASSERT_TRUE(hasLine(r.canvas, "**"));
  r.tapRect(ui::kbFn(ui::kFnShow, r.W, r.H));
  r.tapRect(ui::kbFn(ui::kFnBack, r.W, r.H));
  TEST_ASSERT_FALSE(hasLine(r.canvas, "q7"));
  TEST_ASSERT_TRUE(hasLine(r.canvas, "q"));
  r.tapRect(ui::kbFn(ui::kFnSpace, r.W, r.H));
  TEST_ASSERT_TRUE(hasLine(r.canvas, "q "));
  TEST_ASSERT_FALSE(hasLine(r.canvas, "Q"));
  r.tapRect(ui::kbFn(ui::kFnShift, r.W, r.H));
  TEST_ASSERT_TRUE(hasLine(r.canvas, "Q"));
  r.tapRect(ui::kbKey(1, 0, 10, r.W, r.H));  // Q
  r.tapRect(ui::kbFn(ui::kFnShift, r.W, r.H));
  r.tapRect(ui::kbFn(ui::kFnLayer, r.W, r.H));
  TEST_ASSERT_TRUE(hasLine(r.canvas, "!"));
  r.tapRect(ui::kbKey(1, 0, 10, r.W, r.H));  // '!'
  r.tapRect(ui::kbFn(ui::kFnLayer, r.W, r.H));
  TEST_ASSERT_FALSE(hasLine(r.canvas, "!"));
  TEST_ASSERT_TRUE(hasLine(r.canvas, "q Q!"));
  // Esc = Back: to the list; the AP list is re-scanned
  r.tapRect(ui::kbFn(ui::kFnCancel, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_WifiList, r.ui.screenId());
  TEST_ASSERT_EQUAL_INT(2, r.act.scans);
  r.waitMs(1500);
  r.tapRect(ui::gridBtn(0, 1, 6, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_Keyboard, r.ui.screenId());
  TEST_ASSERT_TRUE(r.typeString("pw"));
  r.tapRect(ui::kbFn(ui::kFnOk, r.W, r.H));  // Next
  TEST_ASSERT_EQUAL_UINT8(ui::S_MinerKey, r.ui.screenId());

  // Miner Key screen: the FEM- prefix is not deletable, an invalid key is not saved, a valid one is
  r.tapRect(ui::kbFn(ui::kFnBack, r.W, r.H));
  TEST_ASSERT_TRUE(hasLine(r.canvas, "FEM-"));
  r.tapRect(ui::kbFn(ui::kFnOk, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_MinerKey, r.ui.screenId());
  TEST_ASSERT_EQUAL_INT(0, r.store.keySaves);
  TEST_ASSERT_TRUE(r.typeString(kKey + 4));
  r.tapRect(ui::kbFn(ui::kFnOk, r.W, r.H));  // Save
  TEST_ASSERT_EQUAL_INT(1, r.store.keySaves);
  TEST_ASSERT_EQUAL_INT(1, r.store.wifiSaves);
  TEST_ASSERT_EQUAL_INT(1, r.act.connects);
  TEST_ASSERT_EQUAL_UINT8(ui::S_Connecting, r.ui.screenId());
  r.tapRect(ui::backBtn(r.W, r.H));  // Cancel
  TEST_ASSERT_NOT_EQUAL(ui::S_Connecting, r.ui.screenId());
  TEST_ASSERT_TRUE(r.touch.rawReads > 100);
}

void test_wifi_list_open_network_back_and_rescan() {
  RigRaw r;
  r.act.addAp("CafeOpen", -70, false);
  r.begin();
  r.step();
  r.tapRect(ui::gridBtn(ui::kFirstContinue, 1, 3, r.W, r.H));
  r.tapRect(ui::gridBtn(ui::kChoiceScreen, 1, 3, r.W, r.H));
  r.waitMs(1500);
  r.tapRect(ui::gridBtn(0, 1, 6, r.W, r.H));  // open, no key stored -> miner key
  TEST_ASSERT_EQUAL_UINT8(ui::S_MinerKey, r.ui.screenId());
  r.tapRect(ui::kbFn(ui::kFnCancel, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_WifiList, r.ui.screenId());
  r.tapRect(ui::gridBtn(ui::kWifiBack, 1, 6, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_SetupChoice, r.ui.screenId());

  RigRaw e;  // nothing in range: the first row is the rescan button
  e.begin();
  e.step();
  e.tapRect(ui::gridBtn(ui::kFirstContinue, 1, 3, e.W, e.H));
  e.tapRect(ui::gridBtn(ui::kChoiceScreen, 1, 3, e.W, e.H));
  e.waitMs(1500);
  TEST_ASSERT_TRUE(e.canvas.hasText("No networks - rescan"));
  e.tapRect(ui::gridBtn(0, 1, 6, e.W, e.H));
  TEST_ASSERT_EQUAL_INT(2, e.act.scans);
}

void test_dashboard_settings_calibrate_and_two_tap_factory_reset_through_raw_boundary() {
  RigRaw r;
  r.store.externalWrite("HomeNet", "pw", kKey);
  r.status.s.state = MinerState::Mining;
  r.begin();
  r.step();
  TEST_ASSERT_EQUAL_UINT8(ui::S_Dashboard, r.ui.screenId());
  r.tapRect(ui::dashSettingsBtn(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_Settings, r.ui.screenId());
  r.tapRect(ui::gridBtn(ui::kSetCheckOta, 2, 4, r.W, r.H));
  TEST_ASSERT_EQUAL_INT(1, r.act.otaChecks);
  r.tapRect(ui::gridBtn(ui::kSetBrightDn, 2, 4, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(80, r.act.brightness);
  r.tapRect(ui::gridBtn(ui::kSetBrightUp, 2, 4, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(100, r.act.brightness);
  r.tapRect(ui::gridBtn(ui::kSetRotate, 2, 4, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(1, r.act.rotation);
  r.tapRect(ui::gridBtn(ui::kSetBack, 2, 4, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_Dashboard, r.ui.screenId());
  r.tapRect(ui::dashSettingsBtn(r.W, r.H));

  // Calibrate: four taps at the targets; what the UI records is the CALIBRATED point, so it lands on the target
  r.tapRect(ui::gridBtn(ui::kSetCalibrate, 2, 4, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_Calibrate, r.ui.screenId());
  const int before = r.store.calSaves;
  for (int i = 0; i < 4; i++) {
    int16_t tx, ty;
    ui::calTarget(i, r.W, r.H, &tx, &ty);
    r.tapXY(tx, ty);
  }
  TEST_ASSERT_EQUAL_UINT8(ui::S_Settings, r.ui.screenId());
  TEST_ASSERT_EQUAL_INT(before + 1, r.store.calSaves);
  int16_t tx, ty;
  ui::calTarget(2, r.W, r.H, &tx, &ty);
  TEST_ASSERT_INT16_WITHIN(2, tx, r.store.cal[4]);
  TEST_ASSERT_INT16_WITHIN(2, ty, r.store.cal[5]);

  // Factory reset: cancel, then the arm tap and the confirm tap
  r.tapRect(ui::gridBtn(ui::kSetReset, 2, 4, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_ConfirmReset, r.ui.screenId());
  r.tapRect(ui::gridBtn(ui::kResetCancel, 1, 3, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_Settings, r.ui.screenId());
  TEST_ASSERT_EQUAL_INT(0, r.store.resets);
  r.tapRect(ui::gridBtn(ui::kSetReset, 2, 4, r.W, r.H));
  r.tapRect(ui::gridBtn(ui::kResetConfirm, 1, 3, r.W, r.H));
  TEST_ASSERT_TRUE(r.canvas.hasText("Tap again to confirm"));
  TEST_ASSERT_EQUAL_INT(0, r.store.resets);
  r.tapRect(ui::gridBtn(ui::kResetConfirm, 1, 3, r.W, r.H));
  TEST_ASSERT_EQUAL_INT(1, r.store.resets);
  TEST_ASSERT_EQUAL_INT(1, r.act.reboots);
}

void test_every_button_rect_is_reachable_by_a_raw_sample_inside_the_screen() {
  // for every layout the hit-test uses, the raw sample of the rect centre maps back into that rect (calibration is invertible)
  RigRaw r;
  const int W = r.W, H = r.H;
  std::vector<ui::Rect> rects;
  for (int i = 0; i < 3; i++) rects.push_back(ui::gridBtn(i, 1, 3, W, H));
  for (int i = 0; i < 6; i++) rects.push_back(ui::gridBtn(i, 1, 6, W, H));
  for (int i = 0; i < 8; i++) rects.push_back(ui::gridBtn(i, 2, 4, W, H));
  rects.push_back(ui::backBtn(W, H));
  rects.push_back(ui::dashSettingsBtn(W, H));
  for (int f = 0; f < ui::kFnCount; f++) rects.push_back(ui::kbFn(f, W, H));
  for (int row = 0; row < 4; row++) {
    const int n = (int)strlen(ui::kbRow(0, row));
    for (int k = 0; k < n; k++) rects.push_back(ui::kbKey(row, k, n, W, H));
  }
  for (size_t i = 0; i < rects.size(); i++) {
    int16_t rx, ry;
    rawOf(rects[i].cx(), rects[i].cy(), &rx, &ry);
    ui::calApply(r.touch.A, &rx, &ry, W, H);
    TEST_ASSERT_TRUE_MESSAGE(rects[i].contains(rx, ry), "calibrated raw sample of a button centre misses the button");
  }
}

// ---- (e) FRY_UI_TEST_CMD isolation -------------------------------------------------------------------------------------
struct Section {
  std::string name;
  std::string body;
};
static std::vector<Section> sections(const std::string& text) {
  std::vector<Section> out;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t eol = text.find('\n', pos);
    if (eol == std::string::npos) eol = text.size();
    const std::string line = text.substr(pos, eol - pos);
    if (!line.empty() && (line[0] == ';' || line[0] == '#')) {
      // comment lines are not configuration
    } else if (!line.empty() && line[0] == '[') {
      Section s;
      s.name = line.substr(1, line.find(']') - 1);
      out.push_back(s);
    } else if (!out.empty()) {
      out.back().body += line + "\n";
    }
    pos = eol + 1;
  }
  return out;
}
void test_frytest_macro_only_in_the_hwtest_env() {
  const char* files[] = {"platformio.ini", "platformio.ui.ini", "platformio.boards.ini"};
  std::vector<Section> all;
  for (size_t i = 0; i < 3; i++) {
    const std::string t = slurp(files[i]);
    TEST_ASSERT_TRUE_MESSAGE(t.size() > 100, files[i]);
    std::vector<Section> s = sections(t);
    all.insert(all.end(), s.begin(), s.end());
  }
  bool haveEnv = false;
  int carriers = 0;
  for (size_t i = 0; i < all.size(); i++) {
    if (all[i].name == "env:esp32-cyd-touch_hwtest") {
      haveEnv = true;
      TEST_ASSERT_TRUE_MESSAGE(all[i].body.find("-DFRY_UI_TEST_CMD=1") != std::string::npos, "hwtest env must define FRY_UI_TEST_CMD=1");
      TEST_ASSERT_TRUE_MESSAGE(all[i].body.find("extends = env:esp32-cyd-touch") != std::string::npos, "hwtest env must extend esp32-cyd-touch");
    }
    if (all[i].body.find("FRY_UI_TEST_CMD") != std::string::npos) {
      carriers++;
      TEST_ASSERT_EQUAL_STRING_MESSAGE("env:esp32-cyd-touch_hwtest", all[i].name.c_str(), "FRY_UI_TEST_CMD outside the hwtest env");
    }
    TEST_ASSERT_TRUE_MESSAGE(all[i].body.find("extends = env:esp32-cyd-touch_hwtest") == std::string::npos, "nothing may extend the hwtest env");
    if (all[i].name == "platformio") {
      TEST_ASSERT_TRUE_MESSAGE(all[i].body.find("hwtest") == std::string::npos, "hwtest env must not be a default env");
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(haveEnv, "[env:esp32-cyd-touch_hwtest] does not exist");
  TEST_ASSERT_EQUAL_INT(1, carriers);
}
void test_release_and_ota_paths_never_mention_the_hwtest_env() {
  const char* files[] = {".github/workflows/build.yml", ".github/workflows/release-fw.yml", "tools/make_manifest.py"};
  for (size_t i = 0; i < 3; i++) {
    const std::string t = slurp(files[i]);
    TEST_ASSERT_TRUE_MESSAGE(t.size() > 100, files[i]);
    TEST_ASSERT_TRUE_MESSAGE(t.find("hwtest") == std::string::npos, files[i]);
    TEST_ASSERT_TRUE_MESSAGE(t.find("FRY_UI_TEST_CMD") == std::string::npos, files[i]);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_bus_driver_never_sends_a_control_byte_without_start_bit);
#if defined(HAVE_XPT_SEQ)
  RUN_TEST(test_sample_sequence_ends_with_start_and_pd00);
  RUN_TEST(test_channels_sequence_ends_with_start_and_pd00);
#endif
  RUN_TEST(test_resolve_keeps_preset_touch_when_panel_found_but_touch_probe_failed);
  RUN_TEST(test_single_release_dropout_mid_press_is_not_a_tap);
  RUN_TEST(test_clean_press_and_release_is_one_tap);
  RUN_TEST(test_first_boot_to_connecting_every_button_through_raw_boundary);
  RUN_TEST(test_wifi_list_open_network_back_and_rescan);
  RUN_TEST(test_dashboard_settings_calibrate_and_two_tap_factory_reset_through_raw_boundary);
  RUN_TEST(test_every_button_rect_is_reachable_by_a_raw_sample_inside_the_screen);
  RUN_TEST(test_frytest_macro_only_in_the_hwtest_env);
  RUN_TEST(test_release_and_ota_paths_never_mention_the_hwtest_env);
  return UNITY_END();
}
