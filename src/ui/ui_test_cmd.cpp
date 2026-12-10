// FRY_TEST protocol (bench image only, see ui_test_cmd.h). One request line `FRY_TEST <CMD> [args]`, one reply line `FRYT {json}`.
//
//   INFO | TOUCH_HW | PALETTE | PIXEL x y | HIST x y w h | TAP_RAW rx ry z | TAP x y | PRESS x y z [S] | RELEASE | CALIB_TEST |
//   SCREEN_STATE | SOAK ms | RESET_UI | GOTO dashboard|settings|calibrate|factory_reset
//
// Never printed: SSID, Wi-Fi password, miner key, wallet, tokens. Typed input is reported as length + CRC32 only; Wi-Fi scan results as
// a count only. TAP_RAW / PRESS inject at the TouchHal boundary BEFORE the software calibration (see canvas_lgfx.cpp LgfxTouch::read), so
// pressure threshold, calibration, release debounce, hit test, state change and redraw all run for real.
#include "ui_test_cmd.h"

#if defined(FRY_UI_TEST_CMD) && defined(FRY_HAS_DISPLAY)

#include <Arduino.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/improv_serial_glue.h"
#include "../display/display_dev.h"
#include FRY_INC_LIB(touch_cal.h)
#include FRY_INC_LIB(touch_ui_v2.h)
#include FRY_INC_LIB(ui_widgets.h)
#include FRY_INC_LIB(test_line.h)

#ifndef FRY_FIRMWARE_VERSION
#define FRY_FIRMWARE_VERSION "0.0.0-dev"
#endif
#ifndef FRY_GIT_SHA
#define FRY_GIT_SHA "n/a"
#endif

namespace fry_uitest_hooks {
fry::ui::TouchUI* touchUi();
const fry::disp::Info& resolved();
uint32_t tickCount();
uint32_t avgTickUs();
uint32_t maxTickUs();
void resetTickStats();
}  // namespace fry_uitest_hooks

namespace fry_ui_test {
namespace {

using fry::ui::TouchUI;

enum Pending { P_NONE, P_INJECT, P_PRESS, P_SOAK };
Pending s_pending = P_NONE;
const char* s_pendingCmd = "";
uint32_t s_deadline = 0, s_started = 0, s_edges0 = 0, s_soakHeap0 = 0;
uint32_t s_soakFullClears0 = 0, s_soakPartialRedraws0 = 0, s_soakSpriteFallbacks0 = 0;
long s_replySeq = -1, s_pendSeq = -1;  // sequence id of the request being answered / of the pending (deferred) request
uint32_t s_replyRx = 0, s_pendRx = 0;   // millis() when that request was handled

struct SerialIf {
  int available() { return Serial.available(); }
  int peek() { return Serial.peek(); }
  int read() { return Serial.read(); }
};
LineAssembler<SerialIf> s_lines;
bool s_settle = false;  // injected tap finished: one more loop pass so the redraw of its result is done before the reply

const char* kScreenNames[] = {"first_boot", "setup_choice", "wifi_list", "keyboard", "connecting", "miner_key",
                              "dashboard",  "settings",     "ota",       "confirm_reset", "calibrate", "app_qr"};

const char* kV2ScreenNames[] = {"boot",     "welcome",    "app_qr",    "key",         "wifi_list",
                                "wifi_ssid","wifi_pass",  "wallet",    "earn",        "olostep",
                                "review",   "connect",    "done",      "home",        "update",
                                "reset_hold","calibrate"};

const char* kV2TabNames[] = {"status", "network", "miner", "settings"};

uint32_t crc32(const uint8_t* p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(c & 1)));
  }
  return ~c;
}

void reply(const char* fmt, ...) {
  char out[768], framed[832];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(out, sizeof(out), fmt, ap);
  va_end(ap);
  // every reply (busy / timeout / args NACKs too) carries the request's seq + timing, so the host can attribute it or discard it as stale
  if (!withSeq(framed, sizeof(framed), out, s_replySeq, millis(), s_replyRx)) snprintf(framed, sizeof(framed), "%s", out);
  Serial.print("FRYT ");
  Serial.println(framed);
}

const char* tModeName(fry::disp::Mode m) {
  return m == fry::disp::FRY_DISP_TOUCHSCREEN ? "TOUCHSCREEN" : (m == fry::disp::FRY_DISP_SCREEN_ONLY ? "SCREEN_ONLY" : "NONE");
}

const char* tScreenName(uint8_t id) { return id < sizeof(kScreenNames) / sizeof(kScreenNames[0]) ? kScreenNames[id] : "?"; }

const char* tV2ScreenName(uint8_t id) {
  return id < sizeof(kV2ScreenNames) / sizeof(kV2ScreenNames[0]) ? kV2ScreenNames[id] : "?";
}

const char* tV2TabName(uint8_t id) {
  return id < sizeof(kV2TabNames) / sizeof(kV2TabNames[0]) ? kV2TabNames[id] : "?";
}

bool canvasHasSmooth() {
#if defined(FRY_HAS_SMOOTH_UI)
  fry::disp::Canvas* cv = fry_dispdev::lgfxCanvas();
  return cv && cv->hasSmooth();
#else
  return false;
#endif
}

void replyState(const char* cmd) {
  TouchUI* ui = fry_uitest_hooks::touchUi();
  if (!ui) {
    reply("{\"cmd\":\"%s\",\"ok\":false,\"err\":\"no_touch_ui\"}", cmd);
    return;
  }
  const uint8_t sc = ui->screenId();
  const fry::ui::TouchUIv2* v2 = ui->v2();
  const char* focus = sc == fry::ui::S_Keyboard ? "wifi_password" : (sc == fry::ui::S_MinerKey ? "miner_key" : "none");
  if (v2) {
    switch (v2->v2Screen()) {
      case fry::ui::V2Screen::Key: focus = v2->keyEditMode() ? "miner_key" : "key_choice"; break;
      case fry::ui::V2Screen::WifiSsid: focus = "wifi_ssid"; break;
      case fry::ui::V2Screen::WifiPass: focus = "wifi_password"; break;
      case fry::ui::V2Screen::Wallet: focus = "wallet"; break;
      default: break;
    }
  }
  const char* modal = sc == fry::ui::S_ConfirmReset ? (ui->resetArmed() ? "confirm_armed" : "confirm") : "none";
  if (v2 && v2->consentModalOpen()) modal = "olostep_consent";
  const uint32_t inCrc = crc32((const uint8_t*)ui->inputBytesForCrcOnly(), ui->inputLen());
  const uint8_t v2Sc = v2 ? (uint8_t)v2->v2Screen() : 255u;
  const uint8_t v2Tab = v2 ? (uint8_t)v2->homeTab() : 0u;
  const uint8_t holdPct = v2 ? v2->holdResetState().progressPct : 0u;
  uint32_t st[8] = {sc, ui->keyboardLayer(), ui->keyboardShowing(), ui->inputLen(), ui->resetArmed(),
                    (uint32_t)ui->scanCount(), v2Sc, v2Tab};
  reply("{\"cmd\":\"%s\",\"ok\":true,\"ui_ver\":%u,\"screen\":%u,\"name\":\"%s\",\"v2_screen\":%u,\"v2_name\":\"%s\","
        "\"tab\":%u,\"tab_name\":\"%s\",\"saver\":%s,\"consent\":%s,\"hold_pct\":%u,\"dvpn\":%s,\"olostep\":%s,"
        "\"focus\":\"%s\",\"input_len\":%u,\"input_crc\":\"%08x\","
        "\"layer\":%u,\"show\":%u,\"modal\":\"%s\",\"scan_count\":%d,\"scanning\":%u,\"cw\":%d,\"ch\":%d,\"cal_step\":%u,"
        "\"rot\":%u,\"bright\":%u,\"has_key\":%s,\"has_wifi\":%s,\"redraws\":%u,\"full_clears\":%u,\"partial_redraws\":%u,"
        "\"sprite_depth\":%u,\"sprite_fallbacks\":%u,\"has_smooth\":%s,\"avg_tick_us\":%u,\"max_tick_us\":%u,"
        "\"state_crc\":\"%08x\",\"heap\":%u}",
        cmd, v2 ? 2u : 1u, (unsigned)sc, tScreenName(sc), (unsigned)v2Sc, v2 ? tV2ScreenName(v2Sc) : "none",
        (unsigned)v2Tab, v2 ? tV2TabName(v2Tab) : "none", (v2 && v2->saverActive()) ? "true" : "false",
        (v2 && v2->consentModalOpen()) ? "true" : "false", (unsigned)holdPct,
        (v2 && v2->dvpnEnabled()) ? "true" : "false", (v2 && v2->olostepEnabled()) ? "true" : "false",
        focus, (unsigned)ui->inputLen(), (unsigned)inCrc, (unsigned)ui->keyboardLayer(),
        (unsigned)ui->keyboardShowing(), modal, ui->scanCount(), (unsigned)ui->scanInProgress(), ui->canvasW(), ui->canvasH(), (unsigned)ui->calibrateStep(),
        (unsigned)ui->rotationState(), (unsigned)ui->brightnessState(), ui->hasMinerKeyStored() ? "true" : "false",
        ui->hasWifiStored() ? "true" : "false", (unsigned)ui->redrawCount(),
        (unsigned)ui->fullClearCount(), (unsigned)ui->partialRedrawCount(),
        (unsigned)fry_dispdev::lgfxSpriteDepth(), (unsigned)fry_dispdev::lgfxSpriteFallbacks(), canvasHasSmooth() ? "true" : "false",
        (unsigned)fry_uitest_hooks::avgTickUs(), (unsigned)fry_uitest_hooks::maxTickUs(),
        (unsigned)crc32((const uint8_t*)st, sizeof(st)), (unsigned)ESP.getFreeHeap());
}

bool nextInt(char** save, long* out) {
  char* t = strtok_r(nullptr, " ", save);
  if (!t) return false;
  char* e = nullptr;
  *out = strtol(t, &e, 10);
  return e && *e == 0;
}

void cmdInfo() {
  const fry::disp::Info& r = fry_uitest_hooks::resolved();
  reply("{\"cmd\":\"INFO\",\"ok\":true,\"fw\":\"%s\",\"git\":\"%s\",\"chip\":\"%s\",\"mode\":\"%s\",\"panel\":\"%s\",\"touch\":\"%s\","
        "\"touch_init_ok\":%s,\"w\":%u,\"h\":%u,\"free_heap\":%u,\"uptime_ms\":%u,\"sprite_depth\":%u,\"sprite_w\":%u,\"sprite_h\":%u,"
        "\"sprite_fallbacks\":%u,\"has_smooth\":%s,\"tap_raw_space\":\"lgfx_getTouch_pre_calibration\"}",
        FRY_FIRMWARE_VERSION, FRY_GIT_SHA, ESP.getChipModel(), tModeName(r.mode), fry::disp::panelName(r.panel), fry::disp::touchName(r.touch),
        fry_dispdev::lgfxTouchInitOk() ? "true" : "false", (unsigned)r.width, (unsigned)r.height, (unsigned)ESP.getFreeHeap(),
        (unsigned)millis(), (unsigned)fry_dispdev::lgfxSpriteDepth(), (unsigned)fry_dispdev::lgfxSpriteW(),
        (unsigned)fry_dispdev::lgfxSpriteH(), (unsigned)fry_dispdev::lgfxSpriteFallbacks(), canvasHasSmooth() ? "true" : "false");
}

void cmdTouchHw() {
  fry_dispdev::TestTouchHw h;
  if (!fry_dispdev::lgfxTestTouchHw(h)) {
    reply("{\"cmd\":\"TOUCH_HW\",\"ok\":false,\"err\":\"xpt2046_not_active\"}");
    return;
  }
  // A touch is being sensed (Z1 up) while PENIRQ is still HIGH after the 0x80 power-down: PENIRQ is disabled or stuck -> reads blocked.
  const bool blocked = h.z1 > 200 && h.penirqAfter == 1;
  reply("{\"cmd\":\"TOUCH_HW\",\"ok\":true,\"temp0\":%u,\"vbat\":%u,\"z1\":%u,\"z2\":%u,\"x\":%u,\"y\":%u,\"z\":%d,"
        "\"penirq_before\":%d,\"penirq_after\":%d,\"last_cmd\":\"0x%02X\",\"blocked\":%s}",
        (unsigned)h.temp0, (unsigned)h.vbat, (unsigned)h.z1, (unsigned)h.z2, (unsigned)h.x, (unsigned)h.y, h.z, h.penirqBefore, h.penirqAfter,
        (unsigned)h.lastCmd, blocked ? "true" : "false");
}

void cmdPalette() {
  const fry::ui::Pal p = fry::ui::palette(false);
  reply("{\"cmd\":\"PALETTE\",\"ok\":true,\"bg\":\"%04x\",\"fg\":\"%04x\",\"accent\":\"%04x\",\"ok_c\":\"%04x\",\"err\":\"%04x\",\"warn\":\"%04x\","
        "\"dim\":\"%04x\",\"btn\":\"%04x\",\"primary\":\"%04x\",\"on_primary\":\"%04x\",\"pressed\":\"%04x\",\"pressed_text\":\"%04x\","
        "\"err_text\":\"%04x\",\"surface\":\"%04x\",\"border\":\"%04x\"}",
        p.bg, p.fg, p.accent, p.ok, p.err, p.warn, p.dim, p.btn, p.primary, p.onPrimary, p.pressed, p.pressedText, p.errText, p.surface, p.border);
}

uint16_t to565(uint8_t r, uint8_t g, uint8_t b) { return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)); }

void cmdPixel(char* save) {
  long x, y;
  if (!nextInt(&save, &x) || !nextInt(&save, &y)) {
    reply("{\"cmd\":\"PIXEL\",\"ok\":false,\"err\":\"args\"}");
    return;
  }
  uint8_t r, g, b;
  if (!fry_dispdev::lgfxTestPixel((int16_t)x, (int16_t)y, &r, &g, &b)) {
    reply("{\"cmd\":\"PIXEL\",\"ok\":false,\"err\":\"no_display\"}");
    return;
  }
  reply("{\"cmd\":\"PIXEL\",\"ok\":true,\"x\":%d,\"y\":%d,\"rgb565\":\"%04x\",\"r\":%u,\"g\":%u,\"b\":%u}", (int)x, (int)y,
        to565(r, g, b), r, g, b);
}

void cmdHist(char* save) {
  long x, y, w, h;
  if (!nextInt(&save, &x) || !nextInt(&save, &y) || !nextInt(&save, &w) || !nextInt(&save, &h) || w < 1 || h < 1 || w * h > 400) {
    reply("{\"cmd\":\"HIST\",\"ok\":false,\"err\":\"args\"}");
    return;
  }
  uint16_t col[10];
  uint16_t cnt[10];
  int n = 0;
  for (long yy = y; yy < y + h; yy++)
    for (long xx = x; xx < x + w; xx++) {
      uint8_t r, g, b;
      if (!fry_dispdev::lgfxTestPixel((int16_t)xx, (int16_t)yy, &r, &g, &b)) continue;
      const uint16_t c = to565(r, g, b);
      int i = 0;
      while (i < n && col[i] != c) i++;
      if (i == n && n < 10) {
        col[n] = c;
        cnt[n] = 0;
        n++;
      }
      if (i < n) cnt[i]++;
    }
  char list[200];
  size_t o = 0;
  list[0] = 0;
  for (int i = 0; i < n && o + 20 < sizeof(list); i++) o += snprintf(list + o, sizeof(list) - o, "%s[\"%04x\",%u]", i ? "," : "", col[i], cnt[i]);
  reply("{\"cmd\":\"HIST\",\"ok\":true,\"colors\":[%s]}", list);
}

void armInject(const char* cmd, int16_t x, int16_t y, uint16_t z, bool screen, bool hold) {
  if (s_pending != P_NONE) {
    reply("{\"cmd\":\"%s\",\"ok\":false,\"err\":\"busy\"}", cmd);
    return;
  }
  if (!fry_uitest_hooks::touchUi()) {
    reply("{\"cmd\":\"%s\",\"ok\":false,\"err\":\"no_touch_ui\"}", cmd);
    return;
  }
  fry_dispdev::lgfxTestInjectClear();
  s_pendingCmd = cmd;
  s_pendSeq = s_replySeq;
  s_pendRx = s_replyRx;
  s_started = millis();
  if (hold) {
    fry_dispdev::lgfxTestPress(x, y, z, screen);
    s_pending = P_PRESS;
    s_deadline = s_started + 250;  // a few UI ticks: press edge seen, button redrawn pressed
  } else {
    fry_dispdev::lgfxTestTap(x, y, z, screen);
    s_pending = P_INJECT;
    s_deadline = s_started + 3000;
  }
}

void cmdCalib() {
  const fry::disp::Info& r = fry_uitest_hooks::resolved();
  fry::disp::Canvas* cv = fry_dispdev::lgfxCanvas();
  const int W = (cv && cv->width() > 0) ? (int)cv->width() : (r.width > r.height ? r.width : r.height);
  const int H = (cv && cv->height() > 0) ? (int)cv->height() : (r.width > r.height ? r.height : r.width);
  int16_t pts[9][2];
  fry::ui::calibSamplePoints(W, H, pts);
  char list[330];
  size_t o = 0;
  list[0] = 0;
  bool cal = false;
  for (int i = 0; i < 9; i++) {
    int16_t x = pts[i][0], y = pts[i][1];
    cal = fry_dispdev::lgfxTestMapCal(&x, &y);
    o += snprintf(list + o, sizeof(list) - o, "%s[%d,%d,%d,%d]", i ? "," : "", pts[i][0], pts[i][1], x, y);
  }
  reply("{\"cmd\":\"CALIB_TEST\",\"ok\":true,\"cal\":%s,\"w\":%d,\"h\":%d,\"pts\":[%s]}", cal ? "true" : "false", W, H, list);
}

void handle(char* line) {
  // line = "FRY_TEST CMD args [#seq]"
  s_replySeq = parseSeq(line);
  s_replyRx = millis();
  char* save = nullptr;
  strtok_r(line, " ", &save);  // FRY_TEST
  char* cmd = strtok_r(nullptr, " ", &save);
  if (!cmd) {
    reply("{\"ok\":false,\"err\":\"no_cmd\"}");
    return;
  }
  for (char* c = cmd; *c; c++)
    if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
  long a, b, z;
  if (rejectWhileBusy(s_pending != P_NONE, cmd)) {
    reply("{\"cmd\":\"%s\",\"ok\":false,\"err\":\"busy\"}", cmd);
    return;
  }
  if (!strcmp(cmd, "INFO")) cmdInfo();
  else if (!strcmp(cmd, "TOUCH_HW")) cmdTouchHw();
  else if (!strcmp(cmd, "PALETTE")) cmdPalette();
  else if (!strcmp(cmd, "PIXEL")) cmdPixel(save);
  else if (!strcmp(cmd, "HIST")) cmdHist(save);
  else if (!strcmp(cmd, "TAP_RAW")) {
    if (nextInt(&save, &a) && nextInt(&save, &b) && nextInt(&save, &z)) armInject("TAP_RAW", (int16_t)a, (int16_t)b, (uint16_t)z, false, false);
    else reply("{\"cmd\":\"TAP_RAW\",\"ok\":false,\"err\":\"args\"}");
  } else if (!strcmp(cmd, "TAP")) {
    if (nextInt(&save, &a) && nextInt(&save, &b)) armInject("TAP", (int16_t)a, (int16_t)b, 900, true, false);
    else reply("{\"cmd\":\"TAP\",\"ok\":false,\"err\":\"args\"}");
  } else if (!strcmp(cmd, "PRESS")) {
    if (nextInt(&save, &a) && nextInt(&save, &b) && nextInt(&save, &z)) {
      const char* s = strtok_r(nullptr, " ", &save);
      armInject("PRESS", (int16_t)a, (int16_t)b, (uint16_t)z, s && (s[0] == 'S' || s[0] == 's'), true);
    } else reply("{\"cmd\":\"PRESS\",\"ok\":false,\"err\":\"args\"}");
  } else if (!strcmp(cmd, "RELEASE")) {
    if (s_pending != P_NONE && s_pending != P_PRESS) {
      reply("{\"cmd\":\"RELEASE\",\"ok\":false,\"err\":\"busy\"}");
    } else {
      s_pending = P_INJECT;
      s_pendingCmd = "RELEASE";
      s_pendSeq = s_replySeq;
      s_pendRx = s_replyRx;
      s_started = millis();
      s_deadline = s_started + 3000;
      fry_dispdev::lgfxTestInjectClear();
      fry_dispdev::lgfxTestRelease();
      if (!fry_dispdev::lgfxTestInjectActive()) {  // nothing was held
        s_pending = P_NONE;
        replyState("RELEASE");
      }
    }
  } else if (!strcmp(cmd, "CALIB_TEST")) cmdCalib();
  else if (!strcmp(cmd, "SCREEN_STATE")) replyState("SCREEN_STATE");
  else if (!strcmp(cmd, "SOAK")) {
    if (nextInt(&save, &a) && a >= 100 && a <= 60000 && s_pending == P_NONE) {
      TouchUI* ui = fry_uitest_hooks::touchUi();
      if (ui) ui->tick(millis());
      s_pending = P_SOAK;
      s_pendingCmd = "SOAK";
      s_pendSeq = s_replySeq;
      s_pendRx = s_replyRx;
      s_started = millis();
      s_deadline = s_started + (uint32_t)a;
      s_edges0 = fry_dispdev::lgfxTestEdges();
      s_soakHeap0 = ESP.getFreeHeap();
      s_soakFullClears0 = ui ? ui->fullClearCount() : 0u;
      s_soakPartialRedraws0 = ui ? ui->partialRedrawCount() : 0u;
      s_soakSpriteFallbacks0 = fry_dispdev::lgfxSpriteFallbacks();
      fry_uitest_hooks::resetTickStats();
    } else reply("{\"cmd\":\"SOAK\",\"ok\":false,\"err\":\"args_or_busy\"}");
  } else if (!strcmp(cmd, "GOTO")) {
    // Screen state only (no config write, no Wi-Fi, no NVS): legacy aliases + all V2 screens
    const char* w = strtok_r(nullptr, " ", &save);
    TouchUI* ui = fry_uitest_hooks::touchUi();
    bool ok = false;
    if (ui && w) {
      fry::ui::TouchUIv2* v2 = ui->v2();
      if (v2) {
        using fry::ui::HomeTab;
        using fry::ui::V2Screen;
        const uint32_t now = millis();
        if (!strcmp(w, "dashboard") || !strcmp(w, "home_status")) ok = v2->gotoV2ForTest(V2Screen::Home, HomeTab::Status, false, now);
        else if (!strcmp(w, "home_network")) ok = v2->gotoV2ForTest(V2Screen::Home, HomeTab::Network, false, now);
        else if (!strcmp(w, "home_miner")) ok = v2->gotoV2ForTest(V2Screen::Home, HomeTab::Miner, false, now);
        else if (!strcmp(w, "settings") || !strcmp(w, "home_settings")) ok = v2->gotoV2ForTest(V2Screen::Home, HomeTab::Settings, false, now);
        else if (!strcmp(w, "calibrate")) ok = v2->gotoV2ForTest(V2Screen::Calibrate, HomeTab::Status, false, now);
        else if (!strcmp(w, "factory_reset") || !strcmp(w, "reset_hold")) ok = v2->gotoV2ForTest(V2Screen::ResetHold, HomeTab::Settings, false, now);
        else if (!strcmp(w, "welcome")) ok = v2->gotoV2ForTest(V2Screen::Welcome, HomeTab::Status, false, now);
        else if (!strcmp(w, "app_qr")) ok = v2->gotoV2ForTest(V2Screen::AppQr, HomeTab::Status, false, now);
        else if (!strcmp(w, "key")) ok = v2->gotoV2ForTest(V2Screen::Key, HomeTab::Status, false, now);
        else if (!strcmp(w, "key_kb")) ok = v2->gotoV2ForTest(V2Screen::Key, HomeTab::Status, true, now);
        else if (!strcmp(w, "wifi_list")) ok = v2->gotoV2ForTest(V2Screen::WifiList, HomeTab::Status, false, now);
        else if (!strcmp(w, "wifi_ssid")) ok = v2->gotoV2ForTest(V2Screen::WifiSsid, HomeTab::Status, false, now);
        else if (!strcmp(w, "wifi_pass")) ok = v2->gotoV2ForTest(V2Screen::WifiPass, HomeTab::Status, false, now);
        else if (!strcmp(w, "wallet")) ok = v2->gotoV2ForTest(V2Screen::Wallet, HomeTab::Status, false, now);
        else if (!strcmp(w, "earn")) ok = v2->gotoV2ForTest(V2Screen::Earn, HomeTab::Status, false, now);
        else if (!strcmp(w, "olostep")) ok = v2->gotoV2ForTest(V2Screen::OlostepConsent, HomeTab::Miner, false, now);
        else if (!strcmp(w, "review")) ok = v2->gotoV2ForTest(V2Screen::Review, HomeTab::Status, false, now);
        else if (!strcmp(w, "connect")) ok = v2->gotoV2ForTest(V2Screen::Connect, HomeTab::Status, false, now);
        else if (!strcmp(w, "done")) ok = v2->gotoV2ForTest(V2Screen::Done, HomeTab::Status, false, now);
        else if (!strcmp(w, "saver")) {
          ok = v2->gotoV2ForTest(V2Screen::Home, HomeTab::Status, false, now);
          if (ok) v2->triggerSaverNow();
        }
      } else {
        uint8_t id = 255;
        if (!strcmp(w, "dashboard")) id = fry::ui::S_Dashboard;
        else if (!strcmp(w, "settings")) id = fry::ui::S_Settings;
        else if (!strcmp(w, "calibrate")) id = fry::ui::S_Calibrate;
        else if (!strcmp(w, "factory_reset")) id = fry::ui::S_ConfirmReset;
        if (id != 255) ok = ui->gotoForTest(id, millis());
      }
    }
    if (!ok) reply("{\"cmd\":\"GOTO\",\"ok\":false,\"err\":\"args\"}");
    else replyState("GOTO");
  } else if (!strcmp(cmd, "RESET_UI")) {
    TouchUI* ui = fry_uitest_hooks::touchUi();
    if (ui) {
      ui->resetForTest(millis());
      ui->tick(millis());
    }
    replyState("RESET_UI");
  } else {
    reply("{\"ok\":false,\"err\":\"unknown_cmd\"}");
  }
}

void service() {
  if (s_pending == P_NONE) return;
  const uint32_t now = millis();
  s_replySeq = s_pendSeq;  // deferred replies answer the request that armed them, not whichever line came last
  s_replyRx = s_pendRx;
  if (s_pending == P_INJECT) {
    if (fry_dispdev::lgfxTestInjectDone() && !s_settle) {
      s_settle = true;  // release samples are consumed; give the UI tick that debounces + redraws one more pass
    } else if (s_settle) {
      s_settle = false;
      fry_dispdev::lgfxTestInjectClear();
      s_pending = P_NONE;
      replyState(s_pendingCmd);
    } else if ((int32_t)(now - s_deadline) >= 0) {
      s_pending = P_NONE;
      s_settle = false;
      fry_dispdev::lgfxTestInjectAbort();  // a tap reported as failed must not execute later and desynchronise the next steps
      reply("{\"cmd\":\"%s\",\"ok\":false,\"err\":\"timeout\"}", s_pendingCmd);
    }
  } else if (s_pending == P_PRESS) {
    if ((int32_t)(now - s_deadline) >= 0) {
      s_pending = P_NONE;
      replyState(s_pendingCmd);
    }
  } else if (s_pending == P_SOAK) {
    if ((int32_t)(now - s_deadline) >= 0) {
      s_pending = P_NONE;
      const uint32_t n = fry_dispdev::lgfxTestEdges() - s_edges0;
      const uint32_t heapNow = ESP.getFreeHeap();
      const int32_t heapDelta = (int32_t)heapNow - (int32_t)s_soakHeap0;
      TouchUI* ui = fry_uitest_hooks::touchUi();
      const uint32_t fullClearsDelta = ui ? (uint32_t)(ui->fullClearCount() - s_soakFullClears0) : 0u;
      const uint32_t partialRedrawsDelta = ui ? (uint32_t)(ui->partialRedrawCount() - s_soakPartialRedraws0) : 0u;
      const uint32_t spriteFallbacksDelta = (uint32_t)(fry_dispdev::lgfxSpriteFallbacks() - s_soakSpriteFallbacks0);
      reply("{\"cmd\":\"SOAK\",\"ok\":true,\"ms\":%u,\"touches\":%u,\"phantoms\":%u,\"ticks\":%u,\"avg_tick_us\":%u,\"max_tick_us\":%u,"
            "\"heap_start\":%u,\"heap\":%u,\"heap_delta\":%d,\"full_clears_delta\":%u,\"partial_redraws_delta\":%u,\"sprite_fallbacks_delta\":%u}",
            (unsigned)(now - s_started), (unsigned)n, (unsigned)n,
            (unsigned)fry_uitest_hooks::tickCount(), (unsigned)fry_uitest_hooks::avgTickUs(),
            (unsigned)fry_uitest_hooks::maxTickUs(), (unsigned)s_soakHeap0, (unsigned)heapNow, (int)heapDelta,
            (unsigned)fullClearsDelta, (unsigned)partialRedrawsDelta, (unsigned)spriteFallbacksDelta);
    }
  }
}

}  // namespace

bool tap(bool improvTransportRunning) {
  service();
  // The assembler leaves every byte that does not start a FRY_TEST line where Improv will read it, and reports when it owns the stream
  // (half a line received, or an 'F' at the head) so main.cpp keeps Improv off the stream in that iteration: Improv discards bytes it does
  // not recognise and used to swallow the tail of a line that was still arriving (a lost command, no reply).
  SerialIf io;
  s_lines.drainOthers = true;  // sole reader of the bench image's serial stream (Improv's own read loop is compiled out): see test_line.h
  return s_lines.step(io, millis(), [](char* line) { handle(line); },
                      [improvTransportRunning](uint8_t b) { fry_improv::feedByte(b, improvTransportRunning); });
}

}  // namespace fry_ui_test

#endif
