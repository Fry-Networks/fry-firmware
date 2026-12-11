// Screen / touch UI interfaces and the two firmware hooks (weak no-ops in src/core/ui_hooks.cpp).
// Declarations only; no Arduino include (host-compilable). The class members beyond the SPEC'd
// public API (private state) are added by the UI implementation track.
#ifndef FRY_TOUCH_UI_H
#define FRY_TOUCH_UI_H

#include <stdint.h>

#include "fry_config_store.h"
#include "fry_display_hal.h"

extern "C" void fry_ui_setup(void);
extern "C" void fry_ui_loop(void);
// USB-serial `FRY+DISPLAY=<name>` line tap (strong in src/ui/ui_glue.cpp on esp32 / esp32s3). True = it owns the stream this iteration.
extern "C" bool fry_ui_serial_tap(bool improvTransportRunning);
// Called after fry_config::factoryReset() (button, serial, or touch UI) to reset UI integration prefs without reconnecting VPN.
extern "C" void fry_ui_on_factory_reset(void);

namespace fry {
namespace ui {

struct Ble0AStatus;
class TouchUIv2;

enum class MinerState : uint8_t { Boot, SetupAP, WifiConnecting, Mining, HeartbeatOk, OtaUpdating, Error };

struct MinerStatus {
  MinerState state;
  char ssid[33];
  char ip[16];
  int8_t rssi;
  uint32_t uptimeS;
  bool lastHeartbeatOk;
  uint8_t otaPct;
  char otaStage[12];
  uint16_t errCode;
  char apSsid[33];
  char apIp[16];
  char boardName[24];
  char fwVersion[12];
  char minerKeyLast4[5];
};

struct StatusSource {  // device impl reads status_snapshot
  virtual void read(MinerStatus& out) = 0;
  virtual ~StatusSource() {}
};

struct TouchPoint {
  int16_t x, y;
  bool pressed;
};

struct TouchHal {  // raw->screen mapping inside, uses cal
  virtual bool read(TouchPoint& out) = 0;
  virtual ~TouchHal() {}
};

struct Actions {  // side effects the UI requests; device impl calls existing code, tests record
  virtual bool startWifiScan() = 0;
  virtual int scanResults(char ssids[][33], int8_t* rssi, bool* secured, int max) = 0;
  virtual void requestConnect() = 0;   // after saveWifi: same path as provisioning readyToConnect/restartToApply
  virtual void requestOtaCheck() = 0;  // fry_trigger_ota_now
  virtual void reboot() = 0;
  virtual void setBrightness(uint8_t pct) = 0;
  virtual void setRotation(uint8_t r) = 0;
  virtual uint8_t bootRotation() { return 0; }  // the rotation the panel is in when the UI starts (Settings>Rotate cycles from it)
  virtual void applyTouchCal(const int16_t cal[8]) { (void)cal; }  // push a reset (all zero) or fitted calibration to the live touch driver now
  virtual bool getDvpnEnabled() { return true; }
  virtual bool getOlostepOptIn() { return false; }
  virtual void setIntegrations(bool dvpn, bool olostep) { (void)dvpn; (void)olostep; }
  virtual ~Actions() {}
};

class ScreenAnimator {  // non-touch screens; non-blocking
 public:
  void begin(disp::Canvas& c, uint16_t fpsCap);
  bool tick(uint32_t nowMs, const MinerStatus& s);  // true if a frame was drawn
  uint32_t framesDrawn() const;
  // Draw one frame of `state` at animation step `frame` inside the given box (widget used by TouchUI too).
  static void drawInto(disp::Canvas& c, const MinerStatus& s, uint32_t frame, int16_t x, int16_t y, int16_t w,
                       int16_t h, bool full);
  // Additive HTML-ported BLE 0A PROTOCOL.md v1.1 display renderer (zero heap, bounded Canvas ops).
  static void drawBle0A(disp::Canvas& c, const Ble0AStatus& st, uint32_t frame, int16_t x, int16_t y, int16_t w,
                        int16_t h, bool full = true);
  bool tickBle0A(uint32_t nowMs, const Ble0AStatus& st);
  uint32_t frameNo() const;

 private:  // state added by the implementation track (no heap after begin())
  disp::Canvas* c_ = nullptr;
  uint32_t intervalMs_ = 100;
  uint32_t lastDrawMs_ = 0;
  uint32_t frames_ = 0;
  uint32_t frameNo_ = 0;
  MinerState lastState_ = MinerState::Boot;
  uint8_t lastBle0AMode_ = 0xFF;
  bool drawnOnce_ = false;
};

enum Screen : uint8_t {
  S_FirstBoot = 0, S_SetupChoice, S_WifiList, S_Keyboard, S_Connecting, S_MinerKey, S_Dashboard, S_Settings, S_Ota,
  S_ConfirmReset, S_Calibrate, S_AppQr
};

class TouchUI {  // touch screens; superset: uses ScreenAnimator widgets
 public:
  ~TouchUI();
  void begin(disp::Canvas& c, TouchHal& t, cfg::Store& st, StatusSource& src, Actions& a);
  // Additive HTML-ported touchscreen v2 mode (zero heap: constructed in fixed aligned member storage).
  void beginV2(disp::Canvas& c, TouchHal& t, cfg::Store& st, StatusSource& src, Actions& a);
  TouchUIv2* v2() { return v2_; }
  const TouchUIv2* v2() const { return v2_; }
  bool tick(uint32_t nowMs);  // non-blocking; returns true if redrawn
#if defined(FRY_UI_TEST_CMD)  // bench image only (esp32-cyd-touch_hwtest): read-only views + a state reset for src/ui/ui_test_cmd.cpp
  uint32_t redrawCount() const;
  uint32_t fullClearCount() const;
  uint32_t partialRedrawCount() const;
  bool resetArmed() const;
  uint8_t inputLen() const;
  const char* inputBytesForCrcOnly() const;  // never print: callers hash it
  uint8_t keyboardLayer() const;
  bool keyboardShowing() const;
  int scanCount() const;
  bool scanInProgress() const;
  bool hasMinerKeyStored() const;
  bool hasWifiStored() const;
  int canvasW() const { return c_ ? c_->width() : 0; }
  int canvasH() const { return c_ ? c_->height() : 0; }
  uint8_t calibrateStep() const;
  uint8_t rotationState() const;
  uint8_t brightnessState() const;
  // Switch the screen state only: dashboard / settings / confirm_reset / calibrate. Writes no config, starts no Wi-Fi, touches no NVS.
  bool gotoForTest(uint8_t screen, uint32_t nowMs);
  void resetForTest(uint32_t nowMs);  // back to the first screen for the stored config; clears typed text and the reset arm
#endif
  uint8_t screenId() const;   // tests: FirstBoot, SetupChoice, WifiList, Keyboard, Connecting, MinerKey, Dashboard, Settings, Ota, ConfirmReset, Calibrate, AppQr

 private:  // state added by the implementation track (all fixed-size, no heap after begin())
  void go(uint8_t s, uint32_t now);
  void onTap(int16_t x, int16_t y, uint32_t now);
  void tapKeyboard(int16_t x, int16_t y, uint32_t now);
  void typeChar(char ch);
  void finishSetup(uint32_t now);
  void poll(uint32_t now);
  void render();
  void renderKeyboard(const char* title);
  void renderButtons(const char* const* labels, int n, int cols, int rows);

  disp::Canvas* c_ = nullptr;
  TouchHal* t_ = nullptr;
  cfg::Store* st_ = nullptr;
  StatusSource* src_ = nullptr;
  Actions* a_ = nullptr;
  uint8_t screen_ = S_FirstBoot;
  uint8_t returnScreen_ = S_Dashboard;
  bool dirty_ = true;
  bool started_ = false;
  bool prevPressed_ = false;
#if defined(FRY_UI_TEST_CMD)
  uint32_t redraws_ = 0;
#endif
  uint8_t relCount_ = 0;  // consecutive released samples while a press is open (release debounce)
  TouchPoint last_ = {0, 0, false};
  uint32_t lastPollMs_ = 0, lastFrameMs_ = 0, screenSinceMs_ = 0, lastScanMs_ = 0, armedAtMs_ = 0, nowMs_ = 0;
  uint32_t lastGen_ = 0;
  uint32_t animFrame_ = 0;
  cfg::Snapshot snap_;
  MinerStatus status_;
  char ssids_[6][33];
  int8_t rssis_[6];
  bool secs_[6];
  int nSsid_ = 0;
  bool scanning_ = false;
  char selSsid_[33];
  bool selSecured_ = false;
  char text_[66];
  uint8_t textLen_ = 0;
  uint8_t layer_ = 0;  // 0 lower 1 upper 2 symbols
  bool show_ = false;
  char pass_[65];
  char key_[37];
  bool armed_ = false;
  uint8_t calStep_ = 0;
  int16_t cal_[8];
  bool connectFailed_ = false;
  bool saveFailed_ = false;
  uint8_t bright_ = 100, rot_ = 0;
  TouchUIv2* v2_ = nullptr;
  alignas(8) uint8_t v2Buf_[2048];
};

}  // namespace ui
}  // namespace fry

#endif  // FRY_TOUCH_UI_H
