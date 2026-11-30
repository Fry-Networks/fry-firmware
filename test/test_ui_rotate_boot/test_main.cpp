// Settings>Rotate cycles the panel rotation from TouchUI's own counter. canvas_lgfx.cpp boots a portrait-native panel in rotation 1
// (landscape) but the counter started at 0, so the first Rotate tap sent rotation 1 -> 1 (no visible change) and four taps ended back at
// portrait. The counter must start at the rotation the panel really is in (Actions::bootRotation). Compiles with or without the hook.
#include <unity.h>

#include "../support/ui_fakes.h"

using namespace fry;
using namespace fry::uitest;

namespace {
struct BootRot1 : FakeActions {
  uint8_t bootRotation() { return 1; }  // no `override`: this file also builds (and fails) on the tree without the hook
};
struct R {
  disp::MemCanvas canvas;
  FakeTouch touch;
  FakeStore store;
  FakeStatus status;
  BootRot1 act;
  TouchUI ui;
  uint32_t now = 1000;
  R() : canvas(320, 240, false) {}
  void tapRect(const ui::Rect& r) {
    touch.tap(r.cx(), r.cy());
    for (int i = 0; i < 3; i++) {
      now += 20;
      ui.tick(now);
    }
  }
};
}  // namespace

void setUp(void) {}
void tearDown(void) {}

void test_first_rotate_tap_leaves_the_boot_rotation() {
  R r;
  r.store.externalWrite("HomeNet", "pw", "FEM-" "0123456789abcdef" "ABCDEF0123456789");
  r.status.s.state = ui::MinerState::Mining;
  r.ui.begin(r.canvas, r.touch, r.store, r.status, r.act);
  r.ui.tick(r.now += 20);
  r.tapRect(ui::dashSettingsBtn(320, 240));
  TEST_ASSERT_EQUAL_UINT8(ui::S_Settings, r.ui.screenId());
  r.tapRect(ui::gridBtn(ui::kSetRotate, 2, 4, 320, 240));
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(2, r.act.rotation, "first Rotate tap from boot rotation 1 must move to 2, not stay at 1");
  r.tapRect(ui::gridBtn(ui::kSetRotate, 2, 4, 320, 240));
  TEST_ASSERT_EQUAL_UINT8(3, r.act.rotation);
  r.tapRect(ui::gridBtn(ui::kSetRotate, 2, 4, 320, 240));
  r.tapRect(ui::gridBtn(ui::kSetRotate, 2, 4, 320, 240));
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(1, r.act.rotation, "four taps return to the boot rotation");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_first_rotate_tap_leaves_the_boot_rotation);
  return UNITY_END();
}
