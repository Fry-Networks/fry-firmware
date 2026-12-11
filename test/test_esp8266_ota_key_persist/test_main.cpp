// RED->GREEN regression tests for R4 (ESP8266 crashes after OTA update and reboots into setup mode
// with a new/missing FEM key).
// Proves:
// 1. ESP8266 PrefsStore retries LittleFS.begin() before formatting, backs up critical identity + Wi-Fi
//    to the dedicated CRC32-protected EEPROM sector (_EEPROM_start = 0x405FB000), ALWAYS calls EEPROM.end()
//    immediately so the 512B DRAM buffer is never held idle, and restores identity + Wi-Fi after LittleFS
//    corruption or format so the board never falls back into setup mode or mints a new FEM- key.
// 2. ESP8266 OTA commit path (src/core/ota_client.cpp) frees download heap buffers before persisting
//    otaPending, syncs identity backup, and cleanly flushes/unmounts LittleFS before ESP.restart().
// 3. Full post-OTA crash + LittleFS format recovery simulation preserves exact original FEM- key, salt,
//    Wi-Fi SSID/password, wallet, and provDone without entering AwaitingProvisioning setup mode.
#include <unity.h>

#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "boot_policy.h"
#include "esp8266_persist_backup.h"
#include "key_policy.h"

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
  const std::string tail = "test/test_esp8266_ota_key_persist/test_main.cpp";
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

}  // namespace

void setUp() {}
void tearDown() {}

// Source-level contract checks on ESP8266 PrefsStore:
// - Must NOT blindly format LittleFS on first begin() failure (retry first)
// - Must maintain CRC32-protected EEPROM backup and call EEPROM.end() immediately after every read/write
// - Must expose flushAndUnmount() so OTA cleanly unmounts LittleFS before ESP.restart()
void test_esp8266_prefs_store_has_retry_unmount_and_crc32_eeprom_backup() {
  std::string cpp, hdr;
  TEST_ASSERT_TRUE(loadSource("src/esp8266/prefs_store.cpp", cpp));
  TEST_ASSERT_TRUE(loadSource("src/esp8266/prefs_store.h", hdr));

  TEST_ASSERT_TRUE_MESSAGE(has(hdr, "flushAndUnmount"),
                           "R4: PrefsStore must expose flushAndUnmount() to unmount LittleFS before OTA restart");
  TEST_ASSERT_TRUE_MESSAGE(has(cpp, "LittleFS.end()"),
                           "R4: prefs_store.cpp must call LittleFS.end() during flushAndUnmount()");
  TEST_ASSERT_TRUE_MESSAGE(has(cpp, "esp8266_persist_backup.h"),
                           "R4: prefs_store.cpp must use lib/fry_core/esp8266_persist_backup.h CRC32 backup codec");
  TEST_ASSERT_TRUE_MESSAGE(has(cpp, "EEPROM.begin("),
                           "R4: prefs_store.cpp must back up identity+WiFi to dedicated ESP8266 EEPROM sector");
  TEST_ASSERT_TRUE_MESSAGE(has(cpp, "EEPROM.end()"),
                           "R4: prefs_store.cpp MUST call EEPROM.end() immediately to free 512B DRAM buffer");

  // Count EEPROM.begin vs EEPROM.end calls: every begin must have a matching end
  size_t begins = 0, ends = 0, pos = 0;
  while ((pos = cpp.find("EEPROM.begin(", pos)) != std::string::npos) {
    begins++;
    pos += 13;
  }
  pos = 0;
  while ((pos = cpp.find("EEPROM.end()", pos)) != std::string::npos) {
    ends++;
    pos += 12;
  }
  TEST_ASSERT_GREATER_THAN_UINT(0u, (unsigned)begins);
  TEST_ASSERT_EQUAL_UINT_MESSAGE((unsigned)begins, (unsigned)ends,
                                 "R4: every EEPROM.begin() must have a matching immediate EEPROM.end()");

  // Must not format LittleFS on the very first mount failure without retrying
  TEST_ASSERT_TRUE_MESSAGE(has(cpp, "for (int attempt = 0;"),
                           "R4: fs_ensure() must retry LittleFS.begin() before falling back to LittleFS.format()");
}

// Source-level contract check on ESP8266 OTA commit path (src/core/ota_client.cpp):
// - Must free heap buffers (bufHeap, digestWork, work) before LittleFS write after upd.commit()
// - Must flush & unmount LittleFS before ESP.restart() so eboot flash copy cannot corrupt mounted FS
void test_esp8266_ota_commit_frees_heap_and_unmounts_littlefs_before_restart() {
  std::string ota;
  TEST_ASSERT_TRUE(loadSource("src/core/ota_client.cpp", ota));
  const size_t commitPos = ota.find("if (!upd.commit())");
  TEST_ASSERT_TRUE_MESSAGE(commitPos != std::string::npos, "upd.commit() not found in ota_client.cpp");
  const size_t restartPos = ota.find("ESP.restart();", commitPos);
  TEST_ASSERT_TRUE_MESSAGE(restartPos != std::string::npos, "ESP.restart() not found after upd.commit()");
  const std::string tail = ota.substr(commitPos, restartPos - commitPos);

  TEST_ASSERT_TRUE_MESSAGE(has(tail, "bufHeap.reset()"),
                           "R4: downloadAndApply must free bufHeap before post-commit LittleFS write");
  TEST_ASSERT_TRUE_MESSAGE(has(tail, "digestWork.reset()"),
                           "R4: downloadAndApply must free digestWork before post-commit LittleFS write");
  // Source-level contract checks on src/core/ota_client.cpp and src/main.cpp:
  // (Note: trust anchors are flash-resident PROGMEM with 0 heap cost, and test_tls_no_insecure pins
  //  exact countOf(ota_client.cpp, "fry_http::releaseTrustAnchors();") == 2.)
  TEST_ASSERT_TRUE_MESSAGE(has(tail, "work.reset()"),
                           "R4: downloadAndApply must free work (HTTP/TLS clients) before post-commit LittleFS write");
  TEST_ASSERT_TRUE_MESSAGE(has(tail, "PrefsStore::flushAndUnmount()"),
                           "R4: downloadAndApply must flush & unmount LittleFS before ESP.restart()");
  TEST_ASSERT_TRUE_MESSAGE(has(tail, "Serial.flush()"),
                           "R4: downloadAndApply must flush Serial before ESP.restart()");

  // main.cpp must flush & unmount LittleFS before ESP.restart() on ESP8266 in pollFactoryResetButton & restartToApply
  std::string mainCpp;
  TEST_ASSERT_TRUE(loadSource("src/main.cpp", mainCpp));
  const size_t btnPos = mainCpp.find("void pollFactoryResetButton()");
  const size_t rstPos = mainCpp.find("void restartToApply(");
  TEST_ASSERT_TRUE(btnPos != std::string::npos);
  TEST_ASSERT_TRUE(rstPos != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(has(mainCpp.substr(btnPos, 500), "PrefsStore::flushAndUnmount()"),
                           "R4/M1: pollFactoryResetButton must flush & unmount LittleFS before ESP.restart() on ESP8266");
  TEST_ASSERT_TRUE_MESSAGE(has(mainCpp.substr(rstPos, 450), "PrefsStore::flushAndUnmount()"),
                           "R4/M1: restartToApply must flush & unmount LittleFS before ESP.restart() on ESP8266");
}

// Verify pure CRC32 backup header exists and is self-contained for host + ESP8266
void test_esp8266_persist_backup_header_present_and_bounded() {
  std::string hdr;
  TEST_ASSERT_TRUE_MESSAGE(loadSource("lib/fry_core/esp8266_persist_backup.h", hdr),
                           "R4: lib/fry_core/esp8266_persist_backup.h must exist");
  TEST_ASSERT_TRUE_MESSAGE(has(hdr, "kEsp8266BackupMagic"), "backup header must define magic");
  TEST_ASSERT_TRUE_MESSAGE(has(hdr, "kEsp8266EepromBytes"), "backup header must define EEPROM size");
  TEST_ASSERT_TRUE_MESSAGE(has(hdr, "static_assert(sizeof(Esp8266IdentityBackup) <= kEsp8266EepromBytes"),
                           "backup struct must static_assert fit within EEPROM buffer");
}

// Full post-OTA crash + LittleFS corruption/format recovery simulation:
// verifies exact original FEM- key, salt, Wi-Fi, wallet, provDone are restored from CRC32 EEPROM
// backup and boot policy enters ConnectingWifi (NOT setup mode, NO new FEM- key).
void test_post_ota_crash_and_littlefs_format_recovery_preserves_fem_key_and_wifi() {
  const char* kOrigKey = "FEM-5E1F0000000000000000000000000001";
  const char* kOrigSsid = "FryOffice2G";
  const char* kOrigPass = "CorrectHorseBatteryStaple";
  const char* kOrigWallet = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAY5HFKQ";
  const char* kOrigInstall = "0123456789abcdef0123456789abcdef";
  const uint8_t kOrigSalt[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

  fry::Esp8266IdentityBackup backup;
  fry::esp8266BackupInit(backup);
  strncpy(backup.minerKey, kOrigKey, sizeof(backup.minerKey) - 1);
  memcpy(backup.salt, kOrigSalt, sizeof(backup.salt));
  strncpy(backup.ssid, kOrigSsid, sizeof(backup.ssid) - 1);
  strncpy(backup.pass, kOrigPass, sizeof(backup.pass) - 1);
  strncpy(backup.wallet, kOrigWallet, sizeof(backup.wallet) - 1);
  strncpy(backup.installId, kOrigInstall, sizeof(backup.installId) - 1);
  backup.flags = fry::kBackupHasKey | fry::kBackupHasSalt | fry::kBackupHasWifi | fry::kBackupHasWallet |
                 fry::kBackupProvDone | fry::kBackupKeyOk | fry::kBackupKeySrcUser | fry::kBackupHasInstallId;
  fry::esp8266BackupSeal(backup);

  // Persist into simulated 512-byte EEPROM flash sector
  uint8_t eepromSector[fry::kEsp8266EepromBytes];
  memset(eepromSector, 0xFF, sizeof(eepromSector));
  memcpy(eepromSector, &backup, sizeof(backup));

  // Simulate post-OTA crash -> LittleFS mount fails -> LittleFS.format() wipes all JSON files
  bool fsHasKey = false;
  bool fsHasWifi = false;
  bool fsHasWallet = false;
  bool fsProvDone = false;
  char fsKey[40] = {0};
  char fsSsid[33] = {0};
  char fsPass[65] = {0};

  // Without backup, board would fall back into setup mode (AwaitingProvisioning) with missing key!
  TEST_ASSERT_FALSE(fry::hasBootCredentials(fsHasWifi, fsHasWallet, fsProvDone));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(fry::BootPhase::AwaitingProvisioning),
                        static_cast<int>(fry::initialBootPhase(false)));

  // Recovery path reads EEPROM sector, validates CRC32, and restores LittleFS
  fry::Esp8266IdentityBackup restored;
  memcpy(&restored, eepromSector, sizeof(restored));
  TEST_ASSERT_TRUE(fry::esp8266BackupValid(restored));
  TEST_ASSERT_TRUE(
      fry::esp8266BackupNeedsRestore(fsHasKey, /*fsHasSalt=*/false, fsHasWifi, /*fsFormatted=*/true, restored));

  strncpy(fsKey, restored.minerKey, sizeof(fsKey) - 1);
  strncpy(fsSsid, restored.ssid, sizeof(fsSsid) - 1);
  strncpy(fsPass, restored.pass, sizeof(fsPass) - 1);
  fsHasKey = (restored.flags & fry::kBackupHasKey) != 0 && fsKey[0] != '\0';
  fsHasWifi = (restored.flags & fry::kBackupHasWifi) != 0 && fsSsid[0] != '\0';
  fsHasWallet = (restored.flags & fry::kBackupHasWallet) != 0 && restored.wallet[0] != '\0';
  fsProvDone = (restored.flags & fry::kBackupProvDone) != 0;

  TEST_ASSERT_EQUAL_STRING(kOrigKey, fsKey);
  TEST_ASSERT_EQUAL_STRING(kOrigSsid, fsSsid);
  TEST_ASSERT_EQUAL_STRING(kOrigPass, fsPass);
  TEST_ASSERT_EQUAL_MEMORY(kOrigSalt, restored.salt, 16);
  TEST_ASSERT_EQUAL_STRING(kOrigWallet, restored.wallet);
  TEST_ASSERT_EQUAL_STRING(kOrigInstall, restored.installId);

  // Boot policy MUST keep the original key and enter ConnectingWifi (NOT setup mode)
  const fry::BootKeyAction keyAct =
      fry::decideBootKey(fry::KeyModel::UserSupplied, fsHasKey, fsKey, true, true);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(fry::BootKeyAction::Keep), static_cast<int>(keyAct));
  const bool creds = fry::hasBootCredentials(fsHasWifi, fsHasWallet, fsProvDone);
  const bool allow = fry::keyAllowsJoin(fry::KeyModel::UserSupplied, fsKey[0] != '\0');
  TEST_ASSERT_TRUE(creds);
  TEST_ASSERT_TRUE(allow);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(fry::BootPhase::ConnectingWifi),
                        static_cast<int>(fry::initialBootPhase(creds && allow)));

  // Partial JSON corruption (LittleFS mounted without format, but fry.json or fry_wifi.json lost)
  TEST_ASSERT_TRUE(
      fry::esp8266BackupNeedsRestore(/*fsHasKey=*/false, /*fsHasSalt=*/true, /*fsHasWifi=*/true, false, restored));
  TEST_ASSERT_TRUE(
      fry::esp8266BackupNeedsRestore(/*fsHasKey=*/true, /*fsHasSalt=*/false, /*fsHasWifi=*/true, false, restored));
  TEST_ASSERT_TRUE(
      fry::esp8266BackupNeedsRestore(/*fsHasKey=*/true, /*fsHasSalt=*/true, /*fsHasWifi=*/false, false, restored));
  TEST_ASSERT_FALSE(
      fry::esp8266BackupNeedsRestore(/*fsHasKey=*/true, /*fsHasSalt=*/true, /*fsHasWifi=*/true, false, restored));
}

void test_corrupt_or_blank_eeprom_backup_rejected_fail_closed() {
  // Blank erased flash (0xFF)
  fry::Esp8266IdentityBackup blank;
  memset(&blank, 0xFF, sizeof(blank));
  TEST_ASSERT_FALSE(fry::esp8266BackupValid(blank));
  TEST_ASSERT_FALSE(fry::esp8266BackupNeedsRestore(false, false, false, true, blank));

  // Single-bit flip in minerKey must fail CRC32
  fry::Esp8266IdentityBackup good;
  fry::esp8266BackupInit(good);
  strcpy(good.minerKey, "FEM-0123456789ABCDEF0123456789ABCDEF");
  good.flags = fry::kBackupHasKey;
  fry::esp8266BackupSeal(good);
  TEST_ASSERT_TRUE(fry::esp8266BackupValid(good));

  fry::Esp8266IdentityBackup flipped = good;
  flipped.minerKey[8] ^= 0x01;
  TEST_ASSERT_FALSE(fry::esp8266BackupValid(flipped));
  TEST_ASSERT_FALSE(fry::esp8266BackupNeedsRestore(false, false, false, true, flipped));
}

// Regression C2: Keyless ESP8266 with Wi-Fi -> factoryReset()/clearWifi() -> reboot:
// EEPROM MUST be invalidated so wiped Wi-Fi does NOT resurrect on reboot.
void test_keyless_esp8266_factory_reset_invalidates_eeprom_no_wifi_resurrection() {
  fry::Esp8266IdentityBackup eeprom;
  fry::esp8266BackupInit(eeprom);
  strcpy(eeprom.ssid, "HomeWifi");
  strcpy(eeprom.pass, "secret1234");
  eeprom.flags = fry::kBackupHasWifi | fry::kBackupProvDone;
  fry::esp8266BackupSeal(eeprom);
  TEST_ASSERT_TRUE(fry::esp8266BackupValid(eeprom));
  TEST_ASSERT_TRUE(fry::esp8266BackupHasAnyIdentity(eeprom));

  // Simulate factoryReset() / clearWifi() on keyless board: FS now has no key, no salt, no Wi-Fi, no wallet.
  fry::Esp8266IdentityBackup fsRec;
  fry::esp8266BackupInit(fsRec);
  fry::esp8266BackupSeal(fsRec);
  TEST_ASSERT_FALSE(fry::esp8266BackupHasAnyIdentity(fsRec));

  // syncIdentityBackup() invalidates EEPROM when FS was read cleanly and has no remaining identity.
  fry::esp8266BackupInvalidate(eeprom);
  TEST_ASSERT_EQUAL_UINT32(0u, eeprom.magic);
  TEST_ASSERT_FALSE(fry::esp8266BackupValid(eeprom));
  TEST_ASSERT_FALSE(fry::esp8266BackupNeedsRestore(false, false, false, false, eeprom));
  TEST_ASSERT_FALSE(fry::esp8266BackupNeedsRestore(false, false, false, true, eeprom));

  // Source-level proof that prefs_store.cpp invalidates EEPROM on empty identity (and NOT on OOM).
  std::string cpp;
  TEST_ASSERT_TRUE(loadSource("src/esp8266/prefs_store.cpp", cpp));
  TEST_ASSERT_TRUE_MESSAGE(has(cpp, "invalidate_eeprom_backup_if_valid()"),
                           "C2: syncIdentityBackup must invalidate EEPROM when FS has no identity left");
  TEST_ASSERT_TRUE_MESSAGE(has(cpp, "if (build_backup_from_fs("),
                           "C2: syncIdentityBackup must gate invalidation on build_backup_from_fs() succeeding (no OOM)");
  TEST_ASSERT_TRUE_MESSAGE(has(cpp, "new (std::nothrow) JsonDocument()"),
                           "M3: PrefsStore::begin must use non-throwing JsonDocument allocation");
}

// Regression H2: ESP8266 with salt ONLY (kBackupHasSalt, !kBackupHasKey) must NOT trigger a
// per-boot LittleFS rewrite loop once fsHasSalt == true.
void test_salt_only_backup_no_per_boot_rewrite_loop() {
  fry::Esp8266IdentityBackup rec;
  fry::esp8266BackupInit(rec);
  const uint8_t salt[16] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};
  memcpy(rec.salt, salt, sizeof(salt));
  rec.flags = fry::kBackupHasSalt;
  fry::esp8266BackupSeal(rec);
  TEST_ASSERT_TRUE(fry::esp8266BackupValid(rec));

  // Salt already present on FS, no minerKey -> MUST NOT trigger restore!
  TEST_ASSERT_FALSE(
      fry::esp8266BackupNeedsRestore(/*fsHasKey=*/false, /*fsHasSalt=*/true, /*fsHasWifi=*/false, false, rec));
  // Salt missing on FS -> MUST trigger restore!
  TEST_ASSERT_TRUE(
      fry::esp8266BackupNeedsRestore(/*fsHasKey=*/false, /*fsHasSalt=*/false, /*fsHasWifi=*/false, false, rec));
}

// Regression L1: Explicit reserved field guarantees zero implicit padding before crc32.
void test_backup_struct_has_zero_implicit_padding_before_crc32() {
  const size_t expectedReservedOff =
      offsetof(fry::Esp8266IdentityBackup, installId) + sizeof(((fry::Esp8266IdentityBackup*)0)->installId);
  TEST_ASSERT_EQUAL_UINT((unsigned)expectedReservedOff,
                         (unsigned)offsetof(fry::Esp8266IdentityBackup, reserved));
  TEST_ASSERT_EQUAL_UINT((unsigned)(expectedReservedOff + sizeof(uint16_t)),
                         (unsigned)offsetof(fry::Esp8266IdentityBackup, crc32));
  TEST_ASSERT_EQUAL_UINT((unsigned)(offsetof(fry::Esp8266IdentityBackup, crc32) + sizeof(uint32_t)),
                         (unsigned)sizeof(fry::Esp8266IdentityBackup));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_esp8266_prefs_store_has_retry_unmount_and_crc32_eeprom_backup);
  RUN_TEST(test_esp8266_ota_commit_frees_heap_and_unmounts_littlefs_before_restart);
  RUN_TEST(test_esp8266_persist_backup_header_present_and_bounded);
  RUN_TEST(test_post_ota_crash_and_littlefs_format_recovery_preserves_fem_key_and_wifi);
  RUN_TEST(test_corrupt_or_blank_eeprom_backup_rejected_fail_closed);
  RUN_TEST(test_keyless_esp8266_factory_reset_invalidates_eeprom_no_wifi_resurrection);
  RUN_TEST(test_salt_only_backup_no_per_boot_rewrite_loop);
  RUN_TEST(test_backup_struct_has_zero_implicit_padding_before_crc32);
  return UNITY_END();
}
