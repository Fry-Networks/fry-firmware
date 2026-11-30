// D5 source pins (same technique as test_boards_wdt_alive): the arduino-pico core's init_cyw43_wifi() trusts CheckPicoW() (cyw43_wrappers.cpp:116-145,
// "adc29 < 200 means Pico W"); the D4R2 bench run read gp25=f31/d0/l0 adc29=664 on a real Pico W, so isPicoW=0, cyw43_arch_init was never called,
// cyw43_async_context stayed NULL and the first WiFi call (WiFi.macAddress -> cyw43_thread_enter) jumped through a NULL context. D5:
//  1. the firmware owns init_cyw43_wifi (link wrap, Pico W envs only), forces isPicoW, stores the rc;
//  2. every rp2040 path that reaches WiFi / cyw43 asks fry::board::radioReady() first;
//  3. the anti-lockout boot guard (stage magic, report, BOOTSEL) is wired into setup / crumbs / steps.
#include <unity.h>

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

std::string mustLoad(const std::string& rel) {
  const std::string self = __FILE__;
  const std::string tail = "test/test_boards_radio_src/test_main.cpp";
  std::vector<std::string> prefixes;
  if (self.size() >= tail.size() && self.compare(self.size() - tail.size(), tail.size(), tail) == 0) prefixes.push_back(self.substr(0, self.size() - tail.size()));
  const char* ups[] = {"", "../", "../../", "../../../", "../../../../"};
  for (size_t i = 0; i < sizeof(ups) / sizeof(ups[0]); i++) prefixes.push_back(ups[i]);
  std::string s;
  for (size_t i = 0; i < prefixes.size(); i++) {
    if (readFile(prefixes[i] + rel, s)) return s;
  }
  TEST_FAIL_MESSAGE(rel.c_str());
  return "";
}

bool has(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

// Text from the first `sig` to the first "\n}" after it.
std::string bodyOf(const std::string& src, const std::string& sig) {
  const size_t a = src.find(sig);
  if (a == std::string::npos) return "";
  size_t b = src.find("\n}", a);
  if (b == std::string::npos) b = src.size();
  return src.substr(a, b - a);
}

// The [section] a byte offset of an ini file falls into ("rpipicow" for "[env:rpipicow]"), "" when none.
std::string sectionAt(const std::string& ini, size_t pos) {
  const size_t h = ini.rfind("\n[", pos);
  if (h == std::string::npos) return "";
  const size_t e = ini.find(']', h);
  std::string name = ini.substr(h + 2, e - h - 2);
  if (name.compare(0, 4, "env:") == 0) name = name.substr(4);
  return name;
}

size_t countOf(const std::string& hay, const char* needle) {
  size_t n = 0, at = 0;
  const std::string nd = needle;
  while ((at = hay.find(nd, at)) != std::string::npos) {
    n++;
    at += nd.size();
  }
  return n;
}

// In function `sig` of `src`, the first radioReady() call must come before the first use of `use`.
void gated(const std::string& src, const char* sig, const char* use, const char* what) {
  const std::string b = bodyOf(src, sig);
  TEST_ASSERT_TRUE_MESSAGE(!b.empty(), what);
  const size_t g = b.find("radioReady()");
  const size_t u = b.find(use);
  TEST_ASSERT_TRUE_MESSAGE(g != std::string::npos, what);
  TEST_ASSERT_TRUE_MESSAGE(u == std::string::npos || g < u, what);
}

}  // namespace

void setUp() {}
void tearDown() {}

// ---- 1. the link wrap -----------------------------------------------------------------------------------------------------------------
void test_wrap_flag_is_in_the_pico_w_envs_only() {
  const char* files[] = {"platformio.boards.ini", "platformio.ini", "platformio.ui.ini"};
  int found = 0;
  bool inW = false, in2W = false;
  for (size_t f = 0; f < sizeof(files) / sizeof(files[0]); f++) {
    const std::string ini = mustLoad(files[f]);
    size_t at = 0;
    while ((at = ini.find("--wrap=init_cyw43_wifi", at)) != std::string::npos) {
      const std::string sec = sectionAt(ini, at);
      found++;
      TEST_ASSERT_TRUE_MESSAGE(sec == "rpipicow" || sec == "rpipico2w", (std::string("wrap flag leaked into [") + sec + "]").c_str());
      if (sec == "rpipicow") inW = true;
      if (sec == "rpipico2w") in2W = true;
      at += 5;
    }
  }
  TEST_ASSERT_EQUAL_INT_MESSAGE(2, found, "exactly the two Pico W env lines carry the wrap");
  TEST_ASSERT_TRUE(inW && in2W);
  // not in the shared pico_common (it would also reach any future non-W Pico env) and not in the other boards' sections
  const std::string boards = mustLoad("platformio.boards.ini");
  const size_t pc = boards.find("[pico_common]");
  const size_t pcEnd = boards.find("\n[", pc + 1);
  TEST_ASSERT_FALSE(has(boards.substr(pc, pcEnd - pc), "init_cyw43_wifi"));
}

void test_wrapper_forces_pico_w_and_stores_the_rc() {
  const std::string r = mustLoad("src/hal/radio_rp2040.cpp");
  const std::string w = bodyOf(r, "extern \"C\" void __wrap_init_cyw43_wifi(void)");
  TEST_ASSERT_TRUE_MESSAGE(!w.empty(), "__wrap_init_cyw43_wifi must be defined by the firmware");
  TEST_ASSERT_TRUE_MESSAGE(has(w, "__isPicoW = true"), "W-only builds: never trust the GP25/ADC29 heuristic");
  TEST_ASSERT_TRUE_MESSAGE(has(w, "cyw43_arch_init_with_country("), "the arch init is called unconditionally");
  TEST_ASSERT_TRUE_MESSAGE(has(w, "initDone("), "the return code is stored, not dropped (the core ignores it, cyw43_wrappers.cpp:162)");
  TEST_ASSERT_FALSE_MESSAGE(has(r, "= CheckPicoW(") || has(r, "bool CheckPicoW("), "the heuristic is not re-implemented or called");
  TEST_ASSERT_TRUE_MESSAGE(w.find("__isPicoW = true") < w.find("cyw43_arch_init_with_country("), "forced before the init");
  TEST_ASSERT_TRUE_MESSAGE(w.find("guardStage(") < w.find("cyw43_arch_init_with_country("), "the CYW43_INIT guard stage is set before the init");
  // behaviours copied from the core, each with its path:line
  TEST_ASSERT_TRUE(has(w, "250000000") && has(w, "cyw43_set_pio_clock_divisor(4, 0)"));
  TEST_ASSERT_TRUE_MESSAGE(has(r, "cyw43_wrappers.cpp:150-165") && has(r, "cyw43_wrappers.cpp:111-113"), "core path:line cited for every copied behaviour");
  TEST_ASSERT_TRUE(has(r, "int radioInitRc()") && has(r, "bool radioReady()"));
}

void test_hal_header_declares_the_radio_and_guard_api() {
  const std::string h = mustLoad("include/fry_board_hal.h");
  TEST_ASSERT_TRUE(has(h, "bool radioReady();"));
  TEST_ASSERT_TRUE(has(h, "int radioInitRc();"));
  TEST_ASSERT_TRUE(has(h, "void guardStage(uint8_t stage);"));
  TEST_ASSERT_TRUE(has(h, "void guardClear();"));
  TEST_ASSERT_TRUE(has(h, "void guardReady();"));
  TEST_ASSERT_TRUE(has(h, "void guardBoot();"));
  const std::string bk = mustLoad("src/hal/board_hal_bk7231n.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(bk, "bool radioReady()") && has(bk, "void guardBoot()") && has(bk, "void guardReady()"), "the BK7231N HAL keeps the shared interface (inert)");
}

void test_gate_logs_once_and_retries_once() {
  const std::string r = mustLoad("src/hal/radio_rp2040.cpp");
  const std::string b = bodyOf(r, "bool radioReady()");
  TEST_ASSERT_TRUE(has(b, "radioGateCheck("));
  TEST_ASSERT_TRUE(has(b, "[wifi] cyw43 init failed rc="));
  TEST_ASSERT_TRUE(has(b, "RadioAct::RetryNow"));
  TEST_ASSERT_TRUE_MESSAGE(has(b, "cyw43_arch_async_context()"), "the context pointer is part of the answer: never WiFi with a NULL ctx");
}

// ---- 2. every WiFi / cyw43 entry is gated ---------------------------------------------------------------------------------------------
void test_mac_path_is_gated() {
  gated(mustLoad("src/hal/board_hal_rp2040.cpp"), "void resolveMac()", "WiFi.mode(", "resolveMac");
}

void test_station_entry_points_are_gated() {
  const std::string c = mustLoad("src/boards/wifi_connect.cpp");
  gated(c, "bool connect(", "WiFi.mode(", "connect");
  gated(c, "bool isConnected()", "WiFi.", "isConnected");
  gated(c, "String localIp()", "WiFi.", "localIp");
  gated(c, "int8_t rssi()", "WiFi.", "rssi");
  gated(c, "void maintain()", "WiFi.begin(", "maintain");
}

void test_provisioning_is_gated_and_resumes_when_the_radio_comes_up() {
  const std::string p = mustLoad("src/boards/wifi_provisioning.cpp");
  gated(p, "void init(const char* deviceName", "WiFi.mode(", "init");
  gated(p, "void cacheScan()", "WiFi.scanNetworks(", "cacheScan");
  gated(p, "void startAp()", "WiFi.mode(", "startAp");
  const std::string loop = bodyOf(p, "void loop()");
  TEST_ASSERT_TRUE_MESSAGE(has(loop, "s_radioDeferred") && has(loop, "radioReady()"), "the deferred transport starts once the radio is up");
  TEST_ASSERT_TRUE_MESSAGE(has(bodyOf(p, "void init(const char* deviceName"), "s_radioDeferred = true"), "no radio: transport deferred, not faulted");
}

void test_improv_scan_glue_is_gated_line_by_line() {
  const std::string g = mustLoad("src/rp2040/wrap_improv_serial_glue.cpp");
  const size_t end = g.find("struct FryPicoSerialTap");
  TEST_ASSERT_TRUE(end != std::string::npos);
  const std::string head = g.substr(0, end);
  size_t at = 0;
  int calls = 0;
  while ((at = head.find("WiFi.", at)) != std::string::npos) {
    const size_t ls = head.rfind('\n', at) + 1;
    const size_t le = head.find('\n', at);
    const std::string line = head.substr(ls, le - ls);
    if (line.find("#include") == std::string::npos && (line.find("//") == std::string::npos || line.find("//") > line.find("WiFi."))) {
      calls++;
      TEST_ASSERT_TRUE_MESSAGE(has(line, "radioReady()"), line.c_str());
    }
    at = le;
  }
  TEST_ASSERT_TRUE_MESSAGE(calls >= 8, "all eight WiFi forwards are gated");
}

void test_vpn_and_ota_entry_points_are_gated() {
  const std::string v = mustLoad("src/boards/vpn_wireguard_boards.cpp");
  gated(v, "void provisionTick()", "WiFi.", "vpn provisionTick");
  gated(v, "void tick()", "bringUp(", "vpn tick");
  const std::string o = mustLoad("src/boards/ota_boards.cpp");
  gated(o, "bool checkNow()", "WiFiClientSecure", "ota checkNow");
  gated(o, "bool downloadAndApply(", "WiFiClientSecure", "ota downloadAndApply");
}

void test_no_other_boards_file_calls_wifi_without_a_gate_or_a_listed_reason() {
  // Every file of the rp2040 / boards port that names WiFi. or cyw43_ is either gated above or only reachable after fry_wifi::isConnected()
  // (which is gated): http_tls / tls_common / tls_trust_pico take a WiFiClientSecure the caller made after the gate.
  const char* files[] = {"src/boards/http_tls.cpp", "src/boards/tls_common.cpp", "src/rp2040/tls_trust_pico.cpp"};
  for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
    const std::string s = mustLoad(files[i]);
    TEST_ASSERT_FALSE_MESSAGE(has(s, "WiFi.mode(") || has(s, "WiFi.begin(") || has(s, "WiFi.scan") || has(s, "WiFi.macAddress") || has(s, "cyw43_"), files[i]);
  }
  const std::string all = mustLoad("src/boards/main_boards.cpp");
  TEST_ASSERT_FALSE_MESSAGE(has(all, "WiFi.mode(") || has(all, "WiFi.begin(") || has(all, "WiFi.scan") || has(all, "cyw43_arch_gpio_put"), "main_boards.cpp reaches the radio only through fry_wifi / fry_provisioning / the HAL");
}

// ---- 3. anti-lockout guard wiring ---------------------------------------------------------------------------------------------------
void test_guard_is_checked_early_in_setup_and_cleared_at_ready() {
  const std::string m = mustLoad("src/boards/main_boards.cpp");
  const std::string setup = bodyOf(m, "void setup()");
  const size_t win = setup.find("bootselWindow()");
  const size_t gb = setup.find("guardBoot()");
  TEST_ASSERT_TRUE_MESSAGE(gb != std::string::npos, "setup() runs the guard");
  TEST_ASSERT_TRUE_MESSAGE(win < gb, "after the FRY-BOOTSEL window (host wait, dog fed)");
  TEST_ASSERT_TRUE_MESSAGE(gb < setup.find("macAddress(") && gb < setup.find("ensureMinerKey("), "before any radio / flash step");
  const size_t cl = setup.find("guardReady()");
  const size_t rd = setup.find("[boot] ready");
  TEST_ASSERT_TRUE_MESSAGE(cl != std::string::npos && rd != std::string::npos && cl < rd, "guardReady() (magic + loop count wiped, runtime stages exempt) right before [boot] ready");
  TEST_ASSERT_TRUE_MESSAGE(has(m, "watchdog_caused_reboot") && has(m, "guard_stage"), "banner shows watchdog_caused_reboot and the crash stage");
  TEST_ASSERT_TRUE_MESSAGE(has(m, "FRY_GIT_COMMIT"), "banner prints the build commit");
}

void test_hal_stage_marks_come_from_crumbs_and_steps() {
  const std::string h = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE(has(bodyOf(h, "void crumb(uint8_t id)"), "guardStageForCrumb("));
  TEST_ASSERT_TRUE(has(bodyOf(h, "void markStep(uint8_t step)"), "guardStageForStep("));
}

void test_guard_implementation_survives_the_reset_it_must_survive() {
  const std::string r = mustLoad("src/hal/radio_rp2040.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(r, ".uninitialized_data"), "state in NOINIT SRAM: survives the watchdog reset (and the ROM bootloader path, which clobbers scratch s0/s1/s4..s7)");
  TEST_ASSERT_TRUE(has(r, "constructor(102"));
  for (int i = 4; i <= 7; i++) {
    const std::string pat = std::string("scratch[") + char('0' + i);
    TEST_ASSERT_FALSE_MESSAGE(has(r, pat.c_str()), "scratch[4..7] belong to the ROM / SDK");
  }
  TEST_ASSERT_TRUE_MESSAGE(has(r, "watchdog_hw->reason"), "a trip needs a watchdog-style reset reason, never SRAM garbage after a power cycle");
  const std::string gb = bodyOf(r, "void guardBoot()");
  TEST_ASSERT_TRUE_MESSAGE(has(gb, "watchdog_update()"), "the 2 s report is fed");
  TEST_ASSERT_TRUE_MESSAGE(gb.find("clearRec") < gb.find("reset_usb_boot"), "magic cleared, then the ROM bootloader");
  TEST_ASSERT_TRUE_MESSAGE(has(gb, "hw_clear_bits(&watchdog_hw->ctrl, WATCHDOG_CTRL_ENABLE_BITS)") && gb.find("hw_clear_bits") < gb.find("reset_usb_boot"), "dog off before the ROM call");
  TEST_ASSERT_TRUE_MESSAGE(has(r, "WHY NOT SCRATCH"), "the layout decision is documented");
  const std::string w = bodyOf(r, "extern \"C\" void __wrap_init_cyw43_wifi(void)");
  TEST_ASSERT_TRUE_MESSAGE(has(w, "g_tripped"), "a tripped boot skips the radio so USB and setup() come up for the report");
}

void test_commit_stamp_is_wired_for_the_boards_envs() {
  const std::string ini = mustLoad("platformio.boards.ini");
  TEST_ASSERT_TRUE(has(bodyOf(ini, "[boardscommon]"), "tools/fry_commit.py"));
  const std::string py = mustLoad("tools/fry_commit.py");
  TEST_ASSERT_TRUE(has(py, "FRY_GIT_COMMIT") && has(py, "rev-parse"));
}


// ---- D5 decision: runtime stages after [boot] ready never arm the boot magic; only a 3-boot loop of stage deaths reaches BOOTSEL ----------------
void test_runtime_stages_do_not_arm_the_magic() {
  const std::string r = mustLoad("src/hal/radio_rp2040.cpp");
  const std::string gs = bodyOf(r, "void guardStage(uint8_t stage)");
  TEST_ASSERT_TRUE_MESSAGE(!gs.empty(), "guardStage not found");
  TEST_ASSERT_TRUE_MESSAGE(has(gs, "g_ready") && gs.find("g_ready") < gs.find("guardSet("), "after [boot] ready guardStage never sets the magic");
  const std::string gr = bodyOf(r, "void guardReady()");
  TEST_ASSERT_TRUE(has(gr, "g_ready = true") && has(gr, "guardReadyRec("));
}

void test_boot_decision_uses_the_loop_cap_and_the_radio_skip_is_for_bootsel_only() {
  const std::string r = mustLoad("src/hal/radio_rp2040.cpp");
  TEST_ASSERT_TRUE(has(bodyOf(r, "void guardSnapshot()"), "guardBootDecision("));
  const std::string w = bodyOf(r, "extern \"C\" void __wrap_init_cyw43_wifi(void)");
  TEST_ASSERT_TRUE_MESSAGE(has(w, "g_tripped"), "only the BOOTSEL boot skips the radio");
  const std::string gb = bodyOf(r, "void guardBoot()");
  TEST_ASSERT_TRUE_MESSAGE(has(gb, "boot ") && has(gb, "kGuardBootLoopCap"), "a below-cap stage death is logged as 'boot k of 3' and the boot continues");
}

void test_software_bootsel_from_the_healthy_app_keeps_working() {
  // 1200-baud touch (core SerialUSB.cpp checkSerialReset) -> reset_usb_boot -> rom_reset_usb_boot -> D4's wrap: dog off, counter cleared, then the ROM.
  const std::string ini = mustLoad("platformio.boards.ini");
  TEST_ASSERT_TRUE(has(ini, "-Wl,--wrap=rom_reset_usb_boot") && has(ini, "-Wl,--wrap=rom_reset_usb_boot_extra"));
  const std::string k = mustLoad("src/hal/rp2040_recovery.h");
  const std::string w = bodyOf(k, "__wrap_rom_reset_usb_boot(uint32_t");
  TEST_ASSERT_TRUE(has(w, "wdtDisable()") && w.find("wdtDisable()") < w.find("__real_rom_reset_usb_boot("));
  const std::string r = mustLoad("src/hal/radio_rp2040.cpp");
  TEST_ASSERT_FALSE_MESSAGE(has(r, "__wrap_rom_reset_usb_boot"), "the guard adds no second wrap of the ROM entry");
  const std::string m = mustLoad("src/boards/main_boards.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(m, "bootselWindow()"), "FRY-BOOTSEL serial line stays");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_wrap_flag_is_in_the_pico_w_envs_only);
  RUN_TEST(test_wrapper_forces_pico_w_and_stores_the_rc);
  RUN_TEST(test_hal_header_declares_the_radio_and_guard_api);
  RUN_TEST(test_gate_logs_once_and_retries_once);
  RUN_TEST(test_mac_path_is_gated);
  RUN_TEST(test_station_entry_points_are_gated);
  RUN_TEST(test_provisioning_is_gated_and_resumes_when_the_radio_comes_up);
  RUN_TEST(test_improv_scan_glue_is_gated_line_by_line);
  RUN_TEST(test_vpn_and_ota_entry_points_are_gated);
  RUN_TEST(test_no_other_boards_file_calls_wifi_without_a_gate_or_a_listed_reason);
  RUN_TEST(test_guard_is_checked_early_in_setup_and_cleared_at_ready);
  RUN_TEST(test_hal_stage_marks_come_from_crumbs_and_steps);
  RUN_TEST(test_guard_implementation_survives_the_reset_it_must_survive);
  RUN_TEST(test_commit_stamp_is_wired_for_the_boards_envs);
  RUN_TEST(test_runtime_stages_do_not_arm_the_magic);
  RUN_TEST(test_boot_decision_uses_the_loop_cap_and_the_radio_skip_is_for_bootsel_only);
  RUN_TEST(test_software_bootsel_from_the_healthy_app_keeps_working);
  return UNITY_END();
}
