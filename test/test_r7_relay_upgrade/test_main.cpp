// R7 firmware regression tests: WebSocket upgrade header parsing over CDN/proxy edges
// with long headers (> 127 B), RFC 6455 header validation, truncated/EOF responses,
// OTA pause-before-hold ordering, and ESP32 dest_filter wiring.
#include <unity.h>

#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ws_frame.h"

namespace {

using R = fry::WsUpgradeResponse::Result;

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
  const std::string tail = "test/test_r7_relay_upgrade/test_main.cpp";
  std::vector<std::string> prefixes;
  if (self.size() >= tail.size() && self.compare(self.size() - tail.size(), tail.size(), tail) == 0) {
    prefixes.push_back(self.substr(0, self.size() - tail.size()));
  }
  const char* ups[] = {"", "../", "../../", "../../../", "../../../../"};
  for (const char* u : ups) prefixes.push_back(u);
  for (const std::string& p : prefixes) {
    if (readFile(p + rel, out)) return true;
  }
  return false;
}

void test_upgrade_accepts_bunnycdn_headers_with_long_header_line() {
  char acc[40];
  TEST_ASSERT_TRUE(fry::wsAcceptFor("dGhlIHNhbXBsZSBub25jZQ==", acc, sizeof(acc)));
  TEST_ASSERT_EQUAL_STRING("s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", acc);

  // Simulate a BunnyCDN 101 Switching Protocols response where one header line is 190 bytes
  // (longer than the old 128-byte line buffer in relay_link.cpp) BEFORE Sec-WebSocket-Accept.
  const char* resp =
      "HTTP/1.1 101 Switching Protocols\r\n"
      "Upgrade: websocket\r\n"
      "Connection: Upgrade\r\n"
      "Server: BunnyCDN-MSP1-1084\r\n"
      "CDN-PullZone: 5428566\r\n"
      "Content-Security-Policy: default-src 'none'; frame-ancestors 'none'; base-uri 'none'; "
      "form-action 'none'; connect-src https://hardwareapi.frynetworks.com wss://hardwareapi.frynetworks.com\r\n"
      "Sec-WebSocket-Protocol: fry-relay.1\r\n"
      "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"
      "\r\n";

  fry::WsUpgradeResponse parser(acc);
  R res = parser.feedBytes(reinterpret_cast<const uint8_t*>(resp), strlen(resp));
  TEST_ASSERT_EQUAL(R::Ok, res);
  TEST_ASSERT_EQUAL_INT(101, parser.status());
}

void test_upgrade_streaming_small_chunks_with_long_header() {
  char acc[40];
  TEST_ASSERT_TRUE(fry::wsAcceptFor("dGhlIHNhbXBsZSBub25jZQ==", acc, sizeof(acc)));

  const char* resp =
      "HTTP/1.1 101 Switching Protocols\r\n"
      "Upgrade: WebSocket\r\n"
      "Connection: keep-alive, Upgrade\r\n"
      "Sec-WebSocket-Protocol: fry-relay.1\r\n"
      "X-Long-Header: AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
      "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB\r\n"
      "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"
      "\r\n";

  fry::WsUpgradeResponse parser(acc);
  const size_t total = strlen(resp);
  R res = R::NeedMore;
  for (size_t off = 0; off < total && res == R::NeedMore; off += 13) {
    size_t chunk = (total - off < 13) ? (total - off) : 13;
    res = parser.feedBytes(reinterpret_cast<const uint8_t*>(resp + off), chunk);
  }
  TEST_ASSERT_EQUAL(R::Ok, res);
}

void test_upgrade_eof_mid_headers_never_looks_like_end_of_headers() {
  char acc[40];
  TEST_ASSERT_TRUE(fry::wsAcceptFor("dGhlIHNhbXBsZSBub25jZQ==", acc, sizeof(acc)));

  const char* partial =
      "HTTP/1.1 101 Switching Protocols\r\n"
      "Upgrade: websocket\r\n"
      "Connection: Upgrade\r\n"
      "Sec-WebSocket-Protocol: fry-relay.1\r\n"
      "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n";

  fry::WsUpgradeResponse parser(acc);
  R res = parser.feedBytes(reinterpret_cast<const uint8_t*>(partial), strlen(partial));
  TEST_ASSERT_EQUAL(R::NeedMore, res);
  // Feeding 0 bytes (EOF) must stay NeedMore, never flip to Ok or Refused.
  TEST_ASSERT_EQUAL(R::NeedMore, parser.feedBytes(nullptr, 0));
}

void test_upgrade_403_refusal_parses_cleanly() {
  char acc[40];
  TEST_ASSERT_TRUE(fry::wsAcceptFor("dGhlIHNhbXBsZSBub25jZQ==", acc, sizeof(acc)));

  const char* resp =
      "HTTP/1.1 403 Forbidden\r\n"
      "Server: BunnyCDN-MSP1-1084\r\n"
      "Content-Length: 0\r\n"
      "\r\n";

  fry::WsUpgradeResponse parser(acc);
  TEST_ASSERT_EQUAL(R::Refused,
                    parser.feedBytes(reinterpret_cast<const uint8_t*>(resp), strlen(resp)));
  TEST_ASSERT_EQUAL_INT(403, parser.status());
}

void test_upgrade_rejects_embedded_nul_byte() {
  char acc[40];
  TEST_ASSERT_TRUE(fry::wsAcceptFor("dGhlIHNhbXBsZSBub25jZQ==", acc, sizeof(acc)));
  const uint8_t bad[] = {'H', 'T', 'T', 'P', '/', '1', '.', '1', ' ', '1', '0', '1',
                         0x00, '\r', '\n', '\r', '\n'};
  fry::WsUpgradeResponse parser(acc);
  TEST_ASSERT_EQUAL(R::Malformed, parser.feedBytes(bad, sizeof(bad)));
  // Latched: subsequent calls must still return Malformed without mutating state.
  const char* good =
      "HTTP/1.1 101 OK\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
      "Sec-WebSocket-Protocol: fry-relay.1\r\n"
      "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n";
  TEST_ASSERT_EQUAL(R::Malformed,
                    parser.feedBytes(reinterpret_cast<const uint8_t*>(good), strlen(good)));
}

void test_upgrade_rejects_negative_and_non_3digit_status_smuggling() {
  char acc[40];
  TEST_ASSERT_TRUE(fry::wsAcceptFor("dGhlIHNhbXBsZSBub25jZQ==", acc, sizeof(acc)));
  const char* neg =
      "HTTP/1.1 -1 Smuggled\r\n"
      "HTTP/1.1 101 Switching Protocols\r\n"
      "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Protocol: fry-relay.1\r\n"
      "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n";
  {
    fry::WsUpgradeResponse parser(acc);
    TEST_ASSERT_EQUAL(R::Malformed,
                      parser.feedBytes(reinterpret_cast<const uint8_t*>(neg), strlen(neg)));
  }
  const char* huge = "HTTP/1.1 999 Invalid\r\n\r\n";
  {
    fry::WsUpgradeResponse parser(acc);
    TEST_ASSERT_EQUAL(R::Malformed,
                      parser.feedBytes(reinterpret_cast<const uint8_t*>(huge), strlen(huge)));
  }
  const char* alpha = "HTTP/1.1 101X Bad\r\n\r\n";
  {
    fry::WsUpgradeResponse parser(acc);
    TEST_ASSERT_EQUAL(R::Malformed,
                      parser.feedBytes(reinterpret_cast<const uint8_t*>(alpha), strlen(alpha)));
  }
}

void test_upgrade_rejects_duplicate_accept_header() {
  char acc[40];
  TEST_ASSERT_TRUE(fry::wsAcceptFor("dGhlIHNhbXBsZSBub25jZQ==", acc, sizeof(acc)));
  const char* dup =
      "HTTP/1.1 101 Switching Protocols\r\n"
      "Upgrade: websocket\r\n"
      "Connection: Upgrade\r\n"
      "Sec-WebSocket-Protocol: fry-relay.1\r\n"
      "Sec-WebSocket-Accept: AAAAAAAAAAAAAAAAAAAAAAAAAAA=\r\n"
      "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"
      "\r\n";
  fry::WsUpgradeResponse parser(acc);
  TEST_ASSERT_EQUAL(R::Malformed,
                    parser.feedBytes(reinterpret_cast<const uint8_t*>(dup), strlen(dup)));
}

void test_upgrade_rejects_oversized_status_line_and_oversized_accept_bypass() {
  char acc[40];
  TEST_ASSERT_TRUE(fry::wsAcceptFor("dGhlIHNhbXBsZSBub25jZQ==", acc, sizeof(acc)));
  // Oversized status line (> 127 bytes) must be Malformed
  const char* bigStatus =
      "HTTP/1.1 101 Switching Protocols "
      "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
      "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB\r\n"
      "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Protocol: fry-relay.1\r\n"
      "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n";
  {
    fry::WsUpgradeResponse parser(acc);
    TEST_ASSERT_EQUAL(R::Malformed,
                      parser.feedBytes(reinterpret_cast<const uint8_t*>(bigStatus), strlen(bigStatus)));
  }
  // Truncated (> 127B) Sec-WebSocket-Accept line with trailing garbage must NOT match
  const char* bigAccept =
      "HTTP/1.1 101 Switching Protocols\r\n"
      "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Protocol: fry-relay.1\r\n"
      "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=                                          "
      "                                                                    TRAILING\r\n"
      "\r\n";
  {
    fry::WsUpgradeResponse parser(acc);
    TEST_ASSERT_EQUAL(R::Malformed,
                      parser.feedBytes(reinterpret_cast<const uint8_t*>(bigAccept), strlen(bigAccept)));
  }
  // Oversized (> 127B) Sec-WebSocket-Accept followed by a second valid Sec-WebSocket-Accept
  // must STILL be rejected as Malformed (cannot bypass duplicate-Accept tracking via overflow).
  const char* bigAcceptPlusSecond =
      "HTTP/1.1 101 Switching Protocols\r\n"
      "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Protocol: fry-relay.1\r\n"
      "Sec-WebSocket-Accept: AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
      "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB\r\n"
      "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"
      "\r\n";
  {
    fry::WsUpgradeResponse parser(acc);
    TEST_ASSERT_EQUAL(R::Malformed,
                      parser.feedBytes(reinterpret_cast<const uint8_t*>(bigAcceptPlusSecond),
                                       strlen(bigAcceptPlusSecond)));
  }
}

void test_upgrade_validates_rfc6455_required_headers_and_ows() {
  char acc[40];
  TEST_ASSERT_TRUE(fry::wsAcceptFor("dGhlIHNhbXBsZSBub25jZQ==", acc, sizeof(acc)));
  // Missing Upgrade header
  {
    const char* resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Protocol: fry-relay.1\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n";
    fry::WsUpgradeResponse p(acc);
    TEST_ASSERT_EQUAL(R::Malformed, p.feedBytes(reinterpret_cast<const uint8_t*>(resp), strlen(resp)));
  }
  // Missing Connection: Upgrade
  {
    const char* resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Sec-WebSocket-Protocol: fry-relay.1\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n";
    fry::WsUpgradeResponse p(acc);
    TEST_ASSERT_EQUAL(R::Malformed, p.feedBytes(reinterpret_cast<const uint8_t*>(resp), strlen(resp)));
  }
  // Wrong Sec-WebSocket-Protocol
  {
    const char* resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Protocol: other.1\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n";
    fry::WsUpgradeResponse p(acc);
    TEST_ASSERT_EQUAL(R::Malformed, p.feedBytes(reinterpret_cast<const uint8_t*>(resp), strlen(resp)));
  }
  // Missing Sec-WebSocket-Protocol
  {
    const char* resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n";
    fry::WsUpgradeResponse p(acc);
    TEST_ASSERT_EQUAL(R::Malformed, p.feedBytes(reinterpret_cast<const uint8_t*>(resp), strlen(resp)));
  }
  // Trailing OWS on Sec-WebSocket-Accept + multi-token Connection + exact 127-byte line before \r\n
  {
    // "Sec-WebSocket-Accept:" (21) + 78 spaces + 28-byte accept = 127 bytes before \r\n!
    std::string line127 = "Sec-WebSocket-Accept:";
    line127.append(78, ' ');
    line127 += "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=";
    TEST_ASSERT_EQUAL_UINT(127, line127.size());
    std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: WebSocket \t\r\n"
        "Connection: keep-alive, UPGRADE \r\n"
        "Sec-WebSocket-Protocol:  FRY-RELAY.1 \t\r\n" +
        line127 + "\r\n\r\n";
    fry::WsUpgradeResponse p(acc);
    TEST_ASSERT_EQUAL(R::Ok, p.feedBytes(reinterpret_cast<const uint8_t*>(resp.c_str()), resp.size()));
  }
  // Trailing OWS right after accept value
  {
    const char* resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Protocol: fry-relay.1\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=  \t \r\n\r\n";
    fry::WsUpgradeResponse p(acc);
    TEST_ASSERT_EQUAL(R::Ok, p.feedBytes(reinterpret_cast<const uint8_t*>(resp), strlen(resp)));
  }
}

void test_upgrade_latches_ok_and_guards_null_and_huge_rawlen() {
  char acc[40];
  TEST_ASSERT_TRUE(fry::wsAcceptFor("dGhlIHNhbXBsZSBub25jZQ==", acc, sizeof(acc)));
  {
    fry::WsUpgradeResponse parser(acc);
    TEST_ASSERT_EQUAL(R::Malformed, parser.feedLine(nullptr, 1));
  }
  {
    fry::WsUpgradeResponse parser(acc);
    TEST_ASSERT_EQUAL(R::TooLong, parser.feedLine("HTTP/1.1 101 OK", static_cast<size_t>(-1)));
  }
  {
    fry::WsUpgradeResponse parser(acc);
    const char* ok =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Protocol: fry-relay.1\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n";
    TEST_ASSERT_EQUAL(R::Ok, parser.feedBytes(reinterpret_cast<const uint8_t*>(ok), strlen(ok)));
    // Latched Ok even if caller accidentally feeds more bytes afterwards
    const uint8_t trailing[] = {0x82, 0x04, 0x00, 5, 1, 0};
    TEST_ASSERT_EQUAL(R::Ok, parser.feedBytes(trailing, sizeof(trailing)));
  }
}

void test_ota_pauses_relay_before_holdForTimeWait_and_sends_ws_close() {
  std::string ota;
  TEST_ASSERT_TRUE_MESSAGE(loadSource("src/core/ota_client.cpp", ota), "cannot read ota_client.cpp");
  const size_t tickPos = ota.find("void tick() {");
  TEST_ASSERT_TRUE(tickPos != std::string::npos);
  const std::string tickBody = ota.substr(tickPos);
  // Both holdForTimeWait(now) sites in tick() must be preceded by fry_relay::pause()
  const size_t h1 = tickBody.find("if (holdForTimeWait(now)) return;");
  TEST_ASSERT_TRUE(h1 != std::string::npos);
  const size_t p1 = tickBody.rfind("fry_relay::pause();", h1);
  TEST_ASSERT_TRUE_MESSAGE(p1 != std::string::npos && p1 < h1,
                           "first-check holdForTimeWait must be preceded by fry_relay::pause()");
  const size_t h2 = tickBody.find("if (holdForTimeWait(now)) return;", h1 + 1);
  TEST_ASSERT_TRUE(h2 != std::string::npos);
  const size_t p2 = tickBody.rfind("fry_relay::pause();", h2);
  TEST_ASSERT_TRUE_MESSAGE(p2 != std::string::npos && p2 > h1 && p2 < h2,
                           "periodic holdForTimeWait must be preceded by fry_relay::pause()");

  std::string rl;
  TEST_ASSERT_TRUE_MESSAGE(loadSource("src/esp8266/relay_link.cpp", rl), "cannot read relay_link.cpp");
  const size_t pausePos = rl.find("void pause() {");
  TEST_ASSERT_TRUE(pausePos != std::string::npos);
  const std::string pauseBody = rl.substr(pausePos, rl.find("\n}\n", pausePos) - pausePos);
  TEST_ASSERT_TRUE_MESSAGE(pauseBody.find("closeGracefully(") != std::string::npos ||
                               pauseBody.find("kWsClose") != std::string::npos,
                           "relay_link::pause() must send a polite WS Close before tls.stop()");
}

void test_esp32_vpn_wireguard_wires_dest_filter() {
  std::string wg;
  TEST_ASSERT_TRUE_MESSAGE(loadSource("src/esp32/vpn_wireguard.cpp", wg),
                           "cannot read src/esp32/vpn_wireguard.cpp");
  TEST_ASSERT_TRUE_MESSAGE(wg.find("#include \"dest_filter.h\"") != std::string::npos,
                           "vpn_wireguard.cpp must include dest_filter.h");
  TEST_ASSERT_TRUE_MESSAGE(wg.find("fry::destFilterText(") != std::string::npos,
                           "vpn_wireguard.cpp must filter SOCKS5 literals via fry::destFilterText()");
  TEST_ASSERT_TRUE_MESSAGE(wg.find("fry::destFilterV4(") != std::string::npos,
                           "vpn_wireguard.cpp must filter resolved IPv4 via fry::destFilterV4()");
  TEST_ASSERT_TRUE_MESSAGE(wg.find("fry::destIsBlockedV4(") != std::string::npos,
                           "vpn_wireguard.cpp connectTo() must enforce fry::destIsBlockedV4()");
}

}  // namespace

void setUp() {}
void tearDown() {}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_upgrade_accepts_bunnycdn_headers_with_long_header_line);
  RUN_TEST(test_upgrade_streaming_small_chunks_with_long_header);
  RUN_TEST(test_upgrade_eof_mid_headers_never_looks_like_end_of_headers);
  RUN_TEST(test_upgrade_403_refusal_parses_cleanly);
  RUN_TEST(test_upgrade_rejects_embedded_nul_byte);
  RUN_TEST(test_upgrade_rejects_negative_and_non_3digit_status_smuggling);
  RUN_TEST(test_upgrade_rejects_duplicate_accept_header);
  RUN_TEST(test_upgrade_rejects_oversized_status_line_and_oversized_accept_bypass);
  RUN_TEST(test_upgrade_validates_rfc6455_required_headers_and_ows);
  RUN_TEST(test_upgrade_latches_ok_and_guards_null_and_huge_rawlen);
  RUN_TEST(test_ota_pauses_relay_before_holdForTimeWait_and_sends_ws_close);
  RUN_TEST(test_esp32_vpn_wireguard_wires_dest_filter);
  return UNITY_END();
}
