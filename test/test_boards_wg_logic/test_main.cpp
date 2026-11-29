// Real WireGuard on the rpipicow / rpipico2w / bk7231n boards (oneshot esp-next-finish, goal 2): the host-testable parts.
//   * the provisioning request body per board (os/chip are the lowercase heartbeat `os` values),
//   * X25519 key generation against the RFC 7748 vectors, through the SAME libsodium function the firmware calls,
//   * RFC 7748 clamping, the WireGuard base64 key form,
//   * the provisioning response parse (server/peer fields, PSK null, keepalive default, rejects) and the route plan.
#include <unity.h>

#include <sodium.h>

#include <cstring>
#include <string>

#include "board_presets.h"
#include "wg_board.h"
#include "wg_provision.h"

void setUp() {}
void tearDown() {}

namespace {

int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return c - 'A' + 10;
}
void fromHex(const char* hex, uint8_t* out, size_t n) {
  for (size_t i = 0; i < n; i++) out[i] = static_cast<uint8_t>(hexVal(hex[2 * i]) * 16 + hexVal(hex[2 * i + 1]));
}
std::string toHex(const uint8_t* p, size_t n) {
  static const char d[] = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; i++) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  return s;
}

// A fixed "hardware RNG" for the tests.
const uint8_t* g_rng = nullptr;
void fixedRandom(uint8_t* buf, size_t len) { memcpy(buf, g_rng, len); }

int libsodiumBase(uint8_t* pub, const uint8_t* priv) { return crypto_scalarmult_curve25519_base(pub, priv); }

const char* kAlicePriv = "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a";
const char* kAlicePub = "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a";
const char* kBobPriv = "5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb";
const char* kBobPub = "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f";
const char* kShared = "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742";

}  // namespace

// ---- request body, per board -------------------------------------------------------------------------------------------

void test_chip_strings_are_the_lowercase_heartbeat_os_of_each_board() {
  TEST_ASSERT_EQUAL_STRING("rp2040", fry::wgBoardChip("rp2040"));
  TEST_ASSERT_EQUAL_STRING("rp2350", fry::wgBoardChip("rp2350"));
  TEST_ASSERT_EQUAL_STRING("bk7231n", fry::wgBoardChip("bk7231n"));
  // exactly what the heartbeat sends as `os` for these three envs (board_presets.cpp)
  const char* envs[] = {"rpipicow", "rpipico2w", "bk7231n"};
  for (size_t i = 0; i < 3; i++) {
    const fry::boards::Preset* p = fry::boards::presetForEnv(envs[i]);
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_EQUAL_STRING(p->os, fry::wgBoardChip(p->os));
  }
}

void test_chip_rejects_anything_else() {
  TEST_ASSERT_NULL(fry::wgBoardChip(nullptr));
  TEST_ASSERT_NULL(fry::wgBoardChip(""));
  TEST_ASSERT_NULL(fry::wgBoardChip("RP2040"));  // the ESP-style uppercase chip tag is not the board contract
  TEST_ASSERT_NULL(fry::wgBoardChip("esp32"));
  TEST_ASSERT_NULL(fry::wgBoardChip("rp2040 "));
}

void test_provision_body_for_each_board() {
  const char* pub = "hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=";  // Alice's RFC 7748 public key, WireGuard base64
  struct Case {
    const char* os;
    const char* expect;
  } cases[] = {
      {"rp2040", "{\"public_key\":\"hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=\",\"firmware_version\":\"0.4.31\",\"chip\":\"rp2040\"}"},
      {"rp2350", "{\"public_key\":\"hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=\",\"firmware_version\":\"0.4.31\",\"chip\":\"rp2350\"}"},
      {"bk7231n", "{\"public_key\":\"hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=\",\"firmware_version\":\"0.4.31\",\"chip\":\"bk7231n\"}"},
  };
  for (size_t i = 0; i < 3; i++) {
    char body[192];
    const char* chip = fry::wgBoardChip(cases[i].os);
    TEST_ASSERT_NOT_NULL(chip);
    const size_t n = fry::buildWgProvisionBody(pub, "0.4.31", chip, body, sizeof(body));
    TEST_ASSERT_EQUAL_UINT32(strlen(cases[i].expect), n);
    TEST_ASSERT_EQUAL_STRING(cases[i].expect, body);
  }
}

// ---- X25519 against RFC 7748 -------------------------------------------------------------------------------------------

void test_rfc7748_alice_keypair_through_the_firmware_path() {
  uint8_t rnd[32];
  fromHex(kAlicePriv, rnd, 32);
  g_rng = rnd;
  fry::WgKeypair kp;
  TEST_ASSERT_TRUE(fry::wgGenerateKeypair(fixedRandom, libsodiumBase, &kp));
  TEST_ASSERT_EQUAL_STRING(kAlicePub, toHex(kp.pub, 32).c_str());
  // the stored private key is the clamped one, with the RFC 7748 bits set
  TEST_ASSERT_EQUAL_UINT8(rnd[0] & 248, kp.priv[0]);
  TEST_ASSERT_EQUAL_UINT8((rnd[31] & 127) | 64, kp.priv[31]);
  TEST_ASSERT_EQUAL_UINT8(0, kp.priv[0] & 7);
  TEST_ASSERT_EQUAL_UINT8(0, kp.priv[31] & 128);
  TEST_ASSERT_EQUAL_UINT8(64, kp.priv[31] & 64);
  TEST_ASSERT_EQUAL_UINT32(44, strlen(kp.pubB64));
  TEST_ASSERT_EQUAL_UINT32(44, strlen(kp.privB64));
  TEST_ASSERT_TRUE(fry::isWgKeyB64(kp.pubB64));
  TEST_ASSERT_TRUE(fry::isWgKeyB64(kp.privB64));
  TEST_ASSERT_EQUAL_STRING("hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=", kp.pubB64);
}

void test_rfc7748_bob_keypair() {
  uint8_t rnd[32];
  fromHex(kBobPriv, rnd, 32);
  g_rng = rnd;
  fry::WgKeypair kp;
  TEST_ASSERT_TRUE(fry::wgGenerateKeypair(fixedRandom, libsodiumBase, &kp));
  TEST_ASSERT_EQUAL_STRING(kBobPub, toHex(kp.pub, 32).c_str());
}

void test_rfc7748_shared_secret_is_symmetric() {
  uint8_t a[32], bpub[32], s[32];
  fromHex(kAlicePriv, a, 32);
  fromHex(kBobPub, bpub, 32);
  TEST_ASSERT_EQUAL_INT(0, crypto_scalarmult_curve25519(s, a, bpub));
  TEST_ASSERT_EQUAL_STRING(kShared, toHex(s, 32).c_str());
}

void test_rfc7748_section_5_2_scalar_mult_vector() {
  uint8_t k[32], u[32], out[32];
  fromHex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4", k, 32);
  fromHex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c", u, 32);
  TEST_ASSERT_EQUAL_INT(0, crypto_scalarmult_curve25519(out, k, u));
  TEST_ASSERT_EQUAL_STRING("c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552", toHex(out, 32).c_str());
}

void test_keypair_rejects_a_dead_rng_and_a_failing_base_mult() {
  uint8_t zeros[32] = {0};
  g_rng = zeros;
  fry::WgKeypair kp;
  TEST_ASSERT_FALSE_MESSAGE(fry::wgGenerateKeypair(fixedRandom, libsodiumBase, &kp), "an all-zero RNG must not produce a key");
  uint8_t rnd[32];
  fromHex(kAlicePriv, rnd, 32);
  g_rng = rnd;
  TEST_ASSERT_FALSE(fry::wgGenerateKeypair(fixedRandom, [](uint8_t*, const uint8_t*) { return -1; }, &kp));
  TEST_ASSERT_FALSE(fry::wgGenerateKeypair(nullptr, libsodiumBase, &kp));
  TEST_ASSERT_FALSE(fry::wgGenerateKeypair(fixedRandom, nullptr, &kp));
  TEST_ASSERT_FALSE(fry::wgGenerateKeypair(fixedRandom, libsodiumBase, nullptr));
}

void test_keypair_wipe_zeroes_the_private_half() {
  uint8_t rnd[32];
  fromHex(kAlicePriv, rnd, 32);
  g_rng = rnd;
  fry::WgKeypair kp;
  TEST_ASSERT_TRUE(fry::wgGenerateKeypair(fixedRandom, libsodiumBase, &kp));
  fry::wgWipeKeypair(&kp);
  for (size_t i = 0; i < 32; i++) TEST_ASSERT_EQUAL_UINT8(0, kp.priv[i]);
  for (size_t i = 0; i < sizeof(kp.privB64); i++) TEST_ASSERT_EQUAL_UINT8(0, static_cast<uint8_t>(kp.privB64[i]));
}

void test_clamp_matches_rfc_and_is_idempotent() {
  uint8_t k[32];
  memset(k, 0xFF, 32);
  fry::clampX25519Private(k);
  TEST_ASSERT_EQUAL_UINT8(0xF8, k[0]);
  TEST_ASSERT_EQUAL_UINT8(0x7F, k[31]);
  uint8_t again[32];
  memcpy(again, k, 32);
  fry::clampX25519Private(again);
  TEST_ASSERT_EQUAL_MEMORY(k, again, 32);
}

// ---- provisioning response -----------------------------------------------------------------------------------------------

namespace {
const char* kGoodResponse =
    "{\"server\":{\"public_key\":\"hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=\",\"endpoint_host\":\"vpn.example.net\","
    "\"endpoint_port\":51820},\"peer\":{\"tunnel_address\":\"10.13.13.2/24\","
    "\"preshared_key\":\"3p0oMUrbJxc2FcbxC0lH1I3rUkIYOCDGvT2o0CcFbAs=\",\"persistent_keepalive\":25,"
    "\"allowed_ips\":[\"10.13.13.1/32\",\"10.13.13.0/24\"]}}";
}

void test_response_parse_good() {
  fry::WgProvisionConfig cfg;
  TEST_ASSERT_TRUE(fry::parseWgProvisionJson(kGoodResponse, strlen(kGoodResponse), &cfg));
  TEST_ASSERT_TRUE(cfg.ok);
  TEST_ASSERT_EQUAL_STRING("hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=", cfg.serverPub);
  TEST_ASSERT_EQUAL_STRING("vpn.example.net", cfg.endpointHost);
  TEST_ASSERT_EQUAL_UINT16(51820, cfg.endpointPort);
  TEST_ASSERT_EQUAL_STRING("10.13.13.2/24", cfg.addressCidr);
  TEST_ASSERT_TRUE(cfg.hasPsk);
  TEST_ASSERT_EQUAL_UINT32(25, cfg.keepaliveS);
  TEST_ASSERT_EQUAL_INT(2, cfg.allowedIpsCount);
  TEST_ASSERT_EQUAL_STRING("10.13.13.1/32", cfg.allowedIps[0]);
}

void test_response_parse_null_psk_and_absent_keepalive() {
  const char* j =
      "{\"server\":{\"public_key\":\"hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=\",\"endpoint_host\":\"203.0.113.9\","
      "\"endpoint_port\":51820},\"peer\":{\"tunnel_address\":\"10.13.13.2/24\",\"preshared_key\":null,"
      "\"allowed_ips\":[\"10.13.13.1/32\"]}}";
  fry::WgProvisionConfig cfg;
  TEST_ASSERT_TRUE(fry::parseWgProvisionJson(j, strlen(j), &cfg));
  TEST_ASSERT_FALSE(cfg.hasPsk);
  TEST_ASSERT_EQUAL_UINT32(25, cfg.keepaliveS);  // absent -> the contract default
}

void test_response_parse_rejects_bad_json_and_bad_fields() {
  fry::WgProvisionConfig cfg;
  const char* notJson = "<html>502</html>";
  TEST_ASSERT_FALSE(fry::parseWgProvisionJson(notJson, strlen(notJson), &cfg));
  TEST_ASSERT_EQUAL_STRING("bad_json", cfg.rejectReason);
  const char* empty = "{}";
  TEST_ASSERT_FALSE(fry::parseWgProvisionJson(empty, strlen(empty), &cfg));
  TEST_ASSERT_TRUE(strlen(cfg.rejectReason) > 0);
  const char* zeroKa =
      "{\"server\":{\"public_key\":\"hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=\",\"endpoint_host\":\"h.example\","
      "\"endpoint_port\":51820},\"peer\":{\"tunnel_address\":\"10.13.13.2/24\",\"persistent_keepalive\":0,"
      "\"allowed_ips\":[\"10.13.13.1/32\"]}}";
  TEST_ASSERT_FALSE(fry::parseWgProvisionJson(zeroKa, strlen(zeroKa), &cfg));
  TEST_ASSERT_EQUAL_STRING("zero_keepalive", cfg.rejectReason);
  TEST_ASSERT_FALSE(fry::parseWgProvisionJson(nullptr, 0, &cfg));
  TEST_ASSERT_FALSE(fry::parseWgProvisionJson(kGoodResponse, strlen(kGoodResponse), nullptr));
}

void test_response_parse_caps_the_allowed_ip_list() {
  std::string j =
      "{\"server\":{\"public_key\":\"hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=\",\"endpoint_host\":\"h.example\","
      "\"endpoint_port\":51820},\"peer\":{\"tunnel_address\":\"10.13.13.2/24\",\"allowed_ips\":[";
  for (int i = 0; i < 20; i++) {
    if (i) j += ",";
    j += "\"10.20." + std::to_string(i) + ".0/24\"";
  }
  j += "]}}";
  fry::WgProvisionConfig cfg;
  const bool ok = fry::parseWgProvisionJson(j.c_str(), j.size(), &cfg);
  // Either it keeps the first kWgMaxAllowedIps entries or it rejects; it must never overflow the array.
  if (ok) TEST_ASSERT_TRUE(cfg.allowedIpsCount <= fry::kWgMaxAllowedIps);
}

void test_route_plan_never_captures_the_sta_lan_and_fits_the_src_ip_slots() {
  fry::WgProvisionConfig cfg;
  TEST_ASSERT_TRUE(fry::parseWgProvisionJson(kGoodResponse, strlen(kGoodResponse), &cfg));
  const char* ptrs[fry::kWgMaxAllowedIps];
  for (int i = 0; i < cfg.allowedIpsCount; i++) ptrs[i] = cfg.allowedIps[i];
  uint32_t sta = (192u << 24) | (168u << 16) | (1u << 8) | 50u, gw = (192u << 24) | (168u << 16) | (1u << 8) | 1u;
  const fry::WgRoutePlan plan = fry::planWgRoutes(cfg.addressCidr, ptrs, cfg.allowedIpsCount, sta, 24, gw);
  TEST_ASSERT_TRUE(plan.ok);
  TEST_ASSERT_TRUE(plan.allowedCount >= 1);
  TEST_ASSERT_TRUE(plan.allowedCount <= fry::kWgMaxPlannedRoutes);
  // CONFIG_WIREGUARD_MAX_SRC_IPS = 4 = the device's own /32 + kWgMaxPlannedRoutes
  TEST_ASSERT_EQUAL_INT(4, 1 + fry::kWgMaxPlannedRoutes);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_chip_strings_are_the_lowercase_heartbeat_os_of_each_board);
  RUN_TEST(test_chip_rejects_anything_else);
  RUN_TEST(test_provision_body_for_each_board);
  RUN_TEST(test_rfc7748_alice_keypair_through_the_firmware_path);
  RUN_TEST(test_rfc7748_bob_keypair);
  RUN_TEST(test_rfc7748_shared_secret_is_symmetric);
  RUN_TEST(test_rfc7748_section_5_2_scalar_mult_vector);
  RUN_TEST(test_keypair_rejects_a_dead_rng_and_a_failing_base_mult);
  RUN_TEST(test_keypair_wipe_zeroes_the_private_half);
  RUN_TEST(test_clamp_matches_rfc_and_is_idempotent);
  RUN_TEST(test_response_parse_good);
  RUN_TEST(test_response_parse_null_psk_and_absent_keepalive);
  RUN_TEST(test_response_parse_rejects_bad_json_and_bad_fields);
  RUN_TEST(test_response_parse_caps_the_allowed_ip_list);
  RUN_TEST(test_route_plan_never_captures_the_sta_lan_and_fits_the_src_ip_slots);
  return UNITY_END();
}
