// Pure C++ BLE 0A PROTOCOL.md v1.1 display state model, error table, responsive tiers & formatters.
// Mirrors Fry Miner Display.html (FRY.deriveMode, FRY.ERR, tierOf, orientOf, pocSlot, pocNext, rssiInfo).
// Zero heap allocations; no Arduino includes.
#ifndef FRY_UI_DISPLAY_MODEL_H
#define FRY_UI_DISPLAY_MODEL_H

#include <stddef.h>
#include <stdint.h>

#include "../../include/fry_touch_ui.h"

namespace fry {
namespace ui {

enum class DisplayMode : uint8_t {
  Boot = 0,
  Updating,
  Mining,
  Idle,
  Connecting,
  Pairing,
  Retry,
  Error,
  Setup,
};

enum class DisplayTone : uint8_t {
  Neutral = 0,
  Teal,
  Amber,
  Red,
  Blue,
};

enum class DisplayTier : uint8_t {
  Micro = 0,  // min(w,h) < 100  (e.g. 128x64 OLED, 80x160)
  Xs,         // < 150           (e.g. 128x128, 135x240)
  S,          // < 210           (e.g. 170x320)
  M,          // < 300           (e.g. 240x240, 240x320, 320x240)
  L,          // < 440           (e.g. 320x480, 480x320)
  Xl,         // >= 440          (e.g. 480x480, 800x480)
};

enum class DisplayOrient : uint8_t {
  Landscape = 0,  // w / h > 1.2
  Portrait,       // w / h < 0.83
  Square,         // otherwise
};

enum class FixTarget : uint8_t {
  None = 0,
  Wifi,
  Pass,
  Wallet,
  Key,
};

enum class UptimeStyle : uint8_t {
  Tiny = 0,
  Compact,
  Full,
};

struct Ble0AStatus {
  bool boot;
  int8_t upd;       // -1 = no OTA update; 0..100 = OTA %
  uint8_t s;        // PROTOCOL.md state 0..4 (0=setup, 1=pairing, 2=connecting, 3=connected, 4=error)
  uint8_t e;        // legacy error code 0..5
  uint8_t d;        // v1.1 detail error code 0..13
  bool k;           // miner key stored
  bool kc;          // miner key confirmed by 2xx registration
  int16_t reg;      // last registration HTTP status
  int32_t hb;       // seconds since last 2xx heartbeat (-1 = none)
  int8_t vpn;       // -1 = unknown, 0 = down, 1 = up
  int8_t olo;       // -1 = unknown, 0 = off, 1 = on
  int8_t rssi;      // dBm
  bool hasRssi;     // false = unknown/offline
  uint32_t up;      // uptime seconds
  uint32_t relayed; // bytes relayed since boot
  uint16_t p50;     // relay p50 latency ms
  uint16_t p95;     // relay p95 latency ms
  int32_t retry;    // seconds until next auto-retry (-1 = none)
  int32_t retryOf;  // current retry backoff window seconds
  uint64_t epochS;  // UTC epoch seconds (for PoC slot/countdown)
  char name[24];
  char chip[12];
  char fw[12];
  char ota[12];
  char ssid[33];
  char ip[16];
  char updTo[12];
};

struct ErrInfo {
  const char* title;
  const char* microTitle;
  const char* shortHint;
  const char* hint;
  bool retry;
  FixTarget fix;
};

struct DerivedMode {
  DisplayMode mode;
  DisplayTone tone;
  const char* word;
  bool mining;
  uint8_t code;        // active error code when mode == Retry or Error
  const ErrInfo* err;  // non-null when mode == Retry or Error
  const char* reason;  // optional subtitle reason (e.g. Idle)
};

// PROTOCOL.md v1.1 error table (codes 1..13 + unknown fallback).
const ErrInfo& errInfo(uint8_t code);

// Exact port of FRY.deriveMode from Fry Miner Display.html.
DerivedMode deriveMode(const Ble0AStatus& st);

// Responsive panel tier and orientation.
DisplayTier tierOf(uint16_t w, uint16_t h);
DisplayOrient orientOf(uint16_t w, uint16_t h);

// PoC 10-minute slot index (0..143) and seconds remaining in slot (1..600).
uint16_t pocSlot(uint64_t epochS);
uint16_t pocNextS(uint64_t epochS);

// Wi-Fi RSSI signal bars (0..4) and quality label.
uint8_t rssiBars(int8_t rssi, bool hasRssi);
const char* rssiWord(int8_t rssi, bool hasRssi);

// Formatting helpers (bounded, stack-buffer safe).
void fmtUptimeV2(uint32_t sec, UptimeStyle style, char* out, size_t cap);
void fmtBytes(uint32_t bytes, char* out, size_t cap);
void fmtAgo(int32_t sec, char* out, size_t cap);
void fmtClock(uint32_t sec, char* out, size_t cap);

// Bridge helper converting legacy MinerStatus into Ble0AStatus when full telemetry is unavailable.
Ble0AStatus ble0AFromMinerStatus(const MinerStatus& ms);

}  // namespace ui
}  // namespace fry

#endif  // FRY_UI_DISPLAY_MODEL_H
