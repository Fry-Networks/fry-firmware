// Additive NB-1 Unity suite: two-tier ESP32-C3 reduced-TX step-down (8.5 dBm -> 5.0 dBm)
// and winning-tier retention across reconnects. Keeps test/test_wifi_tx_fallback untouched.
#include <unity.h>

#include <fstream>
#include <sstream>
#include <string>

#include "wifi_tx_fallback.h"

namespace {

bool readFile(const std::string& path, std::string& out) {
  std::ifstream f(path.c_str(), std::ios::in | std::ios::binary);
  if (!f) return false;
  std::stringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}

bool loadSource(std::string& out) {
  const char* prefixes[] = {"", "./", "../", "../../", "../../../"};
  for (const char* p : prefixes) {
    if (readFile(std::string(p) + "src/esp32/wifi_connect.cpp", out)) return true;
  }
  return false;
}

void test_two_tier_step_down_constants_and_continuation() {
  TEST_ASSERT_EQUAL_UINT8(2, fry::kLowTxStepCount);
  TEST_ASSERT_EQUAL_INT8(34, fry::kLowTxQuarterDbm[0]);  // 8.5 dBm
  TEST_ASSERT_EQUAL_INT8(20, fry::kLowTxQuarterDbm[1]);  // 5.0 dBm
  // Timeout (reason=0) or handshake failures at 8.5 dBm must still advance to 5.0 dBm.
  const uint8_t contReasons[] = {0, 2, 15, 202, 203, 204};
  for (uint8_t r : contReasons) TEST_ASSERT_TRUE(fry::shouldContinueLowTxStep(r, 1));
  // Terminal non-RF reasons (NO_AP_FOUND=201, ASSOC_LEAVE=8) and out-of-range steps stop.
  TEST_ASSERT_FALSE(fry::shouldContinueLowTxStep(201, 1));
  TEST_ASSERT_FALSE(fry::shouldContinueLowTxStep(8, 1));
  TEST_ASSERT_FALSE(fry::shouldContinueLowTxStep(0, 2));
  TEST_ASSERT_FALSE(fry::shouldContinueLowTxStep(202, 2));
}

void test_source_has_5dbm_step_and_retains_winning_tier() {
  std::string src;
  TEST_ASSERT_TRUE_MESSAGE(loadSource(src), "cannot read src/esp32/wifi_connect.cpp");
  const std::string guardTxt = "#if defined(CONFIG_IDF_TARGET_ESP32C3)";
  size_t pos = src.find("WIFI_POWER_5dBm");
  TEST_ASSERT_TRUE_MESSAGE(pos != std::string::npos, "WIFI_POWER_5dBm step-down is missing");
  while (pos != std::string::npos) {
    const size_t g = src.rfind(guardTxt, pos);
    TEST_ASSERT_TRUE_MESSAGE(g != std::string::npos, "WIFI_POWER_5dBm outside C3 guard");
    const size_t e = src.find("#endif", g);
    TEST_ASSERT_TRUE_MESSAGE(e != std::string::npos && e > pos, "WIFI_POWER_5dBm outside C3 guard");
    pos = src.find("WIFI_POWER_5dBm", pos + 1);
  }
  TEST_ASSERT_TRUE_MESSAGE(src.find("s_lowTxLevel") != std::string::npos,
                           "working low-TX tier must be retained across reconnects");
  TEST_ASSERT_TRUE_MESSAGE(src.find("fry::shouldContinueLowTxStep(") != std::string::npos,
                           "step-1 progression must use fry::shouldContinueLowTxStep");
  TEST_ASSERT_TRUE_MESSAGE(src.find("fry::kLowTxQuarterDbm[1]") != std::string::npos,
                           "kLowTxQuarterDbm must be static_asserted against WIFI_POWER_* enums");
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_two_tier_step_down_constants_and_continuation);
  RUN_TEST(test_source_has_5dbm_step_and_retains_winning_tier);
  return UNITY_END();
}
