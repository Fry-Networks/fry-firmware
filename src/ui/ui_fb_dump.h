// Bench-only framebuffer dump + V2 UI render protocol (`BENCH_FB ...`).
// Compiled ONLY into env esp32-cyd-touch_hwtest (-DFRY_UI_TEST_CMD=1) and native_ui unit tests (UNIT_TEST).
// Every production / release / OTA env sees empty declarations and zero code.
#pragma once

#if defined(FRY_UI_TEST_CMD) || defined(UNIT_TEST)

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "fry_inc.h"
#include FRY_INC_LIB(display_model.h)
#include FRY_INC_LIB(display_renderer_v2.h)
#include FRY_INC_LIB(touch_ui_v2.h)

#ifndef FRY_FIRMWARE_VERSION
#define FRY_FIRMWARE_VERSION "0.0.0-dev"
#endif

namespace fry_ui_fb {

// Pack 8-bit R, G, B into big-endian-order numeric RGB565 (R5 G6 B5).
inline uint16_t rgb888To565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((uint16_t)(r & 0xF8u) << 8) | ((uint16_t)(g & 0xFCu) << 3) | ((uint16_t)b >> 3));
}

// Streaming IEEE 802.3 CRC32 (matches Python zlib.crc32).
inline uint32_t crc32Init() { return 0xFFFFFFFFu; }

inline uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (int k = 0; k < 8; k++) {
      crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
  }
  return crc;
}

inline uint32_t crc32Final(uint32_t crc) { return ~crc; }

// Serialize `w` RGB565 pixels as lowercase big-endian hex (`hi = px >> 8, lo = px & 0xFF`).
// Returns number of hex chars written (`4 * w`), or 0 if `hexCap < 4 * w + 1` or invalid args.
// If `crcState` is non-null, feeds the raw big-endian bytes (`2 * w`) into the streaming CRC32.
inline size_t encodeRow565HexBE(const uint16_t* row, int16_t w, char* hexOut, size_t hexCap, uint32_t* crcState) {
  static const char kHex[17] = "0123456789abcdef";
  if (!row || !hexOut || w <= 0) return 0;
  const size_t need = (size_t)w * 4u;
  if (hexCap < need + 1u) return 0;
  uint32_t c = crcState ? *crcState : 0u;
  for (int16_t x = 0; x < w; x++) {
    const uint16_t px = row[x];
    const uint8_t hi = (uint8_t)(px >> 8);
    const uint8_t lo = (uint8_t)(px & 0xFFu);
    if (crcState) {
      const uint8_t pair[2] = {hi, lo};
      c = crc32Update(c, pair, 2);
    }
    const size_t o = (size_t)x * 4u;
    hexOut[o + 0] = kHex[hi >> 4];
    hexOut[o + 1] = kHex[hi & 0x0Fu];
    hexOut[o + 2] = kHex[lo >> 4];
    hexOut[o + 3] = kHex[lo & 0x0Fu];
  }
  hexOut[need] = 0;
  if (crcState) *crcState = c;
  return need;
}

struct NoForward {
  void operator()(uint8_t) const {}
};

// Non-colliding line assembler for prefix `"BENCH_FB "`.
// Never touches bytes that do not start with 'B' so `FRY_TEST ` and Improv frames remain untouched.
template <class S, size_t N = 96>
struct BenchFbLineAssembler {
  static constexpr size_t kPrefixLen = 9;  // strlen("BENCH_FB ")
  char buf[N];
  size_t n = 0;
  bool inLine = false;
  bool drop = false;
  uint32_t lineStart = 0;

  static char prefixAt(size_t i) { return "BENCH_FB "[i]; }

  template <class F, class G = NoForward>
  bool step(S& s, uint32_t now, F onLine, G forward = G()) {
    int guard = 0;
    while (s.available() > 0 && guard++ < 128) {
      if (!inLine) {
        if (s.peek() != 'B') break;  // leave for fry_ui_test / Improv
        inLine = true;
        drop = false;
        n = 0;
        lineStart = now;
      }
      const int c = s.read();
      if (c < 0) break;
      if (n < kPrefixLen) {
        if ((char)c == prefixAt(n)) {
          buf[n++] = (char)c;
        } else {
          for (size_t i = 0; i < n; i++) forward((uint8_t)buf[i]);
          n = 0;
          if (c == 'B') {
            buf[n++] = 'B';
            lineStart = now;
          } else {
            forward((uint8_t)c);
            inLine = false;
          }
        }
        continue;
      }
      if (c == '\n' || c == '\r') {
        inLine = false;
        if (!drop) {
          buf[n] = 0;
          onLine(buf);
        }
        n = 0;
        drop = false;
        continue;
      }
      if (n < N - 1) buf[n++] = (char)c;
      else drop = true;
    }
    if (inLine && (uint32_t)(now - lineStart) > 1000u) {
      if (n < kPrefixLen) {
        for (size_t i = 0; i < n; i++) forward((uint8_t)buf[i]);
      }
      inLine = false;
      n = 0;
      drop = false;
    }
    return inLine || (s.available() > 0 && s.peek() == 'B');
  }
};

// Build deterministic synthetic Ble0AStatus for bench V2 display rendering (zero real credentials/secrets).
inline bool buildSyntheticBle0A(const char* stateName, fry::ui::Ble0AStatus& out) {
  if (!stateName) return false;
  memset(&out, 0, sizeof(out));
  out.upd = -1;
  out.hb = -1;
  out.vpn = 0;
  out.olo = 0;
  out.retry = -1;
  out.retryOf = 0;
  out.epochS = 1764720250ULL;  // deterministic PoC slot/countdown
  strncpy(out.name, "FRY-CYD-DEMO", sizeof(out.name) - 1);
  strncpy(out.chip, "ESP32", sizeof(out.chip) - 1);
  strncpy(out.fw, FRY_FIRMWARE_VERSION, sizeof(out.fw) - 1);
  strncpy(out.ota, "valid", sizeof(out.ota) - 1);

  if (strcmp(stateName, "live") == 0) {
    out.s = 3;
    out.k = true;
    out.kc = true;
    out.reg = 200;
    out.hb = 12;
    out.vpn = 1;
    out.olo = 0;
    out.rssi = -52;
    out.hasRssi = true;
    out.up = 98765;
    out.relayed = 14820000;
    out.p50 = 24;
    out.p95 = 58;
    strncpy(out.ssid, "FRY-Lab-WiFi", sizeof(out.ssid) - 1);
    strncpy(out.ip, "192.168.1.42", sizeof(out.ip) - 1);
    return true;
  }
  if (strcmp(stateName, "setup") == 0) {
    out.s = 0;
    out.k = false;
    out.kc = false;
    out.up = 42;
    return true;
  }
  if (strcmp(stateName, "connecting") == 0) {
    out.s = 2;
    out.k = true;
    out.kc = false;
    out.rssi = -64;
    out.hasRssi = true;
    out.up = 15;
    strncpy(out.ssid, "FRY-Lab-WiFi", sizeof(out.ssid) - 1);
    return true;
  }
  if (strcmp(stateName, "error") == 0) {
    out.s = 4;
    out.e = 4;
    out.d = 6;  // KEY_REQUIRED ("Miner key needed")
    out.k = false;
    out.kc = false;
    out.rssi = -58;
    out.hasRssi = true;
    out.up = 120;
    strncpy(out.ssid, "FRY-Lab-WiFi", sizeof(out.ssid) - 1);
    strncpy(out.ip, "192.168.1.42", sizeof(out.ip) - 1);
    return true;
  }
  if (strcmp(stateName, "ota") == 0) {
    out.s = 3;
    out.upd = 64;
    out.k = true;
    out.kc = true;
    out.reg = 200;
    out.hb = 5;
    out.vpn = 1;
    out.rssi = -52;
    out.hasRssi = true;
    out.up = 3600;
    strncpy(out.ssid, "FRY-Lab-WiFi", sizeof(out.ssid) - 1);
    strncpy(out.ip, "192.168.1.42", sizeof(out.ip) - 1);
    strncpy(out.updTo, "v0.4.34", sizeof(out.updTo) - 1);
    return true;
  }
  if (strcmp(stateName, "boot") == 0) {
    out.boot = true;
    out.s = 0;
    out.up = 1;
    return true;
  }
  if (strcmp(stateName, "pairing") == 0) {
    out.s = 1;
    out.k = false;
    out.up = 25;
    return true;
  }
  if (strcmp(stateName, "idle") == 0) {
    out.s = 3;
    out.k = true;
    out.kc = true;
    out.reg = 200;
    out.hb = 45;
    out.vpn = 0;
    out.olo = 0;
    out.rssi = -56;
    out.hasRssi = true;
    out.up = 1234;
    strncpy(out.ssid, "FRY-Lab-WiFi", sizeof(out.ssid) - 1);
    strncpy(out.ip, "192.168.1.42", sizeof(out.ip) - 1);
    return true;
  }
  if (strcmp(stateName, "retry") == 0) {
    out.s = 4;
    out.e = 4;
    out.d = 13;
    out.k = true;
    out.kc = false;
    out.retry = 42;
    out.retryOf = 60;
    out.rssi = -60;
    out.hasRssi = true;
    out.up = 300;
    strncpy(out.ssid, "FRY-Lab-WiFi", sizeof(out.ssid) - 1);
    strncpy(out.ip, "192.168.1.42", sizeof(out.ip) - 1);
    return true;
  }
  if (strcmp(stateName, "err_key") == 0) {
    out.s = 4;
    out.e = 4;
    out.d = 11;  // KEY_IN_USE ("Miner key active elsewhere")
    out.k = true;
    out.kc = false;
    out.rssi = -55;
    out.hasRssi = true;
    out.up = 240;
    strncpy(out.ssid, "FRY-Lab-WiFi", sizeof(out.ssid) - 1);
    strncpy(out.ip, "192.168.1.42", sizeof(out.ip) - 1);
    return true;
  }
  return false;
}

// Render DisplayRendererV2 directly onto `canvas` for a synthetic state.
inline bool renderV2Display(fry::disp::Canvas& canvas, const char* stateName) {
  fry::ui::Ble0AStatus st;
  if (!buildSyntheticBle0A(stateName, st)) return false;
  fry::ui::DisplayRendererV2::draw(canvas, st, 0, 0, 0, (int16_t)canvas.width(), (int16_t)canvas.height(), true);
  canvas.flush();
  return true;
}

namespace detail {

class BenchNoopStore : public fry::cfg::Store {
 public:
  fry::cfg::Snapshot snap;
  BenchNoopStore() { memset(&snap, 0, sizeof(snap)); }
  bool load(fry::cfg::Snapshot& out) override {
    out = snap;
    return true;
  }
  bool saveWifi(const char*, const char*) override { return true; }
  bool saveMinerKey(const char*) override { return true; }
  bool saveWallet(const char*) override { return true; }
  bool saveDisplayMode(fry::cfg::DisplayMode, uint8_t) override { return true; }
  bool saveTouchCal(const int16_t[8]) override { return true; }
  bool loadTouchCal(int16_t cal[8]) override {
    memset(cal, 0, 16);
    return false;
  }
  bool factoryReset() override { return true; }
};

class BenchNoopStatus : public fry::ui::StatusSource {
 public:
  fry::ui::MinerStatus status;
  BenchNoopStatus() { memset(&status, 0, sizeof(status)); }
  void read(fry::ui::MinerStatus& out) override { out = status; }
};

class BenchNoopTouch : public fry::ui::TouchHal {
 public:
  bool read(fry::ui::TouchPoint& out) override {
    out.x = 0;
    out.y = 0;
    out.pressed = false;
    return true;
  }
};

class BenchNoopActions : public fry::ui::Actions {
 public:
  bool provideDemoAps = false;
  bool startWifiScan() override { return provideDemoAps; }
  int scanResults(char ssids[][33], int8_t* rssi, bool* secured, int max) override {
    if (!provideDemoAps || max < 2) return 0;
    strncpy(ssids[0], "FRY-Lab-WiFi", 32);
    ssids[0][32] = 0;
    rssi[0] = -48;
    secured[0] = true;
    strncpy(ssids[1], "HomeNet-2.4G", 32);
    ssids[1][32] = 0;
    rssi[1] = -62;
    secured[1] = true;
    return 2;
  }
  void requestConnect() override {}
  void requestOtaCheck() override {}
  void reboot() override {}
  void setBrightness(uint8_t) override {}
  void setRotation(uint8_t) override {}
  uint8_t bootRotation() override { return 1; }
  void applyTouchCal(const int16_t[8]) override {}
};

}  // namespace detail

// Render bench-local TouchUIv2 onto `canvas` with zero NVS/radio/Wi-Fi side effects.
// Supported screens (18, + 10 V2_DISP = 28 total BENCH_FB states):
//   welcome | home_status | home_network | home_miner | home_settings | key | wallet | olostep | reset_hold |
//   app_qr | wifi_list | wifi_ssid | wifi_pass | earn | review | connect | done | calibrate
inline bool renderV2Touch(fry::disp::Canvas& canvas, const char* screenName) {
  if (!screenName) return false;

  enum Target {
    T_INVALID = 0,
    T_WELCOME,
    T_HOME_STATUS,
    T_HOME_NETWORK,
    T_HOME_MINER,
    T_HOME_SETTINGS,
    T_KEY,
    T_WALLET,
    T_OLOSTEP,
    T_RESET_HOLD,
    T_APP_QR,
    T_WIFI_LIST,
    T_WIFI_SSID,
    T_WIFI_PASS,
    T_EARN,
    T_REVIEW,
    T_CONNECT,
    T_DONE,
    T_CALIBRATE,
  };
  Target target = T_INVALID;
  if (strcmp(screenName, "welcome") == 0) target = T_WELCOME;
  else if (strcmp(screenName, "home_status") == 0) target = T_HOME_STATUS;
  else if (strcmp(screenName, "home_network") == 0) target = T_HOME_NETWORK;
  else if (strcmp(screenName, "home_miner") == 0) target = T_HOME_MINER;
  else if (strcmp(screenName, "home_settings") == 0) target = T_HOME_SETTINGS;
  else if (strcmp(screenName, "key") == 0) target = T_KEY;
  else if (strcmp(screenName, "wallet") == 0) target = T_WALLET;
  else if (strcmp(screenName, "olostep") == 0) target = T_OLOSTEP;
  else if (strcmp(screenName, "reset_hold") == 0) target = T_RESET_HOLD;
  else if (strcmp(screenName, "app_qr") == 0) target = T_APP_QR;
  else if (strcmp(screenName, "wifi_list") == 0) target = T_WIFI_LIST;
  else if (strcmp(screenName, "wifi_ssid") == 0) target = T_WIFI_SSID;
  else if (strcmp(screenName, "wifi_pass") == 0) target = T_WIFI_PASS;
  else if (strcmp(screenName, "earn") == 0) target = T_EARN;
  else if (strcmp(screenName, "review") == 0) target = T_REVIEW;
  else if (strcmp(screenName, "connect") == 0) target = T_CONNECT;
  else if (strcmp(screenName, "done") == 0) target = T_DONE;
  else if (strcmp(screenName, "calibrate") == 0) target = T_CALIBRATE;
  if (target == T_INVALID) return false;

  detail::BenchNoopStore store;
  detail::BenchNoopStatus status;
  detail::BenchNoopTouch touch;
  detail::BenchNoopActions actions;
  actions.provideDemoAps = (target == T_WIFI_LIST);

  const bool provisioned = (target == T_HOME_STATUS || target == T_HOME_NETWORK || target == T_HOME_MINER ||
                            target == T_HOME_SETTINGS || target == T_OLOSTEP || target == T_RESET_HOLD ||
                            target == T_CALIBRATE);
  if (provisioned) {
    store.snap.hasWifi = true;
    store.snap.hasPass = true;
    store.snap.hasMinerKey = true;
    store.snap.provDone = true;
    strncpy(store.snap.ssid, "FRY-Lab-WiFi", sizeof(store.snap.ssid) - 1);
    memcpy(store.snap.minerKeyLast4, "0001", 4);
    strncpy(store.snap.wallet, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAY5HFKQ", sizeof(store.snap.wallet) - 1);
    store.snap.generation = 1;
  }

  status.status.state = provisioned ? fry::ui::MinerState::Mining : fry::ui::MinerState::SetupAP;
  strncpy(status.status.ssid, "FRY-Lab-WiFi", sizeof(status.status.ssid) - 1);
  strncpy(status.status.ip, "192.168.1.42", sizeof(status.status.ip) - 1);
  status.status.rssi = -52;
  status.status.uptimeS = 98765;
  status.status.lastHeartbeatOk = provisioned;
  strncpy(status.status.boardName, "FRY-CYD-DEMO", sizeof(status.status.boardName) - 1);
  strncpy(status.status.fwVersion, FRY_FIRMWARE_VERSION, sizeof(status.status.fwVersion) - 1);
  if (provisioned) memcpy(status.status.minerKeyLast4, "0001", 4);

  // Static storage avoids ~1.5 KB stack usage on ESP32 while TouchUIv2::begin() resets all fields every call.
  static fry::ui::TouchUIv2 v2;
  v2.begin(canvas, touch, store, status, actions);

  fry::ui::Ble0AStatus ble0a;
  buildSyntheticBle0A((provisioned || target == T_DONE) ? "live" : (target == T_CONNECT ? "connecting" : "setup"), ble0a);
  v2.setBle0AStatus(ble0a);

  char kSynthKey[37];
  memcpy(kSynthKey, "FEM-", 4);
  for (int i = 0; i < 32; i++) kSynthKey[4 + i] = (char)((i & 1) ? ('A' + (i % 6)) : ('0' + (i % 10)));
  kSynthKey[36] = 0;
  static const char* kSynthWallet = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAY5HFKQ";

  uint32_t now = 1000u;
  switch (target) {
    case T_WELCOME:
      break;
    case T_HOME_STATUS:
      v2.selectTab(fry::ui::HomeTab::Status);
      break;
    case T_HOME_NETWORK:
      v2.selectTab(fry::ui::HomeTab::Network);
      break;
    case T_HOME_MINER:
      v2.selectTab(fry::ui::HomeTab::Miner);
      break;
    case T_HOME_SETTINGS:
      v2.selectTab(fry::ui::HomeTab::Settings);
      break;
    case T_KEY:
      v2.setConnectError(fry::ui::ConnectStage::Register, 6, false);  // FixTarget::Key
      v2.jumpToFixTarget(now);
      break;
    case T_WALLET:
      v2.setConnectError(fry::ui::ConnectStage::Register, 5, false);  // FixTarget::Wallet
      v2.jumpToFixTarget(now);
      break;
    case T_OLOSTEP:
      v2.requestToggleOlostep(now);
      break;
    case T_RESET_HOLD:
      v2.openHoldResetSheet(now);
      break;
    case T_APP_QR: {
      // Tap "With Fry app" on Welcome screen via synthetic touch
      struct ScriptTouch : fry::ui::TouchHal {
        fry::ui::TouchPoint pts[3];
        int idx = 0;
        bool read(fry::ui::TouchPoint& o) override {
          o = pts[idx < 3 ? idx++ : 2];
          return true;
        }
      } st;
      const fry::ui::Rect btn =
          fry::ui::v2WelcomeAppRect(canvas.width(), canvas.height(), fry::ui::v2CanvasIsSmooth(&canvas));
      st.pts[0] = {btn.cx(), btn.cy(), true};
      st.pts[1] = {0, 0, false};
      st.pts[2] = {0, 0, false};
      v2.begin(canvas, st, store, status, actions);
      v2.setBle0AStatus(ble0a);
      v2.tick(now);
      v2.tick(now + 20);
      v2.tick(now + 40);
      return v2.v2Screen() == fry::ui::V2Screen::AppQr;
    }
    case T_WIFI_LIST:
      v2.submitMinerKey(kSynthKey, now);
      v2.tick(now);
      now += 300;
      break;
    case T_WIFI_SSID: {
      // From WifiList, tap "Other network..." button (gridBtn(4, 1, 6, W, H))
      struct ScriptTouch : fry::ui::TouchHal {
        fry::ui::TouchPoint pts[3];
        int idx = 0;
        bool read(fry::ui::TouchPoint& o) override {
          o = pts[idx < 3 ? idx++ : 2];
          return true;
        }
      } st;
      const fry::ui::Rect otherBtn = fry::ui::gridBtn(4, 1, 6, canvas.width(), canvas.height());
      st.pts[0] = {otherBtn.cx(), otherBtn.cy(), true};
      st.pts[1] = {0, 0, false};
      st.pts[2] = {0, 0, false};
      v2.begin(canvas, st, store, status, actions);
      v2.setBle0AStatus(ble0a);
      v2.submitMinerKey(kSynthKey, now);
      v2.tick(now);
      v2.tick(now + 20);
      v2.tick(now + 40);
      return v2.v2Screen() == fry::ui::V2Screen::WifiSsid;
    }
    case T_WIFI_PASS:
      v2.setConnectError(fry::ui::ConnectStage::Wifi, 2, false);  // detail=2 WifiAuth -> FixTarget::Pass
      v2.jumpToFixTarget(now);
      break;
    case T_CALIBRATE: {
      struct ScriptTouch : fry::ui::TouchHal {
        fry::ui::TouchPoint pts[3];
        int idx = 0;
        bool read(fry::ui::TouchPoint& o) override {
          o = pts[idx < 3 ? idx++ : 2];
          return true;
        }
      } st;
      const fry::ui::Rect calBtn = fry::ui::v2SettingsCalibrateRect(canvas.width(), canvas.height());
      st.pts[0] = {calBtn.cx(), calBtn.cy(), true};
      st.pts[1] = {0, 0, false};
      st.pts[2] = {0, 0, false};
      v2.begin(canvas, st, store, status, actions);
      v2.setBle0AStatus(ble0a);
      v2.selectTab(fry::ui::HomeTab::Settings);
      v2.tick(now);
      v2.tick(now + 20);
      v2.tick(now + 40);
      return v2.v2Screen() == fry::ui::V2Screen::Calibrate;
    }
    case T_EARN:
      v2.submitMinerKey(kSynthKey, now);
      v2.submitWifi("FRY-Lab-WiFi", "correct-horse", false, now);
      v2.submitWallet(kSynthWallet, now);
      break;
    case T_REVIEW: {
      struct ScriptTouch : fry::ui::TouchHal {
        fry::ui::TouchPoint pts[3];
        int idx = 0;
        bool read(fry::ui::TouchPoint& o) override {
          o = pts[idx < 3 ? idx++ : 2];
          return true;
        }
      } st;
      const fry::ui::Rect nextBtn = fry::ui::gridBtn(2, 1, 3, canvas.width(), canvas.height());
      st.pts[0] = {nextBtn.cx(), nextBtn.cy(), true};
      st.pts[1] = {0, 0, false};
      st.pts[2] = {0, 0, false};
      v2.begin(canvas, st, store, status, actions);
      v2.setBle0AStatus(ble0a);
      v2.submitMinerKey(kSynthKey, now);
      v2.submitWifi("FRY-Lab-WiFi", "correct-horse", false, now);
      v2.submitWallet(kSynthWallet, now);
      v2.tick(now);
      v2.tick(now + 20);
      v2.tick(now + 40);
      return v2.v2Screen() == fry::ui::V2Screen::Review;
    }
    case T_CONNECT:
      v2.submitMinerKey(kSynthKey, now);
      v2.submitWifi("FRY-Lab-WiFi", "correct-horse", false, now);
      v2.submitWallet(kSynthWallet, now);
      v2.commitSetup(now);
      v2.setConnectStage(fry::ui::ConnectStage::Wifi, fry::ui::StageState::Done);
      v2.setConnectStage(fry::ui::ConnectStage::Ip, fry::ui::StageState::Done);
      v2.setConnectStage(fry::ui::ConnectStage::Register, fry::ui::StageState::Active);
      break;
    case T_DONE:
      v2.submitMinerKey(kSynthKey, now);
      v2.submitWifi("FRY-Lab-WiFi", "correct-horse", false, now);
      v2.submitWallet(kSynthWallet, now);
      v2.commitSetup(now);
      v2.tick(now);
      status.status.state = fry::ui::MinerState::Mining;
      now += 1100;
      break;
    case T_INVALID:
      return false;
  }

  v2.tick(now);
  return true;
}

#if defined(FRY_UI_TEST_CMD) && defined(FRY_HAS_DISPLAY)
// Called from loop() ahead of fry_ui_test::tap(). Consumes `BENCH_FB ...` lines; never reads non-'B' head bytes.
// Returns true while it owns the serial stream on this tick (caller skips fry_ui_test::tap and fry_improv::poll).
bool tap(bool improvTransportRunning);
// True while a BENCH_FB V2_* screen is pinned on the display (prevents v1 TouchUI tick from overwriting GRAM).
bool isFrozen();
// Releases any pinned V2_* frame so normal TouchUI loop ticks resume (e.g. before FRY_TEST SOAK).
void unfreeze();
#endif

}  // namespace fry_ui_fb

#endif  // FRY_UI_TEST_CMD || UNIT_TEST
