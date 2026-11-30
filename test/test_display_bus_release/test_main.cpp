// Bus::release() must return EVERY pin the probe drove to INPUT, including the touch RST the probe now pulses (a CST816S / GT911 would
// otherwise keep being driven after the probe). The pin list is lib/fry_ui busReleasePins(); on the tree without it the shim is the
// old list, which lacked touchRst.
#include <unity.h>

#include "../../lib/fry_ui/display_presets.h"

using namespace fry::disp;

void setUp(void) {}
void tearDown(void) {}

#if !defined(FRY_HAVE_BUS_RELEASE_PINS)
static size_t busReleasePinsImpl(const BoardPins& p, int xc, int xm, int xi, int out[16]) {  // the old list
  const int all[] = {p.sda, p.scl, p.spiSck, p.spiMosi, p.spiMiso, p.tftCs, p.tftDc, p.touchCs, p.touchIrq, p.touchSda, p.touchScl, xc, xm, xi};
  size_t n = 0;
  for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++)
    if (all[i] >= 0 && !pinForbidden(p, all[i])) out[n++] = all[i];
  return n;
}
#else
#define busReleasePinsImpl busReleasePins
#endif

static bool has(const int* a, size_t n, int v) {
  for (size_t i = 0; i < n; i++)
    if (a[i] == v) return true;
  return false;
}

void test_release_list_includes_touch_reset_pin_and_skips_unused_and_forbidden() {
  BoardPins p;
  TEST_ASSERT_TRUE(presetPins(PRESET_ESP32S3_CAPTOUCH, p));
  TEST_ASSERT_EQUAL_INT(6, p.touchRst);
  int out[16];
  const size_t n = busReleasePinsImpl(p, -1, -1, -1, out);
  TEST_ASSERT_TRUE_MESSAGE(has(out, n, 6), "touch RST (pulsed by the probe) must be released to INPUT");
  TEST_ASSERT_TRUE(has(out, n, p.touchSda) && has(out, n, p.touchScl) && has(out, n, p.touchIrq));
  for (size_t i = 0; i < n; i++) {
    TEST_ASSERT_TRUE(out[i] >= 0);
    TEST_ASSERT_FALSE(pinForbidden(p, out[i]));
  }
}

void test_release_list_keeps_the_bit_banged_xpt_pins() {
  BoardPins p;
  TEST_ASSERT_TRUE(presetPins(PRESET_ESP32_CYD, p));
  int out[16];
  const size_t n = busReleasePinsImpl(p, 25, 32, 39, out);
  TEST_ASSERT_TRUE(has(out, n, 25) && has(out, n, 32) && has(out, n, 39));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_release_list_includes_touch_reset_pin_and_skips_unused_and_forbidden);
  RUN_TEST(test_release_list_keeps_the_bit_banged_xpt_pins);
  return UNITY_END();
}
