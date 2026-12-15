// R2 RED->GREEN regression suite: ESP32-C3 WiFi 5 dBm TX fallback stuck at tx=80 across retries 1-3,
// `wifi:timeout when WiFi un-init, type=4`, and `reason=2` retry path.
// Pre-existing test/test_wifi_tx_fallback and test/test_nb1_c3_tx_fallback remain 100% untouched.
#include <unity.h>

#include <fstream>
#include <sstream>
#include <string>

#include "wifi_tx_fallback.h"

namespace {

bool readFile(const std::string& path, std::string& out) {
  std::ifstream f(path.c_str(), std::ios::in | std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return !out.empty();
}

bool loadWifiConnect(std::string& out) {
  const char* prefixes[] = {"", "./", "../", "../../", "../../../"};
  for (const char* p : prefixes) {
    if (readFile(std::string(p) + "src/esp32/wifi_connect.cpp", out)) return true;
  }
  return false;
}

void test_r2_c3_retry_tx_latch_holds_5dbm_across_retries_1_to_3_and_reason2() {
#if defined(FRY_WIFI_TX_RETRY_LATCH_API)
  // Pre-association reason=2 (AUTH_EXPIRE) and other handshake-class disconnects MUST latch 5 dBm for retries 1..3.
  const uint8_t handshakeReasons[] = {2, 15, 202, 203, 204};
  for (uint8_t r : handshakeReasons) {
    TEST_ASSERT_TRUE(fry::shouldLatchLowTxForRetry(r, /*associated=*/false, /*lowTxTried=*/false));
    TEST_ASSERT_TRUE(fry::shouldLatchLowTxForRetry(r, /*associated=*/true, /*lowTxTried=*/true));
  }
  // Terminal non-RF reasons (NO_AP_FOUND=201, ASSOC_LEAVE=8) MUST NOT engage low-TX latch.
  TEST_ASSERT_FALSE(fry::shouldLatchLowTxForRetry(201, false, false));
  TEST_ASSERT_FALSE(fry::shouldLatchLowTxForRetry(201, true, true));
  TEST_ASSERT_FALSE(fry::shouldLatchLowTxForRetry(8, false, false));
  TEST_ASSERT_FALSE(fry::shouldLatchLowTxForRetry(8, true, true));
  // Post-association or quiet unassociated timeout after low-TX ladder ran (reason=0, lowTxTried=true)
  // MUST latch 5 dBm for retries 1..3 instead of restoring tx=80 (HIGH-3).
  TEST_ASSERT_TRUE(fry::shouldLatchLowTxForRetry(0, /*associated=*/true, /*lowTxTried=*/true));
  TEST_ASSERT_TRUE_MESSAGE(fry::shouldLatchLowTxForRetry(0, /*associated=*/false, /*lowTxTried=*/true),
                           "HIGH-3 RED: quiet step=1 timeout (reason=0, associated=false, lowTxTried=true) must latch 5 dBm");
  TEST_ASSERT_FALSE(fry::shouldLatchLowTxForRetry(0, /*associated=*/false, /*lowTxTried=*/false));

  // Retries 1, 2, 3 hold 5.0 dBm (20 quarter-dBm), NOT default 80.
  TEST_ASSERT_EQUAL_UINT8(3, fry::kLowTxHoldRetries);
  TEST_ASSERT_EQUAL_INT8(0, fry::selectC3RetryTxQuarterDbm(false, 34, false, 1));
  TEST_ASSERT_EQUAL_INT8(20, fry::selectC3RetryTxQuarterDbm(false, 34, true, 1));
  TEST_ASSERT_EQUAL_INT8(20, fry::selectC3RetryTxQuarterDbm(false, 34, true, 2));
  TEST_ASSERT_EQUAL_INT8(20, fry::selectC3RetryTxQuarterDbm(false, 34, true, 3));
  // After 3 retries at 5 dBm, retry 4 returns 0 (probes default TX once).
  TEST_ASSERT_EQUAL_INT8(0, fry::selectC3RetryTxQuarterDbm(false, 34, true, 4));
  // Once a reduced-TX tier succeeds on this boot, retain that winning tier indefinitely.
  TEST_ASSERT_EQUAL_INT8(34, fry::selectC3RetryTxQuarterDbm(true, 34, false, 0));
  TEST_ASSERT_EQUAL_INT8(20, fry::selectC3RetryTxQuarterDbm(true, 20, true, 4));
#else
  TEST_FAIL_MESSAGE("R2 RED: lib/fry_core/wifi_tx_fallback.h missing FRY_WIFI_TX_RETRY_LATCH_API (retries 1-3 stay stuck at tx=80)");
#endif
}

void test_r2_wifi_connect_applies_tx_after_sta_start_and_begin_and_avoids_uninit_timeout() {
  std::string src;
  TEST_ASSERT_TRUE_MESSAGE(loadWifiConnect(src), "cannot read src/esp32/wifi_connect.cpp");

  // 1. Entry of connect() must NOT immediately call WiFi.disconnect(true) after WiFi.mode(WIFI_STA),
  //    which de-inits WiFi and triggers `wifi:timeout when WiFi un-init, type=4` and clears STA_STARTED_BIT.
  const size_t connPos = src.find("bool connect(");
  TEST_ASSERT_TRUE(connPos != std::string::npos);
  const size_t firstJoinPos = src.find("bool joined = joinOnce(", connPos);
  TEST_ASSERT_TRUE(firstJoinPos != std::string::npos);
  const std::string entryBlock = src.substr(connPos, firstJoinPos - connPos);
  TEST_ASSERT_TRUE_MESSAGE(entryBlock.find("WiFi.disconnect(true);") == std::string::npos,
                           "R2 RED: connect() entry calls WiFi.disconnect(true) causing un-init timeout & STA_STARTED_BIT clear");
  TEST_ASSERT_TRUE_MESSAGE(entryBlock.find("WiFi.disconnect(false);") != std::string::npos,
                           "R2 RED: connect() entry must use WiFi.disconnect(false) to stay initialized");

  // 2. Must wait for STA_STARTED_BIT and apply esp_wifi_set_max_tx_power fallback + apply AFTER WiFi.begin() inside joinOnce().
  TEST_ASSERT_TRUE_MESSAGE(src.find("STA_STARTED_BIT") != std::string::npos,
                           "R2 RED: C3 TX power helper must wait for STA_STARTED_BIT before WiFi.setTxPower");
  TEST_ASSERT_TRUE_MESSAGE(src.find("esp_wifi_set_max_tx_power") != std::string::npos,
                           "R2 RED: C3 TX power helper must invoke esp_wifi_set_max_tx_power fallback");
  const size_t joinFn = src.find("bool joinOnce(");
  TEST_ASSERT_TRUE(joinFn != std::string::npos);
  const size_t beginCall = src.find("WiFi.begin(", joinFn);
  const size_t waitLoop = src.find("while (millis()", beginCall);
  TEST_ASSERT_TRUE(beginCall != std::string::npos && waitLoop != std::string::npos);
  const std::string afterBegin = src.substr(beginCall, waitLoop - beginCall);
  TEST_ASSERT_TRUE_MESSAGE(afterBegin.find("applyC3TxPower(") != std::string::npos,
                           "R2 RED: joinOnce() must apply C3 reduced TX power AFTER WiFi.begin()");

  // 3. Must apply TX power on ARDUINO_EVENT_WIFI_STA_START and must NOT unconditionally restore prevTx (tx=80)
  //    when shouldLatchLowTxForRetry() is true.
  TEST_ASSERT_TRUE_MESSAGE(src.find("ARDUINO_EVENT_WIFI_STA_START") != std::string::npos,
                           "R2 RED: onWifiEvent must re-apply C3 reduced TX power on ARDUINO_EVENT_WIFI_STA_START");
  TEST_ASSERT_TRUE_MESSAGE(src.find("if (!joined) WiFi.setTxPower(prevTx);") == std::string::npos,
                           "R2 RED: unconditional `if (!joined) WiFi.setTxPower(prevTx);` prematurely restores tx=80");
  TEST_ASSERT_TRUE_MESSAGE(src.find("fry::shouldLatchLowTxForRetry(") != std::string::npos,
                           "R2 RED: connect() must latch 5 dBm for retries 1-3 via shouldLatchLowTxForRetry()");
  TEST_ASSERT_TRUE_MESSAGE(src.find("fry::selectC3RetryTxQuarterDbm(") != std::string::npos,
                           "R2 RED: connect() must select retry TX power via selectC3RetryTxQuarterDbm()");

  // 4. Inside the C3 retry loop, disable auto-reconnect & settle disconnect(false) before disconnect(true),
  //    then re-enable auto-reconnect after WiFi.mode(WIFI_STA) (MED-5).
  const size_t ig = src.find("s_ignoreLeave = true;");
  const size_t disTrue = src.find("WiFi.disconnect(true);", ig);
  const size_t modeSta = src.find("WiFi.mode(WIFI_STA);", disTrue);
  TEST_ASSERT_TRUE(ig != std::string::npos && disTrue != std::string::npos && modeSta != std::string::npos);
  const std::string preDis = src.substr(ig, disTrue - ig);
  TEST_ASSERT_TRUE_MESSAGE(preDis.find("WiFi.disconnect(false);") != std::string::npos,
                           "R2 RED: C3 retry loop must settle WiFi.disconnect(false) before WiFi.disconnect(true)");
  TEST_ASSERT_TRUE_MESSAGE(preDis.find("WiFi.setAutoReconnect(false);") != std::string::npos,
                           "MED-5 RED: C3 retry loop must call WiFi.setAutoReconnect(false) before disconnect(false)");
  const std::string postMode = src.substr(modeSta, 120);
  TEST_ASSERT_TRUE_MESSAGE(postMode.find("WiFi.setAutoReconnect(true);") != std::string::npos,
                           "MED-5 RED: C3 retry loop must restore WiFi.setAutoReconnect(true) after WiFi.mode(WIFI_STA)");

  // HIGH-3: s_defaultTx must be captured once via s_defaultTxCaptured when !s_targetTxActive,
  // and shouldRetryLowTx must not step back up to 8.5 dBm when already latched at 5 dBm (!s_lowTxLatched).
  TEST_ASSERT_TRUE_MESSAGE(src.find("bool s_defaultTxCaptured = false;") != std::string::npos,
                           "HIGH-3 RED: s_defaultTxCaptured guard missing (s_defaultTx can be overwritten with 20)");
  TEST_ASSERT_TRUE_MESSAGE(src.find("!s_defaultTxCaptured && !s_targetTxActive") != std::string::npos,
                           "HIGH-3 RED: s_defaultTx must only be captured when !s_defaultTxCaptured && !s_targetTxActive");
  TEST_ASSERT_TRUE_MESSAGE(
      src.find("!joined && !s_lowTxLatched && fry::shouldRetryLowTx(s_lastDiscReason, s_l2Associated, s_lowTxTried)") !=
          std::string::npos,
      "HIGH-3 RED: must guard shouldRetryLowTx with !s_lowTxLatched so 5 dBm never steps back up to 8.5 dBm");

  // 5. All C3-only TX power APIs stay strictly guarded under CONFIG_IDF_TARGET_ESP32C3.
  const std::string guard = "#if defined(CONFIG_IDF_TARGET_ESP32C3)";
  size_t pos = src.find("esp_wifi_set_max_tx_power");
  while (pos != std::string::npos) {
    const size_t g = src.rfind(guard, pos);
    const size_t e = src.find("#endif", g);
    TEST_ASSERT_TRUE_MESSAGE(g != std::string::npos && e != std::string::npos && e > pos,
                             "esp_wifi_set_max_tx_power must stay under CONFIG_IDF_TARGET_ESP32C3 guard");
    pos = src.find("esp_wifi_set_max_tx_power", pos + 1);
  }
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_r2_c3_retry_tx_latch_holds_5dbm_across_retries_1_to_3_and_reason2);
  RUN_TEST(test_r2_wifi_connect_applies_tx_after_sta_start_and_begin_and_avoids_uninit_timeout);
  return UNITY_END();
}
