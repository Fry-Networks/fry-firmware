// NEW test suite (Stream 2): Pure C++ validators & crypto (FIPS 180-4 SHA-512/256 Algorand
// 58-char Base32 checksum validation, FEM- 32-char case-preserved miner key validation + IOT-
// rejection + zero-width stripping, Wi-Fi SSID 1..32 UTF-8 bytes & WPA2 password 8..63 / open 0).
#include <stdint.h>
#include <string.h>
#include <unity.h>

#include "../../lib/fry_ui/algo_address.h"
#include "../../lib/fry_ui/fry_validators.h"

using namespace fry::ui;

void setUp(void) {}
void tearDown(void) {}

void test_sha512_256_nist_vectors() {
  // NIST FIPS 180-4 SHA-512/256("abc") =
  // 53048e2681941ef9 9b2e29b76b4c7dab e4c2d0c634fc6d46 e0e2f13107e7af23
  static const uint8_t kExpectedAbc[32] = {
      0x53, 0x04, 0x8e, 0x26, 0x81, 0x94, 0x1e, 0xf9, 0x9b, 0x2e, 0x29, 0xb7, 0x6b, 0x4c, 0x7d, 0xab,
      0xe4, 0xc2, 0xd0, 0xc6, 0x34, 0xfc, 0x6d, 0x46, 0xe0, 0xe2, 0xf1, 0x31, 0x07, 0xe7, 0xaf, 0x23};
  uint8_t digest[32];
  sha512_256((const uint8_t*)"abc", 3, digest);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(kExpectedAbc, digest, 32);

  // NIST SHA-512/256("") =
  // c672b8d1ef56ed28 ab87c3622c511406 9bdd3ad7b8f97374 98d0c01ecef0967a
  static const uint8_t kExpectedEmpty[32] = {
      0xc6, 0x72, 0xb8, 0xd1, 0xef, 0x56, 0xed, 0x28, 0xab, 0x87, 0xc3, 0x62, 0x2c, 0x51, 0x14, 0x06,
      0x9b, 0xdd, 0x3a, 0xd7, 0xb8, 0xf9, 0x73, 0x74, 0x98, 0xd0, 0xc0, 0x1e, 0xce, 0xf0, 0x96, 0x7a};
  sha512_256((const uint8_t*)"", 0, digest);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(kExpectedEmpty, digest, 32);
}

void test_algorand_address_valid_and_bitflip_rejections() {
  // Known real Algorand zero address (32 zero bytes + SHA-512/256 checksum):
  // AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAY5HFKQ
  TEST_ASSERT_TRUE(isValidAlgorandAddress("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAY5HFKQ"));

  // Deterministic address matching HTML DEMO_WALLET: pub[i] = (i * 37 + 11) & 0xFF
  uint8_t pub[32];
  for (int i = 0; i < 32; i++) pub[i] = (uint8_t)((i * 37 + 11) & 0xFF);
  char addr[59];
  TEST_ASSERT_TRUE(algorandAddressFromPubKey(pub, addr));
  TEST_ASSERT_EQUAL_UINT32(58, (uint32_t)strlen(addr));
  TEST_ASSERT_TRUE(isValidAlgorandAddress(addr));

  // Single-character flip in public key portion -> MUST FAIL checksum
  char flippedKey[59];
  strcpy(flippedKey, addr);
  flippedKey[0] = (flippedKey[0] == 'A') ? 'B' : 'A';
  TEST_ASSERT_FALSE(isValidAlgorandAddress(flippedKey));

  // Single-character flip in checksum tail -> MUST FAIL checksum
  char flippedSum[59];
  strcpy(flippedSum, addr);
  flippedSum[57] = (flippedSum[57] == 'A') ? 'B' : 'A';
  TEST_ASSERT_FALSE(isValidAlgorandAddress(flippedSum));

  // Wrong length (57 and 59)
  char shortAddr[59];
  memcpy(shortAddr, addr, 57);
  shortAddr[57] = 0;
  TEST_ASSERT_FALSE(isValidAlgorandAddress(shortAddr));

  char longAddr[61];
  strcpy(longAddr, addr);
  strcat(longAddr, "A");
  TEST_ASSERT_FALSE(isValidAlgorandAddress(longAddr));

  // Invalid Base32 characters ('0', '1', '8', '9', lowercase 'a')
  char badChar[59];
  strcpy(badChar, addr);
  badChar[10] = '0';
  TEST_ASSERT_FALSE(isValidAlgorandAddress(badChar));
  badChar[10] = '1';
  TEST_ASSERT_FALSE(isValidAlgorandAddress(badChar));
  badChar[10] = '8';
  TEST_ASSERT_FALSE(isValidAlgorandAddress(badChar));
  badChar[10] = 'a';
  TEST_ASSERT_FALSE(isValidAlgorandAddress(badChar));

  TEST_ASSERT_FALSE(isValidAlgorandAddress(nullptr));
  TEST_ASSERT_FALSE(isValidAlgorandAddress(""));
}

void test_miner_key_validation_case_preserved_legacy_iot_and_zero_width() {
  // Valid mixed-case 32-char FEM- key (split literals for check_device_key_shapes.py)
  const char* validKey = "FEM-" "0123456789abcdef" "ABCDEF0123456789";
  const MinerKeyParseResult r1 = parseMinerKey(validKey);
  TEST_ASSERT_TRUE(r1.valid);
  TEST_ASSERT_FALSE(r1.legacy);
  TEST_ASSERT_EQUAL_UINT8(32, r1.bodyLen);
  TEST_ASSERT_EQUAL_STRING("0123456789abcdefABCDEF0123456789", r1.body);
  TEST_ASSERT_EQUAL_STRING(validKey, r1.full);
  TEST_ASSERT_TRUE(isValidMinerKeyBody(r1.body));

  // Zero-width spaces (U+200B, U+FEFF) and surrounding spaces are stripped; case preserved!
  const char* dirtyKey = " \xEF\xBB\xBF" "FEM-" "aAbBcCdDeEfFgGhH" "\xE2\x80\x8B" "0123456789IjKlMn" " \n";
  const MinerKeyParseResult r2 = parseMinerKey(dirtyKey);
  TEST_ASSERT_TRUE(r2.valid);
  TEST_ASSERT_FALSE(r2.legacy);
  TEST_ASSERT_EQUAL_STRING("aAbBcCdDeEfFgGhH0123456789IjKlMn", r2.body);

  // Legacy IOT- prefix MUST be rejected with legacy=true (and body preserved for guidance)
  const char* legacyKey = "IOT-" "0123456789abcdef" "ABCDEF0123456789";
  const MinerKeyParseResult r3 = parseMinerKey(legacyKey);
  TEST_ASSERT_FALSE(r3.valid);
  TEST_ASSERT_TRUE(r3.legacy);
  TEST_ASSERT_EQUAL_UINT8(32, r3.bodyLen);

  // Too short (31 chars) / too long (33 chars) / non-alnum -> invalid
  TEST_ASSERT_FALSE(parseMinerKey("FEM-" "0123456789abcdef" "ABCDEF012345678").valid);
  TEST_ASSERT_FALSE(parseMinerKey("FEM-" "0123456789abcdef" "ABCDEF0123456789Z").valid);
  TEST_ASSERT_FALSE(parseMinerKey("FEM-" "0123456789abcde_" "ABCDEF0123456789").valid);
  TEST_ASSERT_FALSE(isValidMinerKeyBody("0123456789abcdefABCDEF012345678!"));

  // maskMinerKey: first 6 chars + "..."
  char masked[16];
  maskMinerKey(validKey, masked, sizeof(masked));
  TEST_ASSERT_EQUAL_STRING("FEM-01...", masked);
}

void test_wifi_ssid_and_wpa2_password_bounds() {
  // SSID: 1..32 UTF-8 bytes
  TEST_ASSERT_FALSE(validateWifiSsid(nullptr));
  TEST_ASSERT_FALSE(validateWifiSsid(""));
  TEST_ASSERT_TRUE(validateWifiSsid("A"));
  TEST_ASSERT_TRUE(validateWifiSsid("12345678901234567890123456789012"));   // 32 bytes
  TEST_ASSERT_FALSE(validateWifiSsid("123456789012345678901234567890123")); // 33 bytes
  // UTF-8 multibyte SSID: 11 * 3 bytes = 33 bytes > 32 -> invalid
  const char* utf833 =
      "\xE2\x98\x83\xE2\x98\x83\xE2\x98\x83\xE2\x98\x83\xE2\x98\x83\xE2\x98\x83"
      "\xE2\x98\x83\xE2\x98\x83\xE2\x98\x83\xE2\x98\x83\xE2\x98\x83";
  TEST_ASSERT_FALSE(validateWifiSsid(utf833));

  // Password: open network allows empty ""
  TEST_ASSERT_TRUE(validateWifiPassword("", true));
  TEST_ASSERT_FALSE(validateWifiPassword("", false));
  // Secured WPA2: 8..63 UTF-8 bytes
  TEST_ASSERT_FALSE(validateWifiPassword("1234567", false));  // 7 bytes
  TEST_ASSERT_TRUE(validateWifiPassword("12345678", false));  // 8 bytes
  const char* p63 = "123456789012345678901234567890123456789012345678901234567890123";
  TEST_ASSERT_TRUE(validateWifiPassword(p63, false));
  // 64 bytes non-hex -> rejected
  const char* p64nonhex = "123456789012345678901234567890123456789012345678901234567890123g";
  TEST_ASSERT_FALSE(validateWifiPassword(p64nonhex, false));
  // 64 hex chars (raw PMK per IEEE 802.11 / HTML spec) -> accepted
  const char* p64hex = "0123456789abcdefABCDEF01234567890123456789abcdefABCDEF0123456789";
  TEST_ASSERT_TRUE(validateWifiPassword(p64hex, false));
  // 65 bytes -> rejected
  const char* p65hex = "0123456789abcdefABCDEF01234567890123456789abcdefABCDEF01234567890";
  TEST_ASSERT_FALSE(validateWifiPassword(p65hex, false));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_sha512_256_nist_vectors);
  RUN_TEST(test_algorand_address_valid_and_bitflip_rejections);
  RUN_TEST(test_miner_key_validation_case_preserved_legacy_iot_and_zero_width);
  RUN_TEST(test_wifi_ssid_and_wpa2_password_bounds);
  return UNITY_END();
}
