// Pure logic behind the Pico W post-boot safety net: the [alive] cadence + line format, the watchdog progress governor, the crash
// marker word and the serial "bootloader" line matcher. Host-only, no Arduino.
#include <unity.h>

#include <cstring>
#include <string>

#include "alive_line.h"
#include "bootsel_cmd.h"
#include "crash_marker.h"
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
  TEST_ASSERT_TRUE(fry::wdtShouldFeed(1000 + 20000, 1000));  // a 20 s WiFi join is legitimate
  TEST_ASSERT_TRUE(fry::wdtShouldFeed(1000 + fry::kWdtMaxBlockMs - 1, 1000));
}

void test_wdt_governor_stops_feeding_a_wedged_wait_loop() {
  TEST_ASSERT_FALSE(fry::wdtShouldFeed(1000 + fry::kWdtMaxBlockMs, 1000));
  TEST_ASSERT_FALSE(fry::wdtShouldFeed(1000 + 10 * fry::kWdtMaxBlockMs, 1000));
  // the block bound plus the timeout is how long a wedged wait can last before the chip resets
  TEST_ASSERT_TRUE(fry::kWdtMaxBlockMs + fry::kWdtTimeoutMs <= 60000);
  // and a legitimate block must be longer than the join timeout (config.h WIFI_CONNECT_TIMEOUT_MS = 20 s)
  TEST_ASSERT_TRUE(fry::kWdtMaxBlockMs > 20000);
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
  RUN_TEST(test_crash_marker_roundtrip);
  RUN_TEST(test_crash_marker_rejects_garbage_and_cleared_registers);
  RUN_TEST(test_crash_steps_are_distinct_and_named);
  RUN_TEST(test_bootsel_matcher_fires_on_the_exact_line_only);
  RUN_TEST(test_bootsel_matcher_accepts_crlf_and_a_noisy_prefix_and_rearms);
  return UNITY_END();
}
