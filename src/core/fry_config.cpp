#include "fry_config.h"

#include <cstring>
#include <ctime>

#include "config.h"
#include "kv_store.h"
#include "wifi_config_read.h"

namespace fry_config {

// ── fry_wifi ──────────────────────────────────────────────────────────────

bool hasWifi() {
  KvStore p;
  p.begin("fry_wifi", true);
  bool has = p.isKey("ssid");
  p.end();
  return has;
}

bool getWifi(char* ssid, size_t ssidLen, char* pass, size_t passLen) {
  KvStore p;
  p.begin("fry_wifi", true);
  // Delegates to lib/fry_core/wifi_config_read.h so null/zero-len buffers never hit Preferences::getString().
  bool has = fry::readWifiCreds(p, ssid, ssidLen, pass, passLen);
  p.end();
  return has;
}

void setWifi(const char* ssid, const char* pass) {
  KvStore p;
  p.begin("fry_wifi", false);
  p.putString("ssid", ssid);
  p.putString("pass", pass ? pass : "");
  p.end();
}

void clearWifi() {
  KvStore p;
  p.begin("fry_wifi", false);
  p.clear();
  p.end();
}

// ── fry (device identity) ────────────────────────────────────────────────

String getWallet() {
  KvStore p;
  p.begin("fry", true);
  String v = p.getString("wallet", "");
  p.end();
  return v;
}

void setWallet(const char* wallet) {
  KvStore p;
  p.begin("fry", false);
  p.putString("wallet", wallet);
  p.end();
}

bool hasWallet() {
  KvStore p;
  p.begin("fry", true);
  bool has = p.isKey("wallet");
  p.end();
  return has;
}

bool getMinerKey(char* out, size_t outLen) {
  KvStore p;
  p.begin("fry", true);
  bool has = p.isKey("minerKey");
  if (out && outLen) { if (has) p.getString("minerKey", out, outLen); else out[0] = '\0'; }
  p.end();
  return has;
}

void setMinerKey(const char* key) {
  KvStore p;
  p.begin("fry", false);
  p.putString("minerKey", key);
  p.end();
}

bool getSalt(uint8_t out[16]) {
  KvStore p;
  p.begin("fry", true);
  bool has = p.isKey("salt") && p.getBytesLength("salt") == 16;
  if (has) p.getBytes("salt", out, 16);
  p.end();
  return has;
}

void setSalt(const uint8_t salt[16]) {
  KvStore p;
  p.begin("fry", false);
  p.putBytes("salt", salt, 16);
  p.end();
}

bool hasProvDone() {
  KvStore p;
  p.begin("fry", true);
  bool has = p.isKey("provDone") && p.getBool("provDone", false);
  p.end();
  return has;
}

void setProvDone() {
  KvStore p;
  p.begin("fry", false);
  p.putBool("provDone", true);
  p.end();
}

String getInstallId() {
  KvStore p;
  p.begin("fry", true);
  String v = p.getString("installId", "");
  p.end();
  return v;
}

void setInstallId(const char* id) {
  KvStore p;
  p.begin("fry", false);
  p.putString("installId", id);
  p.end();
}

bool hasInstallId() {
  KvStore p;
  p.begin("fry", true);
  bool has = p.isKey("installId");
  p.end();
  return has;
}

String getDeviceToken() {
  KvStore p;
  p.begin("fry", true);
  String v = p.getString("deviceToken", "");
  p.end();
  return v;
}

void setDeviceToken(const char* token) {
  KvStore p;
  p.begin("fry", false);
  p.putString("deviceToken", token);
  p.end();
}

String getApiBase() {
  KvStore p;
  p.begin("fry", true);
  String v = p.getString("apiBase", "");
  p.end();
  if (v.length() == 0) return String(HARDWAREAPI_BASE);
  return v;
}

void setApiBase(const char* base) {
  KvStore p;
  p.begin("fry", false);
  p.putString("apiBase", base);
  p.end();
}

bool getKeyOk() {
  KvStore p;
  p.begin("fry", true);
  bool ok = p.isKey("keyOk") && p.getBool("keyOk", false);
  p.end();
  return ok;
}

void setKeyOk(bool ok) {
  KvStore p;
  p.begin("fry", false);
  p.putBool("keyOk", ok);
  p.end();
}

String getKeySrc() {
  KvStore p;
  p.begin("fry", true);
  String v = p.getString("keySrc", "");
  p.end();
  return v;
}

void setKeySrc(const char* src) {
  KvStore p;
  p.begin("fry", false);
  p.putString("keySrc", src);
  p.end();
}

String getApCode() {
  KvStore p;
  p.begin("fry", true);
  String v = p.getString("apCode", "");
  p.end();
  return v;
}

void setApCode(const char* code) {
  KvStore p;
  p.begin("fry", false);
  p.putString("apCode", code);
  p.end();
}

void clearInstallation() {
  KvStore p;
  p.begin("fry", false);
  p.remove("installId");
  p.remove("deviceToken");
  p.end();
}

// ── fry_vpn ───────────────────────────────────────────────────────────────

String getWgPriv() {
  KvStore p;
  p.begin("fry_vpn", true);
  String v = p.getString("wgPriv", "");
  p.end();
  return v;
}
void setWgPriv(const char* v) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putString("wgPriv", v);
  p.end();
}

String getWgPub() {
  KvStore p;
  p.begin("fry_vpn", true);
  String v = p.getString("wgPub", "");
  p.end();
  return v;
}
void setWgPub(const char* v) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putString("wgPub", v);
  p.end();
}

String getWgPeerPub() {
  KvStore p;
  p.begin("fry_vpn", true);
  String v = p.getString("wgPeerPub", "");
  p.end();
  return v;
}
void setWgPeerPub(const char* v) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putString("wgPeerPub", v);
  p.end();
}

String getWgPsk() {
  KvStore p;
  p.begin("fry_vpn", true);
  String v = p.getString("wgPsk", "");
  p.end();
  return v;
}
void setWgPsk(const char* v) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putString("wgPsk", v);
  p.end();
}

String getWgEndpoint() {
  KvStore p;
  p.begin("fry_vpn", true);
  String v = p.getString("wgEndpoint", "");
  p.end();
  return v;
}
void setWgEndpoint(const char* v) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putString("wgEndpoint", v);
  p.end();
}

uint32_t getWgPort() {
  KvStore p;
  p.begin("fry_vpn", true);
  uint32_t v = p.getUInt("wgPort", 51820);
  p.end();
  return v;
}
void setWgPort(uint32_t v) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putUInt("wgPort", v);
  p.end();
}

String getWgAddr() {
  KvStore p;
  p.begin("fry_vpn", true);
  String v = p.getString("wgAddr", "");
  p.end();
  return v;
}
void setWgAddr(const char* v) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putString("wgAddr", v);
  p.end();
}

uint32_t getSocksPort() {
  KvStore p;
  p.begin("fry_vpn", true);
  uint32_t v = p.getUInt("socksPort", SOCKS5_PORT);
  p.end();
  return v;
}
void setSocksPort(uint32_t v) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putUInt("socksPort", v);
  p.end();
}

String getWgAllowed() {
  KvStore p;
  p.begin("fry_vpn", true);
  String v = p.getString("wgAllowed", "");
  p.end();
  return v;
}
void setWgAllowed(const char* csv) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putString("wgAllowed", csv);
  p.end();
}

uint32_t getWgKeepalive() {
  KvStore p;
  p.begin("fry_vpn", true);
  uint32_t v = p.getUInt("wgKeepalive", 25);
  p.end();
  return v;
}
void setWgKeepalive(uint32_t v) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putUInt("wgKeepalive", v);
  p.end();
}

uint32_t getWgProvAt() {
  KvStore p;
  p.begin("fry_vpn", true);
  uint32_t v = p.getUInt("wgProvAt", 0);
  p.end();
  return v;
}
void setWgProvAt(uint32_t epochS) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putUInt("wgProvAt", epochS);
  p.end();
}

void setWgKeypair(const char* priv, const char* pub) {
  KvStore p;
  p.begin("fry_vpn", false);
  p.putString("wgPriv", priv);
  p.putString("wgPub", pub);
  p.end();
}

void setWgProvisioned(const char* peerPub, const char* psk, const char* endpointHost,
                      uint16_t endpointPort, const char* addrCidr, const char* allowedCsv,
                      uint32_t keepaliveS) {
  setWgPsk(psk);
  setWgEndpoint(endpointHost);
  setWgPort(endpointPort);
  setWgAddr(addrCidr);
  setWgAllowed(allowedCsv);
  setWgKeepalive(keepaliveS);
  setWgPeerPub(peerPub);  // hasVpnConfig()'s existing commit marker
  setWgProvAt(static_cast<uint32_t>(time(nullptr)));  // the new production-trust gate, written LAST
}

bool hasVpnConfig() {
  KvStore p;
  p.begin("fry_vpn", true);
  bool has = p.isKey("wgPeerPub") && p.isKey("wgEndpoint");
  p.end();
  return has;
}

void clearVpn() {
  KvStore p;
  p.begin("fry_vpn", false);
  p.clear();
  p.end();
}

// ── fry_ota ───────────────────────────────────────────────────────────────

String getOtaPending() {
  KvStore p;
  p.begin("fry_ota", true);
  String v = p.getString("pending", "");
  p.end();
  return v;
}
void setOtaPending(const char* version) {
  KvStore p;
  p.begin("fry_ota", false);
  p.putString("pending", version);
  p.end();
}
void clearOtaPending() {
  KvStore p;
  p.begin("fry_ota", false);
  p.remove("pending");
  p.end();
}

String getOtaUrl() {
  KvStore p;
  p.begin("fry_ota", true);
  String v = p.getString("url", "");
  p.end();
  return v;
}
void setOtaUrl(const char* url) {
  KvStore p;
  p.begin("fry_ota", false);
  if (url && strlen(url) > 0) {
    p.putString("url", url);
  } else {
    p.remove("url");  // empty string restores the compiled default, per PROTOCOL.md section 7
  }
  p.end();
}

uint8_t getOtaBootFails() {
  KvStore p;
  p.begin("fry_ota", true);
  uint8_t v = p.getUChar("bootfails", 0);
  p.end();
  return v;
}
void setOtaBootFails(uint8_t v) {
  KvStore p;
  p.begin("fry_ota", false);
  p.putUChar("bootfails", v);
  p.end();
}
void clearOtaBootFails() {
  KvStore p;
  p.begin("fry_ota", false);
  p.remove("bootfails");
  p.end();
}

String getOtaBadVer() {
  KvStore p;
  p.begin("fry_ota", true);
  String v = p.getString("badver", "");
  p.end();
  return v;
}
uint8_t getOtaBadN() {
  KvStore p;
  p.begin("fry_ota", true);
  uint8_t v = p.getUChar("badn", 0);
  p.end();
  return v;
}
void setOtaStrikes(const char* version, uint8_t strikes) {
  KvStore p;
  p.begin("fry_ota", false);
  if (version && version[0]) {
    p.putString("badver", version);
    p.putUChar("badn", strikes);
  } else {
    p.remove("badver");
    p.remove("badn");
  }
  p.end();
}

bool getOtaPlannedRestart() {
  KvStore p;
  p.begin("fry_ota", true);
  bool v = p.isKey("planrst") && p.getBool("planrst", false);
  p.end();
  return v;
}
void setOtaPlannedRestart(bool planned) {
  KvStore p;
  p.begin("fry_ota", false);
  if (planned) {
    p.putBool("planrst", true);
  } else {
    p.remove("planrst");
  }
  p.end();
}

bool getOtaRolledBack() {
  KvStore p;
  p.begin("fry_ota", true);
  bool v = p.isKey("rbk") && p.getBool("rbk", false);
  p.end();
  return v;
}
void setOtaRolledBack(bool rolledBack) {
  KvStore p;
  p.begin("fry_ota", false);
  if (rolledBack) {
    p.putBool("rbk", true);
  } else {
    p.remove("rbk");
  }
  p.end();
}

// ── factory reset ─────────────────────────────────────────────────────────

void factoryReset() {
  clearWifi();

  // fry namespace: remove wallet/provDone/installId/deviceToken but PRESERVE salt + minerKey.
  KvStore p;
  p.begin("fry", false);
  p.remove("wallet");
  p.remove("provDone");
  p.remove("installId");
  p.remove("deviceToken"); p.remove("shdwInstallId"); p.remove("shdwDevToken");  // + the heal's shadow copy of that pair
  p.end();

  clearVpn();

  KvStore o;
  o.begin("fry_ota", false);
  o.clear();
  o.end(); FRY_OLOSTEP_ON_FACTORY_RESET()
}

// The stale-token heal's shadow copy of the installation pair (src/core/hardwareapi_client.cpp kShadowId and
// kShadowToken: the same two key names). A new key or a factory reset empties the live pair on purpose, and boot
// recovery would put the shadow pair back into it. NOT part of clearInstallation(): the heal itself clears the live
// pair right after it stashed the shadows.
void clearIdentityShadows() {
  KvStore p;
  p.begin("fry", false);
  if (p.isKey("shdwInstallId")) p.remove("shdwInstallId");  // only an erase when the key exists: no NVS error line
  if (p.isKey("shdwDevToken")) p.remove("shdwDevToken");
  p.end();
}

// The install-attempt record, the boot-fail write check and the quarantine note (src/core/ota_client.cpp,
// lib/fry_core/ota_confirm.h) live below the factory reset on purpose: tools/test_factory_reset_consent.py pins
// the line of the macro in factoryReset(), so nothing may be added above it.
#if !defined(ARDUINO_ARCH_ESP8266)  // the install-attempt record is used by the ESP32 family only
String getOtaAttempts() {
  KvStore p;
  p.begin("fry_ota", true);
  String v = p.getString("att", "");
  p.end();
  return v;
}
bool setOtaAttempts(const char* record) {
  KvStore p;
  p.begin("fry_ota", false);
  const bool ok = p.putString("att", record ? record : "") > 0;  // 0 bytes written: the write failed
  p.end();
  return ok;
}
bool setOtaBootFailsChecked(uint8_t v) {
  KvStore p;
  p.begin("fry_ota", false);
  const bool ok = p.putUChar("bootfails", v) > 0;
  p.end();
  return ok;
}
void clearOtaAttempts() {
  KvStore p;
  p.begin("fry_ota", false);
  p.remove("att");
  p.end();
}
String getOtaQuarantined() {
  KvStore p;
  p.begin("fry_ota", true);
  String v = p.getString("qver", "");
  p.end();
  return v;
}
void setOtaQuarantined(const char* version) {
  KvStore p;
  p.begin("fry_ota", false);
  if (version && version[0]) {
    p.putString("qver", version);
  } else {
    p.remove("qver");
  }
  p.end();
}
#endif

}  // namespace fry_config
