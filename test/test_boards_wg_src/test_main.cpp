// Source pins for the WireGuard wiring of the rpipicow / rpipico2w / bk7231n envs (oneshot esp-next-finish, goal 2). The firmware side
// needs the Pico and LibreTiny cores, so what the build selects and what the endpoint file must contain is pinned here.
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

bool loadSource(const std::string& rel, std::string& out) {
  const std::string self = __FILE__;
  const std::string tail = "test/test_boards_wg_src/test_main.cpp";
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

bool has(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

// The text of one [section] of an ini file (up to the next "\n[" ).
std::string section(const std::string& ini, const std::string& header) {
  const size_t a = ini.find(header);
  if (a == std::string::npos) return "";
  size_t b = ini.find("\n[", a + 1);
  if (b == std::string::npos) b = ini.size();
  return ini.substr(a, b - a);
}

// Every non-comment line of a section.
std::string code(const std::string& sec) {
  std::istringstream in(sec);
  std::string line, out;
  while (std::getline(in, line)) {
    size_t i = line.find_first_not_of(" \t");
    if (i == std::string::npos || line[i] == ';') continue;
    out += line + "\n";
  }
  return out;
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_library_pin_matches_the_esp32_family_exactly() {
  const std::string esp = mustLoad("platformio.ini");
  const std::string boards = mustLoad("platformio.boards.ini");
  TEST_ASSERT_TRUE_MESSAGE(has(code(section(esp, "[esp32common]")), "droscy/esp_wireguard@0.4.5"), "ESP32 reference pin moved");
  TEST_ASSERT_TRUE_MESSAGE(has(code(section(boards, "[pico_common]")), "droscy/esp_wireguard@0.4.5"),
                           "pico_common (rpipicow + rpipico2w) must pin droscy/esp_wireguard@0.4.5");
  TEST_ASSERT_TRUE_MESSAGE(has(code(section(boards, "[env:bk7231n]")), "droscy/esp_wireguard@0.4.5"),
                           "bk7231n must pin droscy/esp_wireguard@0.4.5");
}

void test_no_floating_wireguard_versions() {
  const std::string boards = mustLoad("platformio.boards.ini");
  TEST_ASSERT_FALSE(has(code(boards), "esp_wireguard@^"));
  TEST_ASSERT_FALSE(has(code(boards), "esp_wireguard@~"));
  TEST_ASSERT_FALSE(has(code(boards), "esp_wireguard@>"));
  TEST_ASSERT_FALSE(has(code(boards), "esp_wireguard\n"));
}

void test_vpn_none_is_out_of_the_three_envs() {
  const std::string boards = mustLoad("platformio.boards.ini");
  const std::string pico = code(section(boards, "[pico_common]"));
  const std::string bk = code(section(boards, "[env:bk7231n]"));
  TEST_ASSERT_TRUE_MESSAGE(has(pico, "-<boards/vpn_none.cpp>"), "pico_common must drop boards/vpn_none.cpp from the build");
  TEST_ASSERT_TRUE_MESSAGE(has(bk, "-<boards/vpn_none.cpp>"), "bk7231n must drop boards/vpn_none.cpp from the build");
  // and the replacement is picked up by the existing +<boards/> entry
  TEST_ASSERT_TRUE(has(pico, "+<boards/>"));
  TEST_ASSERT_TRUE(has(bk, "+<boards/>"));
  // the exclusion comes AFTER the include, otherwise PlatformIO's ordered filter would re-add it
  TEST_ASSERT_TRUE(pico.find("+<boards/>") < pico.find("-<boards/vpn_none.cpp>"));
  TEST_ASSERT_TRUE(bk.find("+<boards/>") < bk.find("-<boards/vpn_none.cpp>"));
}

void test_src_ip_slot_count_matches_the_esp32_family() {
  const std::string boards = mustLoad("platformio.boards.ini");
  TEST_ASSERT_TRUE(has(code(section(boards, "[pico_common]")), "-DCONFIG_WIREGUARD_MAX_SRC_IPS=4"));
  TEST_ASSERT_TRUE(has(code(section(boards, "[env:bk7231n]")), "-DCONFIG_WIREGUARD_MAX_SRC_IPS=4"));
}

void test_endpoint_file_has_the_esp32_contract() {
  const std::string v = mustLoad("src/boards/vpn_wireguard_boards.cpp");
  TEST_ASSERT_TRUE(has(v, "extern \"C\" void fry_trigger_start_vpn()"));
  TEST_ASSERT_TRUE(has(v, "[wg] ready (awaiting registration)"));
  TEST_ASSERT_TRUE_MESSAGE(has(v, "getDeviceToken()"), "gated on the device token, like src/esp32/wg_provision_client.cpp");
  TEST_ASSERT_TRUE_MESSAGE(has(v, "heapGatePass("), "gated on the heap");
  TEST_ASSERT_TRUE_MESSAGE(has(v, "ntpRestartDue("), "NTP is kicked at most once per interval, like the ESP32 client");
  TEST_ASSERT_TRUE_MESSAGE(has(v, "/vpn/v1/wireguard/"), "the peer route");
  TEST_ASSERT_TRUE(has(v, "buildWgProvisionBody("));
  TEST_ASSERT_TRUE(has(v, "wgBoardChip("));
  TEST_ASSERT_TRUE(has(v, "parseWgProvisionJson("));
  TEST_ASSERT_TRUE(has(v, "planWgRoutes("));
  TEST_ASSERT_TRUE(has(v, "esp_wireguard_init("));
  TEST_ASSERT_TRUE(has(v, "esp_wireguard_connect("));
  TEST_ASSERT_TRUE(has(v, "esp_wireguard_peer_is_up("));
  TEST_ASSERT_TRUE(has(v, "esp_wireguard_add_allowed_ip("));
  TEST_ASSERT_TRUE(has(v, "noteTunnelFetchAttempted()"));
  TEST_ASSERT_TRUE(has(v, "RelayLatency relayLatency()"));
  TEST_ASSERT_TRUE(has(v, "uint32_t relayedBytes()"));
}

void test_tunnel_is_never_the_default_route_and_lwip_calls_are_locked() {
  const std::string v = mustLoad("src/boards/vpn_wireguard_boards.cpp");
  // The code may mention the call in a comment; it must never CALL it (the call would be followed by "(&").
  TEST_ASSERT_FALSE_MESSAGE(has(v, "esp_wireguard_set_default(&"), "making the tunnel the default route would cut the board's own uplink");
  TEST_ASSERT_TRUE_MESSAGE(has(v, "LWIPMutex") || has(v, "LOCK_TCPIP_CORE") || has(v, "lwipLock"),
                           "lwIP is not thread-safe here: bring-up must go through the core's locking");
}

void test_nothing_secret_is_compiled_in() {
  const char* files[] = {"src/boards/vpn_wireguard_boards.cpp", "lib/fry_core/wg_board.h", "lib/fry_core/wg_board.cpp"};
  for (size_t i = 0; i < 3; i++) {
    const std::string s = mustLoad(files[i]);
    TEST_ASSERT_FALSE_MESSAGE(has(s, "BEGIN PRIVATE"), files[i]);
    TEST_ASSERT_FALSE_MESSAGE(has(s, "fem_"), files[i]);
    TEST_ASSERT_FALSE_MESSAGE(has(s, "Bearer ey"), files[i]);
    // no 44-character base64 key literal: a WireGuard key in source would be a compiled-in secret
    size_t q = 0;
    while ((q = s.find('"', q)) != std::string::npos) {
      const size_t e = s.find('"', q + 1);
      if (e == std::string::npos) break;
      const std::string lit = s.substr(q + 1, e - q - 1);
      if (lit.size() == 44 && lit[43] == '=') TEST_FAIL_MESSAGE(files[i]);
      q = e + 1;
    }
  }
}

void test_vpn_none_stays_for_nothing_else_in_these_envs() {
  // vpn_none.cpp still exists (other builds / history) but the three envs must not compile a second fry_trigger_start_vpn()
  const std::string boards = mustLoad("platformio.boards.ini");
  TEST_ASSERT_TRUE(has(boards, "vpn_none.cpp"));
}

void test_bk7231n_trims_the_library_for_flash() {
  const std::string bk = code(section(mustLoad("platformio.boards.ini"), "[env:bk7231n]"));
  TEST_ASSERT_TRUE_MESSAGE(has(bk, "-Os"), "bk7231n builds the WireGuard path with -Os");
  TEST_ASSERT_TRUE(has(bk, "-ffunction-sections"));
  TEST_ASSERT_TRUE(has(bk, "--gc-sections"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_library_pin_matches_the_esp32_family_exactly);
  RUN_TEST(test_no_floating_wireguard_versions);
  RUN_TEST(test_vpn_none_is_out_of_the_three_envs);
  RUN_TEST(test_src_ip_slot_count_matches_the_esp32_family);
  RUN_TEST(test_endpoint_file_has_the_esp32_contract);
  RUN_TEST(test_tunnel_is_never_the_default_route_and_lwip_calls_are_locked);
  RUN_TEST(test_nothing_secret_is_compiled_in);
  RUN_TEST(test_vpn_none_stays_for_nothing_else_in_these_envs);
  RUN_TEST(test_bk7231n_trims_the_library_for_flash);
  return UNITY_END();
}
