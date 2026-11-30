// Built only by the Pico / BK7231N envs (platformio.boards.ini defines FRY_BOARDS_PORT); the ESP envs compile all of src/.
#if defined(FRY_BOARDS_PORT)
// Real WireGuard for the rpipicow, rpipico2w and bk7231n boards, replacing src/boards/vpn_none.cpp in those three envs. It is the
// ESP32 family's endpoint (src/esp32/vpn_wireguard.cpp + src/esp32/wg_provision_client.cpp) on the same library, droscy/esp_wireguard
// 0.4.5, and the same server contract:
//   * once the board holds a device token (it has registered), a clock (NTP) and enough heap, it makes an x25519 keypair, persists it,
//     and POSTs {apiBase}/vpn/v1/wireguard/{minerKey}/peer with the Bearer device token and {public_key, firmware_version, chip};
//   * the 2xx answer (server.public_key / endpoint_host / endpoint_port, peer.tunnel_address / preshared_key / persistent_keepalive /
//     allowed_ips) is validated and route-planned by lib/fry_core/wg_provision.h and persisted with fry_config::setWgProvisioned();
//   * only then is the tunnel brought up. Nothing is compiled in: no key, no peer, no token, no endpoint.
// Deliberately NOT done: esp_wireguard_set_default() (it would make the tunnel the default route and cut the board's own uplink),
// and the ESP-only relay (SOCKS5 forwarder / NAPT): these boards report vpn=up when the handshake is live and relayed=0.
//
// lwIP on both cores is shared with a worker that runs outside loop() (arduino-pico: a low-priority IRQ under
// PICO_CYW43_ARCH_THREADSAFE_BACKGROUND; LibreTiny: the tcpip thread), so every call into esp_wireguard, which creates a netif, a UDP pcb
// and timeouts, runs under the core's own lwIP lock (LWIPMutex / LOCK_TCPIP_CORE). Blocking waits stay outside the lock.
#include "esp_compat.h"

#include <ArduinoJson.h>
#include <WiFi.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#if defined(FRY_BOARD_PICO)
#include <lwip_wrap.h>  // LWIPMutex: arduino-pico's recursive lwIP lock
#else
#include <lwip/opt.h>
#include <lwip/tcpip.h>  // LOCK_TCPIP_CORE / UNLOCK_TCPIP_CORE
#endif

extern "C" {
#include <esp_wireguard.h>
#include <sodium/crypto_scalarmult_curve25519.h>
}

#include "../core/fry_config.h"
#include "../core/hardwareapi_client.h"
#include "../core/http_tls.h"
#include "../core/miner_key.h"
#include "../core/ota_client.h"
#include "../core/vpn_relay.h"
#include "config.h"
#include "fry_board_hal.h"
#include "heap_gate.h"
#include "log_throttle.h"
#include "ntp_kick.h"
#include "vpn_status.h"
#include "wg_board.h"
#include "wg_status.h"
#include "wg_provision.h"

#ifndef FRY_FIRMWARE_VERSION
#define FRY_FIRMWARE_VERSION "0.0.0-dev"
#endif
#ifndef FRY_BUILD_ENV
#define FRY_BUILD_ENV "unknown"
#endif

// The same compile-time guard as src/esp32/vpn_wireguard.cpp: slot 0 is the device's own /32, the other three are the planned routes
// (lib/fry_core/wg_provision.h kWgMaxPlannedRoutes). A build that loses the flag would bring up a tunnel that never answers.
#ifndef CONFIG_WIREGUARD_MAX_SRC_IPS
#error "CONFIG_WIREGUARD_MAX_SRC_IPS is unset - see [pico_common] / [env:bk7231n] in platformio.boards.ini"
#elif CONFIG_WIREGUARD_MAX_SRC_IPS != 4
#error "CONFIG_WIREGUARD_MAX_SRC_IPS must be exactly 4 - see src/esp32/vpn_wireguard.cpp"
#endif

// ---- C hooks the library and the platform shims call -----------------------------------------------------------------------

extern "C" void fry_wg_log(char level, const char* tag, const char* fmt, ...) {
  char msg[96];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  Serial.printf("wg: %c %s: %s\n", level, tag, msg);
}

#if defined(FRY_BOARD_PICO)
// wireguard-platform.c takes its entropy through esp_fill_random() on every target that is neither ESP8266 nor LibreTiny
// (src/boards/shim/esp_system.h declares it; the mbedtls entropy shim in src/rp2040/shim is the other consumer).
extern "C" void esp_fill_random(void* buf, size_t len) {
  uint8_t* p = static_cast<uint8_t*>(buf);
  for (size_t i = 0; i < len; i += 4) {
    const uint32_t r = fry::board::random32();
    for (size_t j = 0; j < 4 && i + j < len; j++) p[i + j] = static_cast<uint8_t>(r >> (8 * j));
  }
}
#endif

namespace {

// The core's lwIP lock for one call into the library.
struct LwipGuard {
#if defined(FRY_BOARD_PICO)
  LWIPMutex lock;
#elif LWIP_TCPIP_CORE_LOCKING
  LwipGuard() { LOCK_TCPIP_CORE(); }
  ~LwipGuard() { UNLOCK_TCPIP_CORE(); }
#endif
};

void hwFillRandom(uint8_t* buf, size_t len) {
  for (size_t i = 0; i < len; i += 4) {
    const uint32_t r = fry::board::random32();
    for (size_t j = 0; j < 4 && i + j < len; j++) buf[i + j] = static_cast<uint8_t>(r >> (8 * j));
  }
}

int x25519Base(uint8_t* pub, const uint8_t* priv) { return crypto_scalarmult_curve25519_base(pub, priv); }

// IPAddress -> host-order uint32 (first octet in the high byte), the convention lib/fry_core/wg_provision.h uses on every platform.
uint32_t hostOrder(const IPAddress& a) {
  return (static_cast<uint32_t>(a[0]) << 24) | (static_cast<uint32_t>(a[1]) << 16) | (static_cast<uint32_t>(a[2]) << 8) |
         static_cast<uint32_t>(a[3]);
}

// ---- provisioning fetch (src/esp32/wg_provision_client.cpp on the boards) --------------------------------------------------

unsigned long s_nextAttemptMs = 0;
uint32_t s_attemptNumber = 0;

// Reuses the persisted keypair when both halves exist, otherwise generates, persists (BEFORE the POST, so a reset between keygen and the
// answer orphans nothing: the server's idempotent replay recovers on retry) and logs the 8-character public prefix, nothing more.
bool ensureKeypair(char pubOut[45]) {
  const String existingPriv = fry_config::getWgPriv();
  const String existingPub = fry_config::getWgPub();
  if (existingPriv.length() == 44 && existingPub.length() == 44) {
    strncpy(pubOut, existingPub.c_str(), 44);
    pubOut[44] = 0;
    Serial.printf("wg: keypair reused pub=%.8s\n", pubOut);
    return true;
  }
  fry::WgKeypair kp;
  if (!fry::wgGenerateKeypair(hwFillRandom, x25519Base, &kp)) return false;
  fry_config::setWgKeypair(kp.privB64, kp.pubB64);
  strncpy(pubOut, kp.pubB64, 44);
  pubOut[44] = 0;
  fry::wgWipeKeypair(&kp);
  Serial.printf("wg: keypair generated pub=%.8s\n", pubOut);
  return true;
}

void provisionTick() {
  if (!fry::board::radioReady()) return;  // D5: WiFi.localIP() / the TLS client below need a live CYW43 context
  if (fry_config::hasVpnConfig()) return;  // never re-provisions an existing config

  const unsigned long now = millis();
  if (s_nextAttemptMs != 0 && now < s_nextAttemptMs) return;

  // Token: fry/deviceToken ONLY. No compiled bootstrap token here (unlike hardwareapi_client.cpp): a board mints a WireGuard peer only
  // once it has registered and holds its own per-device token. A USER_SUPPLIED board without a key has no peer path to ask for.
  const String token = fry_config::getDeviceToken();
  char minerKey[40] = {0};
  if (token.length() > 0) fry_identity::ensureMinerKey(minerKey, sizeof(minerKey));
  const bool hasToken = token.length() > 0 && minerKey[0] != 0;
  const bool heapOk = fry::heapGatePass(fry::board::freeHeap(), fry::queryMaxFreeBlock(), HEAP_GATE_OTA,
                                        fry::otaMinContiguousBlock(/*isHttps=*/true, /*bearsslSingleBuffer=*/false, HEAP_GATE_OTA_BLOCK));

  // configTime() RESTARTS SNTP, so it is issued once and again only after lib/fry_core/ntp_kick.h's interval; every other pass reads.
  static bool s_ntpStarted = false;
  static unsigned long s_ntpStartedMs = 0;
  bool clockOk;
  if (fry::ntpRestartDue(s_ntpStarted, static_cast<uint32_t>(now), static_cast<uint32_t>(s_ntpStartedMs))) {
    s_ntpStarted = true;
    s_ntpStartedMs = now;
    clockOk = fry_hwapi::ensureNtpSynced(/*timeoutMs=*/1);
  } else {
    clockOk = static_cast<time_t>(time(nullptr)) > 946684800;
  }

  const char* chip = fry::wgBoardChip(FRY_BUILD_ENV);  // "rp2040" | "rp2350" | "bk7231n": the heartbeat `os`
  int32_t httpStatus = -1;
  uint32_t retryAfterS = 0;
  fry::WgProvisionConfig cfg;
  bool parsedOk = false;

  if (hasToken && heapOk && clockOk && chip) {
    char pubB64[45];
    if (!ensureKeypair(pubB64)) {
      Serial.println("wg: keypair generation failed");
    } else {
      char body[192];
      fry::buildWgProvisionBody(pubB64, FRY_FIRMWARE_VERSION, chip, body, sizeof(body));

      const String url = fry_config::getApiBase() + "/vpn/v1/wireguard/" + minerKey + "/peer";
      WiFiClientSecure sec;
      HTTPClient http;
      if (fry_http::beginHttpsUrl(http, sec, url)) {
        // A credentialed POST: a redirect would re-send the Bearer token and the body to the 3xx target.
        http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
        const char* retryAfterHeader[] = {"Retry-After"};
        http.collectHeaders(retryAfterHeader, 1);
        http.addHeader("Authorization", "Bearer " + token);
        http.addHeader("Content-Type", "application/json");
        httpStatus = http.POST(body);
        if (httpStatus > 0 && httpStatus < 300) {
          const String answer = http.getString();
          parsedOk = fry::parseWgProvisionJson(answer.c_str(), answer.length(), &cfg);
          if (!parsedOk) Serial.printf("wg: provision response rejected reason=%s\n", cfg.rejectReason);
        } else {
          const String ra = http.header("Retry-After");
          if (ra.length() > 0) retryAfterS = static_cast<uint32_t>(ra.toInt());
        }
      }
      http.end();
    }
  }

  // A fetch that really went out has completed one attempt, whatever its outcome.
  if (hasToken && heapOk && clockOk) fry_ota::noteTunnelFetchAttempted();

  if (parsedOk) {
    const uint32_t staIp = hostOrder(WiFi.localIP());
    const uint32_t staGw = hostOrder(WiFi.gatewayIP());
    const int staPrefix = fry::maskToPrefix(hostOrder(WiFi.subnetMask()));

    const char* allowed[fry::kWgMaxAllowedIps];
    for (int i = 0; i < cfg.allowedIpsCount; i++) allowed[i] = cfg.allowedIps[i];
    const fry::WgRoutePlan plan = fry::planWgRoutes(cfg.addressCidr, allowed, cfg.allowedIpsCount, staIp, staPrefix, staGw);

    String allowedCsv;
    for (int i = 0; i < plan.allowedCount; i++) {
      if (i > 0) allowedCsv += ";";
      allowedCsv += plan.allowedCidr[i];
    }
    fry_config::setWgProvisioned(cfg.serverPub, cfg.hasPsk ? cfg.psk : "", cfg.endpointHost, cfg.endpointPort, cfg.addressCidr,
                                 allowedCsv.c_str(), cfg.keepaliveS);
    char pub8[9] = {0};
    strncpy(pub8, cfg.serverPub, 8);
    Serial.printf("wg: provisioned peer=%s\n", pub8);
    memset(&cfg, 0, sizeof(cfg));  // the PSK was in there
    s_nextAttemptMs = 0;
    s_attemptNumber = 0;
    return;
  }

  Serial.printf("wg: provision POST http=%d\n", static_cast<int>(httpStatus));
  // No chip contract for this build env behaves like a missing token: the long deferral, never a request.
  const fry::WgFetchOutcome outcome = chip ? fry::classifyWgFetch(hasToken, heapOk, clockOk, httpStatus)
                                           : fry::WgFetchOutcome::NoToken;
  const fry::WgRetrySchedule sched = fry::wgRetryDelayMs(outcome, s_attemptNumber, retryAfterS);
  if (s_attemptNumber != 0xFFFFFFFFu) s_attemptNumber++;
  s_nextAttemptMs = now + sched.delayMs;
  static fry::LogThrottle s_deferLog;
  if (fry::shouldLogState(s_deferLog, static_cast<int32_t>(outcome), millis(), fry::kLogStateMinIntervalMs)) {
    Serial.printf("wg: provision deferred reason=%s retry_in=%us\n", fry::wgOutcomeName(outcome), static_cast<unsigned>(sched.delayMs / 1000));
  }
}

// ---- tunnel (src/esp32/vpn_wireguard.cpp, minus the relay) -----------------------------------------------------------------

wireguard_config_t s_wgConfig;
wireguard_ctx_t s_wgCtx;
bool s_initAttempted = false;  // esp_wireguard_init() must never run twice in one boot
bool s_initialized = false;
bool s_wasUp = false;
bool s_readyLogged = false;
unsigned long s_lastBringUpAttemptMs = 0;
// esp_wireguard keeps the pointers, it does not copy the strings: they live as long as the config does.
String s_priv, s_pub, s_psk, s_addr, s_netmask, s_endpoint;

const int kConnectAttempts = 10;
const uint32_t kConnectRetryMs = 500;
const unsigned long kBringUpRetryMs = 5000;

bool loadConfig() {
  s_priv = fry_config::getWgPriv();
  s_pub = fry_config::getWgPeerPub();
  s_psk = fry_config::getWgPsk();
  s_addr = fry_config::getWgAddr();  // e.g. "10.13.13.2/24"
  s_endpoint = fry_config::getWgEndpoint();
  if (s_priv.length() == 0 || s_pub.length() == 0 || s_endpoint.length() == 0) return false;

  uint32_t addrIp;
  int addrPrefix;
  char netmaskBuf[16];
  if (fry::parseIpv4Cidr(s_addr.c_str(), &addrIp, &addrPrefix) &&
      fry::formatIpv4(fry::prefixToMask(addrPrefix), netmaskBuf, sizeof(netmaskBuf)) > 0) {
    s_netmask = netmaskBuf;
  } else {
    s_netmask = "255.255.255.0";
  }
  const int slash = s_addr.indexOf('/');
  s_addr = (slash >= 0) ? s_addr.substring(0, slash) : s_addr;
  return true;
}

// A config only counts when the server provisioned it (wgProvAt set by provisionTick): these boards have no lab `set_wg` path.
bool provisioningGateOpen() { return fry_config::getWgProvAt() != 0; }

void applyAllowedIps() {
  const String csv = fry_config::getWgAllowed();
  int start = 0;
  while (start <= static_cast<int>(csv.length())) {
    const int sep = csv.indexOf(';', start);
    const String entry = (sep < 0) ? csv.substring(start) : csv.substring(start, sep);
    if (entry.length() > 0) {
      uint32_t ip;
      int prefix;
      if (fry::parseIpv4Cidr(entry.c_str(), &ip, &prefix)) {
        char ipStr[16];
        char maskStr[16];
        fry::formatIpv4(ip, ipStr, sizeof(ipStr));
        fry::formatIpv4(fry::prefixToMask(prefix), maskStr, sizeof(maskStr));
        esp_err_t err;
        {
          LwipGuard g;
          err = esp_wireguard_add_allowed_ip(&s_wgCtx, ipStr, maskStr);
        }
        Serial.printf("wg: allowed-ip %s/%s %s\n", ipStr, maskStr, err == ESP_OK ? "ok" : "FAILED");
      }
    }
    if (sep < 0) break;
    start = sep + 1;
  }
}

bool bringUp() {
  // A WireGuard handshake with an unset clock cannot succeed (the initiation carries a TAI64N timestamp the server checks for replay).
  if (!fry_hwapi::ensureNtpSynced()) {
    Serial.println("wg: NTP not synced - skipping handshake");
    return false;
  }

  memset(&s_wgConfig, 0, sizeof(s_wgConfig));
  s_wgConfig.private_key = s_priv.c_str();
  s_wgConfig.public_key = s_pub.c_str();
  s_wgConfig.preshared_key = s_psk.length() ? s_psk.c_str() : nullptr;
  s_wgConfig.address = s_addr.c_str();
  s_wgConfig.netmask = s_netmask.c_str();
  s_wgConfig.endpoint = s_endpoint.c_str();
  s_wgConfig.port = static_cast<uint16_t>(fry_config::getWgPort());
  s_wgConfig.persistent_keepalive = static_cast<uint16_t>(fry_config::getWgKeepalive());

  esp_err_t err;
  if (!s_initAttempted) {
    s_initAttempted = true;
    {
      LwipGuard g;
      err = esp_wireguard_init(&s_wgConfig, &s_wgCtx);
    }
    if (err != ESP_OK) {
      fry_ota::noteTunnelBringUpAttempted();
      Serial.printf("wg: init failed err=%d\n", static_cast<int>(err));
      return false;
    }
  }
  for (int attempt = 1; attempt <= kConnectAttempts; ++attempt) {
    {
      LwipGuard g;
      err = esp_wireguard_connect(&s_wgCtx);
    }
    if (err != ESP_ERR_RETRY) break;  // success, or a real failure worth reporting
    Serial.printf("wg: endpoint DNS pending, retry %d/%d\n", attempt, kConnectAttempts);
    delay(kConnectRetryMs);  // outside the lock: the DNS answer is delivered by the lwIP worker
  }
  fry_ota::noteTunnelBringUpAttempted();
  if (err != ESP_OK) {
    Serial.printf("wg: connect failed err=%d\n", static_cast<int>(err));
    return false;
  }
  // Deliberately never esp_wireguard_set_default(): the tunnel must not become this board's default route.
  s_initialized = true;
  applyAllowedIps();
  return true;
}

void announceReady() {
  if (s_readyLogged) return;
  s_readyLogged = true;
  Serial.println("[wg] ready (awaiting registration)");
}

}  // namespace

namespace fry_vpn {

void init() {
  // Called once WiFi is up, before registration finishes: nothing can be provisioned until the board holds a device token, so this
  // only announces that the endpoint is built in and waiting; tick() drives the fetch and then the bring-up.
  announceReady();
}

void tick() {
  if (!fry::board::radioReady()) return;  // D5: no tunnel work without the radio (the driver context is NULL)
  if (s_initialized) {
    bool up;
    {
      LwipGuard g;
      up = (esp_wireguard_peer_is_up(&s_wgCtx) == ESP_OK);
    }
    if (up && !s_wasUp) {
      char pub8[9] = {0};
      strncpy(pub8, s_wgConfig.public_key, 8);
      Serial.printf("wg: handshake ok peer=%s endpoint=%s:%u\n", pub8, s_wgConfig.endpoint, s_wgConfig.port);
    }
    s_wasUp = up;
    return;
  }

  provisionTick();  // its own backoff (lib/fry_core/wg_provision.h); a no-op once a config exists

  const unsigned long now = millis();
  if (now - s_lastBringUpAttemptMs < kBringUpRetryMs) return;
  s_lastBringUpAttemptMs = now;
  // Checked before loadConfig(): hasVpnConfig() is cached, loadConfig() reads five keys.
  static fry::LogThrottle s_configLog;
  const bool configPresent = fry_config::hasVpnConfig();
  const bool logNow = fry::shouldLogState(s_configLog, configPresent ? 0 : 1, millis(), configPresent ? 0 : fry::kLogStateMinIntervalMs);
  if (!configPresent) {
    if (logNow) Serial.println("wg: no VPN config - skipping");
    return;
  }
  if (logNow) Serial.println("wg: VPN config present - bringing it up");
  if (!loadConfig()) return;
  if (!provisioningGateOpen()) return;
  bringUp();
}

bool isUp() { return s_initialized && s_wasUp; }

// One-shot boot status (src/boards/vpn_status.h): what the endpoint is waiting for, from persisted config only. No WiFi, no radio, no tunnel start.
void printStatus() {
  const char* state = fry::wgBootState(fry_config::hasWifi(), fry_config::getDeviceToken().length() > 0, fry_config::hasVpnConfig(), s_initialized, s_initialized && s_wasUp);
  char line[120];
  fry::wgStatusLine(line, sizeof(line), "esp_wireguard-0.4.5" /* the library pinned in platformio.boards.ini */, state);
  Serial.println(line);
  Serial.flush();
}
uint32_t relayedBytes() { return 0; }  // no relay on these boards: the tunnel is the endpoint, nothing forwards through it
RelayLatency relayLatency() { return RelayLatency{0, 0, 0}; }

}  // namespace fry_vpn

#include "../core/trigger_hooks.h"

// Strong override of the weak stub in trigger_stubs.cpp, the same contract as src/esp32/vpn_wireguard.cpp.
extern "C" void fry_trigger_start_vpn() { fry_vpn::init(); }
#endif  // FRY_BOARDS_PORT
