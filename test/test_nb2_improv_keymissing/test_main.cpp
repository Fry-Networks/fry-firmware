// Additive NB-2 Unity suite: ProvErr::KeyRequired maps to Improv Error::NotAuthorized (0x04)
// and pollWifiOutcome() ends State::Provisioning cleanly instead of hanging forever.
// Keeps test/test_improv_serial untouched.
#include <unity.h>

#include <fstream>
#include <sstream>
#include <string>

#include "improv_serial.h"

namespace {

using fry::improv::Error;

void test_prov_err_to_improv_error_maps_key_required_and_wifi_errors(void) {
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Error::NotAuthorized),
                          static_cast<uint8_t>(fry::improv::provErrToImprovError(fry::ProvErr::KeyRequired)));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Error::UnableToConnect),
                          static_cast<uint8_t>(fry::improv::provErrToImprovError(fry::ProvErr::WifiAuth)));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Error::UnableToConnect),
                          static_cast<uint8_t>(fry::improv::provErrToImprovError(fry::ProvErr::NoIp)));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Error::UnableToConnect),
                          static_cast<uint8_t>(fry::improv::provErrToImprovError(fry::ProvErr::BadSsid)));
  // Non-Wi-Fi / post-join API errors must not break an active Wi-Fi wait.
  const fry::ProvErr keepWaiting[] = {fry::ProvErr::None, fry::ProvErr::ApiFail, fry::ProvErr::Reg401,
                                      fry::ProvErr::Reg403, fry::ProvErr::Reg409, fry::ProvErr::Unreachable};
  for (fry::ProvErr e : keepWaiting) {
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Error::None),
                            static_cast<uint8_t>(fry::improv::provErrToImprovError(e)));
  }
}

void test_improv_glue_poll_wifi_outcome_uses_prov_err_mapping(void) {
  const char* prefixes[] = {"", "./", "../", "../../", "../../../"};
  std::string src;
  for (const char* pre : prefixes) {
    std::ifstream f((std::string(pre) + "src/core/improv_serial_glue.cpp").c_str(),
                    std::ios::in | std::ios::binary);
    if (f) {
      std::ostringstream ss;
      ss << f.rdbuf();
      src = ss.str();
      break;
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(!src.empty(), "cannot read src/core/improv_serial_glue.cpp");
  const size_t fn = src.find("void pollWifiOutcome()");
  TEST_ASSERT_TRUE_MESSAGE(fn != std::string::npos, "pollWifiOutcome missing");
  const size_t call = src.find("fry::improv::provErrToImprovError(fry_provisioning::lastError())", fn);
  const size_t sendErr = src.find("sendError(impErr);", call);
  const size_t sendRdy = src.find("sendState(State::Ready);", sendErr);
  TEST_ASSERT_TRUE_MESSAGE(call != std::string::npos && sendErr != std::string::npos && sendRdy != std::string::npos,
                           "pollWifiOutcome must map KeyRequired via provErrToImprovError and emit Error + Ready");
}

}  // namespace

void setUp(void) {}
void tearDown(void) {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_prov_err_to_improv_error_maps_key_required_and_wifi_errors);
  RUN_TEST(test_improv_glue_poll_wifi_outcome_uses_prov_err_mapping);
  return UNITY_END();
}
