// Additive Unity suite for src/ui/ui_fb_dump.h companion nits (runs automatically under native_ui):
// 1. Dynamic FRY_FIRMWARE_VERSION instead of hardcoded "0.4.33" in buildSyntheticBle0A & renderV2Touch.
// 2. T_WIFI_PASS passes detail=2 (WifiAuth -> FixTarget::Pass -> V2Screen::WifiPass) instead of detail=3 (NoIp).
#include <string.h>
#include <unity.h>

#include <fstream>
#include <sstream>
#include <string>

#define FRY_FIRMWARE_VERSION "0.4.34"

#include "../../lib/fry_ui/mem_canvas.h"
#include "../../src/ui/ui_fb_dump.h"

namespace {

bool loadUiFbDumpSource(std::string& out) {
  const char* prefixes[] = {"", "./", "../", "../../", "../../../"};
  for (const char* pre : prefixes) {
    std::ifstream f((std::string(pre) + "src/ui/ui_fb_dump.h").c_str(), std::ios::in | std::ios::binary);
    if (f) {
      std::ostringstream ss;
      ss << f.rdbuf();
      out = ss.str();
      return true;
    }
  }
  return false;
}

void test_synthetic_ble0a_uses_dynamic_firmware_version() {
  fry::ui::Ble0AStatus st;
  TEST_ASSERT_TRUE(fry_ui_fb::buildSyntheticBle0A("live", st));
  TEST_ASSERT_EQUAL_STRING(FRY_FIRMWARE_VERSION, st.fw);

  std::string src;
  TEST_ASSERT_TRUE_MESSAGE(loadUiFbDumpSource(src), "cannot read src/ui/ui_fb_dump.h");
  TEST_ASSERT_TRUE_MESSAGE(src.find("strncpy(out.fw, FRY_FIRMWARE_VERSION") != std::string::npos,
                           "buildSyntheticBle0A must use FRY_FIRMWARE_VERSION dynamically");
  TEST_ASSERT_TRUE_MESSAGE(src.find("strncpy(status.status.fwVersion, FRY_FIRMWARE_VERSION") != std::string::npos,
                           "renderV2Touch must use FRY_FIRMWARE_VERSION dynamically");
  TEST_ASSERT_TRUE_MESSAGE(src.find("\"0.4.33\"") == std::string::npos,
                           "hardcoded 0.4.33 string must not remain in src/ui/ui_fb_dump.h");
}

void test_wifi_pass_uses_detail_2_wifiauth_and_renders_password_screen() {
  fry::disp::MemCanvas canvas(320, 240, false);
  TEST_ASSERT_TRUE(fry_ui_fb::renderV2Touch(canvas, "wifi_pass"));
  TEST_ASSERT_TRUE_MESSAGE(canvas.hasText("Wi-Fi password"),
                           "renderV2Touch(wifi_pass) must render V2Screen::WifiPass (detail=2 WifiAuth)");

  std::string src;
  TEST_ASSERT_TRUE_MESSAGE(loadUiFbDumpSource(src), "cannot read src/ui/ui_fb_dump.h");
  const size_t pos = src.find("case T_WIFI_PASS:");
  TEST_ASSERT_TRUE_MESSAGE(pos != std::string::npos, "case T_WIFI_PASS missing");
  const size_t nextCase = src.find("case T_CALIBRATE:", pos);
  const std::string block = src.substr(pos, nextCase - pos);
  TEST_ASSERT_TRUE_MESSAGE(block.find("setConnectError(fry::ui::ConnectStage::Wifi, 2, false)") != std::string::npos,
                           "T_WIFI_PASS must pass detail=2 (WifiAuth -> FixTarget::Pass)");
}

}  // namespace

void setUp(void) {}
void tearDown(void) {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_synthetic_ble0a_uses_dynamic_firmware_version);
  RUN_TEST(test_wifi_pass_uses_detail_2_wifiauth_and_renders_password_screen);
  return UNITY_END();
}
