// RED->GREEN regression tests for Track 2B Bugs #10 & #11 (wt-fw-hq):
// - NvsStore::getString / getBytesLength / getBytes guard with prefs_.isKey(key) + null-termination
// - NvsStore::putString retries on transient write failure
// - fry_config::getMinerKey null-terminates when absent without shifting line 559
// - main.cpp + main_boards.cpp refuse to enter Ready without a miner key under FRY_KEY_MODEL=1
// - hardwareapi_client.cpp skips PoC cleanly with "poc: skipped (no miner key)" instead of put=-1
// - esp8266/vpn_socks5.cpp enforces idle timeout in Greeting & AwaitingConnect states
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
  const std::string tail = "test/test_nvs_key_guard_discord10/test_main.cpp";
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

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

std::string slice(const std::string& src, const std::string& start, const std::string& end) {
  const size_t a = src.find(start);
  if (a == std::string::npos) return "";
  const size_t b = src.find(end, a + start.size());
  if (b == std::string::npos) return src.substr(a);
  return src.substr(a, b - a);
}

}  // namespace

void test_kv_store_guards_nvs_reads_with_isKey_and_retries_putString() {
  std::string src;
  TEST_ASSERT_TRUE(loadSource("src/core/kv_store.h", src));
  const std::string getStrChar = slice(src, "size_t getString(const char* key, char* value, size_t maxLen)", "String getString(");
  TEST_ASSERT_TRUE_MESSAGE(has(getStrChar, "!prefs_.isKey(key)"), "char* getString must check isKey before Preferences::getString");
  TEST_ASSERT_TRUE_MESSAGE(has(getStrChar, "value[0] = '\\0'"), "char* getString must null-terminate output when absent");

  const std::string getStrObj = slice(src, "String getString(const char* key, String defaultValue", "size_t getBytesLength(");
  TEST_ASSERT_TRUE_MESSAGE(has(getStrObj, "!prefs_.isKey(key)"), "String getString must check isKey before Preferences::getString");

  const std::string getBytes = slice(src, "size_t getBytesLength(const char* key)", "static fry::NvsAbsentCache");
  TEST_ASSERT_TRUE_MESSAGE(has(getBytes, "prefs_.isKey(key)"), "getBytesLength/getBytes must check isKey");

  const std::string putStr = slice(src, "size_t putString(const char* key, const char* value)", "size_t putBytes(");
  TEST_ASSERT_TRUE_MESSAGE(has(putStr, "n == 0 || !prefs_.isKey(key)"), "putString must retry once when write fails");
}

void test_fry_config_getMinerKey_null_terminates_and_preserves_line_559() {
  std::string src;
  TEST_ASSERT_TRUE(loadSource("src/core/fry_config.cpp", src));
  const std::string fn = slice(src, "bool getMinerKey(char* out, size_t outLen)", "void setMinerKey(");
  TEST_ASSERT_TRUE_MESSAGE(has(fn, "if (has) p.getString(\"minerKey\", out, outLen);"), "getMinerKey must guard getString with if (has)");
  TEST_ASSERT_TRUE_MESSAGE(has(fn, "out[0] = '\\0'"), "getMinerKey must null-terminate when absent");

  // Verify line 559 is unshifted for test_factory_reset_consent.py
  std::istringstream iss(src);
  std::string line;
  int lineNo = 0;
  std::string line559;
  while (std::getline(iss, line)) {
    lineNo++;
    if (lineNo == 559) {
      line559 = line;
      break;
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(has(line559, "FRY_OLOSTEP_ON_FACTORY_RESET()"), "line 559 must stay FRY_OLOSTEP_ON_FACTORY_RESET()");
}

void test_main_and_boards_refuse_ready_without_miner_key() {
  const char* files[2] = {"src/main.cpp", "src/boards/main_boards.cpp"};
  for (int i = 0; i < 2; i++) {
    std::string src;
    TEST_ASSERT_TRUE_MESSAGE(loadSource(files[i], src), files[i]);
    const std::string aw = slice(src, "case BootPhase::AwaitingProvisioning:", "case BootPhase::ConnectingWifi:");
    TEST_ASSERT_TRUE_MESSAGE(has(aw, "fry::keyAllowsJoin(fry::kBuildKeyModel, s_minerKey[0] != 0)"), files[i]);
    TEST_ASSERT_TRUE_MESSAGE(has(aw, "fry_provisioning::notifyKeyMissing();"), files[i]);

    const std::string conn = slice(src, "void attemptWifiConnect()", "char ssid[33]");
    TEST_ASSERT_TRUE_MESSAGE(has(conn, "!fry::keyAllowsJoin(fry::kBuildKeyModel, s_minerKey[0] != 0)"), files[i]);
    TEST_ASSERT_TRUE_MESSAGE(has(conn, "setPhase(BootPhase::AwaitingProvisioning);"), files[i]);

    const std::string onKey = slice(src, "void onOwnerKeyChanged()", "restartToApply(");
    TEST_ASSERT_TRUE_MESSAGE(has(onKey, "s_phase == BootPhase::AwaitingProvisioning"), files[i]);
    TEST_ASSERT_TRUE_MESSAGE(has(onKey, "setPhase(BootPhase::ConnectingWifi);"), files[i]);
  }
}

void test_hwapi_poc_skips_cleanly_without_miner_key() {
  std::string src;
  TEST_ASSERT_TRUE(loadSource("src/core/hardwareapi_client.cpp", src));
  const std::string poc = slice(src, "int putPoc() {", "WiFiClientSecure sec;");
  TEST_ASSERT_TRUE_MESSAGE(has(poc, "if (minerKey[0] == 0) return -2;"), "putPoc must distinguish missing key (-2)");

  const std::string tick = slice(src, "void tick() {", "bool registerAtBoot()");
  TEST_ASSERT_TRUE_MESSAGE(has(tick, "putCode == -2"), "tick must handle missing-key return -2");
  TEST_ASSERT_TRUE_MESSAGE(has(tick, "poc: skipped (no miner key)"), "tick must log clear missing-key PoC skip");
}

void test_esp8266_socks5_enforces_idle_timeout_in_handshake() {
  std::string src;
  TEST_ASSERT_TRUE(loadSource("src/esp8266/vpn_socks5.cpp", src));
  const std::string greet = slice(src, "case RelayState::Greeting:", "case RelayState::AwaitingConnect:");
  const std::string conn = slice(src, "case RelayState::AwaitingConnect:", "case RelayState::Relaying:");
  TEST_ASSERT_TRUE_MESSAGE(has(greet, "kIdleTimeoutMs"), "Greeting state must enforce idle timeout");
  TEST_ASSERT_TRUE_MESSAGE(has(conn, "kIdleTimeoutMs"), "AwaitingConnect state must enforce idle timeout");
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_kv_store_guards_nvs_reads_with_isKey_and_retries_putString);
  RUN_TEST(test_fry_config_getMinerKey_null_terminates_and_preserves_line_559);
  RUN_TEST(test_main_and_boards_refuse_ready_without_miner_key);
  RUN_TEST(test_hwapi_poc_skips_cleanly_without_miner_key);
  RUN_TEST(test_esp8266_socks5_enforces_idle_timeout_in_handshake);
  return UNITY_END();
}
