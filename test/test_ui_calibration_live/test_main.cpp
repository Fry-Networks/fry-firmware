// Calibrate resets the stored calibration, but the live touch driver kept applying the OLD transform until a restart, so the four
// calibration taps were measured through the stale correction. Resetting (entering Calibrate) must put the live transform back
// to identity at once, and saving the four points must apply the new transform at once, with no restart in between.
// The test hook is Actions::applyTouchCal; this file compiles with or without it (no `override`), so it is RED on the unfixed tree.
#include <string.h>
#include <unity.h>

#include "../support/raw_touch.h"
#include "../support/ui_fakes.h"

using namespace fry;
using namespace fry::uitest;
using fry::ui::MinerState;

namespace {
struct LiveActions : FakeActions {
  RawTouch* touch = 0;
  int applied = 0;
  int lastAllZero = -1;
  // same effect as ui_glue s_actions -> driverApplyCal -> LgfxTouch::setCal (all-zero -> calFit false -> identity)
  void applyTouchCal(const int16_t cal[8]) {
    applied++;
    bool zero = true;
    for (int i = 0; i < 8; i++)
      if (cal[i]) zero = false;
    lastAllZero = zero ? 1 : 0;
    touch->calOk = ui::calFit(cal, touch->W, touch->H, touch->A);
  }
};

struct LiveRig {
  disp::MemCanvas canvas;
  RawTouch touch;
  FakeStore store;
  FakeStatus status;
  LiveActions act;
  TouchUI ui;
  uint32_t now = 1000;
  int W = 320, H = 240;
  LiveRig() : canvas(320, 240, false) {
    int16_t cal[8];
    for (int i = 0; i < 4; i++) {
      int16_t tx, ty;
      ui::calTarget(i, W, H, &tx, &ty);
      rawOf(tx, ty, &cal[i * 2], &cal[i * 2 + 1]);
    }
    touch.calOk = ui::calFit(cal, W, H, touch.A);  // as loaded from NVS at boot
    act.touch = &touch;
  }
  void step(int n) {
    for (int i = 0; i < n; i++) {
      now += 20;
      ui.tick(now);
    }
  }
  void tapXY(int sx, int sy) {
    int16_t rx, ry;
    rawOf(sx, sy, &rx, &ry);
    touch.push(rx, ry, 900);
    touch.push(rx, ry, 900);
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    step(6);
  }
  void tapRect(const ui::Rect& r) { tapXY(r.cx(), r.cy()); }
  // what the live driver reports for the raw sample of screen position (sx,sy), without touching the UI
  void liveMap(int sx, int sy, int16_t* ox, int16_t* oy) {
    int16_t rx, ry;
    rawOf(sx, sy, &rx, &ry);
    touch.push(rx, ry, 900);
    TouchPoint p;
    touch.read(p);
    *ox = p.x;
    *oy = p.y;
    touch.push(0, 0, 0);
    touch.read(p);
  }
};
}  // namespace

void setUp(void) {}
void tearDown(void) {}

static void toCalibrate(LiveRig& r) {
  r.store.externalWrite("HomeNet", "pw", "FEM-" "0123456789abcdef" "ABCDEF0123456789");
  r.status.s.state = MinerState::Mining;
  r.ui.begin(r.canvas, r.touch, r.store, r.status, r.act);
  r.step(1);
  r.tapRect(ui::dashSettingsBtn(r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_Settings, r.ui.screenId());
  r.tapRect(ui::gridBtn(ui::kSetCalibrate, 2, 4, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_Calibrate, r.ui.screenId());
}

void test_calibrate_reset_makes_the_live_transform_identity_without_restart() {
  LiveRig r;
  int16_t x, y, rx, ry;
  r.liveMap(160, 120, &x, &y);  // before: stored calibration active, raw maps back onto the screen position
  TEST_ASSERT_INT16_WITHIN(2, 160, x);
  TEST_ASSERT_INT16_WITHIN(2, 120, y);
  toCalibrate(r);
  rawOf(160, 120, &rx, &ry);
  r.liveMap(160, 120, &x, &y);
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, r.act.applied, "entering Calibrate must tell the live driver the calibration was reset");
  TEST_ASSERT_EQUAL_INT(1, r.act.lastAllZero);
  TEST_ASSERT_FALSE_MESSAGE(r.touch.calOk, "live transform must be identity after the reset");
  TEST_ASSERT_EQUAL_INT16_MESSAGE(rx, x, "live touch still applies the old calibration after the reset");
  TEST_ASSERT_EQUAL_INT16(ry, y);
}

void test_calibrate_save_applies_the_fitted_transform_without_restart() {
  LiveRig r;
  toCalibrate(r);
  for (int i = 0; i < 4; i++) {
    int16_t tx, ty;
    ui::calTarget(i, r.W, r.H, &tx, &ty);
    r.tapXY(tx, ty);
  }
  TEST_ASSERT_EQUAL_UINT8(ui::S_Settings, r.ui.screenId());
  TEST_ASSERT_EQUAL_INT_MESSAGE(2, r.act.applied, "saving the four points must apply them to the live driver");
  TEST_ASSERT_EQUAL_INT(0, r.act.lastAllZero);
  TEST_ASSERT_TRUE(r.touch.calOk);
  int16_t x, y;
  r.liveMap(160, 120, &x, &y);
  TEST_ASSERT_INT16_WITHIN(2, 160, x);
  TEST_ASSERT_INT16_WITHIN(2, 120, y);
  r.liveMap(40, 200, &x, &y);
  TEST_ASSERT_INT16_WITHIN(2, 40, x);
  TEST_ASSERT_INT16_WITHIN(2, 200, y);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_calibrate_reset_makes_the_live_transform_identity_without_restart);
  RUN_TEST(test_calibrate_save_applies_the_fitted_transform_without_restart);
  return UNITY_END();
}
