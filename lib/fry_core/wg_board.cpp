#include "wg_board.h"

#include <ArduinoJson.h>

#include <string.h>

namespace fry {

namespace {

void secureZero(void* p, size_t n) {
  volatile uint8_t* v = static_cast<volatile uint8_t*>(p);
  while (n--) *v++ = 0;
}

bool allZero(const uint8_t* p, size_t n) {
  uint8_t acc = 0;
  for (size_t i = 0; i < n; i++) acc |= p[i];
  return acc == 0;
}

}  // namespace

const char* wgBoardChip(const char* buildEnv) {
  if (!buildEnv) return nullptr;
  if (strcmp(buildEnv, "rp2040") == 0) return "rp2040";
  if (strcmp(buildEnv, "rp2350") == 0) return "rp2350";
  if (strcmp(buildEnv, "bk7231n") == 0) return "bk7231n";
  return nullptr;
}

bool wgGenerateKeypair(WgFillRandomFn rnd, WgX25519BaseFn base, WgKeypair* out) {
  if (!out) return false;
  secureZero(out, sizeof(*out));
  if (!rnd || !base) return false;

  rnd(out->priv, sizeof(out->priv));
  if (allZero(out->priv, sizeof(out->priv))) {
    wgWipeKeypair(out);
    return false;
  }
  clampX25519Private(out->priv);
  if (base(out->pub, out->priv) != 0 || allZero(out->pub, sizeof(out->pub))) {
    wgWipeKeypair(out);
    secureZero(out->pub, sizeof(out->pub));
    return false;
  }
  if (encodeWgKeyB64(out->priv, out->privB64, sizeof(out->privB64)) == 0 ||
      encodeWgKeyB64(out->pub, out->pubB64, sizeof(out->pubB64)) == 0) {
    secureZero(out, sizeof(*out));
    return false;
  }
  return true;
}

void wgWipeKeypair(WgKeypair* kp) {
  if (!kp) return;
  secureZero(kp->priv, sizeof(kp->priv));
  secureZero(kp->privB64, sizeof(kp->privB64));
}

bool parseWgProvisionJson(const char* json, size_t len, WgProvisionConfig* cfg) {
  if (!cfg) return false;
  *cfg = WgProvisionConfig();
  if (!json) {
    strncpy(cfg->rejectReason, "bad_json", sizeof(cfg->rejectReason) - 1);
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, json, len)) {
    strncpy(cfg->rejectReason, "bad_json", sizeof(cfg->rejectReason) - 1);
    return false;
  }

  WgProvisionRaw raw;
  raw.serverPub = doc["server"]["public_key"] | "";
  raw.endpointHost = doc["server"]["endpoint_host"] | "";
  raw.endpointPort = doc["server"]["endpoint_port"] | 0;
  raw.tunnelAddress = doc["peer"]["tunnel_address"] | "";

  JsonVariant psk = doc["peer"]["preshared_key"];
  raw.psk = psk.isNull() ? nullptr : psk.as<const char*>();

  JsonVariant ka = doc["peer"]["persistent_keepalive"];
  raw.keepaliveProvided = !ka.isNull();
  raw.keepaliveValue = ka | 0;

  const char* allowed[kWgMaxAllowedIps];
  int count = 0;
  for (JsonVariant v : doc["peer"]["allowed_ips"].as<JsonArray>()) {
    if (count >= kWgMaxAllowedIps) break;
    allowed[count++] = v.as<const char*>();
  }
  raw.allowedIps = allowed;
  raw.allowedIpsCount = count;

  *cfg = validateWgProvision(raw);
  return cfg->ok;
}

}  // namespace fry
