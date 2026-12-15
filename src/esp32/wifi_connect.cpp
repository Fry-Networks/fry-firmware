// ESP32/S3/C3 WiFi station connect. The stock arduino-esp32 WiFi stack is far more robust than
// ESP8266's, so this does not need the scan-then-match-by-BSSID / forced-PHY workarounds in
// src/esp8266/wifi_connect.cpp — just a disconnect-reason-aware wait loop and a reconnect watchdog.
#include "../core/wifi_station.h"
#include "bench_fault.h"
#include "wifi_reason.h"
#include "wifi_tx_fallback.h"

#include <WiFi.h>
#if defined(CONFIG_IDF_TARGET_ESP32C3)
#include <esp_wifi.h>
#endif

#include <cstring>

namespace fry_wifi {

namespace {

void (*s_waitHook)() = nullptr;
volatile bool s_l2Associated = false;
volatile uint8_t s_lastDiscReason = 0;
bool s_everConnected = false;
volatile uint8_t s_lastChannel = 0;
volatile uint8_t s_lastAuthMode = 0;
#if defined(CONFIG_IDF_TARGET_ESP32C3)
// Set once a join only succeeded at reduced TX power: RAM only, this boot only, kept across reconnects.
bool s_lowTx = false;
// The reduced TX power tier that succeeded on this boot (WIFI_POWER_8_5dBm or WIFI_POWER_5dBm).
wifi_power_t s_lowTxLevel = WIFI_POWER_8_5dBm;
// Set when the low-TX retry has been made, joined or not: it is never repeated this boot (RAM only).
bool s_lowTxTried = false;
// True while our own disconnect() settles, so its ASSOC_LEAVE (8) event cannot become the reported reason.
volatile bool s_ignoreLeave = false;
// Latched after a handshake/auth-class failure (including pre-association reason=2) so retries 1..3 hold 5 dBm.
bool s_lowTxLatched = false;
uint8_t s_lowTxRetryCount = 0;
wifi_power_t s_defaultTx = WIFI_POWER_19_5dBm;
bool s_defaultTxCaptured = false;
volatile bool s_targetTxActive = false;
volatile wifi_power_t s_targetTxLevel = WIFI_POWER_5dBm;

bool applyC3TxPower(wifi_power_t power) {
  WiFi.waitStatusBits(STA_STARTED_BIT, 500);
  if (WiFi.setTxPower(power)) return true;
  return esp_wifi_set_max_tx_power(static_cast<int8_t>(power)) == ESP_OK;
}
#endif

void onWifiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
#if defined(CONFIG_IDF_TARGET_ESP32C3)
  if (event == ARDUINO_EVENT_WIFI_STA_START && s_targetTxActive) {
    esp_wifi_set_max_tx_power(static_cast<int8_t>(s_targetTxLevel));
  }
#endif
  if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
    s_l2Associated = true;
    s_lastChannel = info.wifi_sta_connected.channel;
    s_lastAuthMode = static_cast<uint8_t>(info.wifi_sta_connected.authmode);
  } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
#if defined(CONFIG_IDF_TARGET_ESP32C3)
    if (s_ignoreLeave && info.wifi_sta_disconnected.reason == 8) return;
#endif
    s_lastDiscReason = info.wifi_sta_disconnected.reason;
  }
}

// One WiFi.begin + wait loop. True once the station is connected.
bool joinOnce(const char* ssid, const char* pass, uint32_t timeoutMs) {
  s_l2Associated = false;
  s_lastDiscReason = 0;
  WiFi.begin(ssid, (pass && strlen(pass)) ? pass : nullptr);
#if defined(CONFIG_IDF_TARGET_ESP32C3)
  if (s_targetTxActive) {
    applyC3TxPower(s_targetTxLevel);
  }
#endif
  unsigned long start = millis();
  while (millis() - start < timeoutMs) {
    if (WiFi.status() == WL_CONNECTED) return true;
    if (s_waitHook) s_waitHook();
    delay(250);
  }
  return false;
}

}  // namespace

void setWaitHook(void (*hook)()) { s_waitHook = hook; }

bool connect(const char* ssid, const char* pass, uint32_t timeoutMs, fry::ProvErr* errOut) {
  static bool eventRegistered = false;
  if (!eventRegistered) {
    WiFi.onEvent(onWifiEvent);
    eventRegistered = true;
  }

#if defined(FRY_TEST_FAULT) && FRY_TEST_FAULT == 4
  // Test channel only (tools/fry_prebuild.py defines FRY_TEST_FAULT for *_test envs and refuses everything
  // else): the first two joins after a boot fail as if the network were down, so the background retry of
  // the stored network (lib/fry_core/wifi_retry.h) can be watched on hardware.
  static int s_faultJoins = 0;
  if (s_faultJoins < 2) {
    s_faultJoins++;
    Serial.printf("[fault] FRY_TEST_FAULT=4 - join %d refused\n", s_faultJoins);
    delay(5000);
    if (errOut) *errOut = fry::ProvErr::BadSsid;
    return false;
  }
#endif
  WiFi.persistent(false);  // don't wear the flash — we persist credentials ourselves
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false);
  delay(100);
#if defined(CONFIG_IDF_TARGET_ESP32C3)
  const uint8_t nextRetryIdx = (s_lowTxLatched && !s_lowTx) ? static_cast<uint8_t>(s_lowTxRetryCount + 1) : 0;
  const int8_t retryTxQdbm = fry::selectC3RetryTxQuarterDbm(
      s_lowTx, static_cast<int8_t>(s_lowTxLevel), s_lowTxLatched, nextRetryIdx);
  if (retryTxQdbm > 0) {
    if (s_lowTxLatched && !s_lowTx) s_lowTxRetryCount = nextRetryIdx;
    s_targetTxActive = true;
    s_targetTxLevel = static_cast<wifi_power_t>(retryTxQdbm);
    applyC3TxPower(s_targetTxLevel);
    if (!s_lowTx) {
      Serial.printf("wifi: retry %u holding reduced tx power tx=%d\n",
                    (unsigned)s_lowTxRetryCount, (int)s_targetTxLevel);
    }
  } else if (s_lowTxLatched && !s_lowTx) {
    s_lowTxLatched = false;
    s_lowTxRetryCount = 0;
    s_targetTxActive = false;
    applyC3TxPower(s_defaultTx);
  } else {
    s_targetTxActive = false;
  }
#endif
  bool joined = joinOnce(ssid, pass, timeoutMs);

#if defined(CONFIG_IDF_TARGET_ESP32C3)
  if (joined && s_targetTxActive && !s_lowTx) {
    s_lowTx = true;
    s_lowTxLevel = s_targetTxLevel;
    Serial.printf("wifi: joined at reduced tx power tx=%d (this boot only)\n", (int)s_lowTxLevel);
  }
  if (!joined && !s_lowTxLatched && fry::shouldRetryLowTx(s_lastDiscReason, s_l2Associated, s_lowTxTried)) {
    // Associated but the handshake failed: step down reduced TX power (8.5 dBm -> 5.0 dBm), bounded once per boot.
    s_lowTxTried = true;
    if (!s_defaultTxCaptured && !s_targetTxActive) {
      s_defaultTx = WiFi.getTxPower();
      s_defaultTxCaptured = true;
    }
    const wifi_power_t prevTx = s_defaultTx;
    const wifi_power_t kSteps[fry::kLowTxStepCount] = {WIFI_POWER_8_5dBm, WIFI_POWER_5dBm};
    static_assert(WIFI_POWER_8_5dBm == static_cast<wifi_power_t>(fry::kLowTxQuarterDbm[0]),
                  "kLowTxQuarterDbm[0] must match WIFI_POWER_8_5dBm");
    static_assert(WIFI_POWER_5dBm == static_cast<wifi_power_t>(fry::kLowTxQuarterDbm[1]),
                  "kLowTxQuarterDbm[1] must match WIFI_POWER_5dBm");
    for (uint8_t step = 0; !joined && step < fry::kLowTxStepCount; step++) {
      if (step > 0 && !fry::shouldContinueLowTxStep(s_lastDiscReason, step)) break;
      Serial.printf("wifi: join retry at reduced tx power step=%u tx=%d reason=%u\n",
                    (unsigned)step, (int)kSteps[step], (unsigned)s_lastDiscReason);
      s_ignoreLeave = true;
      WiFi.setAutoReconnect(false);
      WiFi.disconnect(false);
      delay(150);
      WiFi.disconnect(true);
      delay(150);
      s_ignoreLeave = false;
      s_targetTxActive = true;
      s_targetTxLevel = kSteps[step];
      WiFi.mode(WIFI_STA);
      WiFi.setAutoReconnect(true);
      applyC3TxPower(kSteps[step]);
      joined = joinOnce(ssid, pass, fry::lowTxRetryTimeoutMs(timeoutMs));
      if (joined) {
        s_lowTx = true;
        s_lowTxLevel = kSteps[step];
        Serial.printf("wifi: joined at reduced tx power tx=%d (this boot only)\n", (int)s_lowTxLevel);
      }
    }
    if (!joined) {
      if (fry::shouldLatchLowTxForRetry(s_lastDiscReason, s_l2Associated, s_lowTxTried)) {
        s_lowTxLatched = true;
        s_lowTxRetryCount = 0;
        s_targetTxActive = true;
        s_targetTxLevel = WIFI_POWER_5dBm;
        applyC3TxPower(WIFI_POWER_5dBm);
      } else {
        s_targetTxActive = false;
        applyC3TxPower(prevTx);
      }
    }
  } else if (!joined && !s_lowTx && !s_lowTxLatched &&
             fry::shouldLatchLowTxForRetry(s_lastDiscReason, s_l2Associated, s_lowTxTried)) {
    // Pre-association handshake/auth-class failure (e.g. reason=2 AUTH_EXPIRE on C3 with RF mismatch):
    // latch 5.0 dBm (tx=20) so retries 1..3 hold reduced TX instead of staying stuck at tx=80.
    if (!s_defaultTxCaptured && !s_targetTxActive) {
      s_defaultTx = WiFi.getTxPower();
      s_defaultTxCaptured = true;
    }
    s_lowTxLatched = true;
    s_lowTxRetryCount = 0;
    s_targetTxActive = true;
    s_targetTxLevel = WIFI_POWER_5dBm;
    applyC3TxPower(WIFI_POWER_5dBm);
  }
#endif

  if (joined) {
    s_everConnected = true;
    Serial.printf("wifi connected ip=%s rssi=%d tx=%d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI(),
                  (int)WiFi.getTxPower());
    return true;
  }

  if (errOut) {
    if (s_l2Associated) {
      *errOut = fry::ProvErr::NoIp;  // associated but DHCP never completed
    } else {
      // 201 NO_AP_FOUND -> BadSsid; auth/assoc failures and an undiagnosed 0 -> WifiAuth.
      *errOut = fry::classifyWifiDisconnect(s_lastDiscReason);
    }
  }
  Serial.printf("wifi connect failed reason=%u associated=%d\n", s_lastDiscReason, (int)s_l2Associated);
  Serial.printf("wifi diag rssi=%d channel=%u auth=%u tx=%d\n", WiFi.RSSI(), (unsigned)s_lastChannel,
                (unsigned)s_lastAuthMode, (int)WiFi.getTxPower());
  return false;
}

bool isConnected() { return WiFi.status() == WL_CONNECTED; }
String localIp() { return WiFi.localIP().toString(); }
int8_t rssi() { return static_cast<int8_t>(WiFi.RSSI()); }

void maintain() {
  static unsigned long s_lastCheck = 0;
  static unsigned long s_lost = 0;
  unsigned long now = millis();
  if (now - s_lastCheck < 5000) return;
  s_lastCheck = now;

  if (WiFi.status() == WL_CONNECTED) {
    s_lost = 0;
    return;
  }
  if (!s_everConnected) return;  // never connected yet — the boot sequence owns the first attempt
  if (!s_lost) {
    s_lost = now;
    Serial.println("wifi: link DOWN - recovering");
  }
  if (now - s_lost > 20000) {
#if defined(CONFIG_IDF_TARGET_ESP32C3)
    if (s_lowTx) applyC3TxPower(s_lowTxLevel);
#endif
    WiFi.reconnect();
    s_lost = now;  // retry every ~20s, matching the sensmos-proven cadence
  }
}

}  // namespace fry_wifi
