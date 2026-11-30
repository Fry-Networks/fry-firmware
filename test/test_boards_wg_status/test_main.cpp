// D5c: an honest one-shot "[wg] ..." status line at boot (after the banner, before "[boot] ready"). fry_vpn::init() only runs once station WiFi is up, so a board
// that never gets there showed no [wg] evidence at all. The line is printed by the real vpn_wireguard_boards module through fry_vpn::printStatus(), derived from
// the persisted config only: it never starts the tunnel and never touches the radio. Pure state choice: lib/fry_core/wg_status.h.
#include <unity.h>

#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "wg_status.h"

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
  const std::string tail = "test/test_boards_wg_status/test_main.cpp";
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

std::string bodyOf(const std::string& src, const std::string& sig) {
  const size_t a = src.find(sig);
  if (a == std::string::npos) return "";
  size_t b = src.find("\n}", a);
  if (b == std::string::npos) b = src.size();
  return src.substr(a, b - a);
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_state_names_follow_the_provisioning_order() {
  // wifi? token? vpn config? initialized? up?
  TEST_ASSERT_EQUAL_STRING("awaiting_wifi", fry::wgBootState(false, false, false, false, false));
  TEST_ASSERT_EQUAL_STRING("awaiting_registration", fry::wgBootState(true, false, false, false, false));
  TEST_ASSERT_EQUAL_STRING("awaiting_peer_provision", fry::wgBootState(true, true, false, false, false));
  TEST_ASSERT_EQUAL_STRING("config_present_awaiting_tick", fry::wgBootState(true, true, true, false, false));
  TEST_ASSERT_EQUAL_STRING("handshake_pending", fry::wgBootState(true, true, true, true, false));
  TEST_ASSERT_EQUAL_STRING("up", fry::wgBootState(true, true, true, true, true));
}

void test_a_live_tunnel_wins_over_any_stale_flag() {
  TEST_ASSERT_EQUAL_STRING("up", fry::wgBootState(false, false, false, true, true));
  TEST_ASSERT_EQUAL_STRING("handshake_pending", fry::wgBootState(false, false, false, true, false));
}

void test_line_format_is_the_one_the_bench_greps() {
  char line[120];
  fry::wgStatusLine(line, sizeof(line), "esp_wireguard-0.4.5", "awaiting_wifi");
  TEST_ASSERT_EQUAL_STRING("[wg] impl=esp_wireguard-0.4.5 state=awaiting_wifi (awaiting registration)", line);
  fry::wgStatusLine(line, sizeof(line), "esp_wireguard-0.4.5", "up");
  TEST_ASSERT_TRUE(strncmp(line, "[wg] impl=esp_wireguard-0.4.5 state=up", 38) == 0);
}

void test_line_never_overflows_a_small_buffer() {
  char tiny[12];
  fry::wgStatusLine(tiny, sizeof(tiny), "esp_wireguard-0.4.5", "awaiting_wifi");
  TEST_ASSERT_EQUAL_UINT(sizeof(tiny) - 1, strlen(tiny));
}

void test_module_prints_the_status_without_touching_radio_or_tunnel() {
  const std::string v = mustLoad("src/boards/vpn_wireguard_boards.cpp");
  const std::string p = bodyOf(v, "void printStatus()");
  TEST_ASSERT_TRUE_MESSAGE(!p.empty(), "fry_vpn::printStatus() must be defined by the real WireGuard boards module");
  TEST_ASSERT_TRUE(has(p, "wgBootState(") && has(p, "wgStatusLine("));
  TEST_ASSERT_TRUE_MESSAGE(has(p, "fry_config::hasWifi()") && has(p, "fry_config::getDeviceToken()") && has(p, "fry_config::hasVpnConfig()"), "state from persisted config only");
  const char* forbidden[] = {"radioReady", "WiFi.", "bringUp(", "esp_wireguard_init", "provisionTick(", "fry_wifi::", "cyw43", "announceReady("};
  for (size_t i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); i++) TEST_ASSERT_FALSE_MESSAGE(has(p, forbidden[i]), forbidden[i]);
  TEST_ASSERT_TRUE_MESSAGE(has(v, "esp_wireguard-0.4.5"), "impl string");
  const std::string ini = mustLoad("platformio.boards.ini");
  TEST_ASSERT_TRUE_MESSAGE(has(ini, "droscy/esp_wireguard@0.4.5"), "the printed impl version is the pinned library version");
}

void test_declared_for_the_boards_port_and_defined_by_both_vpn_modules() {
  const std::string h = mustLoad("src/boards/vpn_status.h");
  TEST_ASSERT_TRUE(has(h, "namespace fry_vpn") && has(h, "void printStatus();"));
  TEST_ASSERT_TRUE(has(mustLoad("src/boards/vpn_none.cpp"), "void printStatus()"));
}

void test_main_calls_it_after_the_banner_and_before_ready_and_does_not_hardcode_the_line() {
  const std::string m = mustLoad("src/boards/main_boards.cpp");
  const std::string setup = bodyOf(m, "void setup()");
  const size_t banner = setup.find("FRY boot v%s");
  const size_t call = setup.find("fry_vpn::printStatus()");
  const size_t ready = setup.find("[boot] ready");
  TEST_ASSERT_TRUE_MESSAGE(call != std::string::npos, "setup() prints the [wg] status");
  TEST_ASSERT_TRUE_MESSAGE(banner < call && call < ready, "after the banner, before [boot] ready");
  TEST_ASSERT_FALSE_MESSAGE(has(m, "[wg] impl="), "the line comes from the module, not from main");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_state_names_follow_the_provisioning_order);
  RUN_TEST(test_a_live_tunnel_wins_over_any_stale_flag);
  RUN_TEST(test_line_format_is_the_one_the_bench_greps);
  RUN_TEST(test_line_never_overflows_a_small_buffer);
  RUN_TEST(test_module_prints_the_status_without_touching_radio_or_tunnel);
  RUN_TEST(test_declared_for_the_boards_port_and_defined_by_both_vpn_modules);
  RUN_TEST(test_main_calls_it_after_the_banner_and_before_ready_and_does_not_hardcode_the_line);
  return UNITY_END();
}
