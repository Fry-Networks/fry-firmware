// Pico W post-boot hang safety net (oneshot esp-next-finish, goal 1b). The board enumerated and then stopped answering USB with 0
// serial bytes, so the firmware gains: an armed 8 s hardware watchdog that is fed for real, an "[alive]" line every 5 s in EVERY
// phase, a reset-cause + crash-marker banner, a core0 stack with measured headroom, and a serial command into the ROM bootloader.
// The hardware pieces need the arduino-pico core, so these are source pins (same technique as test_vpn_start_order); the pure logic
// is in test/test_boards_alive_logic.
#include <unity.h>

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

bool readFile(const std::string& path, std::string& out) {
  std::ifstream f(path.c_str(), std::ios::in | std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return !out.empty();
}

bool loadSource(const std::string& rel, std::string& out) {
  const std::string self = __FILE__;
  const std::string tail = "test/test_boards_wdt_alive/test_main.cpp";
  std::vector<std::string> prefixes;
  if (self.size() >= tail.size() && self.compare(self.size() - tail.size(), tail.size(), tail) == 0) {
    prefixes.push_back(self.substr(0, self.size() - tail.size()));
  }
  const char* ups[] = {"", "../", "../../", "../../../", "../../../../"};
  for (size_t i = 0; i < sizeof(ups) / sizeof(ups[0]); i++) prefixes.push_back(ups[i]);
  for (size_t i = 0; i < prefixes.size(); i++) {
    if (readFile(prefixes[i] + rel, out)) return true;
  }
  return false;
}

std::string mustLoad(const std::string& rel) {
  std::string s;
  TEST_ASSERT_TRUE_MESSAGE(loadSource(rel, s), rel.c_str());
  return s;
}

// Text of the first function whose signature line starts with `sig`, up to the first "\n}\n" at column 0 (or "}" line).
std::string bodyOf(const std::string& src, const std::string& sig) {
  const size_t a = src.find(sig);
  if (a == std::string::npos) return "";
  size_t b = src.find("\n}", a);
  if (b == std::string::npos) b = src.size();
  return src.substr(a, b - a);
}

bool has(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

// "board_upload.maximum_ram_size = N" inside [env:<name>] of platformio.boards.ini.
long ramSizeOf(const std::string& ini, const char* envName) {
  const std::string hdr = std::string("[env:") + envName + "]";
  const size_t a = ini.find(hdr);
  if (a == std::string::npos) return -1;
  size_t b = ini.find("\n[", a + 1);
  if (b == std::string::npos) b = ini.size();
  const std::string sec = ini.substr(a, b - a);
  const std::string key = "board_upload.maximum_ram_size";
  const size_t k = sec.find(key);
  if (k == std::string::npos) return -1;
  const size_t eq = sec.find('=', k);
  if (eq == std::string::npos) return -1;
  return std::strtol(sec.c_str() + eq + 1, nullptr, 10);
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_hal_arms_an_8s_watchdog() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "wdt_begin(8000)"), "board_hal_rp2040.cpp must arm rp2040.wdt_begin(8000)");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "void armWatchdog()"), "HAL must expose armWatchdog()");
}

void test_hal_feed_is_real() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  const std::string feed = bodyOf(hal, "void feedWatchdog()");
  TEST_ASSERT_TRUE_MESSAGE(!feed.empty(), "feedWatchdog() not found");
  TEST_ASSERT_TRUE_MESSAGE(has(feed, "wdt_reset()"), "feedWatchdog() must call rp2040.wdt_reset()");
  TEST_ASSERT_FALSE_MESSAGE(has(hal, "void feedWatchdog() {}"), "feedWatchdog() is still the no-op");
}

void test_hal_blocking_waits_feed_under_the_progress_governor() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "wdtShouldFeed("), "delay()/yield() feed must be gated by wdt_policy.h wdtShouldFeed()");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "void delay(unsigned long"), "HAL must override the core's weak delay() so a blocking step feeds");
}

void test_hal_reset_cause_and_crash_marker() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE(has(hal, "watchdog_enable_caused_reboot"));
  TEST_ASSERT_TRUE(has(hal, "watchdog_caused_reboot"));
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "scratch["), "the crash marker lives in a watchdog scratch register");
  TEST_ASSERT_TRUE(has(hal, "void markStep("));
  TEST_ASSERT_TRUE(has(hal, "takeCrashMarker("));
}

void test_hal_reports_stack_headroom_against_the_linker_limit() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE(has(hal, "__StackLimit"));
  TEST_ASSERT_TRUE(has(hal, "stackFree("));
}

void test_alive_line_in_every_phase() {
  const std::string m = mustLoad("src/boards/main_boards.cpp");
  const std::string loop = bodyOf(m, "void loop()");
  TEST_ASSERT_TRUE_MESSAGE(!loop.empty(), "loop() not found");
  const size_t alive = loop.find("emitAliveIfDue()");
  const size_t sw = loop.find("switch (s_phase)");
  TEST_ASSERT_TRUE_MESSAGE(alive != std::string::npos, "loop() must call emitAliveIfDue()");
  TEST_ASSERT_TRUE_MESSAGE(sw != std::string::npos, "loop() lost its phase switch");
  TEST_ASSERT_TRUE_MESSAGE(alive < sw, "the alive line must be emitted before the phase switch, so no phase can skip it");
  TEST_ASSERT_TRUE_MESSAGE(has(m, "alive_line.h"), "main_boards.cpp must use the shared alive_line helper");
}

void test_alive_line_also_runs_inside_the_blocking_wait_hook() {
  const std::string m = mustLoad("src/boards/main_boards.cpp");
  const std::string hook = bodyOf(m, "void pollFactoryResetButton()");
  TEST_ASSERT_TRUE_MESSAGE(!hook.empty(), "pollFactoryResetButton() not found");
  TEST_ASSERT_TRUE_MESSAGE(has(hook, "emitAliveIfDue()"),
                           "the WiFi join waits through this hook for up to 20 s: it must keep printing [alive]");
}

void test_watchdog_armed_first_in_setup_and_fed_by_the_loop() {
  const std::string m = mustLoad("src/boards/main_boards.cpp");
  const std::string setup = bodyOf(m, "void setup()");
  const size_t arm = setup.find("armWatchdog()");
  const size_t serial = setup.find("Serial.begin");
  TEST_ASSERT_TRUE_MESSAGE(arm != std::string::npos, "setup() must call fry::board::armWatchdog()");
  TEST_ASSERT_TRUE_MESSAGE(serial != std::string::npos && arm < serial, "the watchdog is armed before Serial.begin / the 3 s wait");
  const std::string loop = bodyOf(m, "void loop()");
  TEST_ASSERT_TRUE(has(loop, "feedWatchdog()"));
}

void test_banner_prints_reset_cause_and_crash_marker() {
  const std::string m = mustLoad("src/boards/main_boards.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(m, "reset_cause="), "the boot banner must print reset_cause=");
  TEST_ASSERT_TRUE_MESSAGE(has(m, "[boot] crash_marker"), "the boot banner must print the surviving crash marker");
  TEST_ASSERT_TRUE(has(m, "takeCrashMarker("));
}

void test_bootloader_command_exists() {
  const std::string w = mustLoad("src/rp2040/wrap_improv_serial_glue.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(w, "rebootToBootloader()"), "the serial tap must call rp2040.rebootToBootloader()");
  TEST_ASSERT_TRUE_MESSAGE(has(w, "bootsel_cmd.h"), "the byte matcher is the shared, host-tested helper");
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "rebootToBootloader"), "HAL exposes the bootloader reboot");
}

void test_usb_reset_interface_not_disabled() {
  const std::string ini = mustLoad("platformio.boards.ini");
  TEST_ASSERT_FALSE_MESSAGE(has(ini, "DISABLE_USB_SERIAL"), "the 1200-baud touch needs the core's USB serial");
  TEST_ASSERT_FALSE_MESSAGE(has(ini, "PICO_STDIO_USB_ENABLE_RESET_VIA_BAUD_RATE=0"), "the 1200-baud touch must stay enabled");
  TEST_ASSERT_FALSE(has(ini, "NO_USB"));
}

// Core0 stack budget. The linker script ends RAM at ORIGIN+LENGTH(RAM) and the stack grows down from the top of SCRATCH_Y, so the
// real stack is the distance between those two; board_upload.maximum_ram_size is what sets LENGTH(RAM). The base gave 8 KB
// (and the core's own 4 KB / 2 KB nominal figures); the static worst call chain measured in evidence/pico-static is 1948 B (loop)
// and 1248 B (provisioning handler) plus IRQ nesting. The pin demands 16 KB at least.
void test_stack_budget_rp2040() {
  const std::string ini = mustLoad("platformio.boards.ini");
  const long ram = ramSizeOf(ini, "rpipicow");
  TEST_ASSERT_TRUE_MESSAGE(ram > 0, "[env:rpipicow] must set board_upload.maximum_ram_size");
  const long region = 0x42000L - ram;  // top of SCRATCH_Y (0x20042000) - end of RAM
  TEST_ASSERT_TRUE_MESSAGE(region >= 16384, "rpipicow core0 stack region < 16 KB");
  TEST_ASSERT_TRUE_MESSAGE(region <= 32768, "rpipicow stack region > 32 KB would starve the heap");
  TEST_ASSERT_TRUE_MESSAGE(ram % 4096 == 0, "RAM length must stay 4 KB aligned");
}

void test_stack_budget_rp2350() {
  const std::string ini = mustLoad("platformio.boards.ini");
  const long ram = ramSizeOf(ini, "rpipico2w");
  TEST_ASSERT_TRUE_MESSAGE(ram > 0, "[env:rpipico2w] must set board_upload.maximum_ram_size");
  const long region = 0x82000L - ram;
  TEST_ASSERT_TRUE_MESSAGE(region >= 16384, "rpipico2w core0 stack region < 16 KB");
  TEST_ASSERT_TRUE_MESSAGE(region <= 32768, "rpipico2w stack region > 32 KB would starve the heap");
  TEST_ASSERT_TRUE(ram % 4096 == 0);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_hal_arms_an_8s_watchdog);
  RUN_TEST(test_hal_feed_is_real);
  RUN_TEST(test_hal_blocking_waits_feed_under_the_progress_governor);
  RUN_TEST(test_hal_reset_cause_and_crash_marker);
  RUN_TEST(test_hal_reports_stack_headroom_against_the_linker_limit);
  RUN_TEST(test_alive_line_in_every_phase);
  RUN_TEST(test_alive_line_also_runs_inside_the_blocking_wait_hook);
  RUN_TEST(test_watchdog_armed_first_in_setup_and_fed_by_the_loop);
  RUN_TEST(test_banner_prints_reset_cause_and_crash_marker);
  RUN_TEST(test_bootloader_command_exists);
  RUN_TEST(test_usb_reset_interface_not_disabled);
  RUN_TEST(test_stack_budget_rp2040);
  RUN_TEST(test_stack_budget_rp2350);
  return UNITY_END();
}
