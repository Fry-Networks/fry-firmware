// Fleet-safety scope of the boot probe (unified default images): a miner with unknown wiring only ever gets the
// bounded I2C probe on the default I2C pins. SPI / TFT / XPT2046 probing needs a board preset or an explicit
// display_mode (screen / touch). NONE leaves nothing to poll. S3 forbidden pins (GPIO19-20, 26-37) are never used.
#include <unity.h>

#include "../../include/fry_config_store.h"
#include "../../lib/fry_ui/display_presets.h"
#include "../support/display_mock.h"

using namespace fry;
using namespace fry::disp;
using fry::cfg::DisplayMode;

void setUp(void) {}
void tearDown(void) {}

namespace {
struct CountHook : BusHook {
  int selects = 0, releases = 0;
  void select(uint8_t, const BoardPins&) override { selects++; }
  void release(const BoardPins&) override { releases++; }
};

void cydPanel(disptest::MockBus& b) {
  b.tftMode = 1;
  b.idD3[0] = 0x00; b.idD3[1] = 0x93; b.idD3[2] = 0x41;
  b.id04[0] = 0x00; b.id04[1] = 0x93; b.id04[2] = 0x41;
  b.xptPresent = true;
}
const uint8_t kEsp32Cands[2] = {PRESET_ESP32_OLED, PRESET_ESP32_CYD};
const uint8_t kS3Cands[3] = {PRESET_ESP32S3_CAPTOUCH, PRESET_ESP32S3_TFT, PRESET_ESP32S3_OLED};
}  // namespace

void test_scope_policy() {
  TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::I2cDefault, (uint8_t)probeScope(0, (uint8_t)DisplayMode::Auto));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::Off, (uint8_t)probeScope(0, (uint8_t)DisplayMode::None));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::Off, (uint8_t)probeScope(PRESET_ESP32_CYD, (uint8_t)DisplayMode::None));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::Preset, (uint8_t)probeScope(PRESET_ESP32_CYD, (uint8_t)DisplayMode::Auto));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::Candidates, (uint8_t)probeScope(0, (uint8_t)DisplayMode::Screen));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::Candidates, (uint8_t)probeScope(0, (uint8_t)DisplayMode::Touch));
}

void test_no_preset_auto_issues_no_spi_ops_even_with_a_cyd_attached() {
  disptest::MockBus b;
  cydPanel(b);  // a CYD is wired up, but nothing says so
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t r = bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_UINT8(0, r);
  TEST_ASSERT_EQUAL_UINT8(FRY_DISP_NONE, best.mode);
  TEST_ASSERT_FALSE(have);
  TEST_ASSERT_EQUAL_INT(0, b.spiReads);
  TEST_ASSERT_EQUAL_INT(0, b.pullSets);
  TEST_ASSERT_EQUAL_INT(0, b.xptSamples);
  // only the default I2C pins 21 / 22 were ever used
  for (int i = 0; i < b.nPins; i++) TEST_ASSERT_TRUE(b.pinsUsed[i] == 21 || b.pinsUsed[i] == 22);
  TEST_ASSERT_TRUE(b.i2cBegins >= 1);
}

void test_no_preset_auto_finds_i2c_oled_on_default_pins() {
  disptest::MockBus b;
  b.oled3C = true;
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t r = bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_OLED, r);
  TEST_ASSERT_EQUAL_UINT8(FRY_DISP_SCREEN_ONLY, best.mode);
  TEST_ASSERT_TRUE(have);
  TEST_ASSERT_EQUAL_INT(-1, pins.spiSck);
  TEST_ASSERT_EQUAL_INT(-1, pins.tftCs);
  TEST_ASSERT_EQUAL_INT(0, b.spiReads);
  TEST_ASSERT_EQUAL_INT(0, b.xptSamples);
}

void test_none_result_means_resolve_none_and_no_polling() {
  disptest::MockBus b;  // nothing wired
  Info best;
  BoardPins pins;
  bool have = false;
  bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  const Info res = resolve(best, (uint8_t)DisplayMode::Auto, 0);
  TEST_ASSERT_EQUAL_UINT8(FRY_DISP_NONE, res.mode);
  TEST_ASSERT_FALSE(shouldPoll(res.mode));
  TEST_ASSERT_FALSE(wantsTouchPolling(res.mode));
  TEST_ASSERT_EQUAL_UINT32(0, loopIntervalMs(res.mode));
}

void test_display_mode_none_touches_nothing_at_all() {
  disptest::MockBus b;
  cydPanel(b);
  b.oled3C = true;
  Info best;
  BoardPins pins;
  bool have = false;
  bootProbe(PRESET_ESP32_CYD, (uint8_t)DisplayMode::None, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_INT(0, b.calls);
  TEST_ASSERT_EQUAL_UINT8(FRY_DISP_NONE, best.mode);
}

void test_preset_enables_spi_probe() {
  disptest::MockBus b;
  cydPanel(b);
  CountHook h;
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t r = bootProbe(PRESET_ESP32_CYD, (uint8_t)DisplayMode::Auto, PRESET_ESP32_OLED, kEsp32Cands, 2, b, &h, 400, best, pins, have);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, r);
  TEST_ASSERT_EQUAL_UINT8(FRY_DISP_TOUCHSCREEN, best.mode);
  TEST_ASSERT_TRUE(b.spiReads > 0);
  TEST_ASSERT_TRUE(b.xptSamples > 0);
  TEST_ASSERT_EQUAL_INT(1, h.selects);
}

void test_explicit_screen_mode_without_preset_tries_candidates() {
  disptest::MockBus b;
  cydPanel(b);
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t r = bootProbe(0, (uint8_t)DisplayMode::Touch, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, r);
  TEST_ASSERT_EQUAL_UINT8(FRY_DISP_TOUCHSCREEN, best.mode);
  TEST_ASSERT_TRUE(b.spiReads > 0);
}

void test_s3_auto_never_touches_forbidden_or_spi_pins() {
  disptest::MockBus b;
  cydPanel(b);
  Info best;
  BoardPins pins;
  bool have = false;
  bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32S3_OLED, kS3Cands, 3, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_INT(0, b.spiReads);
  TEST_ASSERT_EQUAL_INT(0, b.xptSamples);
  for (int i = 0; i < b.nPins; i++) {
    const int p = b.pinsUsed[i];
    TEST_ASSERT_TRUE(p == 8 || p == 9);
    TEST_ASSERT_FALSE(p == 19 || p == 20 || (p >= 26 && p <= 37));
  }
}

void test_s3_explicit_candidates_never_touch_forbidden_pins() {
  disptest::MockBus b;
  b.everythingTimesOut = false;
  Info best;
  BoardPins pins;
  bool have = false;
  bootProbe(0, (uint8_t)DisplayMode::Screen, PRESET_ESP32S3_OLED, kS3Cands, 3, b, nullptr, 400, best, pins, have);
  for (int i = 0; i < b.nPins; i++) {
    const int p = b.pinsUsed[i];
    TEST_ASSERT_FALSE(p == 19 || p == 20 || (p >= 26 && p <= 37));
  }
}

// ---- v0.4.35: idle-gated I2C recovery (fleet safety) --------------------------------------------------------------------------
// An unknown board's GPIO21/22 (S3: 8/9) may be another circuit's push-pull output: an idle bus gets no recovery clocks and no 0x7E probe.

void test_idle_bus_no_preset_auto_issues_zero_recovery_and_no_0x7e() {
  disptest::MockBus b;
  b.busIdle = true;  // nothing attached, both lines read HIGH
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t r = bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_UINT8(0, r);
  TEST_ASSERT_EQUAL_UINT8(FRY_DISP_NONE, best.mode);
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, b.recovers, "an idle bus must get no 9-clock recovery");
  TEST_ASSERT_EQUAL_INT(0, b.recoverWhileIdle);
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, b.probed7E, "an idle bus must not be probed at the reserved address 0x7E");
  TEST_ASSERT_EQUAL_INT_MESSAGE(2, b.i2cProbes, "only 0x3C and 0x3D are probed");
  TEST_ASSERT_EQUAL_INT(1, b.idleChecks);
  TEST_ASSERT_EQUAL_INT(0, b.spiReads);
  TEST_ASSERT_EQUAL_INT(0, b.xptSamples);
  TEST_ASSERT_EQUAL_INT(0, b.pullSets);
  for (int i = 0; i < b.nPins; i++) TEST_ASSERT_TRUE(b.pinsUsed[i] == 21 || b.pinsUsed[i] == 22);
  for (int p = 2; p <= 39; p++)
    if (p != 21 && p != 22) TEST_ASSERT_FALSE_MESSAGE(b.pinWasUsed(p), "GPIO 2/12/13/14/15 (and every pin but 21/22) stay untouched");
}

void test_idle_check_is_read_only_and_runs_before_the_bus_is_opened() {
  disptest::MockBus b;
  b.busIdle = true;
  Info best;
  BoardPins pins;
  bool have = false;
  bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_TRUE(b.firstIdleSeq >= 0 && b.firstBeginSeq >= 0);
  TEST_ASSERT_TRUE_MESSAGE(b.firstIdleSeq < b.firstBeginSeq, "i2cBusIdle must run before i2cBegin hands the pins to the I2C peripheral");
}

void test_stuck_bus_still_recovers_bounded() {
  disptest::MockBus b;
  b.busIdle = false;  // a line reads low
  b.i2cAckAll = true;  // and the bus ACKs everything: a slave holding SDA
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t r = bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_UINT8(0, r);
  TEST_ASSERT_EQUAL_UINT8(FRY_DISP_NONE, best.mode);
  TEST_ASSERT_TRUE_MESSAGE(b.recovers >= 1, "a stuck bus is still recovered");
  TEST_ASSERT_TRUE_MESSAGE(b.recovers <= 4, "recovery stays bounded");
  TEST_ASSERT_TRUE_MESSAGE(b.probed7E >= 1, "a busy bus keeps the reserved-address stuck check");
}

void test_busy_bus_without_a_stuck_slave_keeps_the_old_path() {
  disptest::MockBus b;
  b.busIdle = false;  // unknown / busy, but nothing ACKs 0x7E
  b.oled3C = true;
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t r = bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_OLED, r);
  TEST_ASSERT_EQUAL_INT(1, b.recovers);  // exactly the pre-0.4.35 sequence: one recovery, then 0x7E, 0x3C
  TEST_ASSERT_EQUAL_INT(1, b.probed7E);
}

void test_oled_on_idle_bus_still_detected() {
  disptest::MockBus b;
  b.busIdle = true;
  b.oled3C = true;
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t r = bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_OLED, r);
  TEST_ASSERT_EQUAL_UINT8(FRY_DISP_SCREEN_ONLY, best.mode);
  TEST_ASSERT_EQUAL_UINT8(0x3C, best.i2cAddr);
  TEST_ASSERT_TRUE(have);
  TEST_ASSERT_EQUAL_INT(0, b.recovers);
  TEST_ASSERT_EQUAL_INT(0, b.probed7E);

  disptest::MockBus d;  // the 0x3D strap
  d.busIdle = true;
  d.oled3D = true;
  Info best2;
  BoardPins pins2;
  bool have2 = false;
  const uint8_t r2 = bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32_OLED, kEsp32Cands, 2, d, nullptr, 400, best2, pins2, have2);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_OLED, r2);
  TEST_ASSERT_EQUAL_UINT8(0x3D, best2.i2cAddr);
  TEST_ASSERT_EQUAL_INT(0, d.recovers);
}

void test_s3_default_i2c_pins_also_skip_recovery_on_an_idle_bus() {
  disptest::MockBus b;
  b.busIdle = true;
  Info best;
  BoardPins pins;
  bool have = false;
  bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32S3_OLED, kS3Cands, 3, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_INT(0, b.recovers);
  TEST_ASSERT_EQUAL_INT(0, b.probed7E);
  for (int i = 0; i < b.nPins; i++) TEST_ASSERT_TRUE(b.pinsUsed[i] == 8 || b.pinsUsed[i] == 9);
}

// ---- F6: where the touch-path recovery pulses can run -----------------------------------------------------------------------------
// detectI2cTouch() recovers the bus when a touch controller ACKed but its register read failed. That code is reached only after a
// display panel answered on the scope's own pins AND the scope declares a separate touch I2C bus (only PRESET_ESP32S3_CAPTOUCH does).
// The no-preset Auto scope strips the touch pins (i2cOnlyPins), so an unknown board can never get there; the owner's explicit
// mode 2/3 sweep gets there only past a matched panel. Every zero below has a positive control (the last test).

void test_no_preset_auto_never_reaches_the_touch_path_even_with_a_touch_controller_that_acks() {
  disptest::MockBus b;
  b.busIdle = true;
  b.oled3C = true;             // a display on the default I2C pins ...
  b.addReg(0x15, 0xA7, 0xB5);  // ... and a controller that ACKs at 0x15 but whose reads fail (a stuck slave)
  b.ackOnlyNoRead = true;
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t r = bootProbe(0, (uint8_t)DisplayMode::Auto, PRESET_ESP32S3_OLED, kS3Cands, 3, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32S3_OLED, r);
  TEST_ASSERT_EQUAL_UINT8(FRY_DISP_SCREEN_ONLY, best.mode);
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, b.recovers, "no touch-path recovery may run on a no-preset board in Auto");
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, b.i2cProbes, "only the OLED address is probed: the touch addresses are never asked");
  TEST_ASSERT_EQUAL_INT(0, b.i2cReads);
  TEST_ASSERT_FALSE(b.pinWasUsed(4));
  TEST_ASSERT_FALSE(b.pinWasUsed(5));
  TEST_ASSERT_FALSE(b.pinWasUsed(6));
}

void test_explicit_sweep_without_a_matched_panel_never_runs_a_touch_recovery() {
  disptest::MockBus b;
  b.busIdle = true;
  b.addReg(0x15, 0xA7, 0xB5);  // a controller that would ACK, but there is no display for it
  b.ackOnlyNoRead = true;
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t r = bootProbe(0, (uint8_t)DisplayMode::Touch, PRESET_ESP32S3_OLED, kS3Cands, 3, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_UINT8(0, r);
  TEST_ASSERT_EQUAL_INT(0, b.recovers);
  TEST_ASSERT_FALSE_MESSAGE(b.pinWasUsed(4) || b.pinWasUsed(5) || b.pinWasUsed(6), "the touch bus is not opened without a panel");
}

void test_touch_recovery_runs_only_with_a_matched_panel_on_a_declared_touch_bus_and_is_bounded() {
  // The positive control for the two tests above: preset CAPTOUCH, panel present, controller ACKs but reads fail.
  disptest::MockBus b;
  b.busIdle = true;
  b.tftMode = 1;
  b.idD3[0] = 0x00; b.idD3[1] = 0x93; b.idD3[2] = 0x41;
  b.id04[0] = 0x00; b.id04[1] = 0x93; b.id04[2] = 0x41;
  b.addReg(0x15, 0xA7, 0xB5);
  b.ackOnlyNoRead = true;
  Info best;
  BoardPins pins;
  bool have = false;
  bootProbe(PRESET_ESP32S3_CAPTOUCH, (uint8_t)DisplayMode::Auto, PRESET_ESP32S3_OLED, kS3Cands, 3, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_TRUE_MESSAGE(b.recovers >= 1, "control: the recovery path exists and is reachable here");
  TEST_ASSERT_TRUE(b.recovers <= 3);
  TEST_ASSERT_TRUE(b.pinWasUsed(4) && b.pinWasUsed(5));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_scope_policy);
  RUN_TEST(test_no_preset_auto_issues_no_spi_ops_even_with_a_cyd_attached);
  RUN_TEST(test_no_preset_auto_finds_i2c_oled_on_default_pins);
  RUN_TEST(test_none_result_means_resolve_none_and_no_polling);
  RUN_TEST(test_display_mode_none_touches_nothing_at_all);
  RUN_TEST(test_preset_enables_spi_probe);
  RUN_TEST(test_explicit_screen_mode_without_preset_tries_candidates);
  RUN_TEST(test_s3_auto_never_touches_forbidden_or_spi_pins);
  RUN_TEST(test_s3_explicit_candidates_never_touch_forbidden_pins);
  RUN_TEST(test_idle_bus_no_preset_auto_issues_zero_recovery_and_no_0x7e);
  RUN_TEST(test_idle_check_is_read_only_and_runs_before_the_bus_is_opened);
  RUN_TEST(test_stuck_bus_still_recovers_bounded);
  RUN_TEST(test_busy_bus_without_a_stuck_slave_keeps_the_old_path);
  RUN_TEST(test_oled_on_idle_bus_still_detected);
  RUN_TEST(test_s3_default_i2c_pins_also_skip_recovery_on_an_idle_bus);
  RUN_TEST(test_no_preset_auto_never_reaches_the_touch_path_even_with_a_touch_controller_that_acks);
  RUN_TEST(test_explicit_sweep_without_a_matched_panel_never_runs_a_touch_recovery);
  RUN_TEST(test_touch_recovery_runs_only_with_a_matched_panel_on_a_declared_touch_bus_and_is_bounded);
  return UNITY_END();
}
