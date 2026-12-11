// PrefsStore — Preferences-compatible LittleFS JSON store (ESP8266 port; see prefs_store.h).
// Mirrors critical identity (minerKey, salt, wallet, provDone, keyOk, keySrc, installId) and Wi-Fi
// credentials into the dedicated 4 KB EEPROM sector (_EEPROM_start = 0x405FB000 in eagle.flash.4m1m.ld,
// disjoint from LittleFS 0x40500000..0x405FA000) with IEEE CRC32 protection, releasing the 512 B
// DRAM buffer immediately after every read/write so it is never held idle.
#include "prefs_store.h"

#include "esp8266_persist_backup.h"
#include "flash_fmt.h"

#include <ArduinoJson.h>
#include <EEPROM.h>
#include <LittleFS.h>
#include <libb64/cdecode.h>
#include <libb64/cencode.h>
#include <new>

static uint8_t s_fs_flags = 0;  // bit0 = mounted, bit1 = recovery checked
static constexpr uint8_t kFsMounted = 1u << 0;
static constexpr uint8_t kFsRecoveryChecked = 1u << 1;

static JsonDocument& doc_of(void* p) { return *(JsonDocument*)p; }

static const char* load_pstr(char* buf, size_t cap, PGM_P p) {
  strncpy_P(buf, p, cap - 1);
  buf[cap - 1] = '\0';
  return buf;
}

static bool is_critical_ns(const char* ns) {
  return ns && (strcmp_P(ns, PSTR("fry")) == 0 || strcmp_P(ns, PSTR("fry_wifi")) == 0);
}

static bool write_json_atomic(const char* path, const JsonDocument& doc) {
  char tmp[56];
  FRY_SNPRINTF(tmp, sizeof(tmp), "%s.tmp", path);
  File f = LittleFS.open(tmp, "w");
  if (!f) return false;
  serializeJson(doc, f);
  f.flush();
  f.close();
  if (!LittleFS.rename(tmp, path)) {
    LittleFS.remove(tmp);
    return false;
  }
  return true;
}

static bool read_json_file(const char* path, JsonDocument& doc) {
  doc.clear();
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  DeserializationError e = deserializeJson(doc, f);
  f.close();
  if (e) {
    doc.clear();
    return false;
  }
  return true;
}

static bool decode_b64_salt(const char* s, uint8_t out[16]) {
  if (!s || strncmp_P(s, PSTR("b64:"), 4) != 0) return false;
  s += 4;
  size_t slen = strlen(s);
  char tmp[32];
  if (slen > 28) return false;
  base64_decodestate st;
  base64_init_decodestate(&st);
  int n = base64_decode_block(s, slen, tmp, &st);
  if (n != 16) return false;
  memcpy(out, tmp, 16);
  return true;
}

static void encode_b64_salt(const uint8_t in[16], char out[32]) {
  memcpy_P(out, PSTR("b64:"), 4);
  base64_encodestate st;
  base64_init_encodestate(&st);
  int n = base64_encode_block(reinterpret_cast<const char*>(in), 16, out + 4, &st);
  n += base64_encode_blockend(out + 4 + n, &st);
  while (n > 0 && (out[4 + n - 1] == '\n' || out[4 + n - 1] == '\r')) n--;
  out[4 + n] = '\0';
}

static bool read_eeprom_backup(fry::Esp8266IdentityBackup& out) {
  EEPROM.begin(fry::kEsp8266EepromBytes);
  EEPROM.get(0, out);
  EEPROM.end();
  return fry::esp8266BackupValid(out);
}

static bool write_eeprom_raw(const fry::Esp8266IdentityBackup& rec) {
  EEPROM.begin(fry::kEsp8266EepromBytes);
  EEPROM.put(0, rec);
  const bool ok = EEPROM.end();
  if (!ok) Serial.printf_P(PSTR("[prefs] EEPROM commit failed\n"));
  return ok;
}

static void write_eeprom_backup_if_changed(const fry::Esp8266IdentityBackup& rec) {
  fry::Esp8266IdentityBackup* cur = new (std::nothrow) fry::Esp8266IdentityBackup();
  if (!cur) return;  // OOM: skip rather than forcing an unnecessary EEPROM write
  const bool same = read_eeprom_backup(*cur) && memcmp(cur, &rec, sizeof(rec)) == 0;
  delete cur;
  if (same) return;
  write_eeprom_raw(rec);
}

static void invalidate_eeprom_backup_if_valid() {
  fry::Esp8266IdentityBackup* cur = new (std::nothrow) fry::Esp8266IdentityBackup();
  if (!cur) return;
  if (read_eeprom_backup(*cur)) {
    fry::esp8266BackupInvalidate(*cur);
    write_eeprom_raw(*cur);
  }
  delete cur;
}

static void format_ns_path(char* out, size_t cap, PGM_P nsP) {
  char nsBuf[12];
  strncpy_P(nsBuf, nsP, sizeof(nsBuf) - 1);
  nsBuf[sizeof(nsBuf) - 1] = '\0';
  snprintf_P(out, cap, PSTR("/fry_ns_%s.json"), nsBuf);
}

static bool build_backup_from_fs(fry::Esp8266IdentityBackup& rec, bool* fsHasKey, bool* fsHasSalt,
                                 bool* fsHasWifi) {
  fry::esp8266BackupInit(rec);
  *fsHasKey = false;
  *fsHasSalt = false;
  *fsHasWifi = false;
  JsonDocument* d = new (std::nothrow) JsonDocument();
  if (!d) return false;

  char path[32];
  char kbuf[12];
  format_ns_path(path, sizeof(path), PSTR("fry"));
  if (read_json_file(path, *d)) {
    JsonVariant v;
    v = (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("minerKey"))];
    if (v.is<const char*>() && v.as<const char*>()[0]) {
      strlcpy(rec.minerKey, v.as<const char*>(), sizeof(rec.minerKey));
      rec.flags |= fry::kBackupHasKey;
      *fsHasKey = true;
    }
    v = (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("salt"))];
    if (v.is<const char*>() && decode_b64_salt(v.as<const char*>(), rec.salt)) {
      rec.flags |= fry::kBackupHasSalt;
      *fsHasSalt = true;
    }
    v = (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("wallet"))];
    if (v.is<const char*>() && v.as<const char*>()[0]) {
      strlcpy(rec.wallet, v.as<const char*>(), sizeof(rec.wallet));
      rec.flags |= fry::kBackupHasWallet;
    }
    v = (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("provDone"))];
    if (v.is<bool>() && v.as<bool>()) {
      rec.flags |= fry::kBackupProvDone;
    }
    v = (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("keyOk"))];
    if (v.is<bool>() && v.as<bool>()) {
      rec.flags |= fry::kBackupKeyOk;
    }
    v = (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("keySrc"))];
    if (v.is<const char*>() && strcmp_P(v.as<const char*>(), PSTR("user")) == 0) {
      rec.flags |= fry::kBackupKeySrcUser;
    }
    v = (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("installId"))];
    if (v.is<const char*>() && v.as<const char*>()[0]) {
      strlcpy(rec.installId, v.as<const char*>(), sizeof(rec.installId));
      rec.flags |= fry::kBackupHasInstallId;
    }
  }

  format_ns_path(path, sizeof(path), PSTR("fry_wifi"));
  if (read_json_file(path, *d)) {
    JsonVariant vs = (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("ssid"))];
    const char* ssid = vs.is<const char*>() ? vs.as<const char*>() : nullptr;
    JsonVariant vp = (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("pass"))];
    const char* pass = vp.is<const char*>() ? vp.as<const char*>() : nullptr;
    if (ssid && ssid[0]) {
      strlcpy(rec.ssid, ssid, sizeof(rec.ssid));
      strlcpy(rec.pass, pass ? pass : "", sizeof(rec.pass));
      rec.flags |= fry::kBackupHasWifi;
      *fsHasWifi = true;
    }
  }
  delete d;
  fry::esp8266BackupSeal(rec);
  return true;
}

static bool restore_fs_from_backup(const fry::Esp8266IdentityBackup& rec, bool restoreFry, bool restoreWifi) {
  JsonDocument* d = new (std::nothrow) JsonDocument();
  if (!d) return false;

  bool ok = true;
  char path[32];
  char kbuf[12];
  if (restoreFry) {
    format_ns_path(path, sizeof(path), PSTR("fry"));
    read_json_file(path, *d);
    if ((rec.flags & fry::kBackupHasKey) && rec.minerKey[0]) {
      (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("minerKey"))] = rec.minerKey;
    }
    if (rec.flags & fry::kBackupHasSalt) {
      char b64[32];
      encode_b64_salt(rec.salt, b64);
      (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("salt"))] = b64;
    }
    if ((rec.flags & fry::kBackupHasWallet) && rec.wallet[0]) {
      (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("wallet"))] = rec.wallet;
    }
    if (rec.flags & fry::kBackupProvDone) (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("provDone"))] = true;
    if (rec.flags & fry::kBackupKeyOk) (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("keyOk"))] = true;
    if (rec.flags & fry::kBackupKeySrcUser) {
      char ubuf[8];
      (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("keySrc"))] = load_pstr(ubuf, sizeof(ubuf), PSTR("user"));
    }
    if ((rec.flags & fry::kBackupHasInstallId) && rec.installId[0]) {
      (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("installId"))] = rec.installId;
    }
    if (!write_json_atomic(path, *d)) ok = false;
  }

  if (restoreWifi && (rec.flags & fry::kBackupHasWifi) && rec.ssid[0]) {
    format_ns_path(path, sizeof(path), PSTR("fry_wifi"));
    d->clear();
    (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("ssid"))] = rec.ssid;
    (*d)[load_pstr(kbuf, sizeof(kbuf), PSTR("pass"))] = rec.pass;
    if (!write_json_atomic(path, *d)) ok = false;
  }
  delete d;
  return ok;
}

static void recover_from_backup_if_needed(bool formatted) {
  fry::Esp8266IdentityBackup* eep = new (std::nothrow) fry::Esp8266IdentityBackup();
  fry::Esp8266IdentityBackup* fsRec = new (std::nothrow) fry::Esp8266IdentityBackup();
  if (!eep || !fsRec) {
    delete eep;
    delete fsRec;
    return;
  }
  const bool haveBackup = read_eeprom_backup(*eep);
  bool fsHasKey = false;
  bool fsHasSalt = false;
  bool fsHasWifi = false;
  if (build_backup_from_fs(*fsRec, &fsHasKey, &fsHasSalt, &fsHasWifi)) {
    if (haveBackup && fry::esp8266BackupNeedsRestore(fsHasKey, fsHasSalt, fsHasWifi, formatted, *eep)) {
      const bool needFry = formatted || ((eep->flags & fry::kBackupHasKey) && !fsHasKey) ||
                           ((eep->flags & fry::kBackupHasSalt) && !fsHasSalt);
      const bool needWifi = formatted || ((eep->flags & fry::kBackupHasWifi) && !fsHasWifi);
      const bool ok = restore_fs_from_backup(*eep, needFry, needWifi);
      Serial.printf_P(ok ? PSTR("[prefs] restored identity/wifi from EEPROM backup (fmt=%u)\n")
                         : PSTR("[prefs] EEPROM backup restore FAILED (fmt=%u)\n"),
                      formatted ? 1u : 0u);
    } else if (!haveBackup && fry::esp8266BackupHasAnyIdentity(*fsRec)) {
      // Seed backup for boards upgraded from pre-backup firmware before their next OTA.
      write_eeprom_backup_if_changed(*fsRec);
    }
  }
  delete eep;
  delete fsRec;
}

static bool fs_ensure() {
  if (s_fs_flags & kFsMounted) return true;
  // Retry mount before ever formatting: an ungraceful post-OTA reset must not silently wipe LittleFS.
  for (int attempt = 0; attempt < 3; attempt++) {
    if (LittleFS.begin()) {
      s_fs_flags |= kFsMounted;
      break;
    }
    yield();
    delay(50);
  }
  bool formatted = false;
  if (!(s_fs_flags & kFsMounted)) {  // all retries failed: format once, retry
    LittleFS.format();
    if (LittleFS.begin()) {
      s_fs_flags |= kFsMounted;
      formatted = true;
    }
  }
  if ((s_fs_flags & kFsMounted) && !(s_fs_flags & kFsRecoveryChecked)) {
    s_fs_flags |= kFsRecoveryChecked;
    recover_from_backup_if_needed(formatted);
  }
  return (s_fs_flags & kFsMounted) != 0;
}

void PrefsStore::flushAndUnmount() {
  if (!(s_fs_flags & kFsMounted)) return;
  LittleFS.end();
  s_fs_flags = (uint8_t)(s_fs_flags & ~kFsMounted);
}

void PrefsStore::syncIdentityBackup() {
  if (!fs_ensure()) return;
  fry::Esp8266IdentityBackup* rec = new (std::nothrow) fry::Esp8266IdentityBackup();
  if (!rec) return;
  bool fsHasKey = false;
  bool fsHasSalt = false;
  bool fsHasWifi = false;
  if (build_backup_from_fs(*rec, &fsHasKey, &fsHasSalt, &fsHasWifi)) {
    if (fry::esp8266BackupHasAnyIdentity(*rec)) {
      write_eeprom_backup_if_changed(*rec);
    } else {
      invalidate_eeprom_backup_if_valid();
    }
  }
  delete rec;
}

bool PrefsStore::begin(const char* ns, bool readOnly) {
  if (_open) end();
  if (!fs_ensure()) return false;
  FRY_SNPRINTF(_path, sizeof(_path), "/fry_ns_%s.json", ns);
  _readOnly = readOnly;
  _criticalNs = is_critical_ns(ns);
  _wroteCritical = false;
  _doc = new (std::nothrow) JsonDocument();
  if (!_doc) return false;
  load();
  _open = true;
  _dirty = false;
  return true;
}

bool PrefsStore::load() {
  // Drop a stale <path>.tmp left by a write interrupted before its atomic rename.
  char tmp[56];
  FRY_SNPRINTF(tmp, sizeof(tmp), "%s.tmp", _path);
  if (LittleFS.exists(tmp)) LittleFS.remove(tmp);
  File f = LittleFS.open(_path, "r");
  if (!f) return false;
  DeserializationError e = deserializeJson(doc_of(_doc), f);
  f.close();
  if (e) doc_of(_doc).clear();  // corrupt file -> defaults
  return !e;
}

bool PrefsStore::save() {
  if (_readOnly) return false;
  // Crash-safe write: serialize to <path>.tmp, flush+close, then atomically rename over <path>.
  // A reset mid-write leaves either the complete old file or the complete new file — never a
  // truncated one (open(_path,"w") would truncate the live file before the new content lands).
  if (!write_json_atomic(_path, doc_of(_doc))) return false;
  _dirty = false;
  if (_criticalNs) _wroteCritical = true;
  return true;
}

void PrefsStore::end() {
  if (!_open) return;
  if (_dirty) save();
  const bool needSync = _wroteCritical;
  delete (JsonDocument*)_doc;
  _doc = nullptr;
  _open = false;
  _criticalNs = false;
  _wroteCritical = false;
  if (needSync) syncIdentityBackup();
}

String PrefsStore::getString(const char* key, const String& defaultValue) {
  if (!_open) return defaultValue;
  JsonVariant v = doc_of(_doc)[key];
  if (v.is<const char*>()) return String(v.as<const char*>());
  return defaultValue;
}

size_t PrefsStore::getString(const char* key, char* value, size_t maxLen) {
  if (!value || maxLen == 0) return 0;
  String s = getString(key, "");
  strlcpy(value, s.c_str(), maxLen);
  return strlen(value);
}

size_t PrefsStore::putString(const char* key, const char* value) {
  if (!_open || _readOnly) return 0;
  doc_of(_doc)[key] = value;
  return save() ? strlen(value) : 0;
}

bool PrefsStore::getBool(const char* key, bool defaultValue) {
  if (!_open) return defaultValue;
  JsonVariant v = doc_of(_doc)[key];
  return v.is<bool>() ? v.as<bool>() : defaultValue;
}
size_t PrefsStore::putBool(const char* key, bool value) {
  if (!_open || _readOnly) return 0;
  doc_of(_doc)[key] = value;
  return save() ? 1 : 0;
}

int32_t PrefsStore::getInt(const char* key, int32_t defaultValue) {
  if (!_open) return defaultValue;
  JsonVariant v = doc_of(_doc)[key];
  return v.is<int32_t>() ? v.as<int32_t>() : defaultValue;
}
size_t PrefsStore::putInt(const char* key, int32_t value) {
  if (!_open || _readOnly) return 0;
  doc_of(_doc)[key] = value;
  return save() ? 4 : 0;
}

uint32_t PrefsStore::getUInt(const char* key, uint32_t defaultValue) {
  if (!_open) return defaultValue;
  JsonVariant v = doc_of(_doc)[key];
  return v.is<uint32_t>() ? v.as<uint32_t>() : defaultValue;
}
size_t PrefsStore::putUInt(const char* key, uint32_t value) {
  if (!_open || _readOnly) return 0;
  doc_of(_doc)[key] = value;
  return save() ? 4 : 0;
}

uint8_t PrefsStore::getUChar(const char* key, uint8_t defaultValue) {
  return (uint8_t)getUInt(key, defaultValue);
}
size_t PrefsStore::putUChar(const char* key, uint8_t value) { return putUInt(key, value) ? 1 : 0; }

// Binary values: stored as "b64:<base64>" strings.
size_t PrefsStore::putBytes(const char* key, const void* value, size_t len) {
  if (!_open || _readOnly) return 0;
  size_t b64cap = ((len + 2) / 3) * 4 + 8;
  char* b64 = (char*)malloc(b64cap + 4);
  if (!b64) return 0;
  memcpy_P(b64, PSTR("b64:"), 4);
  base64_encodestate st;
  base64_init_encodestate(&st);
  int n = base64_encode_block((const char*)value, len, b64 + 4, &st);
  n += base64_encode_blockend(b64 + 4 + n, &st);
  while (n > 0 && (b64[4 + n - 1] == '\n' || b64[4 + n - 1] == '\r')) n--;  // libb64 trailing NL
  b64[4 + n] = 0;
  doc_of(_doc)[key] = b64;
  free(b64);
  return save() ? len : 0;
}

size_t PrefsStore::getBytes(const char* key, void* buf, size_t maxLen) {
  if (!_open) return 0;
  JsonVariant v = doc_of(_doc)[key];
  if (!v.is<const char*>()) return 0;
  const char* s = v.as<const char*>();
  if (strncmp_P(s, PSTR("b64:"), 4) != 0) return 0;
  s += 4;
  size_t slen = strlen(s);
  char* tmp = (char*)malloc(slen + 4);
  if (!tmp) return 0;
  base64_decodestate st;
  base64_init_decodestate(&st);
  int n = base64_decode_block(s, slen, tmp, &st);
  size_t out = (n < 0) ? 0 : ((size_t)n > maxLen ? maxLen : (size_t)n);
  if (out) memcpy(buf, tmp, out);
  free(tmp);
  return out;
}

size_t PrefsStore::getBytesLength(const char* key) {
  if (!_open) return 0;
  JsonVariant v = doc_of(_doc)[key];
  if (!v.is<const char*>()) return 0;
  const char* s = v.as<const char*>();
  if (strncmp_P(s, PSTR("b64:"), 4) != 0) return 0;
  size_t slen = strlen(s + 4), pad = 0;
  if (slen >= 1 && s[4 + slen - 1] == '=') pad++;
  if (slen >= 2 && s[4 + slen - 2] == '=') pad++;
  return (slen / 4) * 3 - pad;
}

bool PrefsStore::isKey(const char* key) {
  if (!_open) return false;
  return !doc_of(_doc)[key].isNull();
}

bool PrefsStore::remove(const char* key) {
  if (!_open || _readOnly) return false;
  doc_of(_doc).remove(key);
  return save();
}

bool PrefsStore::clear() {
  if (!_open || _readOnly) return false;
  doc_of(_doc).clear();
  LittleFS.remove(_path);
  if (_criticalNs) _wroteCritical = true;
  return true;
}
