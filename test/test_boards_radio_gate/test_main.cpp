// D5: the radio gate and the anti-lockout boot guard, pure logic (lib/fry_core/radio_gate.h, lib/fry_core/boot_guard.h).
// Background: the D4R2 bench run showed the arduino-pico core's CheckPicoW() heuristic (cyw43_wrappers.cpp:116-145) calling a real Pico W "not a
// Pico W" (isPicoW=0 gp25=f31/d0/l0 adc29=664), so cyw43_arch_init was never called, the async context stayed NULL and the first WiFi call faulted.
// The firmware now owns the init (src/hal/radio_rp2040.cpp), keeps its return code, and every WiFi entry asks radioReady() first.
#include <unity.h>

#include <cstring>

#include "boot_guard.h"
#include "breadcrumb.h"
#include "crash_marker.h"
#include "radio_gate.h"

void setUp() {}
void tearDown() {}

// ---- radio gate ------------------------------------------------------------------------------------------------------------------------
void test_gate_ready_after_rc_zero_with_a_context() {
  fry::RadioGate g;
  g.initDone(0);
  TEST_ASSERT_TRUE(g.ready);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::Proceed), static_cast<int>(fry::radioGateCheck(g, 1000, true)));
}

void test_gate_never_proceeds_with_a_null_context_even_after_rc_zero() {
  fry::RadioGate g;
  g.initDone(0);
  TEST_ASSERT_NOT_EQUAL(static_cast<int>(fry::RadioAct::Proceed), static_cast<int>(fry::radioGateCheck(g, 1000, false)));
}

void test_gate_before_any_init_is_not_ready_rc_is_the_never_called_marker() {
  fry::RadioGate g;
  TEST_ASSERT_FALSE(g.ready);
  TEST_ASSERT_EQUAL_INT(fry::kRadioRcNeverCalled, g.rc);
}

void test_gate_failure_logs_once_then_skips_then_retries_once_after_2s() {
  fry::RadioGate g;
  g.initDone(-1);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::LogAndSkip), static_cast<int>(fry::radioGateCheck(g, 5000, false)));
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::Skip), static_cast<int>(fry::radioGateCheck(g, 5001, false)));
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::Skip), static_cast<int>(fry::radioGateCheck(g, 6999, false)));
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::RetryNow), static_cast<int>(fry::radioGateCheck(g, 7000, false)));
  // the caller retried and it failed again: never a second retry, never a second log
  g.initDone(-1);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::Skip), static_cast<int>(fry::radioGateCheck(g, 9000, false)));
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::Skip), static_cast<int>(fry::radioGateCheck(g, 900000, false)));
}

void test_gate_retry_success_makes_the_radio_ready() {
  fry::RadioGate g;
  g.initDone(-7);
  (void)fry::radioGateCheck(g, 100, false);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::RetryNow), static_cast<int>(fry::radioGateCheck(g, 2100, false)));
  g.initDone(0);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::Proceed), static_cast<int>(fry::radioGateCheck(g, 2101, true)));
}

void test_gate_retry_delay_is_measured_from_the_first_failure_and_survives_millis_wrap() {
  fry::RadioGate g;
  g.initDone(-1);
  const uint32_t t0 = 0xFFFFFF00u;
  (void)fry::radioGateCheck(g, t0, false);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::Skip), static_cast<int>(fry::radioGateCheck(g, t0 + 1000u, false)));
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::RetryNow), static_cast<int>(fry::radioGateCheck(g, t0 + 2000u, false)));
}

void test_gate_ready_flag_alone_is_not_enough_when_the_context_goes_away() {
  fry::RadioGate g;
  g.initDone(0);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::RadioAct::LogAndSkip), static_cast<int>(fry::radioGateCheck(g, 10, false)));
}

// ---- boot guard ------------------------------------------------------------------------------------------------------------------------
void test_guard_magic_is_the_operators_FRYB() {
  TEST_ASSERT_EQUAL_HEX32(0x46525942u, fry::kGuardMagic);
}

void test_guard_set_then_valid_then_clear() {
  fry::GuardRec r = {0, 0, 0};
  TEST_ASSERT_FALSE(fry::guardValid(r));
  fry::guardSet(&r, fry::GS_WIFI_SCAN);
  TEST_ASSERT_TRUE(fry::guardValid(r));
  TEST_ASSERT_EQUAL_UINT8(fry::GS_WIFI_SCAN, fry::guardStageOf(r));
  fry::guardClear(&r);
  TEST_ASSERT_FALSE(fry::guardValid(r));
  TEST_ASSERT_EQUAL_UINT8(0, fry::guardStageOf(r));
}

void test_guard_garbage_and_bit_flips_are_not_valid() {
  fry::GuardRec r = {0xDEADBEEFu, 3, 0x12345678u};
  TEST_ASSERT_FALSE(fry::guardValid(r));
  fry::guardSet(&r, fry::GS_SOFTAP);
  r.stage ^= 0x4u;  // a flipped stage bit: the check word no longer matches
  TEST_ASSERT_FALSE(fry::guardValid(r));
  fry::guardSet(&r, fry::GS_SOFTAP);
  r.magic ^= 1u;
  TEST_ASSERT_FALSE(fry::guardValid(r));
}

void test_guard_trips_only_for_a_set_stage_after_a_watchdog_style_reset() {
  fry::GuardRec r = {0, 0, 0};
  fry::guardSet(&r, fry::GS_CYW43_INIT);
  TEST_ASSERT_TRUE(fry::guardTrips(r, fry::kGuardReasonTimer));  // the dog fired
  TEST_ASSERT_TRUE(fry::guardTrips(r, fry::kGuardReasonForce));  // a fault / panic / backstop forced reset
  TEST_ASSERT_FALSE_MESSAGE(fry::guardTrips(r, 0), "power-on / pin reset (reason 0): SRAM garbage must never trip the guard");
  fry::guardClear(&r);
  TEST_ASSERT_FALSE_MESSAGE(fry::guardTrips(r, fry::kGuardReasonTimer), "cleared at [boot] ready: a later dog reset is not a boot crash");
}

void test_guard_stage_names_cover_the_operators_six_stages() {
  TEST_ASSERT_EQUAL_STRING("CYW43_INIT", fry::guardStageName(fry::GS_CYW43_INIT));
  TEST_ASSERT_EQUAL_STRING("LITTLEFS", fry::guardStageName(fry::GS_LITTLEFS));
  TEST_ASSERT_EQUAL_STRING("WIFI_SCAN", fry::guardStageName(fry::GS_WIFI_SCAN));
  TEST_ASSERT_EQUAL_STRING("SOFTAP", fry::guardStageName(fry::GS_SOFTAP));
  TEST_ASSERT_EQUAL_STRING("WEBSERVER", fry::guardStageName(fry::GS_WEBSERVER));
  TEST_ASSERT_EQUAL_STRING("WG_INIT", fry::guardStageName(fry::GS_WG_INIT));
  TEST_ASSERT_EQUAL_STRING("none", fry::guardStageName(0));
  TEST_ASSERT_EQUAL_STRING("unknown", fry::guardStageName(99));
}

void test_guard_stage_ids_are_1_to_6_in_boot_order() {
  TEST_ASSERT_EQUAL_UINT8(1, fry::GS_CYW43_INIT);
  TEST_ASSERT_EQUAL_UINT8(2, fry::GS_LITTLEFS);
  TEST_ASSERT_EQUAL_UINT8(3, fry::GS_WIFI_SCAN);
  TEST_ASSERT_EQUAL_UINT8(4, fry::GS_SOFTAP);
  TEST_ASSERT_EQUAL_UINT8(5, fry::GS_WEBSERVER);
  TEST_ASSERT_EQUAL_UINT8(6, fry::GS_WG_INIT);
}

void test_guard_maps_breadcrumbs_and_crash_steps_to_stages() {
  TEST_ASSERT_EQUAL_UINT8(fry::GS_CYW43_INIT, fry::guardStageForCrumb(static_cast<uint8_t>(fry::Crumb::MacAddress)));
  TEST_ASSERT_EQUAL_UINT8(fry::GS_LITTLEFS, fry::guardStageForCrumb(static_cast<uint8_t>(fry::Crumb::KvIdentity)));
  TEST_ASSERT_EQUAL_UINT8(0, fry::guardStageForCrumb(static_cast<uint8_t>(fry::Crumb::Banner)));
  TEST_ASSERT_EQUAL_UINT8(0, fry::guardStageForCrumb(static_cast<uint8_t>(fry::Crumb::SetupDone)));
  TEST_ASSERT_EQUAL_UINT8(fry::GS_WIFI_SCAN, fry::guardStageForStep(static_cast<uint8_t>(fry::CrashStep::ProvScan)));
  TEST_ASSERT_EQUAL_UINT8(fry::GS_SOFTAP, fry::guardStageForStep(static_cast<uint8_t>(fry::CrashStep::ProvAp)));
  TEST_ASSERT_EQUAL_UINT8(fry::GS_WEBSERVER, fry::guardStageForStep(static_cast<uint8_t>(fry::CrashStep::ProvServer)));
  TEST_ASSERT_EQUAL_UINT8(fry::GS_WG_INIT, fry::guardStageForStep(static_cast<uint8_t>(fry::CrashStep::VpnStart)));
  TEST_ASSERT_EQUAL_UINT8(0, fry::guardStageForStep(static_cast<uint8_t>(fry::CrashStep::WifiJoin)));
  TEST_ASSERT_EQUAL_UINT8(0, fry::guardStageForStep(static_cast<uint8_t>(fry::CrashStep::PhaseReady)));
}


// ---- boot-loop cap (D5 decision): only boot init stages can send a board to BOOTSEL, and only after kGuardBootLoopCap consecutive such deaths ----
void test_loop_cap_is_three() { TEST_ASSERT_EQUAL_UINT32(3, fry::kGuardBootLoopCap); }

void test_first_and_second_stage_death_continue_normally() {
  fry::GuardRec r = {0, 0, 0};
  fry::guardSet(&r, fry::GS_WG_INIT);
  fry::GuardDecision d = fry::guardBootDecision(r, fry::kGuardReasonTimer);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::GuardVerdict::Continue), static_cast<int>(d.verdict));
  TEST_ASSERT_EQUAL_UINT32(1, d.fails);
  fry::guardSetFails(&r, d.fails);
  fry::guardSet(&r, fry::GS_SOFTAP);
  d = fry::guardBootDecision(r, fry::kGuardReasonForce);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::GuardVerdict::Continue), static_cast<int>(d.verdict));
  TEST_ASSERT_EQUAL_UINT32(2, d.fails);
}

void test_third_consecutive_stage_death_goes_to_bootsel() {
  fry::GuardRec r = {0, 0, 0};
  fry::guardSetFails(&r, 2);
  fry::guardSet(&r, fry::GS_CYW43_INIT);
  const fry::GuardDecision d = fry::guardBootDecision(r, fry::kGuardReasonTimer);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::GuardVerdict::Bootsel), static_cast<int>(d.verdict));
  TEST_ASSERT_EQUAL_UINT32(3, d.fails);
}

void test_a_boot_that_did_not_die_in_a_stage_restarts_the_count() {
  fry::GuardRec r = {0, 0, 0};
  fry::guardSetFails(&r, 2);  // two earlier stage deaths, but this boot's predecessor was not inside a stage
  fry::GuardDecision d = fry::guardBootDecision(r, fry::kGuardReasonTimer);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::GuardVerdict::Clean), static_cast<int>(d.verdict));
  TEST_ASSERT_EQUAL_UINT32(0, d.fails);
}

void test_power_cycle_never_trips_whatever_sram_holds() {
  fry::GuardRec r = {0, 0, 0};
  fry::guardSetFails(&r, 2);
  fry::guardSet(&r, fry::GS_WEBSERVER);
  const fry::GuardDecision d = fry::guardBootDecision(r, 0);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::GuardVerdict::Clean), static_cast<int>(d.verdict));
  TEST_ASSERT_EQUAL_UINT32(0, d.fails);
}

void test_corrupt_fail_count_reads_as_zero() {
  fry::GuardRec r = {0, 0, 0};
  r.fails = 2;
  r.failsCheck = 0x12345678u;  // not fails ^ mask
  fry::guardSet(&r, fry::GS_SOFTAP);
  const fry::GuardDecision d = fry::guardBootDecision(r, fry::kGuardReasonTimer);
  TEST_ASSERT_EQUAL(static_cast<int>(fry::GuardVerdict::Continue), static_cast<int>(d.verdict));
  TEST_ASSERT_EQUAL_UINT32(1, d.fails);
}

void test_stage_end_keeps_the_count_and_ready_wipes_everything() {
  fry::GuardRec r = {0, 0, 0};
  fry::guardSetFails(&r, 2);
  fry::guardSet(&r, fry::GS_LITTLEFS);
  fry::guardClear(&r);  // a stage ended: the loop count must survive until [boot] ready
  TEST_ASSERT_EQUAL_UINT32(2, fry::guardFailsOf(r));
  fry::guardReadyRec(&r);
  TEST_ASSERT_EQUAL_UINT32(0, fry::guardFailsOf(r));
  TEST_ASSERT_FALSE(fry::guardValid(r));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_gate_ready_after_rc_zero_with_a_context);
  RUN_TEST(test_gate_never_proceeds_with_a_null_context_even_after_rc_zero);
  RUN_TEST(test_gate_before_any_init_is_not_ready_rc_is_the_never_called_marker);
  RUN_TEST(test_gate_failure_logs_once_then_skips_then_retries_once_after_2s);
  RUN_TEST(test_gate_retry_success_makes_the_radio_ready);
  RUN_TEST(test_gate_retry_delay_is_measured_from_the_first_failure_and_survives_millis_wrap);
  RUN_TEST(test_gate_ready_flag_alone_is_not_enough_when_the_context_goes_away);
  RUN_TEST(test_guard_magic_is_the_operators_FRYB);
  RUN_TEST(test_guard_set_then_valid_then_clear);
  RUN_TEST(test_guard_garbage_and_bit_flips_are_not_valid);
  RUN_TEST(test_guard_trips_only_for_a_set_stage_after_a_watchdog_style_reset);
  RUN_TEST(test_guard_stage_names_cover_the_operators_six_stages);
  RUN_TEST(test_guard_stage_ids_are_1_to_6_in_boot_order);
  RUN_TEST(test_guard_maps_breadcrumbs_and_crash_steps_to_stages);
  RUN_TEST(test_loop_cap_is_three);
  RUN_TEST(test_first_and_second_stage_death_continue_normally);
  RUN_TEST(test_third_consecutive_stage_death_goes_to_bootsel);
  RUN_TEST(test_a_boot_that_did_not_die_in_a_stage_restarts_the_count);
  RUN_TEST(test_power_cycle_never_trips_whatever_sram_holds);
  RUN_TEST(test_corrupt_fail_count_reads_as_zero);
  RUN_TEST(test_stage_end_keeps_the_count_and_ready_wipes_everything);
  return UNITY_END();
}
