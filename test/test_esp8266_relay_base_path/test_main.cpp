// Track 2 (R2) regression tests: ESP8266 relay_link.cpp api_base URL base-path preservation.
// Covers pure C++ helper (lib/fry_core/relay_url.{h,cpp}) parsing, normalization, validation,
// and strict buffer overflow guards, plus source wiring invariants in src/esp8266/relay_link.cpp.
#include <unity.h>

#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "relay_url.h"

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
  const std::string tail = "test/test_esp8266_relay_base_path/test_main.cpp";
  std::vector<std::string> prefixes;
  if (self.size() >= tail.size() &&
      self.compare(self.size() - tail.size(), tail.size(), tail) == 0) {
    prefixes.push_back(self.substr(0, self.size() - tail.size()));
  }
  const char* ups[] = {"", "../", "../../", "../../../", "../../../../"};
  for (const char* u : ups) prefixes.push_back(u);
  for (const std::string& p : prefixes) {
    if (readFile(p + rel, out)) return true;
  }
  return false;
}

int dramLiteralPrints(const std::string& src) {
  const char* calls[] = {"Serial.printf(", "Serial.println(", "Serial.print("};
  int n = 0;
  for (const char* call : calls) {
    const std::string needle = call;
    for (size_t pos = src.find(needle); pos != std::string::npos;
         pos = src.find(needle, pos + needle.size())) {
      size_t i = pos + needle.size();
      while (i < src.size() &&
             (src[i] == ' ' || src[i] == '\t' || src[i] == '\n' || src[i] == '\r')) {
        i++;
      }
      if (i < src.size() && src[i] == '"') n++;
    }
  }
  return n;
}

void test_fry_farm_base_path_preserved() {
  char host[64];
  char basePath[64];
  char wsPath[128];
  uint16_t port = 0;

  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://fry.farm/fry-wg1", host, sizeof(host), port,
                                          basePath, sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("fry.farm", host);
  TEST_ASSERT_EQUAL_UINT16(443, port);
  TEST_ASSERT_EQUAL_STRING("/fry-wg1", basePath);

  TEST_ASSERT_TRUE(fry::formatRelayWsPath(basePath, "FEM-TEST1234", wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("/fry-wg1/relay/v1/ws/FEM-TEST1234", wsPath);

  TEST_ASSERT_TRUE(fry::buildRelayEndpoint("https://fry.farm/fry-wg1", "FEM-TEST1234", host,
                                           sizeof(host), port, wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("fry.farm", host);
  TEST_ASSERT_EQUAL_UINT16(443, port);
  TEST_ASSERT_EQUAL_STRING("/fry-wg1/relay/v1/ws/FEM-TEST1234", wsPath);
}

void test_trailing_slashes_normalized_without_double_slash() {
  char host[64];
  char basePath[64];
  char wsPath[128];
  uint16_t port = 0;

  // Single trailing slash
  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://fry.farm/fry-wg1/", host, sizeof(host), port,
                                          basePath, sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("fry.farm", host);
  TEST_ASSERT_EQUAL_UINT16(443, port);
  TEST_ASSERT_EQUAL_STRING("/fry-wg1", basePath);
  TEST_ASSERT_TRUE(fry::formatRelayWsPath(basePath, "FEM-KEY", wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("/fry-wg1/relay/v1/ws/FEM-KEY", wsPath);

  // Multiple trailing slashes
  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://fry.farm/fry-wg1///", host, sizeof(host), port,
                                          basePath, sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("fry.farm", host);
  TEST_ASSERT_EQUAL_UINT16(443, port);
  TEST_ASSERT_EQUAL_STRING("/fry-wg1", basePath);
  TEST_ASSERT_TRUE(fry::formatRelayWsPath(basePath, "FEM-KEY", wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("/fry-wg1/relay/v1/ws/FEM-KEY", wsPath);

  // Nested path segments with trailing slashes
  TEST_ASSERT_TRUE(fry::buildRelayEndpoint("https://fry.farm/a/b/c///", "FEM-KEY", host,
                                           sizeof(host), port, wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("fry.farm", host);
  TEST_ASSERT_EQUAL_UINT16(443, port);
  TEST_ASSERT_EQUAL_STRING("/a/b/c/relay/v1/ws/FEM-KEY", wsPath);

  // formatRelayWsPath also strips trailing slashes on basePath directly
  TEST_ASSERT_TRUE(fry::formatRelayWsPath("/fry-wg1///", "FEM-KEY", wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("/fry-wg1/relay/v1/ws/FEM-KEY", wsPath);
  TEST_ASSERT_TRUE(fry::formatRelayWsPath("///", "FEM-KEY", wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("/relay/v1/ws/FEM-KEY", wsPath);
}

void test_default_root_url_with_and_without_trailing_slashes() {
  char host[64];
  char basePath[64];
  char wsPath[128];
  uint16_t port = 0;

  const char* roots[] = {
      "https://hardwareapi.frynetworks.com",
      "https://hardwareapi.frynetworks.com/",
      "https://hardwareapi.frynetworks.com///",
  };
  for (const char* url : roots) {
    TEST_ASSERT_TRUE(fry::parseRelayApiBase(url, host, sizeof(host), port, basePath,
                                            sizeof(basePath)));
    TEST_ASSERT_EQUAL_STRING("hardwareapi.frynetworks.com", host);
    TEST_ASSERT_EQUAL_UINT16(443, port);
    TEST_ASSERT_EQUAL_STRING("", basePath);
    TEST_ASSERT_TRUE(fry::formatRelayWsPath(basePath, "FEM-ROOT", wsPath, sizeof(wsPath)));
    TEST_ASSERT_EQUAL_STRING("/relay/v1/ws/FEM-ROOT", wsPath);
  }
}

void test_custom_port_and_scheme_variants() {
  char host[64];
  char basePath[64];
  char wsPath[128];
  uint16_t port = 0;

  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://example.test:8443/prefix", host, sizeof(host),
                                          port, basePath, sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("example.test", host);
  TEST_ASSERT_EQUAL_UINT16(8443, port);
  TEST_ASSERT_EQUAL_STRING("/prefix", basePath);
  TEST_ASSERT_TRUE(fry::formatRelayWsPath(basePath, "FEM-PORT", wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("/prefix/relay/v1/ws/FEM-PORT", wsPath);

  TEST_ASSERT_TRUE(fry::buildRelayEndpoint("https://example.test:8443", "FEM-PORT", host,
                                           sizeof(host), port, wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("example.test", host);
  TEST_ASSERT_EQUAL_UINT16(8443, port);
  TEST_ASSERT_EQUAL_STRING("/relay/v1/ws/FEM-PORT", wsPath);

  // Case-insensitive https and wss schemes
  TEST_ASSERT_TRUE(fry::buildRelayEndpoint("HTTPS://Fry.Farm/fry-wg1/", "FEM-CASE", host,
                                           sizeof(host), port, wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("Fry.Farm", host);
  TEST_ASSERT_EQUAL_UINT16(443, port);
  TEST_ASSERT_EQUAL_STRING("/fry-wg1/relay/v1/ws/FEM-CASE", wsPath);

  TEST_ASSERT_TRUE(fry::buildRelayEndpoint("wss://fry.farm:9443/fry-wg1", "FEM-WSS", host,
                                           sizeof(host), port, wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("fry.farm", host);
  TEST_ASSERT_EQUAL_UINT16(9443, port);
  TEST_ASSERT_EQUAL_STRING("/fry-wg1/relay/v1/ws/FEM-WSS", wsPath);
}

void test_query_and_fragment_stripped() {
  char host[64];
  char basePath[64];
  char wsPath[128];
  uint16_t port = 0;

  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://fry.farm/fry-wg1?foo=1#bar", host, sizeof(host),
                                          port, basePath, sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("fry.farm", host);
  TEST_ASSERT_EQUAL_UINT16(443, port);
  TEST_ASSERT_EQUAL_STRING("/fry-wg1", basePath);
  TEST_ASSERT_TRUE(fry::formatRelayWsPath(basePath, "FEM-Q", wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("/fry-wg1/relay/v1/ws/FEM-Q", wsPath);

  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://fry.farm/fry-wg1/?foo=1#bar", host, sizeof(host),
                                          port, basePath, sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("/fry-wg1", basePath);

  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://fry.farm/fry-wg1#frag", host, sizeof(host), port,
                                          basePath, sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("/fry-wg1", basePath);

  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://fry.farm?foo=1#bar", host, sizeof(host), port,
                                          basePath, sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("fry.farm", host);
  TEST_ASSERT_EQUAL_UINT16(443, port);
  TEST_ASSERT_EQUAL_STRING("", basePath);

  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://fry.farm:8443?foo=1", host, sizeof(host), port,
                                          basePath, sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("fry.farm", host);
  TEST_ASSERT_EQUAL_UINT16(8443, port);
  TEST_ASSERT_EQUAL_STRING("", basePath);

  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://fry.farm:8443#bar", host, sizeof(host), port,
                                          basePath, sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("fry.farm", host);
  TEST_ASSERT_EQUAL_UINT16(8443, port);
  TEST_ASSERT_EQUAL_STRING("", basePath);
}

void test_empty_and_malformed_urls_rejected() {
  char host[64];
  char basePath[64];
  uint16_t port = 999;

  const char* badUrls[] = {
      nullptr,
      "",
      "   ",
      "http://fry.farm/fry-wg1",
      "ws://fry.farm/fry-wg1",
      "ftp://fry.farm/fry-wg1",
      "fry.farm/fry-wg1",
      "://fry.farm/fry-wg1",
      "https://",
      "https:///fry-wg1",
      "https://:443/fry-wg1",
      "https://fry.farm:",
      "https://fry.farm:/fry-wg1",
      "https://fry.farm:0/fry-wg1",
      "https://fry.farm:65536/fry-wg1",
      "https://fry.farm:999999999999/fry-wg1",
      "https://fry.farm:abc/fry-wg1",
      "https://fry.farm:-443/fry-wg1",
      "https://fry.farm:+443/fry-wg1",
      "https://fry.farm:443:443/fry-wg1",
      "https://user:pass@fry.farm/fry-wg1",
      "https://user@fry.farm/fry-wg1",
      "https://.fry.farm/fry-wg1",
      "https://fry.farm./fry-wg1",
      "https://fry..farm/fry-wg1",
      "https://fry farm/fry-wg1",
      "https://fry.farm/fry wg1",
      "https://fry.farm/fry-wg1\r\nHost: evil",
      "https://fry.farm/fry\\wg1",
      " https://fry.farm/fry-wg1",
      // Leading/internal empty segments and dot-segment path traversal
      "https://fry.farm//fry-wg1",
      "https://fry.farm/a//b",
      "https://fry.farm/.",
      "https://fry.farm/..",
      "https://fry.farm/fry-wg1/.",
      "https://fry.farm/fry-wg1/..",
      "https://fry.farm/fry-wg1/../other",
      "https://fry.farm/fry-wg1/./",
      // Control chars / whitespace / non-ASCII in discarded ?query or #fragment tail
      "https://fry.farm/fry-wg1?foo=1\r\nX-Inject: 1",
      "https://fry.farm/fry-wg1?foo=1\nbar",
      "https://fry.farm/fry-wg1#frag\r\n",
      "https://fry.farm?foo=bar baz",
      "https://fry.farm?foo=\x7f",
  };

  for (const char* bad : badUrls) {
    host[0] = 'X';
    basePath[0] = 'Y';
    port = 1234;
    TEST_ASSERT_FALSE_MESSAGE(
        fry::parseRelayApiBase(bad, host, sizeof(host), port, basePath, sizeof(basePath)),
        bad ? bad : "<nullptr>");
    TEST_ASSERT_EQUAL_STRING("", host);
    TEST_ASSERT_EQUAL_STRING("", basePath);
    TEST_ASSERT_EQUAL_UINT16(0, port);
  }

  // formatRelayWsPath input validation
  char wsPath[64];
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("", nullptr, wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("", "", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("", "bad/key", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("", "bad?key", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("", "bad#key", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("", "bad key", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("", "bad\r\nkey", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("no-leading-slash", "FEM-1", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/bad path", "FEM-1", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/bad?q", "FEM-1", wsPath, sizeof(wsPath)));
  // Dot-segments and empty segments in basePath, plus "."/".." minerKey
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("//fry-wg1", "FEM-1", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/a//b", "FEM-1", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/.", "FEM-1", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/..", "FEM-1", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/fry-wg1/.", "FEM-1", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/fry-wg1/..", "FEM-1", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/fry-wg1", ".", wsPath, sizeof(wsPath)));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/fry-wg1", "..", wsPath, sizeof(wsPath)));
  // Positive control: dots inside non-dot segments remain allowed
  TEST_ASSERT_TRUE(fry::formatRelayWsPath("/v1.2/fry-wg1", "FEM.123", wsPath, sizeof(wsPath)));
  TEST_ASSERT_EQUAL_STRING("/v1.2/fry-wg1/relay/v1/ws/FEM.123", wsPath);
}

void test_format_ws_path_supports_inplace_aliasing() {
  char buf[64];

  std::strcpy(buf, "/fry-wg1");
  TEST_ASSERT_TRUE(fry::formatRelayWsPath(buf, "FEM-ALIAS", buf, sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING("/fry-wg1/relay/v1/ws/FEM-ALIAS", buf);

  std::strcpy(buf, "/fry-wg1///");
  TEST_ASSERT_TRUE(fry::formatRelayWsPath(buf, "FEM-ALIAS", buf, sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING("/fry-wg1/relay/v1/ws/FEM-ALIAS", buf);

  std::strcpy(buf, "///");
  TEST_ASSERT_TRUE(fry::formatRelayWsPath(buf, "FEM-ALIAS", buf, sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING("/relay/v1/ws/FEM-ALIAS", buf);

  // Overflow during in-place aliasing fails cleanly and clears buffer
  char small[20];
  std::strcpy(small, "/fry-wg1");
  TEST_ASSERT_FALSE(fry::formatRelayWsPath(small, "FEM-ALIAS", small, sizeof(small)));
  TEST_ASSERT_EQUAL_STRING("", small);

  // Invalid basePath during in-place aliasing fails cleanly and clears buffer
  std::strcpy(buf, "/fry-wg1/..");
  TEST_ASSERT_FALSE(fry::formatRelayWsPath(buf, "FEM-ALIAS", buf, sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING("", buf);
}

void test_strict_buffer_overflow_guards() {
  char host[64];
  char basePath[64];
  char wsPath[64];
  uint16_t port = 0;

  // Null / zero-capacity outputs
  TEST_ASSERT_FALSE(fry::parseRelayApiBase("https://fry.farm/fry-wg1", nullptr, 64, port, basePath,
                                           sizeof(basePath)));
  TEST_ASSERT_FALSE(fry::parseRelayApiBase("https://fry.farm/fry-wg1", host, 0, port, basePath,
                                           sizeof(basePath)));
  TEST_ASSERT_FALSE(
      fry::parseRelayApiBase("https://fry.farm/fry-wg1", host, sizeof(host), port, nullptr, 64));
  TEST_ASSERT_FALSE(
      fry::parseRelayApiBase("https://fry.farm/fry-wg1", host, sizeof(host), port, basePath, 0));

  // Host buffer 1 byte too small (8 chars "fry.farm" needs 9 bytes with NUL)
  std::memset(host, 'A', sizeof(host));
  std::memset(basePath, 'B', sizeof(basePath));
  port = 777;
  TEST_ASSERT_FALSE(fry::parseRelayApiBase("https://fry.farm/fry-wg1", host, 8, port, basePath,
                                           sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("", host);
  TEST_ASSERT_EQUAL_STRING("", basePath);
  TEST_ASSERT_EQUAL_UINT16(0, port);

  // Exact host fit (9 bytes) succeeds
  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://fry.farm/fry-wg1", host, 9, port, basePath,
                                          sizeof(basePath)));
  TEST_ASSERT_EQUAL_STRING("fry.farm", host);
  TEST_ASSERT_EQUAL_STRING("/fry-wg1", basePath);
  TEST_ASSERT_EQUAL_UINT16(443, port);

  // basePath buffer 1 byte too small (8 chars "/fry-wg1" needs 9 bytes with NUL)
  port = 777;
  TEST_ASSERT_FALSE(fry::parseRelayApiBase("https://fry.farm/fry-wg1", host, sizeof(host), port,
                                           basePath, 8));
  TEST_ASSERT_EQUAL_STRING("", host);
  TEST_ASSERT_EQUAL_STRING("", basePath);
  TEST_ASSERT_EQUAL_UINT16(0, port);

  // Exact basePath fit (9 bytes) succeeds
  TEST_ASSERT_TRUE(fry::parseRelayApiBase("https://fry.farm/fry-wg1", host, sizeof(host), port,
                                          basePath, 9));
  TEST_ASSERT_EQUAL_STRING("/fry-wg1", basePath);

  // formatRelayWsPath overflow guards
  const char* expected = "/fry-wg1/relay/v1/ws/FEM-1234";
  const size_t need = std::strlen(expected);
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/fry-wg1", "FEM-1234", nullptr, 64));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/fry-wg1", "FEM-1234", wsPath, 0));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/fry-wg1", "FEM-1234", wsPath, 1));
  std::memset(wsPath, 'Z', sizeof(wsPath));
  TEST_ASSERT_FALSE(fry::formatRelayWsPath("/fry-wg1", "FEM-1234", wsPath, need));
  TEST_ASSERT_EQUAL_STRING("", wsPath);
  TEST_ASSERT_TRUE(fry::formatRelayWsPath("/fry-wg1", "FEM-1234", wsPath, need + 1));
  TEST_ASSERT_EQUAL_STRING(expected, wsPath);

  // buildRelayEndpoint overflow guard on wsPathOut
  TEST_ASSERT_FALSE(fry::buildRelayEndpoint("https://fry.farm/fry-wg1", "FEM-1234", host,
                                            sizeof(host), port, wsPath, need));
  TEST_ASSERT_EQUAL_STRING("", wsPath);
  TEST_ASSERT_TRUE(fry::buildRelayEndpoint("https://fry.farm/fry-wg1", "FEM-1234", host,
                                           sizeof(host), port, wsPath, need + 1));
  TEST_ASSERT_EQUAL_STRING(expected, wsPath);
}

void test_relay_url_helper_is_pure_cpp_without_arduino_or_static_ram_buffers() {
  std::string hdr;
  std::string src;
  TEST_ASSERT_TRUE_MESSAGE(loadSource("lib/fry_core/relay_url.h", hdr),
                           "cannot read lib/fry_core/relay_url.h");
  TEST_ASSERT_TRUE_MESSAGE(loadSource("lib/fry_core/relay_url.cpp", src),
                           "cannot read lib/fry_core/relay_url.cpp");
  TEST_ASSERT_TRUE_MESSAGE(hdr.find("#include <Arduino.h>") == std::string::npos &&
                               hdr.find("#include \"Arduino.h\"") == std::string::npos,
                           "relay_url.h must not include Arduino.h");
  TEST_ASSERT_TRUE_MESSAGE(src.find("#include <Arduino.h>") == std::string::npos &&
                               src.find("#include \"Arduino.h\"") == std::string::npos,
                           "relay_url.cpp must not include Arduino.h");
}

void test_relay_link_wires_relay_url_helper_and_preserves_invariants() {
  std::string rl;
  TEST_ASSERT_TRUE_MESSAGE(loadSource("src/esp8266/relay_link.cpp", rl),
                           "cannot read src/esp8266/relay_link.cpp");

  // Must include and call the pure C++ helper
  TEST_ASSERT_TRUE_MESSAGE(rl.find("#include \"relay_url.h\"") != std::string::npos,
                           "relay_link.cpp must include relay_url.h");
  TEST_ASSERT_TRUE_MESSAGE(rl.find("fry::parseRelayApiBase(") != std::string::npos,
                           "relay_link.cpp must parse apiBase via fry::parseRelayApiBase()");
  TEST_ASSERT_TRUE_MESSAGE(rl.find("fry::formatRelayWsPath(") != std::string::npos,
                           "relay_link.cpp must build WS upgrade path via fry::formatRelayWsPath()");

  // Must NOT hardcode bare GET /relay/v1/ws/ dropping the api_base path prefix
  TEST_ASSERT_TRUE_MESSAGE(rl.find("req += F(\"GET \" FRY_RELAY_PATH);") == std::string::npos,
                           "relay_link.cpp must not bypass basePath with bare GET FRY_RELAY_PATH");

  // begin() log must normalize apiBase instead of concatenating raw getApiBase() + FRY_RELAY_PATH
  const size_t beginPos = rl.find("void begin() {");
  TEST_ASSERT_TRUE(beginPos != std::string::npos);
  const std::string beginBody = rl.substr(beginPos, rl.find("\n}\n", beginPos) - beginPos);
  TEST_ASSERT_TRUE_MESSAGE(beginBody.find("fry::parseRelayApiBase(") != std::string::npos,
                           "begin() must normalize apiBase via fry::parseRelayApiBase() for log");
  TEST_ASSERT_TRUE_MESSAGE(
      beginBody.find("PSTR(\"relay: link armed (%s\" FRY_RELAY_PATH") == std::string::npos,
      "begin() must not concatenate raw apiBase with FRY_RELAY_PATH (causes double slash)");

  // Preserve BearSSL stack isolation attributes and R7 polite WS Close
  TEST_ASSERT_TRUE_MESSAGE(
      rl.find("__attribute__((noinline)) bool openTlsConnection(") != std::string::npos,
      "openTlsConnection must stay noinline for BearSSL stack budget");
  TEST_ASSERT_TRUE_MESSAGE(
      rl.find("__attribute__((noinline)) bool performWsUpgrade(") != std::string::npos,
      "performWsUpgrade must stay noinline for BearSSL stack budget");
  TEST_ASSERT_TRUE_MESSAGE(rl.find("__attribute__((noinline)) void openLink()") != std::string::npos,
                           "openLink must stay noinline for BearSSL stack budget");
  TEST_ASSERT_TRUE_MESSAGE(
      rl.find("__attribute__((noinline)) void closeGracefully()") != std::string::npos,
      "closeGracefully must stay noinline");

  // OOM guard on upgrade request String construction
  TEST_ASSERT_TRUE_MESSAGE(rl.find("if (reqLen == 0)") != std::string::npos,
                           "performWsUpgrade must reject empty/OOM request buffer before tls.write");

  // Keep Serial log strings in flash (zero DRAM literal prints)
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, dramLiteralPrints(rl),
                                "relay_link.cpp must keep all Serial log strings in flash");
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_fry_farm_base_path_preserved);
  RUN_TEST(test_trailing_slashes_normalized_without_double_slash);
  RUN_TEST(test_default_root_url_with_and_without_trailing_slashes);
  RUN_TEST(test_custom_port_and_scheme_variants);
  RUN_TEST(test_query_and_fragment_stripped);
  RUN_TEST(test_empty_and_malformed_urls_rejected);
  RUN_TEST(test_format_ws_path_supports_inplace_aliasing);
  RUN_TEST(test_strict_buffer_overflow_guards);
  RUN_TEST(test_relay_url_helper_is_pure_cpp_without_arduino_or_static_ram_buffers);
  RUN_TEST(test_relay_link_wires_relay_url_helper_and_preserves_invariants);
  return UNITY_END();
}
