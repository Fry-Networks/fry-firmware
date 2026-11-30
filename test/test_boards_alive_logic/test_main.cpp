// Pure logic behind the Pico W post-boot safety net: the [alive] cadence + line format, the watchdog progress governor, the crash
// marker word and the serial "bootloader" line matcher. Host-only, no Arduino.
#include <unity.h>

#include <cstring>
#include <string>

#include "alive_line.h"
#include "bootsel_cmd.h"
#include "breadcrumb.h"
#include "crash_marker.h"
#include "mac_policy.h"
#include "recovery_kit.h"
#include "wdt_policy.h"

void setUp() {}
void tearDown() {}

void test_alive_first_call_is_due_then_every_5s() {
  fry::AliveCadence c;
  TEST_ASSERT_TRUE(c.due(1234));    // the first line comes straight away
  TEST_ASSERT_FALSE(c.due(1235));
  TEST_ASSERT_FALSE(c.due(1234 + 4999));
  TEST_ASSERT_TRUE(c.due(1234 + 5000));
  TEST_ASSERT_FALSE(c.due(1234 + 5001));
  TEST_ASSERT_TRUE(c.due(1234 + 10000));
}

void test_alive_cadence_is_millis_wrap_safe() {
  fry::AliveCadence c;
  const uint32_t nearWrap = 0xFFFFFFFFu - 1000u;
  TEST_ASSERT_TRUE(c.due(nearWrap));
  TEST_ASSERT_FALSE(c.due(0xFFFFFFFFu));      // 1000 ms later
  TEST_ASSERT_TRUE(c.due(nearWrap + 5000u));  // wraps to a small number, still exactly 5 s later
}

void test_alive_cadence_does_not_burst_after_a_long_stall() {
  fry::AliveCadence c;
  TEST_ASSERT_TRUE(c.due(0));
  TEST_ASSERT_TRUE(c.due(60000));   // stalled a minute: one line...
  TEST_ASSERT_FALSE(c.due(60001));  // ...not twelve
  TEST_ASSERT_FALSE(c.due(64999));
  TEST_ASSERT_TRUE(c.due(65000));
}

void test_alive_phase_names_cover_every_phase() {
  TEST_ASSERT_EQUAL_STRING("awaiting_provisioning", fry::alivePhaseName(fry::BootPhase::AwaitingProvisioning));
  TEST_ASSERT_EQUAL_STRING("connecting_wifi", fry::alivePhaseName(fry::BootPhase::ConnectingWifi));
  TEST_ASSERT_EQUAL_STRING("ready", fry::alivePhaseName(fry::BootPhase::Ready));
}

void test_alive_line_format() {
  char b[96];
  const int n = fry::formatAliveLine(b, sizeof(b), "awaiting_provisioning", 12345, 171234, 21000);
  TEST_ASSERT_EQUAL_STRING("[alive] phase=awaiting_provisioning up=12s heap=171234 stack_free=21000", b);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(strlen(b)), n);
}

void test_alive_line_unknown_stack_prints_na_and_truncates_safely() {
  char b[96];
  fry::formatAliveLine(b, sizeof(b), "ready", 5000, 100, -1);
  TEST_ASSERT_EQUAL_STRING("[alive] phase=ready up=5s heap=100 stack_free=na", b);
  char tiny[12];
  fry::formatAliveLine(tiny, sizeof(tiny), "ready", 5000, 100, 7);
  TEST_ASSERT_EQUAL_INT(11, static_cast<int>(strlen(tiny)));  // truncated, NUL-terminated, never overflows
}

void test_wdt_governor_feeds_while_progress_is_recent() {
  TEST_ASSERT_EQUAL_UINT32(8000, fry::kWdtTimeoutMs);
  TEST_ASSERT_TRUE(fry::wdtShouldFeed(1000, 1000));
  TEST_ASSERT_TRUE(fry::wdtShouldFeed(1000 + fry::kWdtMaxBlockMs - 1, 1000));
}

void test_wdt_governor_stops_feeding_a_wedged_wait_loop() {
  TEST_ASSERT_FALSE(fry::wdtShouldFeed(1000 + fry::kWdtMaxBlockMs, 1000));
  TEST_ASSERT_FALSE(fry::wdtShouldFeed(1000 + 10 * fry::kWdtMaxBlockMs, 1000));
}

// D3: the cap is 15 s, hard. A stall of that length plus the 8 s watchdog is the worst case before a reset (the 45 s of rounds 1/2 let
// the board look latched for a minute).
void test_wdt_progress_cap_is_15s() {
  TEST_ASSERT_EQUAL_UINT32(15000, fry::kWdtMaxBlockMs);
  TEST_ASSERT_TRUE(fry::kWdtMaxBlockMs + fry::kWdtTimeoutMs <= 23000);
}

void test_wdt_governor_counter_advance_keeps_feeding() {
  fry::WdtGovernor g;
  g.start(0, 0);
  uint32_t counter = 0;
  for (uint32_t t = 500; t <= 120000; t += 500) {
    if (t % 2000 == 0) counter++;  // the main loop makes progress every 2 s
    TEST_ASSERT_TRUE(g.shouldFeed(t, counter));
  }
}

void test_wdt_governor_stalled_counter_stops_feeding_after_15s() {
  fry::WdtGovernor g;
  g.start(1000, 7);
  TEST_ASSERT_TRUE(g.shouldFeed(1500, 8));   // advanced at 1500
  TEST_ASSERT_TRUE(g.shouldFeed(1500 + 14500, 8));
  TEST_ASSERT_FALSE(g.shouldFeed(1500 + 15000, 8));  // 15 s with no advance: not fed any more
  TEST_ASSERT_FALSE(g.shouldFeed(1500 + 60000, 8));
  TEST_ASSERT_TRUE(g.shouldFeed(1500 + 60500, 9));   // progress returns, feeding resumes
}

void test_wdt_governor_never_fed_from_the_start_when_nothing_advances() {
  fry::WdtGovernor g;
  g.start(0, 0);
  TEST_ASSERT_TRUE(g.shouldFeed(14999, 0));
  TEST_ASSERT_FALSE(g.shouldFeed(15000, 0));
}

void test_wdt_governor_counter_wrap_and_millis_wrap() {
  fry::WdtGovernor g;
  g.start(0xFFFFFFFFu - 1000u, 0xFFFFFFFFu);
  TEST_ASSERT_TRUE(g.shouldFeed(2000u, 0u));  // counter wrapped to 0, millis wrapped: still an advance
  TEST_ASSERT_TRUE(g.shouldFeed(2000u + 14000u, 0u));
  TEST_ASSERT_FALSE(g.shouldFeed(2000u + 15000u, 0u));
}

void test_mac_probe_skip_only_after_a_watchdog_death_in_mac_step() {
  TEST_ASSERT_TRUE(fry::macProbeShouldSkip(true, 5, "watchdog_timeout"));
  TEST_ASSERT_FALSE(fry::macProbeShouldSkip(true, 5, "power_on"));         // a power cycle retries the radio
  TEST_ASSERT_FALSE(fry::macProbeShouldSkip(true, 5, "watchdog_reboot"));  // a deliberate reboot too
  TEST_ASSERT_FALSE(fry::macProbeShouldSkip(true, 6, "watchdog_timeout")); // died later: the MAC step had finished
  TEST_ASSERT_FALSE(fry::macProbeShouldSkip(false, 5, "watchdog_timeout"));
  TEST_ASSERT_FALSE(fry::macProbeShouldSkip(true, 5, nullptr));
  TEST_ASSERT_EQUAL_UINT32(3000, fry::kMacProbeTimeoutMs);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(fry::Crumb::MacAddress), fry::kCrumbMacAddressId);
}

void test_provisional_mac_is_the_cyw43_laa_derivation() {
  const uint8_t id[8] = {0xE6, 0x61, 0x41, 0x04, 0x03, 0x7B, 0xA9, 0x2C};
  uint8_t mac[6];
  fry::provisionalMacFromBoardId(id, mac);
  const uint8_t want[6] = {0x42, 0x04, 0x03, 0x7B, 0xA9, 0x2C};  // id[2..7], 0x41 -> unicast (&~1) + locally administered (|2)
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, mac, 6);
  TEST_ASSERT_FALSE(fry::macIsZero(mac));
  const uint8_t zero[6] = {0};
  TEST_ASSERT_TRUE(fry::macIsZero(zero));
}

void test_wdt_governor_is_wrap_safe() {
  TEST_ASSERT_TRUE(fry::wdtShouldFeed(100, 0xFFFFFFFFu - 100));  // 201 ms across the wrap
  TEST_ASSERT_FALSE(fry::wdtShouldFeed(100000, 0xFFFFFFFFu - 100));
}

void test_crash_marker_roundtrip() {
  const uint32_t w = fry::crashMarkWord(fry::CrashStep::ProvScan);
  uint8_t step = 0;
  TEST_ASSERT_TRUE(fry::crashMarkDecode(w, &step));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(fry::CrashStep::ProvScan), step);
  TEST_ASSERT_EQUAL_STRING("prov_scan", fry::crashStepName(step));
}

void test_crash_marker_rejects_garbage_and_cleared_registers() {
  uint8_t step = 77;
  TEST_ASSERT_FALSE(fry::crashMarkDecode(0u, &step));
  TEST_ASSERT_FALSE(fry::crashMarkDecode(0xFFFFFFFFu, &step));
  TEST_ASSERT_FALSE(fry::crashMarkDecode(0x12345678u, &step));
  TEST_ASSERT_EQUAL_UINT8(77, step);  // untouched on failure
  TEST_ASSERT_EQUAL_STRING("unknown", fry::crashStepName(250));
}

void test_crash_steps_are_distinct_and_named() {
  const fry::CrashStep all[] = {fry::CrashStep::SetupEnter, fry::CrashStep::SerialUp, fry::CrashStep::Identity,
                                fry::CrashStep::BannerDone, fry::CrashStep::OtaInit, fry::CrashStep::ImprovInit,
                                fry::CrashStep::PhaseAwaiting, fry::CrashStep::PhaseConnecting, fry::CrashStep::PhaseReady,
                                fry::CrashStep::ProvAlloc, fry::CrashStep::ProvScan, fry::CrashStep::ProvAp,
                                fry::CrashStep::ProvServer, fry::CrashStep::WifiJoin, fry::CrashStep::Register,
                                fry::CrashStep::VpnStart, fry::CrashStep::OtaCheck};
  for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
    const char* nm = fry::crashStepName(static_cast<uint8_t>(all[i]));
    TEST_ASSERT_TRUE(strcmp(nm, "unknown") != 0);
    for (size_t j = i + 1; j < sizeof(all) / sizeof(all[0]); j++) {
      TEST_ASSERT_TRUE(all[i] != all[j]);
      TEST_ASSERT_TRUE(strcmp(nm, fry::crashStepName(static_cast<uint8_t>(all[j]))) != 0);
    }
  }
}

void test_bootsel_matcher_fires_on_the_exact_line_only() {
  fry::BootselMatcher m;
  const char* cmd = "FRY-BOOTSEL\n";
  bool fired = false;
  for (const char* p = cmd; *p; p++) fired = m.feed(static_cast<uint8_t>(*p));
  TEST_ASSERT_TRUE(fired);

  fry::BootselMatcher m2;
  const char* nope = "FRY-BOOTSELX\nFRY-BOOT\nfry-bootsel\n";
  fired = false;
  for (const char* p = nope; *p; p++) fired = fired || m2.feed(static_cast<uint8_t>(*p));
  TEST_ASSERT_FALSE(fired);
}

void test_bootsel_matcher_accepts_crlf_and_a_noisy_prefix_and_rearms() {
  fry::BootselMatcher m;
  bool fired = false;
  const char* s = "\x01\x02garbage IMPROV\x01" "FRY-BOOTSEL\r\n";
  for (const char* p = s; *p; p++) fired = fired || m.feed(static_cast<uint8_t>(*p));
  TEST_ASSERT_TRUE(fired);
  // an Improv packet or any other bytes after a miss must not leave it stuck mid-match
  fry::BootselMatcher m2;
  fired = false;
  const char* t = "FRY-BOOTFRY-BOOTSEL\n";
  for (const char* p = t; *p; p++) fired = fired || m2.feed(static_cast<uint8_t>(*p));
  TEST_ASSERT_TRUE(fired);
}

// ---- D4 recovery kit (lib/fry_core/recovery_kit.h) ----
void test_boot_attempt_counts_unfinished_boots_and_trips_at_two() {
  uint32_t w = 0, next = 0;
  // power-on / cleared register: first unfinished boot -> count 1, no bootloader
  TEST_ASSERT_FALSE(fry::bootAttemptEnter(w, &next));
  TEST_ASSERT_EQUAL_UINT32(1u, fry::bootAttemptDecode(next));
  w = next;
  // second boot in a row that never reached boot-ok: count 2, still runs the image
  TEST_ASSERT_FALSE(fry::bootAttemptEnter(w, &next));
  TEST_ASSERT_EQUAL_UINT32(2u, fry::bootAttemptDecode(next));
  w = next;
  // third boot: two unfinished boots already -> bootloader, counter cleared on the way in
  TEST_ASSERT_TRUE(fry::bootAttemptEnter(w, &next));
  TEST_ASSERT_EQUAL_UINT32(0u, fry::bootAttemptDecode(next));
}

void test_boot_ok_clears_the_counter_so_a_healthy_image_never_trips() {
  uint32_t w = 0, next = 0;
  for (int i = 0; i < 50; i++) {
    TEST_ASSERT_FALSE(fry::bootAttemptEnter(w, &next));
    TEST_ASSERT_EQUAL_UINT32(1u, fry::bootAttemptDecode(next));
    w = fry::bootAttemptOkWord();  // first loop pass reached
    TEST_ASSERT_EQUAL_UINT32(0u, fry::bootAttemptDecode(w));
  }
}

void test_boot_attempt_ignores_foreign_scratch3_values() {
  // what older images left in scratch[3]: a millis value, a HardFault lr, all-ones, all-zero
  const uint32_t foreign[] = {0u, 0xFFFFFFFFu, 654u, 0x10001234u, 0xB7C00005u, 0xFA1100FEu, 0xB0A6FFFFu};
  for (size_t i = 0; i < sizeof(foreign) / sizeof(foreign[0]); i++) {
    uint32_t next = 9;
    TEST_ASSERT_EQUAL_UINT32(0u, fry::bootAttemptDecode(foreign[i]));
    TEST_ASSERT_FALSE(fry::bootAttemptEnter(foreign[i], &next));
    TEST_ASSERT_EQUAL_UINT32(1u, fry::bootAttemptDecode(next));
  }
  TEST_ASSERT_EQUAL_UINT32(2u, fry::kBootAttemptLimit);
  TEST_ASSERT_EQUAL_UINT32(0xFFFFu, fry::bootAttemptDecode(fry::bootAttemptWord(0x12345u)));  // saturates, never wraps to 0
}

void test_boot_attempt_word_does_not_collide_with_crumb_or_marker_magic() {
  uint8_t id = 0, step = 0;
  const uint32_t w = fry::bootAttemptWord(1);
  TEST_ASSERT_FALSE(fry::crumbDecode(w, &id));
  TEST_ASSERT_FALSE(fry::crashMarkDecode(w, &step));
  TEST_ASSERT_FALSE(fry::faultWordIsHardfault(w));
}

void test_crumb_time_shares_scratch2_with_the_id() {
  uint8_t id = 0;
  const uint32_t w = fry::crumbWordMs(5, 654);
  TEST_ASSERT_TRUE(fry::crumbDecode(w, &id));
  TEST_ASSERT_EQUAL_UINT8(5, id);
  TEST_ASSERT_EQUAL_UINT32(512u, fry::crumbWordMsOf(w));  // 654 ms -> 2 * 256
  TEST_ASSERT_EQUAL_UINT32(0xFF00u, fry::crumbWordMsOf(fry::crumbWordMs(5, 10u * 1000u * 1000u)));  // saturates
  TEST_ASSERT_EQUAL_UINT32(0u, fry::crumbWordMsOf(fry::crumbWord(5)));
}

void test_bootsel_window_is_2500ms_extended_by_dtr_and_capped() {
  TEST_ASSERT_EQUAL_UINT32(2500u, fry::kBootselWindowMs);
  TEST_ASSERT_TRUE(fry::bootselWindowOpen(1000, 1000, 0));
  TEST_ASSERT_TRUE(fry::bootselWindowOpen(1000 + 2499, 1000, 0));
  TEST_ASSERT_FALSE(fry::bootselWindowOpen(1000 + 2500, 1000, 0));   // no host: closes at 2.5 s
  // host opened the port at +2000: kept open 1.5 s past that
  TEST_ASSERT_TRUE(fry::bootselWindowOpen(1000 + 3400, 1000, 1000 + 2000));
  TEST_ASSERT_FALSE(fry::bootselWindowOpen(1000 + 3500, 1000, 1000 + 2000));
  // but never past 4 s in total
  TEST_ASSERT_FALSE(fry::bootselWindowOpen(1000 + 4000, 1000, 1000 + 3900));
  // millis wrap
  TEST_ASSERT_TRUE(fry::bootselWindowOpen(100u, 0xFFFFFF00u, 0));
}

void test_stall_backstop_fires_after_cap_plus_hardware_timeout_plus_grace() {
  TEST_ASSERT_FALSE(fry::wdtBackstopDue(1000 + 15000 + 8000, 1000));  // the hardware dog is still allowed to do its job
  TEST_ASSERT_TRUE(fry::wdtBackstopDue(1000 + 15000 + 8000 + 1000, 1000));
  TEST_ASSERT_TRUE(fry::wdtBackstopDue(100u, 0xFFFF8000u));          // wrap
  TEST_ASSERT_FALSE(fry::macWindowBackstopDue(5000 + 3999, 5000));
  TEST_ASSERT_TRUE(fry::macWindowBackstopDue(5000 + 4000, 5000));
  TEST_ASSERT_TRUE(fry::macWindowBackstopDue(2000u, 0xFFFFF000u));   // wrap
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_alive_first_call_is_due_then_every_5s);
  RUN_TEST(test_alive_cadence_is_millis_wrap_safe);
  RUN_TEST(test_alive_cadence_does_not_burst_after_a_long_stall);
  RUN_TEST(test_alive_phase_names_cover_every_phase);
  RUN_TEST(test_alive_line_format);
  RUN_TEST(test_alive_line_unknown_stack_prints_na_and_truncates_safely);
  RUN_TEST(test_wdt_governor_feeds_while_progress_is_recent);
  RUN_TEST(test_wdt_governor_stops_feeding_a_wedged_wait_loop);
  RUN_TEST(test_wdt_governor_is_wrap_safe);
  RUN_TEST(test_wdt_progress_cap_is_15s);
  RUN_TEST(test_wdt_governor_counter_advance_keeps_feeding);
  RUN_TEST(test_wdt_governor_stalled_counter_stops_feeding_after_15s);
  RUN_TEST(test_wdt_governor_never_fed_from_the_start_when_nothing_advances);
  RUN_TEST(test_wdt_governor_counter_wrap_and_millis_wrap);
  RUN_TEST(test_mac_probe_skip_only_after_a_watchdog_death_in_mac_step);
  RUN_TEST(test_provisional_mac_is_the_cyw43_laa_derivation);
  RUN_TEST(test_crash_marker_roundtrip);
  RUN_TEST(test_crash_marker_rejects_garbage_and_cleared_registers);
  RUN_TEST(test_crash_steps_are_distinct_and_named);
  RUN_TEST(test_bootsel_matcher_fires_on_the_exact_line_only);
  RUN_TEST(test_bootsel_matcher_accepts_crlf_and_a_noisy_prefix_and_rearms);
  RUN_TEST(test_boot_attempt_counts_unfinished_boots_and_trips_at_two);
  RUN_TEST(test_boot_ok_clears_the_counter_so_a_healthy_image_never_trips);
  RUN_TEST(test_boot_attempt_ignores_foreign_scratch3_values);
  RUN_TEST(test_boot_attempt_word_does_not_collide_with_crumb_or_marker_magic);
  RUN_TEST(test_crumb_time_shares_scratch2_with_the_id);
  RUN_TEST(test_bootsel_window_is_2500ms_extended_by_dtr_and_capped);
  RUN_TEST(test_stall_backstop_fires_after_cap_plus_hardware_timeout_plus_grace);
  return UNITY_END();
}
