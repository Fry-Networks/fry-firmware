// Built only by the Pico / BK7231N envs (platformio.boards.ini defines FRY_BOARDS_PORT); the ESP envs compile all of src/.
#if defined(FRY_BOARDS_PORT)
// src/core/improv_serial_glue.cpp for arduino-pico, unchanged, behind a small forwarding object: the glue scans with the ESP32-style
// WiFi calls (scanNetworks(async, showHidden), String SSID(i), WIFI_AUTH_OPEN), arduino-pico's scan API has the ESP8266 shapes
// (scanNetworks(async), const char* SSID(i), ENC_TYPE_NONE). Only this translation unit sees the macro.
#include <Arduino.h>
#include <WiFi.h>

#include "bootsel_cmd.h"

namespace {
struct FryPicoWifiScanCompat {
  WiFiMode_t getMode() { return WiFi.getMode(); }
  void mode(WiFiMode_t m) { WiFi.mode(m); }
  int scanNetworks(bool async, bool /*showHidden*/) { return WiFi.scanNetworks(async); }
  int scanComplete() { return WiFi.scanComplete(); }
  void scanDelete() { WiFi.scanDelete(); }
  String SSID(int i) { return String(WiFi.SSID(static_cast<uint8_t>(i))); }
  int32_t RSSI(int i) { return WiFi.RSSI(static_cast<uint8_t>(i)); }
  uint8_t encryptionType(int i) { return WiFi.encryptionType(static_cast<uint8_t>(i)); }
};
FryPicoWifiScanCompat fry_pico_wifi_scan;

// The glue reads every serial byte through Serial.read(); this forwarding object sees the same bytes first and recognises the line
// "FRY-BOOTSEL" (lib/fry_core/bootsel_cmd.h), which reboots into the ROM USB bootloader (rp2040.rebootToBootloader()) from any
// phase, so a board that hung after boot can be reflashed without touching it. The 1200-baud touch of the core stays as it was.
// Everything else is forwarded unchanged; the bytes still reach the Improv parser, which ignores a non-packet line.
struct FryPicoSerialTap {
  fry::BootselMatcher matcher;
  int available() { return ::Serial.available(); }
  int read() {
    const int c = ::Serial.read();
    if (c >= 0 && matcher.feed(static_cast<uint8_t>(c))) {
      ::Serial.println("[boot] FRY-BOOTSEL - rebooting into the USB bootloader");
      ::Serial.flush();
      rp2040.rebootToBootloader();
    }
    return c;
  }
  size_t write(uint8_t b) { return ::Serial.write(b); }
  size_t write(const uint8_t* p, size_t n) { return ::Serial.write(p, n); }
  void flush() { ::Serial.flush(); }
  template <typename... A>
  size_t printf(const char* f, A... a) {
    return ::Serial.printf(f, a...);
  }
  template <typename T>
  size_t print(T v) {
    return ::Serial.print(v);
  }
  template <typename T>
  size_t println(T v) {
    return ::Serial.println(v);
  }
  size_t println() { return ::Serial.println(); }
};
FryPicoSerialTap fry_pico_serial_tap;
}  // namespace

#define WiFi fry_pico_wifi_scan
#define Serial fry_pico_serial_tap
#define WIFI_AUTH_OPEN ENC_TYPE_NONE
#include "../core/improv_serial_glue.cpp"
#endif  // FRY_BOARDS_PORT
