// Opt-in Touchscreen V2 UI faithfully porting Fry Miner Touchscreen.html.
// Pure C++ over Canvas / TouchHal / Store / StatusSource / Actions; zero heap after begin().
#ifndef FRY_UI_TOUCH_UI_V2_H
#define FRY_UI_TOUCH_UI_V2_H

#include <stdint.h>

#include "../../include/fry_config_store.h"
#include "../../include/fry_display_hal.h"
#include "../../include/fry_touch_ui.h"
#include "display_model.h"
#include "touch_layout.h"

namespace fry {
namespace ui {

enum class V2Screen : uint8_t {
  Boot = 0,
  Welcome,
  AppQr,
  Key,
  WifiList,
  WifiSsid,
  WifiPass,
  Wallet,
  Earn,
  OlostepConsent,
  Review,
  Connect,
  Done,
  Home,
  Update,
  ResetHold,
  Calibrate,
};

enum class HomeTab : uint8_t {
  Status = 0,
  Network = 1,
  Miner = 2,
  Settings = 3,
};

enum class ConnectStage : uint8_t {
  Save = 0,
  Wifi = 1,
  Ip = 2,
  Register = 3,
  Relay = 4,
};

enum class StageState : uint8_t {
  Wait = 0,
  Active,
  Done,
  Fail,
  Retrying,
};

struct HoldResetState {
  bool holding;
  uint32_t holdStartMs;
  uint32_t elapsedMs;
  uint8_t progressPct;
};

static const uint32_t kHoldResetMs = 3000;

// Shared geometry helpers (renderer + hit-tester + tests cannot drift).
inline Rect v2TabRect(HomeTab tab, int W, int H) {
  const int barH = 34;
  const int tw = W / 4;
  const int idx = (int)tab;
  Rect r = {(int16_t)(idx * tw), (int16_t)(H - barH), (int16_t)(idx == 3 ? (W - 3 * tw) : tw), (int16_t)barH};
  return r;
}

inline Rect v2HoldResetBtnRect(int W, int H) {
  Rect r = {(int16_t)(W / 2 + 4), (int16_t)(H - 46), (int16_t)(W / 2 - 12), 38};
  return r;
}

inline Rect v2HoldCancelBtnRect(int W, int H) {
  Rect r = {8, (int16_t)(H - 46), (int16_t)(W / 2 - 12), 38};
  return r;
}

inline Rect v2ConsentAcceptRect(int W, int H) {
  Rect r = {(int16_t)(W / 2 + 4), (int16_t)(H - 42), (int16_t)(W / 2 - 12), 34};
  return r;
}

inline Rect v2ConsentDeclineRect(int W, int H) {
  Rect r = {8, (int16_t)(H - 42), (int16_t)(W / 2 - 12), 34};
  return r;
}

inline Rect v2ConnectActionRect(int W, int H) {
  Rect r = {8, (int16_t)(H - 40), (int16_t)(W - 16), 32};
  return r;
}

inline Rect v2KeepKeyRect(int W, int H) {
  Rect r = {8, (int16_t)(H - 84), (int16_t)(W - 16), 34};
  return r;
}

inline Rect v2UseDiffKeyRect(int W, int H) {
  Rect r = {8, (int16_t)(H - 42), (int16_t)(W - 16), 34};
  return r;
}

inline bool v2CanvasIsSmooth(const disp::Canvas* c) {
#if defined(FRY_HAS_SMOOTH_UI)
  return c && c->hasSmooth();
#else
  (void)c;
  return false;
#endif
}

inline Rect v2WelcomeScreenRect(int W, int H, bool smooth = true) {
  if (!smooth) return gridBtn(kChoiceScreen, 1, 3, W, H);
  // Header bar (0..25) + "Set up miner" heading (33..53) + 9px gap -> cards start at y=62.
  // On 320x240: Card 1 = (10, 62, 300, 66) center (160, 95); Card 2 = (10, 140, 300, 66) center (160, 173).
  const int16_t top = 62;
  const int16_t gap = 12;
  const int16_t avail = (int16_t)(H - top - 34);
  int16_t bh = (int16_t)((avail - gap) / 2);
  if (bh > 72) bh = 72;
  if (bh < 36) bh = 36;
  Rect r = {10, top, (int16_t)(W - 20), bh};
  return r;
}

inline Rect v2WelcomeAppRect(int W, int H, bool smooth = true) {
  if (!smooth) return gridBtn(kChoiceApp, 1, 3, W, H);
  const Rect first = v2WelcomeScreenRect(W, H, true);
  const int16_t gap = 12;
  Rect r = {first.x, (int16_t)(first.y + first.h + gap), first.w, first.h};
  return r;
}

inline Rect v2AppQrUseScreenRect(int W, int H) {
  Rect r = {98, (int16_t)(H - 34), (int16_t)(W - 104), 28};
  return r;
}

inline Rect v2SettingsBtnRect(int row, int col, int W, int H) {
  (void)H;
  const int16_t top = 30;
  const int16_t bw = (int16_t)((W - 24) / 2);
  const int16_t bh = 24;
  Rect r = {(int16_t)(col == 0 ? 8 : (16 + bw)), (int16_t)(top + row * 28), bw, bh};
  return r;
}

inline Rect v2SettingsDimRect(int W, int H) { return v2SettingsBtnRect(0, 0, W, H); }
inline Rect v2SettingsBrightRect(int W, int H) { return v2SettingsBtnRect(0, 1, W, H); }
inline Rect v2SettingsTimeoutRect(int W, int H) { return v2SettingsBtnRect(1, 0, W, H); }
inline Rect v2SettingsSaverNowRect(int W, int H) { return v2SettingsBtnRect(1, 1, W, H); }
inline Rect v2SettingsRotateRect(int W, int H) { return v2SettingsBtnRect(2, 0, W, H); }
inline Rect v2SettingsOtaRect(int W, int H) { return v2SettingsBtnRect(2, 1, W, H); }
inline Rect v2SettingsRestartRect(int W, int H) { return v2SettingsBtnRect(3, 0, W, H); }
inline Rect v2SettingsRerunSetupRect(int W, int H) { return v2SettingsBtnRect(3, 1, W, H); }
inline Rect v2SettingsCalibrateRect(int W, int H) { return v2SettingsBtnRect(4, 0, W, H); }
inline Rect v2SettingsResetRect(int W, int H) { return v2SettingsBtnRect(4, 1, W, H); }

class TouchUIv2 {
 public:
  void begin(disp::Canvas& c, TouchHal& t, cfg::Store& st, StatusSource& src, Actions& a);
  bool tick(uint32_t nowMs);

  // Feed live BLE 0A telemetry (e.g. from src/ui/ui_glue.cpp); if not called, derived from StatusSource.
  void setBle0AStatus(const Ble0AStatus& st);

  // State accessors
  V2Screen v2Screen() const { return screen_; }
  HomeTab homeTab() const { return tab_; }
  uint8_t legacyCompatibleScreenId() const;

  // Onboarding / validators
  bool submitMinerKey(const char* raw, uint32_t nowMs);
  bool lastKeyWasLegacy() const { return lastKeyLegacy_; }
  bool submitWifi(const char* ssid, const char* pass, bool openNetwork, uint32_t nowMs);
  bool submitWallet(const char* addr, uint32_t nowMs);
  bool commitSetup(uint32_t nowMs);

  // Olostep opt-in consent gate (default false; explicit accept required; reversible off)
  bool dvpnEnabled() const { return dvpn_; }
  bool olostepEnabled() const { return olostep_; }
  bool consentModalOpen() const { return screen_ == V2Screen::OlostepConsent; }
  void requestToggleDvpn(uint32_t nowMs);
  void requestToggleOlostep(uint32_t nowMs);
  void acceptOlostepConsent(uint32_t nowMs);
  void declineOlostepConsent(uint32_t nowMs);

  // 5-stage connect progression + error recovery
  void setConnectStage(ConnectStage stage, StageState state);
  StageState connectStageState(ConnectStage stage) const { return stages_[(int)stage]; }
  void setConnectError(ConnectStage stage, uint8_t errCode, bool retrying);
  FixTarget connectFixTarget() const { return connectFix_; }
  void jumpToFixTarget(uint32_t nowMs);

  // Home tabs & Settings
  void selectTab(HomeTab tab);
  void setBrightnessPct(uint8_t pct);
  uint8_t brightnessPct() const { return bright_; }
  uint8_t rotationState() const { return rot_; }

  // Screensaver
  void setSaverTimeoutS(uint16_t sec);
  uint16_t saverTimeoutS() const { return saverTimeoutS_; }
  bool saverActive() const { return saverActive_; }
  void triggerSaverNow();

  // 3s Hold-to-Reset preserving miner key
  void openHoldResetSheet(uint32_t nowMs);
  const HoldResetState& holdResetState() const { return holdReset_; }
  void clearNetworkPreserveKey(uint32_t nowMs);

#if defined(FRY_UI_TEST_CMD) || defined(PIO_UNIT_TESTING) || defined(UNIT_TEST)
  uint32_t fullClearCount() const { return fullClears_; }
  uint32_t partialRedrawCount() const { return partialRedraws_; }
#endif

#if defined(FRY_UI_TEST_CMD)
  uint32_t redrawCount() const { return redraws_; }
  uint8_t inputLen() const { return textLen_; }
  const char* inputBytesForCrcOnly() const { return text_; }
  uint8_t keyboardLayer() const { return layer_; }
  bool keyboardShowing() const { return show_; }
  int scanCount() const { return nSsid_; }
  bool scanInProgress() const { return scanning_; }
  bool hasMinerKeyStored() const { return snap_.hasMinerKey; }
  bool hasWifiStored() const { return snap_.hasWifi; }
  uint8_t calibrateStep() const { return calStep_; }
  bool keyEditMode() const { return keyEditMode_; }
  bool gotoV2ForTest(V2Screen s, HomeTab tab, bool editKey, uint32_t nowMs);
  void resetForTest(uint32_t nowMs);
#endif

 private:
  static constexpr uint8_t kDirtyNone = 0;
  static constexpr uint8_t kDirtyCore = 1u << 0;
  static constexpr uint8_t kDirtyInput = 1u << 1;
  static constexpr uint8_t kDirtyHoldBar = 1u << 2;
  static constexpr uint8_t kDirtyTelemetry = 1u << 3;
  static constexpr uint8_t kDirtyStory = 1u << 4;
  static constexpr uint8_t kDirtyAll = 0xFFu;

  void markDirty(uint8_t mask) { dirtyMask_ |= mask; }
  void go(V2Screen s, uint32_t now);
  void onTap(int16_t x, int16_t y, uint32_t now);
  void tapKeyboard(int16_t x, int16_t y, uint32_t now);
  void typeChar(char ch);
  void poll(uint32_t now);
  void render();
  void renderPartial(uint8_t mask);
  void renderKeyboard(const char* title, bool mask);
  void renderKeyboardField(const char* title, bool mask);
  void renderHome();
  void renderConnect();
  void renderConsent();
  void renderHoldReset();
  void renderHoldBarOnly();
  void renderNetworkTelemetry();
  void syncBle0AFromStatus();
  void applyIntegrationOverrides(Ble0AStatus& st) const;
  bool isEntryValid() const;

  disp::Canvas* c_ = nullptr;
  TouchHal* t_ = nullptr;
  cfg::Store* st_ = nullptr;
  StatusSource* src_ = nullptr;
  Actions* a_ = nullptr;

  V2Screen screen_ = V2Screen::Welcome;
  V2Screen prevScreen_ = V2Screen::Home;
  HomeTab tab_ = HomeTab::Status;
  uint8_t dirtyMask_ = kDirtyAll;
  bool renderedOnce_ = false;
  bool started_ = false;
  bool prevPressed_ = false;
  uint8_t relCount_ = 0;
  TouchPoint last_ = {0, 0, false};
#if defined(FRY_UI_TEST_CMD)
  uint32_t redraws_ = 0;
#endif
#if defined(FRY_UI_TEST_CMD) || defined(PIO_UNIT_TESTING) || defined(UNIT_TEST)
  uint32_t fullClears_ = 0;
  uint32_t partialRedraws_ = 0;
#endif

  uint32_t lastPollMs_ = 0;
  uint32_t lastFrameMs_ = 0;
  uint32_t screenSinceMs_ = 0;
  uint32_t lastScanMs_ = 0;
  uint32_t lastInputMs_ = 0;
  uint32_t lastGen_ = 0;
  uint32_t animFrame_ = 0;

  cfg::Snapshot snap_;
  MinerStatus status_;
  Ble0AStatus ble0a_;
  bool externalBle0A_ = false;
  int8_t extVpn_ = -1;
  int8_t extOlo_ = -1;
  bool oloLocal_ = false;
  bool lastPersistedOlo_ = false;
  bool lastPersistedDvpn_ = true;

  // Wi-Fi scan list
  char ssids_[6][33];
  int8_t rssis_[6];
  bool secs_[6];
  int nSsid_ = 0;
  bool scanning_ = false;

  // Onboarding draft (fixed buffers, zero heap)
  char draftKey_[37];
  char draftSsid_[33];
  char draftPass_[65];
  char draftWallet_[59];
  bool draftOpenWifi_ = false;
  bool keyEditMode_ = false;
  bool dvpn_ = true;
  bool olostep_ = false;
  bool lastKeyLegacy_ = false;
  bool validationErr_ = false;
  char errMsg_[48];

  // On-screen keyboard buffer
  char text_[66];
  uint8_t textLen_ = 0;
  uint8_t layer_ = 0;
  bool show_ = false;

  // 5-stage connect
  StageState stages_[5];
  uint8_t connectErrCode_ = 0;
  bool connectRetrying_ = false;
  FixTarget connectFix_ = FixTarget::None;

  // Settings / saver / hold-reset / calibration
  uint8_t bright_ = 90;
  uint8_t rot_ = 0;
  uint16_t saverTimeoutS_ = 60;
  bool saverActive_ = false;
  HoldResetState holdReset_;
  uint8_t calStep_ = 0;
  int16_t cal_[8];
};

static_assert(sizeof(TouchUIv2) <= 2048, "TouchUIv2 must stay <= 2048 bytes");

}  // namespace ui
}  // namespace fry

#endif  // FRY_UI_TOUCH_UI_V2_H
