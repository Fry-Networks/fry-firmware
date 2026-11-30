// OOS-1: a DEVICE_KEEPS build (FRY_KEY_MODEL=0) on rpipicow / rpipico2w must not fail to mint a key because the CYW43 read back
// 00:00:00:00:00:00. The decision is the pure helper fry::macForKeyMint (lib/fry_core/mac_policy.h); the HAL zero branch routes through it.
// Under USER_SUPPLIED (every shipped env) nothing changes: a zero read stays provisional.
#include <unity.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "key_policy.h"
#include "mac_policy.h"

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
  const std::string tail = "test/test_boards_mac_device_keeps/test_main.cpp";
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

const uint8_t kIdA[8] = {0xE6, 0x61, 0x41, 0x04, 0x03, 0x7B, 0xA9, 0x2C};
const uint8_t kIdB[8] = {0xE6, 0x61, 0x50, 0x11, 0x22, 0x33, 0x44, 0x55};
const uint8_t kZero[6] = {0, 0, 0, 0, 0, 0};

}  // namespace

void setUp() {}
void tearDown() {}

void test_zero_radio_mac_under_device_keeps_is_stable_board_id_laa() {
  uint8_t out[6];
  memset(out, 0xEE, sizeof(out));
  TEST_ASSERT_TRUE(fry::macForKeyMint(fry::MacRead::ZeroFromRadio, fry::KeyModel::DeviceKeeps, kZero, kIdA, out));
  const uint8_t want[6] = {0x42, 0x04, 0x03, 0x7B, 0xA9, 0x2C};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, out, 6);
  TEST_ASSERT_EQUAL_UINT8(0x02, out[0] & 0x03);  // locally administered, unicast
  TEST_ASSERT_FALSE(fry::macIsZero(out));
}

void test_zero_radio_mac_derivation_is_deterministic_and_per_board() {
  uint8_t a1[6], a2[6], b[6];
  TEST_ASSERT_TRUE(fry::macForKeyMint(fry::MacRead::ZeroFromRadio, fry::KeyModel::DeviceKeeps, kZero, kIdA, a1));
  TEST_ASSERT_TRUE(fry::macForKeyMint(fry::MacRead::ZeroFromRadio, fry::KeyModel::DeviceKeeps, kZero, kIdA, a2));
  TEST_ASSERT_TRUE(fry::macForKeyMint(fry::MacRead::ZeroFromRadio, fry::KeyModel::DeviceKeeps, kZero, kIdB, b));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(a1, a2, 6);
  TEST_ASSERT_TRUE(memcmp(a1, b, 6) != 0);
  TEST_ASSERT_EQUAL_UINT8(0x02, b[0] & 0x03);
}

void test_zero_radio_mac_under_user_supplied_stays_provisional() {
  uint8_t out[6];
  TEST_ASSERT_FALSE(fry::macForKeyMint(fry::MacRead::ZeroFromRadio, fry::KeyModel::UserSupplied, kZero, kIdA, out));
  const uint8_t want[6] = {0x42, 0x04, 0x03, 0x7B, 0xA9, 0x2C};  // same board-id MAC as today's provisional path
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, out, 6);
}

void test_skipped_and_no_radio_are_provisional_in_every_model() {
  uint8_t out[6];
  const fry::KeyModel models[2] = {fry::KeyModel::DeviceKeeps, fry::KeyModel::UserSupplied};
  const fry::MacRead reads[2] = {fry::MacRead::Skipped, fry::MacRead::NoRadio};
  for (int m = 0; m < 2; m++) {
    for (int r = 0; r < 2; r++) {
      TEST_ASSERT_FALSE(fry::macForKeyMint(reads[r], models[m], kZero, kIdA, out));
      TEST_ASSERT_EQUAL_UINT8(0x02, out[0] & 0x03);
    }
  }
}

void test_real_radio_mac_is_copied_and_stable_in_every_model() {
  const uint8_t radio[6] = {0x28, 0xCD, 0xC1, 0x01, 0x02, 0x03};
  uint8_t out[6];
  TEST_ASSERT_TRUE(fry::macForKeyMint(fry::MacRead::RealFromRadio, fry::KeyModel::DeviceKeeps, radio, kIdA, out));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(radio, out, 6);
  memset(out, 0, sizeof(out));
  TEST_ASSERT_TRUE(fry::macForKeyMint(fry::MacRead::RealFromRadio, fry::KeyModel::UserSupplied, radio, kIdA, out));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(radio, out, 6);
}

void test_hal_zero_branch_routes_through_the_helper_with_the_build_model() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  const size_t z = hal.find("if (fry::macIsZero(mac))");
  TEST_ASSERT_TRUE_MESSAGE(z != std::string::npos, "zero branch present");
  const size_t end = hal.find("memcpy(s_mac, mac, 6);", z);
  TEST_ASSERT_TRUE(end != std::string::npos);
  const std::string branch = hal.substr(z, end - z);
  TEST_ASSERT_TRUE_MESSAGE(branch.find("macForKeyMint(") != std::string::npos, "calls the helper");
  TEST_ASSERT_TRUE_MESSAGE(branch.find("MacRead::ZeroFromRadio") != std::string::npos, "as ZeroFromRadio");
  TEST_ASSERT_TRUE_MESSAGE(branch.find("kBuildKeyModel") != std::string::npos, "with the build key model");
  TEST_ASSERT_TRUE_MESSAGE(branch.find("[mac]") != std::string::npos, "keeps a [mac] log line");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_zero_radio_mac_under_device_keeps_is_stable_board_id_laa);
  RUN_TEST(test_zero_radio_mac_derivation_is_deterministic_and_per_board);
  RUN_TEST(test_zero_radio_mac_under_user_supplied_stays_provisional);
  RUN_TEST(test_skipped_and_no_radio_are_provisional_in_every_model);
  RUN_TEST(test_real_radio_mac_is_copied_and_stable_in_every_model);
  RUN_TEST(test_hal_zero_branch_routes_through_the_helper_with_the_build_model);
  return UNITY_END();
}
