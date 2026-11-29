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
  const std::string arm = bodyOf(hal, "void armWatchdog()");
  TEST_ASSERT_TRUE_MESSAGE(!arm.empty(), "HAL must expose armWatchdog()");
  TEST_ASSERT_TRUE_MESSAGE(has(arm, "watchdog_enable(fry::kWdtTimeoutMs, false)"),
                           "arm with pause_on_debug = false: an attached probe must never hold the dog (rp2040.wdt_begin passes true)");
  TEST_ASSERT_FALSE_MESSAGE(has(hal, "wdt_begin("), "rp2040.wdt_begin() pauses the dog under a debugger");
}

// D3: nothing but the timer pets the dog. feedWatchdog() is a progress mark (counter bump) only.
void test_hal_feed_is_progress_only() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  const std::string feed = bodyOf(hal, "void feedWatchdog()");
  TEST_ASSERT_TRUE_MESSAGE(!feed.empty(), "feedWatchdog() not found");
  TEST_ASSERT_FALSE_MESSAGE(has(feed, "wdt_reset()") || has(feed, "watchdog_update()"), "feedWatchdog() must not pet the dog itself");
  TEST_ASSERT_TRUE_MESSAGE(has(feed, "noteProgress()"), "feedWatchdog() records progress");
}

// The strong delay()/yield() overrides of round 1 are gone (they sat under every blocking call of the core, USB CDC, CYW43 and LittleFS,
// and fed the dog from inside the driver's own wait loops: the Pico latched). The 8 s watchdog is petted from a repeating timer only,
// and only while the main-loop progress counter has advanced within kWdtMaxBlockMs (15 s).
void test_hal_feeds_from_a_timer_under_the_progress_governor() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "WdtGovernor"), "the periodic feed must be gated by the wdt_policy.h WdtGovernor");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, ".shouldFeed("), "the timer asks the governor before it pets");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "add_repeating_timer_ms("), "the feed is a repeating timer");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "watchdog_update()"), "the timer callback must really pet the watchdog");
  TEST_ASSERT_FALSE_MESSAGE(has(hal, "void delay(unsigned long"), "no strong delay() override: it sits under USB CDC / CYW43 / LittleFS");
  TEST_ASSERT_FALSE_MESSAGE(has(hal, "void yield()"), "no strong yield() override");
  // the one and only pet is inside the timer callback
  const std::string cb = bodyOf(hal, "bool feedTimerCb(");
  TEST_ASSERT_TRUE(has(cb, "watchdog_update()"));
  size_t count = 0;
  for (size_t at = hal.find("watchdog_update()"); at != std::string::npos; at = hal.find("watchdog_update()", at + 1)) count++;
  TEST_ASSERT_TRUE_MESSAGE(count == 2 /* the call + the comment mention */ || count == 1, "watchdog_update() appears only in the timer");
  TEST_ASSERT_FALSE_MESSAGE(has(hal, "wdt_reset()"), "no rp2040.wdt_reset() anywhere");
  // no delay()/yield() hook sources anywhere in src/ either
  const std::string main = mustLoad("src/boards/main_boards.cpp");
  TEST_ASSERT_FALSE(has(main, "wdt_reset"));
}

void test_progress_cap_is_15s_in_the_policy_header() {
  const std::string h = mustLoad("lib/fry_core/wdt_policy.h");
  TEST_ASSERT_TRUE_MESSAGE(has(h, "kWdtMaxBlockMs = 15000"), "hard progress cap is 15 s, not 45 s");
  TEST_ASSERT_FALSE(has(h, "= 45000"));
}

// Stalls inside the setup phases are progress-marked by the breadcrumbs / crash steps and the join hook, so the cap bites in every phase.
void test_progress_marks_in_every_phase() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE(has(bodyOf(hal, "void crumb(uint8_t id)"), "noteProgress()"));
  TEST_ASSERT_TRUE(has(bodyOf(hal, "void markStep(uint8_t step)"), "noteProgress()"));
  const std::string m = mustLoad("src/boards/main_boards.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(bodyOf(m, "void pollFactoryResetButton()"), "feedWatchdog()"), "the join hook marks progress");
  TEST_ASSERT_TRUE(has(bodyOf(m, "void loop()"), "feedWatchdog()"));
}

// Panic / abort / exit and HardFault reset at once instead of spinning with the timer still petting the dog.
void test_panic_and_exit_are_wrapped_into_a_reset() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE(has(hal, "__wrap_panic("));
  TEST_ASSERT_TRUE(has(hal, "__wrap__exit("));
  const std::string cr = bodyOf(hal, "void crashReset(");
  TEST_ASSERT_TRUE_MESSAGE(has(cr, "crashMarkWord(step)"), "the marker is recorded first");
  TEST_ASSERT_TRUE_MESSAGE(has(cr, "watchdog_reboot(0, 0, 0)"), "then an immediate watchdog reset");
  TEST_ASSERT_TRUE_MESSAGE(cr.find("crashMarkWord") < cr.find("watchdog_reboot"), "marker before reboot");
  const std::string ini = mustLoad("platformio.boards.ini");
  TEST_ASSERT_TRUE_MESSAGE(has(ini, "-Wl,--wrap=panic"), "the link flag that routes panic() into __wrap_panic");
  TEST_ASSERT_TRUE(has(ini, "-Wl,--wrap=_exit"));
  const std::string hf = bodyOf(hal, "void isr_hardfault(void)");
  TEST_ASSERT_TRUE(has(hf, "watchdog_reboot"));
  TEST_ASSERT_TRUE_MESSAGE(hf.find("0xFA1100FE") < hf.find("watchdog_reboot"), "HardFault records the marker, then resets");
  const std::string cm = mustLoad("lib/fry_core/crash_marker.h");
  TEST_ASSERT_TRUE(has(cm, "\"panic\""));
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

// The first statement of setup() prints and flushes; the watchdog is armed only after that first print (a reset loop must not be able
// to hide a hang that happens before any byte), and before the CYW43 / LittleFS bring-up it is there to catch.
void test_first_print_then_watchdog_then_everything_else() {
  const std::string m = mustLoad("src/boards/main_boards.cpp");
  const std::string setup = bodyOf(m, "void setup()");
  const size_t t0 = setup.find("[boot] t0");
  const size_t flush = setup.find("Serial.flush()");
  const size_t arm = setup.find("armWatchdog()");
  const size_t mac = setup.find("macAddress(");
  const size_t kv = setup.find("ensureMinerKey(");
  TEST_ASSERT_TRUE_MESSAGE(t0 != std::string::npos, "setup() must print \"[boot] t0\"");
  TEST_ASSERT_TRUE_MESSAGE(t0 < setup.find("fry::board::crumb("), "the t0 print comes before every other step");
  TEST_ASSERT_TRUE_MESSAGE(arm < setup.find("Crumb::SerialWait"), "the dog is armed before the host wait");
  TEST_ASSERT_TRUE_MESSAGE(arm < setup.find("delay(10)"), "the dog is armed before the host-wait delay");
  TEST_ASSERT_TRUE_MESSAGE(flush != std::string::npos && flush < arm, "the first print is flushed before the watchdog arms");
  TEST_ASSERT_TRUE_MESSAGE(arm != std::string::npos && t0 < arm, "the watchdog is armed after the first print");
  TEST_ASSERT_TRUE_MESSAGE(arm < mac && arm < kv, "the watchdog is armed before the CYW43 and LittleFS bring-up");
  const std::string loop = bodyOf(m, "void loop()");
  TEST_ASSERT_TRUE(has(loop, "feedWatchdog()"));
}

// Every init step is announced (printed + flushed, id into a scratch register) BEFORE it runs, in boot order.
void test_breadcrumb_before_every_init_step() {
  const std::string m = mustLoad("src/boards/main_boards.cpp");
  const std::string setup = bodyOf(m, "void setup()");
  const char* order[] = {"Crumb::SetupEntry", "Crumb::BootCapture", "Crumb::WdtArm", "Crumb::SerialWait", "Crumb::MacAddress",
                         "Crumb::KvIdentity", "Crumb::Banner",     "Crumb::OtaInit",     "Crumb::ImprovInit",   "Crumb::PhaseInit",
                         "Crumb::SetupDone"};
  size_t last = 0;
  for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
    const size_t at = setup.find(order[i]);
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, order[i]);
    TEST_ASSERT_TRUE_MESSAGE(at >= last, order[i]);
    last = at;
  }
  const size_t macCrumb = setup.find("Crumb::MacAddress");
  TEST_ASSERT_TRUE_MESSAGE(macCrumb < setup.find("fry::board::macAddress("), "the mac_address crumb precedes the CYW43 bring-up");
  TEST_ASSERT_TRUE_MESSAGE(setup.find("Crumb::KvIdentity") < setup.find("ensureMinerKey("), "the kv_identity crumb precedes the LittleFS mount");
  TEST_ASSERT_TRUE_MESSAGE(setup.find("Crumb::PhaseInit") < setup.find("setPhase("), "the phase_init crumb precedes the portal / scan / WebServer");
  TEST_ASSERT_TRUE_MESSAGE(has(bodyOf(m, "void loop()"), "Crumb::LoopFirst"), "loop() announces its first pass");
  TEST_ASSERT_TRUE_MESSAGE(has(m, "prev_breadcrumb="), "the next boot prints the last breadcrumb of the run that ended");
  TEST_ASSERT_TRUE_MESSAGE(has(m, "[boot] hardfault pc="), "the next boot prints the pc / lr of a HardFault");
}

void test_hal_breadcrumb_register_is_not_the_crash_marker() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE(has(hal, "kCrumbReg = 2"));
  TEST_ASSERT_TRUE(has(hal, "kCrumbMsReg = 3"));
  TEST_ASSERT_TRUE(has(hal, "kMarkWordReg = 0"));
  const std::string crumb = bodyOf(hal, "void crumb(uint8_t id)");
  TEST_ASSERT_TRUE_MESSAGE(has(crumb, "captureBootState()"), "the previous run's registers are read before they are overwritten");
  TEST_ASSERT_TRUE_MESSAGE(has(crumb, "Serial.flush()"), "the breadcrumb line is flushed before the step runs");
}

void test_hal_hardfault_handler_records_pc_and_reboots() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "void isr_hardfault(void)"), "the default HardFault handler spins with interrupts masked (USB dies)");
  TEST_ASSERT_TRUE(has(hal, "0xFA1100FE"));
  TEST_ASSERT_TRUE(has(hal, "watchdog_reboot"));
}

// D3: no pre-init WiFi.macAddress() anywhere on the Pico path. The MAC comes from the driver under the core's async-context lock, in a
// 3 s watchdog window, with a board-id fallback; src/core/miner_key.cpp goes through the same cached HAL call.
void test_mac_read_is_driver_level_locked_bounded_and_cached() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_FALSE_MESSAGE(has(hal, "WiFi.macAddress("), "WiFi.macAddress() before WiFi.begin() is the call that hung the D1 board");
  const std::string rm = bodyOf(hal, "void resolveMac()");
  TEST_ASSERT_TRUE_MESSAGE(!rm.empty(), "resolveMac() not found");
  const size_t lock = rm.find("LWIPMutex lock;");
  const size_t up = rm.find("cyw43_wifi_set_up(");
  const size_t get = rm.find("cyw43_wifi_get_mac(");
  TEST_ASSERT_TRUE_MESSAGE(lock != std::string::npos && lock < up && up < get, "lock, then bring-up, then the MAC read");
  const size_t win = rm.find("watchdog_enable(fry::kMacProbeTimeoutMs, false)");
  TEST_ASSERT_TRUE_MESSAGE(win != std::string::npos && win < lock, "the 3 s watchdog window opens before the bring-up");
  TEST_ASSERT_TRUE_MESSAGE(has(rm, "s_feedHold = true"), "the feed timer must not stretch the 3 s window");
  TEST_ASSERT_TRUE_MESSAGE(has(rm, "macProbeShouldSkip("), "a boot that follows a mac_address watchdog death skips the radio");
  const std::string mac = bodyOf(hal, "bool macAddress(");
  TEST_ASSERT_TRUE_MESSAGE(has(mac, "s_macDone"), "cached: later callers never touch the radio through this path");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "pico_get_unique_board_id") && has(hal, "provisionalMacFromBoardId("), "fallback = RP2040 unique board id");
  TEST_ASSERT_TRUE_MESSAGE(has(hal, "[mac] provisional"), "the fallback is logged");
}

void test_no_bare_wifi_macaddress_on_the_boards_path() {
  const std::string mk = mustLoad("src/core/miner_key.cpp");
  const std::string g = bodyOf(mk, "void getMac6(");
  TEST_ASSERT_TRUE_MESSAGE(has(g, "FRY_BOARDS_PORT") && has(g, "fry::board::macAddress("), "boards: getMac6 goes through the HAL");
  const std::string key = bodyOf(mk, "void ensureMinerKey(");
  TEST_ASSERT_TRUE_MESSAGE(has(key, "macIsProvisional()"), "no key is derived from a provisional MAC");
  const std::string prov = mustLoad("src/boards/wifi_provisioning.cpp");
  TEST_ASSERT_FALSE(has(prov, "WiFi.macAddress("));
  const std::string m = mustLoad("src/boards/main_boards.cpp");
  TEST_ASSERT_FALSE(has(m, "WiFi.macAddress("));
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
  RUN_TEST(test_hal_feed_is_progress_only);
  RUN_TEST(test_progress_cap_is_15s_in_the_policy_header);
  RUN_TEST(test_progress_marks_in_every_phase);
  RUN_TEST(test_panic_and_exit_are_wrapped_into_a_reset);
  RUN_TEST(test_no_bare_wifi_macaddress_on_the_boards_path);
  RUN_TEST(test_hal_feeds_from_a_timer_under_the_progress_governor);
  RUN_TEST(test_hal_reset_cause_and_crash_marker);
  RUN_TEST(test_hal_reports_stack_headroom_against_the_linker_limit);
  RUN_TEST(test_alive_line_in_every_phase);
  RUN_TEST(test_alive_line_also_runs_inside_the_blocking_wait_hook);
  RUN_TEST(test_first_print_then_watchdog_then_everything_else);
  RUN_TEST(test_breadcrumb_before_every_init_step);
  RUN_TEST(test_hal_breadcrumb_register_is_not_the_crash_marker);
  RUN_TEST(test_hal_hardfault_handler_records_pc_and_reboots);
  RUN_TEST(test_mac_read_is_driver_level_locked_bounded_and_cached);
  RUN_TEST(test_banner_prints_reset_cause_and_crash_marker);
  RUN_TEST(test_bootloader_command_exists);
  RUN_TEST(test_usb_reset_interface_not_disabled);
  RUN_TEST(test_stack_budget_rp2040);
  RUN_TEST(test_stack_budget_rp2350);
  return UNITY_END();
}
