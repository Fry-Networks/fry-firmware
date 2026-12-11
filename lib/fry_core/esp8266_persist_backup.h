#pragma once
// Pure CRC32-protected identity + Wi-Fi backup codec for ESP8266's dedicated EEPROM sector
// (_EEPROM_start = 0x405FB000 in eagle.flash.4m1m.ld, 4 KB, disjoint from LittleFS 0x40500000..0x405FA000
// and OTA staging). Header-only, zero heap, zero static tables, zero Arduino includes so host tests
// and ESP8266 share the exact same byte layout and CRC32 check.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace fry {

constexpr uint32_t kEsp8266BackupMagic = 0x46525942u;  // "FRYB"
constexpr uint16_t kEsp8266BackupVersion = 1u;
constexpr size_t kEsp8266EepromBytes = 512u;

enum Esp8266BackupFlags : uint16_t {
  kBackupHasKey = 1u << 0,
  kBackupHasSalt = 1u << 1,
  kBackupHasWifi = 1u << 2,
  kBackupHasWallet = 1u << 3,
  kBackupProvDone = 1u << 4,
  kBackupKeyOk = 1u << 5,
  kBackupKeySrcUser = 1u << 6,
  kBackupHasInstallId = 1u << 7,
};

struct Esp8266IdentityBackup {
  uint32_t magic;
  uint16_t version;
  uint16_t flags;
  char minerKey[40];
  uint8_t salt[16];
  char ssid[33];
  char pass[65];
  char wallet[60];
  char installId[40];
  uint16_t reserved;
  uint32_t crc32;
};

static_assert(sizeof(Esp8266IdentityBackup) <= kEsp8266EepromBytes,
              "Esp8266IdentityBackup must fit inside 512-byte EEPROM buffer");
static_assert(offsetof(Esp8266IdentityBackup, reserved) ==
                  offsetof(Esp8266IdentityBackup, installId) + sizeof(((Esp8266IdentityBackup*)0)->installId),
              "No implicit padding before reserved");
static_assert(offsetof(Esp8266IdentityBackup, crc32) ==
                  offsetof(Esp8266IdentityBackup, reserved) + sizeof(uint16_t),
              "No implicit padding before crc32");
static_assert(sizeof(Esp8266IdentityBackup) == offsetof(Esp8266IdentityBackup, crc32) + sizeof(uint32_t),
              "No trailing padding in Esp8266IdentityBackup");

// Bitwise IEEE 802.3 CRC-32 (0xEDB88320): zero 1 KB lookup table, zero .rodata cost on ESP8266.
inline uint32_t esp8266BackupCrc32(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (uint8_t b = 0; b < 8; b++) {
      const uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
      crc = (crc >> 1) ^ (0xEDB88320u & mask);
    }
  }
  return ~crc;
}

inline void esp8266BackupInit(Esp8266IdentityBackup& rec) {
  memset(&rec, 0, sizeof(rec));
  rec.magic = kEsp8266BackupMagic;
  rec.version = kEsp8266BackupVersion;
}

inline void esp8266BackupSeal(Esp8266IdentityBackup& rec) {
  rec.magic = kEsp8266BackupMagic;
  rec.version = kEsp8266BackupVersion;
  rec.minerKey[sizeof(rec.minerKey) - 1] = '\0';
  rec.ssid[sizeof(rec.ssid) - 1] = '\0';
  rec.pass[sizeof(rec.pass) - 1] = '\0';
  rec.wallet[sizeof(rec.wallet) - 1] = '\0';
  rec.installId[sizeof(rec.installId) - 1] = '\0';
  rec.reserved = 0u;
  rec.crc32 = esp8266BackupCrc32(reinterpret_cast<const uint8_t*>(&rec),
                                 offsetof(Esp8266IdentityBackup, crc32));
}

inline void esp8266BackupInvalidate(Esp8266IdentityBackup& rec) {
  memset(&rec, 0, sizeof(rec));
}

inline bool esp8266BackupHasNul(const char* s, size_t cap) {
  for (size_t i = 0; i < cap; i++) {
    if (s[i] == '\0') return true;
  }
  return false;
}

inline bool esp8266BackupValid(const Esp8266IdentityBackup& rec) {
  if (rec.magic != kEsp8266BackupMagic || rec.version != kEsp8266BackupVersion) return false;
  const uint32_t expect = esp8266BackupCrc32(reinterpret_cast<const uint8_t*>(&rec),
                                             offsetof(Esp8266IdentityBackup, crc32));
  if (rec.crc32 != expect) return false;
  if (!esp8266BackupHasNul(rec.minerKey, sizeof(rec.minerKey))) return false;
  if (!esp8266BackupHasNul(rec.ssid, sizeof(rec.ssid))) return false;
  if (!esp8266BackupHasNul(rec.pass, sizeof(rec.pass))) return false;
  if (!esp8266BackupHasNul(rec.wallet, sizeof(rec.wallet))) return false;
  if (!esp8266BackupHasNul(rec.installId, sizeof(rec.installId))) return false;
  if ((rec.flags & kBackupHasKey) && rec.minerKey[0] == '\0') return false;
  if ((rec.flags & kBackupHasWifi) && rec.ssid[0] == '\0') return false;
  return true;
}

inline bool esp8266BackupHasAnyIdentity(const Esp8266IdentityBackup& rec) {
  return (rec.flags & (kBackupHasKey | kBackupHasSalt | kBackupHasWifi | kBackupHasWallet)) != 0;
}

inline bool esp8266BackupNeedsRestore(bool fsHasKey, bool fsHasSalt, bool fsHasWifi, bool fsFormatted,
                                      const Esp8266IdentityBackup& rec) {
  if (!esp8266BackupValid(rec) || !esp8266BackupHasAnyIdentity(rec)) return false;
  if (fsFormatted) return true;
  if ((rec.flags & kBackupHasKey) && !fsHasKey) return true;
  if ((rec.flags & kBackupHasSalt) && !fsHasSalt) return true;
  if ((rec.flags & kBackupHasWifi) && !fsHasWifi) return true;
  return false;
}

}  // namespace fry
