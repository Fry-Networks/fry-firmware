#include "touch_ui_v2.h"

#include <stdio.h>
#include <string.h>

#include "algo_address.h"
#include "display_renderer_v2.h"
#include "fry_validators.h"
#include "qr_draw.h"
#include "ui_widgets.h"

namespace fry {
namespace ui {

namespace {

const uint32_t kPollMs = 1000;
const uint32_t kScanPollMs = 250;
const uint32_t kScanTimeoutMs = 12000;
const uint32_t kFrameMs = 100;

void copyStr(char* dst, size_t cap, const char* src) {
  if (!dst || cap == 0) return;
  if (!src) {
    dst[0] = 0;
    return;
  }
  strncpy(dst, src, cap - 1);
  dst[cap - 1] = 0;
}

const char* stageLabel(ConnectStage s) {
  switch (s) {
    case ConnectStage::Save: return "Save settings";
    case ConnectStage::Wifi: return "Join Wi-Fi";
    case ConnectStage::Ip: return "Get an IP address";
    case ConnectStage::Register: return "Register with Fry";
    case ConnectStage::Relay: return "Start the relay";
  }
  return "";
}

bool isAnimatedV2(V2Screen s, HomeTab tab, bool saver) {
  if (saver) return true;
  if (s == V2Screen::Connect || s == V2Screen::Update || s == V2Screen::Done) return true;
  if (s == V2Screen::Home && tab == HomeTab::Status) return true;
  return false;
}

enum class DirtyImpact : uint8_t {
  None = 0,
  Telemetry = 1,
  Partial = 2,
  Full = 3,
};

bool isMiningLike(MinerState s) {
  return s == MinerState::Mining || s == MinerState::HeartbeatOk;
}

DirtyImpact ble0AChangeImpact(V2Screen s, HomeTab tab, bool saver, const Ble0AStatus& a, const Ble0AStatus& b) {
  if (saver || s == V2Screen::Connect || s == V2Screen::Done || s == V2Screen::Update ||
      (s == V2Screen::Home && tab == HomeTab::Status)) {
    const DerivedMode ma = deriveMode(a);
    const DerivedMode mb = deriveMode(b);
    const bool modeChanged = (ma.mode != mb.mode) || (ma.code != mb.code);
    const bool identityChanged =
        strcmp(a.name, b.name) != 0 ||
        strcmp(a.chip, b.chip) != 0 ||
        strcmp(a.fw, b.fw) != 0 ||
        strcmp(a.updTo, b.updTo) != 0;
    const bool ssidConnectingChanged =
        (ma.mode == DisplayMode::Connecting || mb.mode == DisplayMode::Connecting) && strcmp(a.ssid, b.ssid) != 0;

    const bool retryMode = (ma.mode == DisplayMode::Retry || mb.mode == DisplayMode::Retry);
    const bool retryVisibilityChanged = retryMode && ((a.retry < 0) != (b.retry < 0));
    const bool retryTickChanged =
        retryMode && !retryVisibilityChanged && (b.retry >= 0 && (a.retry != b.retry || a.retryOf != b.retryOf));

    if (saver) {
      // During Saver, NEVER trigger a full-screen clear from delayed VPN/retry/mode/status changes.
      // Mode or structural text updates repaint via buffered region tiles (kDirtyCore | kDirtyTelemetry | kDirtyStory).
      if (modeChanged || identityChanged || ssidConnectingChanged || retryVisibilityChanged || a.vpn != b.vpn ||
          a.olo != b.olo) {
        return DirtyImpact::Partial;
      }
      const bool telemetry =
          a.up != b.up ||
          a.epochS != b.epochS ||
          a.hb != b.hb ||
          a.rssi != b.rssi ||
          a.hasRssi != b.hasRssi ||
          a.relayed != b.relayed ||
          a.p50 != b.p50 ||
          a.p95 != b.p95 ||
          strcmp(a.ip, b.ip) != 0 ||
          strcmp(a.ota, b.ota) != 0 ||
          (a.upd >= 0 && a.upd != b.upd) ||
          retryTickChanged;
      return telemetry ? DirtyImpact::Telemetry : DirtyImpact::None;
    }

    if (modeChanged || identityChanged || ssidConnectingChanged || retryVisibilityChanged) {
      return DirtyImpact::Full;
    }
    // Non-structural VPN/Olostep toggle (same DisplayMode, e.g. olo flips while vpn==1): repaint buffered regions only.
    if (a.vpn != b.vpn || a.olo != b.olo) {
      return DirtyImpact::Partial;
    }
    const bool telemetry =
        a.up != b.up ||
        a.epochS != b.epochS ||
        a.hb != b.hb ||
        a.rssi != b.rssi ||
        a.hasRssi != b.hasRssi ||
        a.relayed != b.relayed ||
        a.p50 != b.p50 ||
        a.p95 != b.p95 ||
        strcmp(a.ip, b.ip) != 0 ||
        strcmp(a.ota, b.ota) != 0 ||
        (a.upd >= 0 && a.upd != b.upd) ||
        retryTickChanged;
    return telemetry ? DirtyImpact::Telemetry : DirtyImpact::None;
  }
  if (s == V2Screen::AppQr) {
    return ((a.s == 1) != (b.s == 1)) ? DirtyImpact::Full : DirtyImpact::None;
  }
  if (s == V2Screen::Home && tab == HomeTab::Network) {
    if (a.vpn != b.vpn || a.relayed != b.relayed || a.p50 != b.p50 || a.rssi != b.rssi || a.hasRssi != b.hasRssi ||
        strcmp(a.ip, b.ip) != 0) {
      return DirtyImpact::Telemetry;
    }
    return DirtyImpact::None;
  }
  if (s == V2Screen::Home && tab == HomeTab::Miner) {
    return (a.kc != b.kc || strcmp(a.chip, b.chip) != 0) ? DirtyImpact::Full : DirtyImpact::None;
  }
  return DirtyImpact::None;
}

DirtyImpact statusChangeImpact(V2Screen s, HomeTab tab, bool saver, const MinerStatus& a, const MinerStatus& b) {
  const bool stateStructural = (a.state != b.state) && !(isMiningLike(a.state) && isMiningLike(b.state));
  const bool stateHbFlip = (a.state != b.state) && !stateStructural;
  if (saver || s == V2Screen::Connect || s == V2Screen::Done || s == V2Screen::Update ||
      (s == V2Screen::Home && tab == HomeTab::Status)) {
    if (saver) {
      if (stateStructural || a.errCode != b.errCode) return DirtyImpact::Partial;
      const bool telemetry =
          stateHbFlip ||
          a.lastHeartbeatOk != b.lastHeartbeatOk ||
          a.uptimeS != b.uptimeS ||
          a.rssi != b.rssi ||
          a.otaPct != b.otaPct ||
          strcmp(a.ip, b.ip) != 0;
      return telemetry ? DirtyImpact::Telemetry : DirtyImpact::None;
    }
    const bool ssidShown = (a.state == MinerState::WifiConnecting || b.state == MinerState::WifiConnecting);
    const bool structural =
        stateStructural ||
        a.errCode != b.errCode ||
        (ssidShown && strcmp(a.ssid, b.ssid) != 0) ||
        strcmp(a.otaStage, b.otaStage) != 0 ||
        strcmp(a.apSsid, b.apSsid) != 0 ||
        strcmp(a.apIp, b.apIp) != 0 ||
        strcmp(a.boardName, b.boardName) != 0 ||
        strcmp(a.fwVersion, b.fwVersion) != 0;
    if (structural) return DirtyImpact::Full;
    const bool telemetry =
        stateHbFlip ||
        a.lastHeartbeatOk != b.lastHeartbeatOk ||
        a.uptimeS != b.uptimeS ||
        a.rssi != b.rssi ||
        a.otaPct != b.otaPct ||
        strcmp(a.ip, b.ip) != 0;
    return telemetry ? DirtyImpact::Telemetry : DirtyImpact::None;
  }
  if (s == V2Screen::Home && tab == HomeTab::Network) {
    const bool structural =
        stateStructural ||
        a.errCode != b.errCode ||
        strcmp(a.ssid, b.ssid) != 0 ||
        strcmp(a.boardName, b.boardName) != 0 ||
        strcmp(a.fwVersion, b.fwVersion) != 0;
    if (structural) return DirtyImpact::Full;
    return (a.rssi != b.rssi || strcmp(a.ip, b.ip) != 0) ? DirtyImpact::Telemetry : DirtyImpact::None;
  }
  if (s == V2Screen::Home && tab == HomeTab::Miner) {
    const bool structural =
        stateStructural ||
        a.errCode != b.errCode ||
        strcmp(a.boardName, b.boardName) != 0 ||
        strcmp(a.fwVersion, b.fwVersion) != 0 ||
        strcmp(a.minerKeyLast4, b.minerKeyLast4) != 0;
    return structural ? DirtyImpact::Full : DirtyImpact::None;
  }
  return DirtyImpact::None;
}

bool screenShowsPressFeedback(V2Screen s, HomeTab tab, bool saver, uint8_t connectErrCode) {
  if (saver) return false;
  switch (s) {
    case V2Screen::Welcome:
    case V2Screen::AppQr:
    case V2Screen::Key:
    case V2Screen::WifiList:
    case V2Screen::WifiSsid:
    case V2Screen::WifiPass:
    case V2Screen::Wallet:
    case V2Screen::Earn:
    case V2Screen::OlostepConsent:
    case V2Screen::Review:
      return true;
    case V2Screen::Connect:
      return connectErrCode != 0;
    case V2Screen::Home:
      return tab != HomeTab::Status;
    case V2Screen::Boot:
    case V2Screen::Done:
    case V2Screen::Update:
    case V2Screen::ResetHold:
    case V2Screen::Calibrate:
    default:
      return false;
  }
}

void drawWrapped(disp::Canvas& c, int16_t x, int16_t y, int16_t maxW, int16_t maxLines, const char* text, uint16_t fg,
                 uint16_t bg) {
  if (!text || maxW < 6 || maxLines <= 0) return;
#if defined(FRY_HAS_SMOOTH_UI)
  if (c.hasSmooth()) {
    const int16_t lh = (int16_t)(c.styledFontHeight(disp::FontRole::BodySm) + 2);
    const size_t n = strlen(text);
    size_t pos = 0;
    for (int line = 0; line < maxLines && pos < n; line++) {
      while (pos < n && text[pos] == ' ') pos++;
      if (pos >= n) break;
      size_t best = 0;
      size_t lastSp = 0;
      char row[72];
      for (size_t k = 1; pos + k <= n && k < sizeof(row) - 1; k++) {
        memcpy(row, text + pos, k);
        row[k] = 0;
        if (c.measureStyledText(row, disp::FontRole::BodySm) > maxW) break;
        best = k;
        if (pos + k == n || text[pos + k] == ' ') lastSp = k;
      }
      if (best == 0) best = 1;
      const size_t take = (pos + best < n && lastSp > 0) ? lastSp : best;
      memcpy(row, text + pos, take);
      row[take] = 0;
      c.drawStyledText(x, (int16_t)(y + line * lh), row, disp::FontRole::BodySm, fg, bg);
      pos += take;
    }
    return;
  }
#endif
  const int cols = maxW / 6;
  const size_t n = strlen(text);
  size_t pos = 0;
  for (int line = 0; line < maxLines && pos < n; line++) {
    while (pos < n && text[pos] == ' ') pos++;
    if (pos >= n) break;
    size_t take = (n - pos > (size_t)cols) ? (size_t)cols : (n - pos);
    if (pos + take < n) {
      size_t sp = take;
      while (sp > 0 && text[pos + sp] != ' ') sp--;
      if (sp > 0) take = sp;
    }
    char row[64];
    if (take >= sizeof(row)) take = sizeof(row) - 1;
    memcpy(row, text + pos, take);
    row[take] = 0;
    c.drawText(x, (int16_t)(y + line * 10), row, 1, fg, bg);
    pos += take;
  }
}

#if defined(FRY_HAS_SMOOTH_UI)
int16_t clampRegionDim(int16_t d) {
  if (d <= 0) return 128;
  return d > 128 ? 128 : d;
}

void drawNetworkTextStrip(disp::Canvas& c, int16_t rx, int16_t ry, int16_t rw, int16_t rh, uint16_t bg,
                          const char* text, disp::FontRole role, uint16_t fg) {
  if (rw <= 0 || rh <= 0) return;
  const int16_t maxW = clampRegionDim(c.maxRegionW());
  const int16_t maxH = clampRegionDim(c.maxRegionH());
  const int16_t firstH = rh > maxH ? maxH : rh;
  const int16_t firstW = rw > maxW ? maxW : rw;
  if (c.beginRegion(rx, ry, firstW, firstH, bg)) {
    c.beginBatch();
    drawTruncStyled(c, rx, ry, rw, text, role, fg, bg);
    c.endRegion();
    const int16_t textW = c.measureStyledText(text, role);
    for (int16_t oy = 0; oy < rh; oy = (int16_t)(oy + maxH)) {
      const int16_t th = (int16_t)((rh - oy) > maxH ? maxH : (rh - oy));
      const int16_t ty = (int16_t)(ry + oy);
      for (int16_t ox = 0; ox < rw; ox = (int16_t)(ox + maxW)) {
        if (ox == 0 && oy == 0) continue;
        const int16_t tw = (int16_t)((rw - ox) > maxW ? maxW : (rw - ox));
        const int16_t tx = (int16_t)(rx + ox);
        if (c.beginRegion(tx, ty, tw, th, bg)) {
          if (textW > ox) {
            drawTruncStyled(c, rx, ry, rw, text, role, fg, bg);
          }
          c.endRegion();
        } else {
          c.fillRect(tx, ty, tw, th, bg);
          if (textW > ox) {
            c.setClip(tx, ty, tw, th);
            drawTruncStyled(c, rx, ry, rw, text, role, fg, bg);
            c.clearClip();
          }
        }
      }
    }
    c.endBatch();
    return;
  }
  c.beginBatch();
  c.fillRect(rx, ry, rw, rh, bg);
  drawTruncStyled(c, rx, ry, rw, text, role, fg, bg);
  c.endBatch();
}

void drawNetworkPillBuffered(disp::Canvas& c, int16_t rx, int16_t ry, int16_t rw, int16_t rh, uint16_t bg,
                             const char* label, bool active, uint16_t col, const Pal& p) {
  if (rw <= 0 || rh <= 0) return;
  const int16_t maxW = clampRegionDim(c.maxRegionW());
  const int16_t maxH = clampRegionDim(c.maxRegionH());
  const int16_t firstH = rh > maxH ? maxH : rh;
  const int16_t firstW = rw > maxW ? maxW : rw;
  if (c.beginRegion(rx, ry, firstW, firstH, bg)) {
    c.beginBatch();
    drawPill(c, rx, ry, rw, rh, label, active, col, p);
    c.endRegion();
    for (int16_t oy = 0; oy < rh; oy = (int16_t)(oy + maxH)) {
      const int16_t th = (int16_t)((rh - oy) > maxH ? maxH : (rh - oy));
      const int16_t ty = (int16_t)(ry + oy);
      for (int16_t ox = 0; ox < rw; ox = (int16_t)(ox + maxW)) {
        if (ox == 0 && oy == 0) continue;
        const int16_t tw = (int16_t)((rw - ox) > maxW ? maxW : (rw - ox));
        const int16_t tx = (int16_t)(rx + ox);
        if (c.beginRegion(tx, ty, tw, th, bg)) {
          drawPill(c, rx, ry, rw, rh, label, active, col, p);
          c.endRegion();
        } else {
          c.fillRect(tx, ty, tw, th, bg);
          c.setClip(tx, ty, tw, th);
          drawPill(c, rx, ry, rw, rh, label, active, col, p);
          c.clearClip();
        }
      }
    }
    c.endBatch();
    return;
  }
  c.beginBatch();
  c.fillRect(rx, ry, rw, rh, bg);
  drawPill(c, rx, ry, rw, rh, label, active, col, p);
  c.endBatch();
}

void drawChoiceCard(disp::Canvas& c, const Rect& r, const char* title, const char* sub, uint16_t accentStripe,
                    const Pal& p) {
  const bool pressed = p.down && r.contains(p.downX, p.downY);
  const uint16_t bg = pressed ? smooth_pal::kS3 : smooth_pal::kS1;
  const uint16_t bd = pressed ? p.accent : smooth_pal::kB1;
  drawCard(c, r.x, r.y, r.w, r.h, bg, bd, 7);
  // Left brand accent stripe
  c.fillRoundRect((int16_t)(r.x + 1), (int16_t)(r.y + 4), 3, (int16_t)(r.h - 8), 1, accentStripe);
  const int16_t textW = (int16_t)(r.w - 30);
  if (r.h >= 34) {
    int16_t ty = (int16_t)(r.y + (r.h - 32) / 2);
    if (ty < r.y + 4) ty = (int16_t)(r.y + 4);
    drawTruncStyled(c, (int16_t)(r.x + 12), ty, textW, title, disp::FontRole::HeadingMd, p.fg, bg);
    drawTruncStyled(c, (int16_t)(r.x + 12), (int16_t)(ty + 18), textW, sub, disp::FontRole::BodySm, p.dim, bg);
  } else {
    const int16_t fh = c.styledFontHeight(disp::FontRole::HeadingMd);
    drawTruncStyled(c, (int16_t)(r.x + 12), (int16_t)(r.y + (r.h - fh) / 2), textW, title, disp::FontRole::HeadingMd,
                    p.fg, bg);
  }
  const int16_t cy = (int16_t)(r.y + r.h / 2);
  const int16_t rx = (int16_t)(r.x + r.w - 13);
  c.drawWideLine((int16_t)(rx - 3), (int16_t)(cy - 4), (int16_t)(rx + 2), cy, 0.9f, p.dim);
  c.drawWideLine((int16_t)(rx + 2), cy, (int16_t)(rx - 3), (int16_t)(cy + 4), 0.9f, p.dim);
}
#endif

}  // namespace

void TouchUIv2::begin(disp::Canvas& c, TouchHal& t, cfg::Store& st, StatusSource& src, Actions& a) {
  c_ = &c;
  t_ = &t;
  st_ = &st;
  src_ = &src;
  a_ = &a;
  memset(&snap_, 0, sizeof(snap_));
  memset(&status_, 0, sizeof(status_));
  memset(&ble0a_, 0, sizeof(ble0a_));
  memset(ssids_, 0, sizeof(ssids_));
  memset(rssis_, 0, sizeof(rssis_));
  memset(secs_, 0, sizeof(secs_));
  memset(draftKey_, 0, sizeof(draftKey_));
  memset(draftSsid_, 0, sizeof(draftSsid_));
  memset(draftPass_, 0, sizeof(draftPass_));
  memset(draftWallet_, 0, sizeof(draftWallet_));
  memset(errMsg_, 0, sizeof(errMsg_));
  memset(text_, 0, sizeof(text_));
  memset(stages_, 0, sizeof(stages_));
  memset(&holdReset_, 0, sizeof(holdReset_));
  memset(cal_, 0, sizeof(cal_));

  externalBle0A_ = false;
  extVpn_ = -1;
  extOlo_ = -1;
  nSsid_ = 0;
  scanning_ = false;
  draftOpenWifi_ = false;
  keyEditMode_ = false;
  dvpn_ = a_ ? a_->getDvpnEnabled() : true;
  lastPersistedDvpn_ = dvpn_;
  lastPersistedOlo_ = a_ ? a_->getOlostepOptIn() : false;
  olostep_ = lastPersistedOlo_;
  oloLocal_ = olostep_;
  lastKeyLegacy_ = false;
  validationErr_ = false;
  textLen_ = 0;
  layer_ = kLayerLower;
  show_ = false;
  connectErrCode_ = 0;
  connectRetrying_ = false;
  connectFix_ = FixTarget::None;
  bright_ = 90;
  rot_ = (uint8_t)(a_->bootRotation() & 3);
  saverTimeoutS_ = 60;
  saverActive_ = false;
  calStep_ = 0;
  started_ = false;
  prevPressed_ = false;
  relCount_ = 0;
  tab_ = HomeTab::Status;

  st_->load(snap_);
  lastGen_ = snap_.generation;
  src_->read(status_);
  syncBle0AFromStatus();
  screen_ = (snap_.hasWifi && snap_.hasMinerKey) ? V2Screen::Home : V2Screen::Welcome;
  prevScreen_ = screen_;
  dirtyMask_ = kDirtyAll;
  renderedOnce_ = false;
#if defined(FRY_UI_TEST_CMD)
  redraws_ = 0;
#endif
#if defined(FRY_UI_TEST_CMD) || defined(PIO_UNIT_TESTING) || defined(UNIT_TEST)
  fullClears_ = 0;
  partialRedraws_ = 0;
#endif
}

void TouchUIv2::applyIntegrationOverrides(Ble0AStatus& st) const {
  if (!dvpn_) {
    st.vpn = 0;
    st.p50 = 0;
    st.p95 = 0;
  }
  if (oloLocal_) {
    st.olo = (st.s == 3 && olostep_) ? 1 : 0;
  }
}

void TouchUIv2::setBle0AStatus(const Ble0AStatus& st) {
  const Ble0AStatus prev = ble0a_;
  extVpn_ = st.vpn;
  extOlo_ = st.olo;
  if (a_) {
    const bool persistedDvpn = a_->getDvpnEnabled();
    if (persistedDvpn != lastPersistedDvpn_) {
      lastPersistedDvpn_ = persistedDvpn;
      dvpn_ = persistedDvpn;
      if (!dvpn_) extVpn_ = 0;
    }
    const bool persistedOlo = a_->getOlostepOptIn();
    if (persistedOlo != lastPersistedOlo_) {
      // External opt-in change (e.g. BLE GATT 4652590b write on FRY_HAS_OLOSTEP=1): sync UI state.
      lastPersistedOlo_ = persistedOlo;
      olostep_ = persistedOlo;
      oloLocal_ = false;
    } else if (oloLocal_ && st.s == 3 && ((st.olo > 0) == olostep_)) {
      // Telemetry caught up with the local toggle; stop masking future backend transitions.
      oloLocal_ = false;
    }
  }
  Ble0AStatus eff = st;
  applyIntegrationOverrides(eff);
  ble0a_ = eff;
  externalBle0A_ = true;
  const DirtyImpact impact = ble0AChangeImpact(screen_, tab_, saverActive_, prev, eff);
  if (impact == DirtyImpact::Full) {
    markDirty(kDirtyAll);
  } else if (impact == DirtyImpact::Partial) {
    markDirty((uint8_t)(kDirtyCore | kDirtyTelemetry | (saverActive_ ? kDirtyStory : 0u)));
  } else if (impact == DirtyImpact::Telemetry) {
    markDirty(kDirtyTelemetry);
  }
}

void TouchUIv2::syncBle0AFromStatus() {
  if (!externalBle0A_) {
    ble0a_ = ble0AFromMinerStatus(status_);
    ble0a_.vpn = (ble0a_.s == 3) ? (dvpn_ ? 1 : 0) : 0;
    ble0a_.olo = (ble0a_.s == 3) ? (olostep_ ? 1 : 0) : 0;
  } else {
    ble0a_.vpn = extVpn_;
    ble0a_.olo = extOlo_;
    applyIntegrationOverrides(ble0a_);
  }
}

uint8_t TouchUIv2::legacyCompatibleScreenId() const {
  switch (screen_) {
    case V2Screen::Boot:
    case V2Screen::Welcome: return S_FirstBoot;
    case V2Screen::AppQr: return S_AppQr;
    case V2Screen::Key: return S_MinerKey;
    case V2Screen::WifiList: return S_WifiList;
    case V2Screen::WifiSsid:
    case V2Screen::WifiPass:
    case V2Screen::Wallet: return S_Keyboard;
    case V2Screen::Connect: return S_Connecting;
    case V2Screen::Home: return tab_ == HomeTab::Settings ? S_Settings : S_Dashboard;
    case V2Screen::Update: return S_Ota;
    case V2Screen::ResetHold: return S_ConfirmReset;
    case V2Screen::Calibrate: return S_Calibrate;
    default: return S_SetupChoice;
  }
}

void TouchUIv2::go(V2Screen s, uint32_t now) {
  screen_ = s;
  screenSinceMs_ = now;
  validationErr_ = false;
  errMsg_[0] = 0;
  memset(&holdReset_, 0, sizeof(holdReset_));
  markDirty(kDirtyAll);

  switch (s) {
    case V2Screen::WifiList:
      nSsid_ = 0;
      scanning_ = a_->startWifiScan();
      lastScanMs_ = now - kScanPollMs;
      break;
    case V2Screen::Key:
      memset(text_, 0, sizeof(text_));
      memcpy(text_, "FEM-", 4);
      textLen_ = 4;
      layer_ = kLayerUpper;
      show_ = true;
      break;
    case V2Screen::WifiSsid:
      memset(text_, 0, sizeof(text_));
      textLen_ = 0;
      layer_ = kLayerLower;
      show_ = true;
      break;
    case V2Screen::WifiPass:
      memset(text_, 0, sizeof(text_));
      textLen_ = 0;
      layer_ = kLayerLower;
      show_ = false;
      break;
    case V2Screen::Wallet:
      memset(text_, 0, sizeof(text_));
      textLen_ = 0;
      layer_ = kLayerUpper;
      show_ = true;
      break;
    case V2Screen::Calibrate:
      calStep_ = 0;
      memset(cal_, 0, sizeof(cal_));
      st_->saveTouchCal(cal_);
      a_->applyTouchCal(cal_);
      break;
    default:
      break;
  }
}

bool TouchUIv2::submitMinerKey(const char* raw, uint32_t nowMs) {
  const MinerKeyParseResult r = parseMinerKey(raw);
  lastKeyLegacy_ = r.legacy;
  if (!r.valid) {
    validationErr_ = true;
    copyStr(errMsg_, sizeof(errMsg_),
            r.legacy ? "IOT- keys are now FEM- keys" : "Need FEM- + 32 letters/digits");
    markDirty(kDirtyAll);
    return false;
  }
  copyStr(draftKey_, sizeof(draftKey_), r.full);
  validationErr_ = false;
  errMsg_[0] = 0;
  go(V2Screen::WifiList, nowMs);
  return true;
}

bool TouchUIv2::submitWifi(const char* ssid, const char* pass, bool openNetwork, uint32_t nowMs) {
  if (!validateWifiSsid(ssid)) {
    validationErr_ = true;
    copyStr(errMsg_, sizeof(errMsg_), "SSID must be 1-32 bytes");
    markDirty(kDirtyAll);
    return false;
  }
  if (!validateWifiPassword(pass, openNetwork)) {
    validationErr_ = true;
    copyStr(errMsg_, sizeof(errMsg_), "WPA2 password: 8-63 chars");
    markDirty(kDirtyAll);
    return false;
  }
  copyStr(draftSsid_, sizeof(draftSsid_), ssid);
  copyStr(draftPass_, sizeof(draftPass_), pass ? pass : "");
  draftOpenWifi_ = openNetwork;
  validationErr_ = false;
  errMsg_[0] = 0;
  go(V2Screen::Wallet, nowMs);
  return true;
}

bool TouchUIv2::submitWallet(const char* addr, uint32_t nowMs) {
  char clean[64];
  stripZeroWidthAndTrim(addr, clean, sizeof(clean));
  if (!isValidAlgorandAddress(clean)) {
    validationErr_ = true;
    copyStr(errMsg_, sizeof(errMsg_), "Invalid 58-char Algorand checksum");
    markDirty(kDirtyAll);
    return false;
  }
  copyStr(draftWallet_, sizeof(draftWallet_), clean);
  validationErr_ = false;
  errMsg_[0] = 0;
  go(V2Screen::Earn, nowMs);
  return true;
}

bool TouchUIv2::commitSetup(uint32_t nowMs) {
  if (!dvpn_ && !olostep_) {
    validationErr_ = true;
    copyStr(errMsg_, sizeof(errMsg_), "Enable at least one relay");
    markDirty(kDirtyAll);
    return false;
  }
  if (!validateWifiSsid(draftSsid_) || !validateWifiPassword(draftPass_, draftOpenWifi_)) {
    validationErr_ = true;
    markDirty(kDirtyAll);
    return false;
  }
  if (draftKey_[0] && !st_->saveMinerKey(draftKey_)) {
    validationErr_ = true;
    copyStr(errMsg_, sizeof(errMsg_), "Miner key save failed");
    markDirty(kDirtyAll);
    return false;
  }
  if (draftWallet_[0] && !st_->saveWallet(draftWallet_)) {
    validationErr_ = true;
    copyStr(errMsg_, sizeof(errMsg_), "Wallet save failed");
    markDirty(kDirtyAll);
    return false;
  }
  if (!st_->saveWifi(draftSsid_, draftPass_)) {
    validationErr_ = true;
    copyStr(errMsg_, sizeof(errMsg_), "Wi-Fi save failed");
    markDirty(kDirtyAll);
    return false;
  }
  // Wipe sensitive draft password after saving
  memset(draftPass_, 0, sizeof(draftPass_));
  memset(text_, 0, sizeof(text_));
  textLen_ = 0;

  for (int i = 0; i < 5; i++) stages_[i] = StageState::Wait;
  stages_[(int)ConnectStage::Save] = StageState::Done;
  stages_[(int)ConnectStage::Wifi] = StageState::Active;
  connectErrCode_ = 0;
  connectRetrying_ = false;
  connectFix_ = FixTarget::None;

  oloLocal_ = true;
  if (a_) {
    a_->setIntegrations(dvpn_, olostep_);
    lastPersistedDvpn_ = a_->getDvpnEnabled();
    lastPersistedOlo_ = a_->getOlostepOptIn();
  }
  a_->requestConnect();
  go(V2Screen::Connect, nowMs);
  return true;
}

void TouchUIv2::requestToggleDvpn(uint32_t nowMs) {
  (void)nowMs;
  dvpn_ = !dvpn_;
  if (!dvpn_) extVpn_ = 0;
  if (a_) {
    a_->setIntegrations(dvpn_, olostep_);
    lastPersistedDvpn_ = a_->getDvpnEnabled();
  }
  syncBle0AFromStatus();
  markDirty(kDirtyAll);
}

void TouchUIv2::requestToggleOlostep(uint32_t nowMs) {
  if (olostep_) {
    // Reversible OFF immediately without modal
    olostep_ = false;
    oloLocal_ = true;
    extOlo_ = 0;
    if (a_) {
      a_->setIntegrations(dvpn_, olostep_);
      lastPersistedOlo_ = a_->getOlostepOptIn();
    }
    syncBle0AFromStatus();
    markDirty(kDirtyAll);
    return;
  }
  // Opt-in ON MUST pass through explicit disclosure consent gate
  prevScreen_ = screen_;
  go(V2Screen::OlostepConsent, nowMs);
}

void TouchUIv2::acceptOlostepConsent(uint32_t nowMs) {
  if (screen_ != V2Screen::OlostepConsent) return;
  olostep_ = true;
  oloLocal_ = true;
  if (a_) {
    a_->setIntegrations(dvpn_, olostep_);
    lastPersistedDvpn_ = a_->getDvpnEnabled();
    lastPersistedOlo_ = a_->getOlostepOptIn();
  }
  syncBle0AFromStatus();
  go(prevScreen_, nowMs);
}

void TouchUIv2::declineOlostepConsent(uint32_t nowMs) {
  if (screen_ != V2Screen::OlostepConsent) return;
  olostep_ = false;
  go(prevScreen_, nowMs);
}

void TouchUIv2::setConnectStage(ConnectStage stage, StageState state) {
  const int idx = (int)stage;
  if (idx < 0 || idx >= 5) return;
  stages_[idx] = state;
  markDirty(kDirtyAll);
}

void TouchUIv2::setConnectError(ConnectStage stage, uint8_t errCode, bool retrying) {
  const int idx = (int)stage;
  if (idx >= 0 && idx < 5) stages_[idx] = retrying ? StageState::Retrying : StageState::Fail;
  connectErrCode_ = errCode;
  connectRetrying_ = retrying;
  const ErrInfo& ei = errInfo(errCode);
  connectFix_ = ei.fix;
  markDirty(kDirtyAll);
}

void TouchUIv2::jumpToFixTarget(uint32_t nowMs) {
  switch (connectFix_) {
    case FixTarget::Wifi: go(V2Screen::WifiList, nowMs); break;
    case FixTarget::Pass: go(V2Screen::WifiPass, nowMs); break;
    case FixTarget::Wallet: go(V2Screen::Wallet, nowMs); break;
    case FixTarget::Key:
      keyEditMode_ = true;
      go(V2Screen::Key, nowMs);
      break;
    case FixTarget::None:
    default: go(V2Screen::Home, nowMs); break;
  }
}

void TouchUIv2::selectTab(HomeTab tab) {
  tab_ = tab;
  markDirty(kDirtyAll);
}

void TouchUIv2::setBrightnessPct(uint8_t pct) {
  if (pct < 10) pct = 10;
  if (pct > 100) pct = 100;
  bright_ = pct;
  if (a_) a_->setBrightness(bright_);
  markDirty(kDirtyAll);
}

void TouchUIv2::setSaverTimeoutS(uint16_t sec) {
  saverTimeoutS_ = sec;
  markDirty(kDirtyAll);
}

void TouchUIv2::triggerSaverNow() {
  saverActive_ = true;
  markDirty(kDirtyAll);
}

void TouchUIv2::openHoldResetSheet(uint32_t nowMs) {
  prevScreen_ = screen_;
  go(V2Screen::ResetHold, nowMs);
}

void TouchUIv2::clearNetworkPreserveKey(uint32_t nowMs) {
  // PROTOCOL.md 7: wipes Wi-Fi, wallet, integrations; preserves miner key on the board.
  if (st_) st_->factoryReset();
  memset(draftSsid_, 0, sizeof(draftSsid_));
  memset(draftPass_, 0, sizeof(draftPass_));
  memset(draftWallet_, 0, sizeof(draftWallet_));
  dvpn_ = true;
  olostep_ = false;
  oloLocal_ = true;
  memset(&holdReset_, 0, sizeof(holdReset_));
  if (a_) {
    a_->setIntegrations(dvpn_, olostep_);
    lastPersistedDvpn_ = a_->getDvpnEnabled();
    lastPersistedOlo_ = a_->getOlostepOptIn();
    a_->reboot();
  }
  syncBle0AFromStatus();
  go(V2Screen::Welcome, nowMs);
}

bool TouchUIv2::isEntryValid() const {
  switch (screen_) {
    case V2Screen::Key: return parseMinerKey(text_).valid;
    case V2Screen::Wallet: return textLen_ == 58 && isValidAlgorandAddress(text_);
    case V2Screen::WifiPass: return validateWifiPassword(text_, draftOpenWifi_);
    case V2Screen::WifiSsid: return validateWifiSsid(text_);
    default: return false;
  }
}

#if defined(FRY_UI_TEST_CMD)
bool TouchUIv2::gotoV2ForTest(V2Screen s, HomeTab tab, bool editKey, uint32_t nowMs) {
  prevPressed_ = false;
  relCount_ = 0;
  saverActive_ = false;
  lastPollMs_ = nowMs;
  tab_ = tab;
  keyEditMode_ = editKey;
  if (s == V2Screen::Calibrate || s == V2Screen::WifiList) {
    // Avoid writing zeros to NVS or kicking off a radio scan during bench GOTO
    screen_ = s;
    screenSinceMs_ = nowMs;
    validationErr_ = false;
    errMsg_[0] = 0;
    memset(&holdReset_, 0, sizeof(holdReset_));
    if (s == V2Screen::Calibrate) {
      calStep_ = 0;
      memset(cal_, 0, sizeof(cal_));
    } else {
      scanning_ = false;
    }
    markDirty(kDirtyAll);
    return true;
  }
  go(s, nowMs);
  return true;
}

void TouchUIv2::resetForTest(uint32_t nowMs) {
  prevPressed_ = false;
  relCount_ = 0;
  saverActive_ = false;
  keyEditMode_ = false;
  lastInputMs_ = nowMs;
  tab_ = HomeTab::Status;
  st_->load(snap_);
  go((snap_.hasWifi && snap_.hasMinerKey) ? V2Screen::Home : V2Screen::Welcome, nowMs);
}
#endif

void TouchUIv2::typeChar(char ch) {
  if (screen_ == V2Screen::Wallet) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    const bool base32 = (ch >= 'A' && ch <= 'Z') || (ch >= '2' && ch <= '7');
    if (!base32) return;
  }
  uint8_t cap = 63;
  if (screen_ == V2Screen::Key) cap = 36;
  else if (screen_ == V2Screen::WifiSsid) cap = 32;
  else if (screen_ == V2Screen::Wallet) cap = 58;
  if (textLen_ >= cap) return;
  text_[textLen_++] = ch;
  text_[textLen_] = 0;
  markDirty(kDirtyInput);
}

void TouchUIv2::tapKeyboard(int16_t x, int16_t y, uint32_t now) {
  const int W = c_->width(), H = c_->height();
  for (int r = 0; r < 4; r++) {
    const char* row = kbRow(layer_, r);
    const int n = (int)strlen(row);
    for (int k = 0; k < n; k++) {
      if (kbKey(r, k, n, W, H).contains(x, y)) {
        char ch = row[k];
        if (screen_ == V2Screen::Wallet && ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
        typeChar(ch);
        return;
      }
    }
  }
  for (int f = 0; f < kFnCount; f++) {
    if (!kbFn(f, W, H).contains(x, y)) continue;
    switch (f) {
      case kFnShift:
        layer_ = (layer_ == kLayerUpper) ? kLayerLower : kLayerUpper;
        markDirty(kDirtyAll);
        break;
      case kFnLayer:
        layer_ = (layer_ == kLayerSym) ? kLayerLower : kLayerSym;
        markDirty(kDirtyAll);
        break;
      case kFnSpace:
        if (screen_ == V2Screen::WifiSsid || screen_ == V2Screen::WifiPass) typeChar(' ');
        break;
      case kFnShow:
        show_ = !show_;
        markDirty(kDirtyAll);
        break;
      case kFnBack:
        if (textLen_ > (screen_ == V2Screen::Key ? 4 : 0)) {
          text_[--textLen_] = 0;
          markDirty(kDirtyAll);
        }
        break;
      case kFnCancel:
        if (screen_ == V2Screen::Key) go(V2Screen::Welcome, now);
        else if (screen_ == V2Screen::WifiSsid || screen_ == V2Screen::WifiPass) go(V2Screen::WifiList, now);
        else if (screen_ == V2Screen::Wallet) go(V2Screen::WifiList, now);
        break;
      case kFnOk:
        if (screen_ == V2Screen::Key) submitMinerKey(text_, now);
        else if (screen_ == V2Screen::WifiSsid) {
          if (validateWifiSsid(text_)) {
            copyStr(draftSsid_, sizeof(draftSsid_), text_);
            draftOpenWifi_ = true;  // manual SSID allows open network if password left empty
            go(V2Screen::WifiPass, now);
          } else {
            validationErr_ = true;
            copyStr(errMsg_, sizeof(errMsg_), "SSID must be 1-32 bytes");
            markDirty(kDirtyAll);
          }
        } else if (screen_ == V2Screen::WifiPass) {
          submitWifi(draftSsid_, text_, draftOpenWifi_, now);
        } else if (screen_ == V2Screen::Wallet) {
          submitWallet(text_, now);
        }
        break;
    }
    return;
  }
}

void TouchUIv2::onTap(int16_t x, int16_t y, uint32_t now) {
  const int W = c_->width(), H = c_->height();
  switch (screen_) {
    case V2Screen::Welcome: {
      const bool smooth = v2CanvasIsSmooth(c_);
      if (v2WelcomeScreenRect(W, H, smooth).contains(x, y)) {
        keyEditMode_ = false;
        go(V2Screen::Key, now);
      } else if (v2WelcomeAppRect(W, H, smooth).contains(x, y)) {
        go(V2Screen::AppQr, now);
      }
      break;
    }

    case V2Screen::AppQr:
      if (backBtn(W, H).contains(x, y)) go(V2Screen::Welcome, now);
      else if (v2AppQrUseScreenRect(W, H).contains(x, y)) {
        keyEditMode_ = false;
        go(V2Screen::Key, now);
      }
      break;

    case V2Screen::Key:
      if (snap_.hasMinerKey && !keyEditMode_) {
        if (v2KeepKeyRect(W, H).contains(x, y)) {
          draftKey_[0] = 0;
          go(V2Screen::WifiList, now);
        } else if (v2UseDiffKeyRect(W, H).contains(x, y)) {
          keyEditMode_ = true;
          go(V2Screen::Key, now);
        }
        break;
      }
      tapKeyboard(x, y, now);
      break;

    case V2Screen::WifiSsid:
    case V2Screen::WifiPass:
    case V2Screen::Wallet:
      tapKeyboard(x, y, now);
      break;

    case V2Screen::WifiList:
      if (gridBtn(kWifiBack, 1, 6, W, H).contains(x, y)) {
        go(V2Screen::Welcome, now);
        break;
      }
      if (nSsid_ == 0 && !scanning_ && gridBtn(0, 1, 6, W, H).contains(x, y)) {
        go(V2Screen::WifiList, now);
        break;
      }
      if (gridBtn(4, 1, 6, W, H).contains(x, y) && nSsid_ <= 4) {
        go(V2Screen::WifiSsid, now);
        break;
      }
      for (int i = 0; i < 4 && i < nSsid_; i++) {
        if (!gridBtn(i, 1, 6, W, H).contains(x, y)) continue;
        copyStr(draftSsid_, sizeof(draftSsid_), ssids_[i]);
        draftOpenWifi_ = !secs_[i];
        draftPass_[0] = 0;
        if (secs_[i]) go(V2Screen::WifiPass, now);
        else go(V2Screen::Wallet, now);
        break;
      }
      break;

    case V2Screen::Earn:
      if (gridBtn(0, 1, 3, W, H).contains(x, y)) requestToggleDvpn(now);
      else if (gridBtn(1, 1, 3, W, H).contains(x, y)) requestToggleOlostep(now);
      else if (gridBtn(2, 1, 3, W, H).contains(x, y) && (dvpn_ || olostep_)) go(V2Screen::Review, now);
      break;

    case V2Screen::OlostepConsent:
      if (v2ConsentAcceptRect(W, H).contains(x, y)) acceptOlostepConsent(now);
      else if (v2ConsentDeclineRect(W, H).contains(x, y)) declineOlostepConsent(now);
      break;

    case V2Screen::Review:
      if (bottomRightBtn(W, H).contains(x, y)) commitSetup(now);
      else if (backBtn(W, H).contains(x, y)) go(V2Screen::Earn, now);
      break;

    case V2Screen::Connect:
      if (v2ConnectActionRect(W, H).contains(x, y)) {
        if (connectErrCode_ && !connectRetrying_) jumpToFixTarget(now);
        else go(V2Screen::Home, now);
      }
      break;

    case V2Screen::Done:
      if (v2ConnectActionRect(W, H).contains(x, y)) {
        tab_ = HomeTab::Status;
        go(V2Screen::Home, now);
      }
      break;

    case V2Screen::Home: {
      // Bottom 4-tab bar
      for (uint8_t i = 0; i < 4; i++) {
        if (v2TabRect((HomeTab)i, W, H).contains(x, y)) {
          selectTab((HomeTab)i);
          return;
        }
      }
      if (tab_ == HomeTab::Network) {
        Rect chg = {8, (int16_t)(H - 72), (int16_t)(W - 16), 28};
        if (chg.contains(x, y)) go(V2Screen::WifiList, now);
      } else if (tab_ == HomeTab::Miner) {
        Rect rDvpn = {8, (int16_t)(H - 102), (int16_t)(W - 16), 26};
        Rect rOlo = {8, (int16_t)(H - 70), (int16_t)(W - 16), 26};
        if (rDvpn.contains(x, y)) requestToggleDvpn(now);
        else if (rOlo.contains(x, y)) requestToggleOlostep(now);
      } else if (tab_ == HomeTab::Settings) {
        if (v2SettingsDimRect(W, H).contains(x, y)) setBrightnessPct(bright_ > 20 ? (uint8_t)(bright_ - 15) : 10);
        else if (v2SettingsBrightRect(W, H).contains(x, y)) setBrightnessPct(bright_ < 85 ? (uint8_t)(bright_ + 15) : 100);
        else if (v2SettingsTimeoutRect(W, H).contains(x, y)) {
          const uint16_t nextT = (saverTimeoutS_ == 30) ? 60 : ((saverTimeoutS_ == 60) ? 300 : ((saverTimeoutS_ == 300) ? 0 : 30));
          setSaverTimeoutS(nextT);
        } else if (v2SettingsSaverNowRect(W, H).contains(x, y)) triggerSaverNow();
        else if (v2SettingsRotateRect(W, H).contains(x, y)) {
          rot_ = (uint8_t)((rot_ + 1) & 3);
          a_->setRotation(rot_);
          markDirty(kDirtyAll);
        } else if (v2SettingsOtaRect(W, H).contains(x, y)) a_->requestOtaCheck();
        else if (v2SettingsRestartRect(W, H).contains(x, y)) a_->reboot();
        else if (v2SettingsRerunSetupRect(W, H).contains(x, y)) go(V2Screen::Welcome, now);
        else if (v2SettingsCalibrateRect(W, H).contains(x, y)) go(V2Screen::Calibrate, now);
        else if (v2SettingsResetRect(W, H).contains(x, y)) openHoldResetSheet(now);
      }
      break;
    }

    case V2Screen::ResetHold:
      if (v2HoldCancelBtnRect(W, H).contains(x, y)) go(V2Screen::Home, now);
      break;

    case V2Screen::Calibrate:
      cal_[calStep_ * 2] = x;
      cal_[calStep_ * 2 + 1] = y;
      calStep_++;
      markDirty(kDirtyAll);
      if (calStep_ >= 4) {
        st_->saveTouchCal(cal_);
        a_->applyTouchCal(cal_);
        tab_ = HomeTab::Settings;
        go(V2Screen::Home, now);
      }
      break;

    default:
      break;
  }
}

void TouchUIv2::poll(uint32_t now) {
  MinerStatus old = status_;
  cfg::Snapshot s;
  if (st_->load(s)) {
    if (s.generation != lastGen_) {
      lastGen_ = s.generation;
      markDirty(kDirtyAll);
    }
    snap_ = s;
  }
  src_->read(status_);
  syncBle0AFromStatus();
  if (!isAnimatedV2(screen_, tab_, saverActive_)) animFrame_++;
  const DirtyImpact impact = statusChangeImpact(screen_, tab_, saverActive_, old, status_);
  if (impact == DirtyImpact::Full) {
    markDirty(kDirtyAll);
  } else if (impact == DirtyImpact::Partial) {
    markDirty((uint8_t)(kDirtyCore | kDirtyTelemetry | (saverActive_ ? kDirtyStory : 0u)));
  } else if (impact == DirtyImpact::Telemetry) {
    markDirty(kDirtyTelemetry);
  }

  if ((screen_ == V2Screen::Welcome || screen_ == V2Screen::AppQr) && snap_.hasWifi && snap_.hasMinerKey &&
      snap_.provDone) {
    go(V2Screen::Home, now);
    return;
  }
  if (screen_ == V2Screen::Home && status_.state == MinerState::OtaUpdating) {
    saverActive_ = false;
    go(V2Screen::Update, now);
    return;
  }
  if (screen_ == V2Screen::Update && status_.state != MinerState::OtaUpdating) {
    go(V2Screen::Home, now);
    return;
  }
  if (screen_ == V2Screen::Connect) {
    if (status_.state == MinerState::Mining || status_.state == MinerState::HeartbeatOk) {
      for (int i = 0; i < 5; i++) stages_[i] = StageState::Done;
      go(V2Screen::Done, now);
    }
  }
}

void TouchUIv2::renderKeyboardField(const char* title, bool mask) {
  const int W = c_->width(), H = c_->height();
  const Pal p = palette(c_->mono());
  const Rect f = kbField(W, H);
  const bool valid = isEntryValid();

  char cnt[16];
  cnt[0] = 0;
  if (screen_ == V2Screen::Key) {
    const unsigned bodyLen = textLen_ >= 4 ? (unsigned)(textLen_ - 4) : 0u;
    snprintf(cnt, sizeof(cnt), "%u/32", bodyLen);
  } else if (screen_ == V2Screen::Wallet) {
    snprintf(cnt, sizeof(cnt), "%u/58", (unsigned)textLen_);
  } else if (screen_ == V2Screen::WifiPass) {
    snprintf(cnt, sizeof(cnt), "%u/63", (unsigned)textLen_);
  } else if (screen_ == V2Screen::WifiSsid) {
    snprintf(cnt, sizeof(cnt), "%u/32", (unsigned)textLen_);
  }
  const char* topLabel = validationErr_ && errMsg_[0] ? errMsg_ : (valid ? "Looks right" : title);
  const uint16_t topCol = validationErr_ ? p.errText : (valid ? p.accent : p.dim);

  char shown[70];
  shown[0] = 0;
  if (textLen_ > 0) {
    if (!mask || show_) {
      copyStr(shown, sizeof(shown), text_);
    } else {
      for (uint8_t i = 0; i < textLen_; i++) shown[i] = '*';
      shown[textLen_] = 0;
    }
  }

#if defined(FRY_HAS_SMOOTH_UI)
  if (c_->hasSmooth()) {
    const uint16_t bd = validationErr_ ? p.err : (valid ? p.accent : smooth_pal::kB2);
    drawCard(*c_, f.x, f.y, f.w, f.h, smooth_pal::kS1, bd, 5);
    int16_t cntW = 0;
    if (cnt[0]) {
      cntW = c_->measureStyledText(cnt, disp::FontRole::MonoSm);
      c_->drawStyledText((int16_t)(f.x + f.w - 6), (int16_t)(f.y + 2), cnt, disp::FontRole::MonoSm,
                         valid ? p.accent : p.dim, smooth_pal::kS1, disp::TextAlign::Right);
    }
    drawTruncStyled(*c_, (int16_t)(f.x + 6), (int16_t)(f.y + 2), (int16_t)(f.w - cntW - 14), topLabel,
                    disp::FontRole::BodySm, topCol, smooth_pal::kS1);
    if (textLen_ > 0) {
      const int maxc = (f.w - 12) / 8;
      const char* start = shown;
      if ((int)textLen_ > maxc && maxc > 0) start = shown + (textLen_ - maxc);
      c_->drawStyledText((int16_t)(f.x + 6), (int16_t)(f.y + 15), start, disp::FontRole::MonoMd, p.fg, smooth_pal::kS1);
    }
    return;
  }
#endif

  c_->fillRect(f.x, f.y, f.w, f.h, p.btn);
  drawOutline(*c_, f.x, f.y, f.w, f.h, validationErr_ ? p.err : (valid ? p.accent : p.border));
  const int16_t cntW = cnt[0] ? textWidth(cnt, 1) : 0;
  if (cnt[0]) {
    c_->drawText((int16_t)(f.x + f.w - cntW - 4), (int16_t)(f.y + 3), cnt, 1, valid ? p.accent : p.dim, p.btn);
  }
  c_->drawText((int16_t)(f.x + 4), (int16_t)(f.y + 3), topLabel, 1, topCol, p.btn);
  if (textLen_ > 0) {
    const int maxc = (f.w - 8) / 6;
    const char* start = shown;
    if ((int)textLen_ > maxc && maxc > 0) start = shown + (textLen_ - maxc);
    c_->drawText((int16_t)(f.x + 4), (int16_t)(f.y + 15), start, 1, p.fg, p.btn);
  }
}

void TouchUIv2::renderKeyboard(const char* title, bool mask) {
  const int W = c_->width(), H = c_->height();
  Pal p = palette(c_->mono());
  p.down = prevPressed_;
  p.downX = last_.x;
  p.downY = last_.y;
  const bool valid = isEntryValid();

  renderKeyboardField(title, mask);

  for (int r = 0; r < 4; r++) {
    const char* row = kbRow(layer_, r);
    const int n = (int)strlen(row);
    for (int k = 0; k < n; k++) {
      const Rect kr = kbKey(r, k, n, W, H);
      const char ch = row[k];
      const bool walletDisallowed =
          (screen_ == V2Screen::Wallet) && (ch == '0' || ch == '1' || ch == '8' || ch == '9');
      char one[2] = {ch, 0};
#if defined(FRY_HAS_SMOOTH_UI)
      if (c_->hasSmooth()) {
        const bool down = !walletDisallowed && p.down && kr.contains(p.downX, p.downY);
        const uint16_t kBg = walletDisallowed ? smooth_pal::kS0 : (down ? p.pressed : smooth_pal::kS2);
        const uint16_t kBd = walletDisallowed ? smooth_pal::kB0 : (down ? p.pressed : smooth_pal::kB1);
        const uint16_t kFg = walletDisallowed ? p.muted2 : (down ? p.pressedText : p.fg);
        c_->fillRoundRect(kr.x, kr.y, kr.w, kr.h, 4, kBg);
        c_->drawRoundRect(kr.x, kr.y, kr.w, kr.h, 4, kBd);
        drawCenteredStyled(*c_, kr, one, disp::FontRole::MonoMd, kFg, kBg);
        continue;
      }
#endif
      const uint16_t kBg = walletDisallowed ? p.bg : p.btn;
      const uint16_t kFg = walletDisallowed ? p.muted2 : p.fg;
      c_->fillRect(kr.x, kr.y, kr.w, kr.h, kBg);
      drawCentered(*c_, kr, one, 2, kFg, kBg);
    }
  }
  const char* labels[kFnCount] = {layer_ == kLayerUpper ? "abc" : "ABC", layer_ == kLayerSym ? "abc?" : "#+=", "Space",
                                  show_ ? "Hide" : "Show", "Del", "Back", "Next"};
  for (int f2 = 0; f2 < kFnCount; f2++) {
    const Rect kr = kbFn(f2, W, H);
#if defined(FRY_HAS_SMOOTH_UI)
    if (c_->hasSmooth()) {
      const bool isOk = (f2 == kFnOk);
      const bool down = p.down && kr.contains(p.downX, p.downY);
      uint16_t bg = isOk ? (valid ? smooth_pal::kRedBtn : smooth_pal::kS1) : smooth_pal::kS3;
      uint16_t bd = isOk ? (valid ? smooth_pal::kRedBtn : smooth_pal::kB1) : smooth_pal::kB2;
      uint16_t fg = isOk ? (valid ? p.onPrimary : p.muted2) : p.fg;
      if (down && (!isOk || valid)) {
        bg = isOk ? smooth_pal::kRedPress : p.pressed;
        bd = p.pressed;
        fg = isOk ? p.onPrimary : p.pressedText;
      }
      c_->fillRoundRect(kr.x, kr.y, kr.w, kr.h, 4, bg);
      if (!isOk || !valid) c_->drawRoundRect(kr.x, kr.y, kr.w, kr.h, 4, bd);
      drawCenteredStyled(*c_, kr, labels[f2], disp::FontRole::BodyBold, fg, bg);
      continue;
    }
#endif
    uint16_t bg = p.btn;
    uint16_t fg = p.fg;
    if (f2 == kFnOk) {
      bg = valid ? p.primary : p.btn;
      fg = valid ? p.onPrimary : p.dim;
    }
    c_->fillRect(kr.x, kr.y, kr.w, kr.h, bg);
    drawCentered(*c_, kr, labels[f2], 1, fg, bg);
  }
}

void TouchUIv2::renderConsent() {
  const int W = c_->width(), H = c_->height();
  Pal p = palette(c_->mono());
  p.down = prevPressed_;
  p.downX = last_.x;
  p.downY = last_.y;
#if defined(FRY_HAS_SMOOTH_UI)
  if (c_->hasSmooth()) {
    c_->drawStyledText(10, 6, "Olostep web relay", disp::FontRole::HeadingMd, p.blue, p.bg);
    drawCard(*c_, 8, 28, (int16_t)(W - 16), (int16_t)(H - 78), smooth_pal::kS1, smooth_pal::kB1, 7);
    drawWrapped(*c_, 14, 34, (int16_t)(W - 28), 9, kOlostepDisclosure, p.fg, smooth_pal::kS1);
    drawButton(*c_, v2ConsentDeclineRect(W, H), "Cancel", p, false);
    drawButton(*c_, v2ConsentAcceptRect(W, H), "Enable", p, true);
    return;
  }
#endif
  c_->drawText(8, 6, "Olostep web relay", 2, p.blue, p.bg);
  c_->fillRect(8, 28, (int16_t)(W - 16), (int16_t)(H - 78), p.surface);
  drawOutline(*c_, 8, 28, (int16_t)(W - 16), (int16_t)(H - 78), p.border);
  drawWrapped(*c_, 14, 34, (int16_t)(W - 28), 10, kOlostepDisclosure, p.fg, p.surface);
  drawButton(*c_, v2ConsentDeclineRect(W, H), "Cancel", p, false);
  drawButton(*c_, v2ConsentAcceptRect(W, H), "Enable", p, true);
}

void TouchUIv2::renderHoldBarOnly() {
  const int W = c_->width(), H = c_->height();
  const Pal p = palette(c_->mono());
  Rect pr = {8, (int16_t)(H - 74), (int16_t)(W - 16), 14};
  char msg[32];
  snprintf(msg, sizeof(msg), holdReset_.holding ? "Holding... %u%%" : "Hold 3s to reset",
           (unsigned)holdReset_.progressPct);
#if defined(FRY_HAS_SMOOTH_UI)
  if (c_->hasSmooth()) {
    c_->fillRect(8, (int16_t)(H - 94), (int16_t)(W - 16), 16, p.bg);
    c_->drawStyledText(8, (int16_t)(H - 93), msg, disp::FontRole::MonoSm,
                       holdReset_.holding ? p.errText : p.dim, p.bg);
    drawProgress(*c_, pr, holdReset_.progressPct, p);
    return;
  }
#endif
  c_->fillRect(8, (int16_t)(H - 94), (int16_t)(W - 16), 14, p.bg);
  c_->drawText(8, (int16_t)(H - 92), msg, 1, p.dim, p.bg);
  Rect prLegacy = {8, (int16_t)(H - 76), (int16_t)(W - 16), 16};
  drawProgress(*c_, prLegacy, holdReset_.progressPct, p);
}

void TouchUIv2::renderHoldReset() {
  const int W = c_->width(), H = c_->height();
  Pal p = palette(c_->mono());
  p.down = prevPressed_;
  p.downX = last_.x;
  p.downY = last_.y;
#if defined(FRY_HAS_SMOOTH_UI)
  if (c_->hasSmooth()) {
    c_->drawStyledText(10, 6, "Factory reset", disp::FontRole::HeadingMd, p.errText, p.bg);
    drawCard(*c_, 8, 30, (int16_t)(W - 16), (int16_t)(H - 132), smooth_pal::kS1, smooth_pal::kB1, 7);
    drawWrapped(*c_, 16, 38, (int16_t)(W - 32), 5,
                "Erases Wi-Fi, wallet and integration settings, then restarts into setup. The miner key stays on the board.",
                p.fg, smooth_pal::kS1);
    renderHoldBarOnly();
    drawButton(*c_, v2HoldCancelBtnRect(W, H), "Cancel", p, false);
    drawButton(*c_, v2HoldResetBtnRect(W, H), "Hold 3s", p, true);
    return;
  }
#endif
  c_->drawText(8, 6, "Factory reset", 2, p.errText, p.bg);
  drawWrapped(*c_, 8, 34, (int16_t)(W - 16), 5,
              "Erases Wi-Fi, wallet and integration settings, then restarts into setup. The miner key stays on the board.",
              p.fg, p.bg);

  // Hold progress bar
  Rect pr = {8, (int16_t)(H - 76), (int16_t)(W - 16), 16};
  drawProgress(*c_, pr, holdReset_.progressPct, p);
  char msg[32];
  snprintf(msg, sizeof(msg), holdReset_.holding ? "Holding... %u%%" : "Hold 3s to reset", (unsigned)holdReset_.progressPct);
  c_->drawText(8, (int16_t)(H - 92), msg, 1, p.dim, p.bg);

  drawButton(*c_, v2HoldCancelBtnRect(W, H), "Cancel", p, false);
  drawButton(*c_, v2HoldResetBtnRect(W, H), "Hold 3s", p, true);
}

void TouchUIv2::renderConnect() {
  const int W = c_->width(), H = c_->height();
  Pal p = palette(c_->mono());
  p.down = prevPressed_;
  p.downX = last_.x;
  p.downY = last_.y;
#if defined(FRY_HAS_SMOOTH_UI)
  if (c_->hasSmooth()) {
    c_->drawStyledText(10, 6, "Connecting", disp::FontRole::HeadingMd, p.accent, p.bg);
    DisplayRendererV2::draw(*c_, ble0a_, animFrame_, 8, 30, 88, 120, false);

    drawCard(*c_, 102, 30, (int16_t)(W - 110), 124, smooth_pal::kS1, smooth_pal::kB0, 6);
    int16_t sy = 40;
    for (uint8_t i = 0; i < 5; i++) {
      const StageState st = stages_[i];
      const uint16_t dotCol = st == StageState::Done ? p.accent : (st == StageState::Fail ? p.errText : (st == StageState::Active || st == StageState::Retrying ? p.warn : smooth_pal::kB2));
      const uint16_t txtCol = st == StageState::Done ? p.fg : (st == StageState::Fail ? p.errText : (st == StageState::Active || st == StageState::Retrying ? p.fg : p.dim));
      c_->fillCircle(114, (int16_t)(sy + 6), 4, dotCol);
      drawTruncStyled(*c_, 124, sy, (int16_t)(W - 136), stageLabel((ConnectStage)i),
                      (st == StageState::Active || st == StageState::Done) ? disp::FontRole::BodyBold
                                                                           : disp::FontRole::BodySm,
                      txtCol, smooth_pal::kS1);
      sy += 22;
    }

    if (connectErrCode_) {
      const ErrInfo& ei = errInfo(connectErrCode_);
      drawTruncStyled(*c_, 10, (int16_t)(H - 60), (int16_t)(W - 20), ei.title, disp::FontRole::BodyBold,
                      connectRetrying_ ? p.warn : p.errText, p.bg);
      drawButton(*c_, v2ConnectActionRect(W, H), connectRetrying_ ? "Go to status" : "Fix issue", p, true);
    }
    return;
  }
#endif
  c_->drawText(8, 6, "Connecting", 2, p.accent, p.bg);
  DisplayRendererV2::draw(*c_, ble0a_, animFrame_, 8, 30, 88, 120, false);

  int16_t sy = 34;
  for (uint8_t i = 0; i < 5; i++) {
    const StageState st = stages_[i];
    const char* mark = st == StageState::Done ? "[OK]" : (st == StageState::Active ? "[..]" : (st == StageState::Fail ? "[X]" : (st == StageState::Retrying ? "[~]" : "[ ]")));
    const uint16_t col = st == StageState::Done ? p.accent : (st == StageState::Fail ? p.errText : (st == StageState::Active || st == StageState::Retrying ? p.warn : p.dim));
    char line[40];
    snprintf(line, sizeof(line), "%s %s", mark, stageLabel((ConnectStage)i));
    c_->drawText(104, sy, line, 1, col, p.bg);
    sy += 20;
  }

  if (connectErrCode_) {
    const ErrInfo& ei = errInfo(connectErrCode_);
    c_->drawText(8, (int16_t)(H - 60), ei.title, 1, connectRetrying_ ? p.warn : p.errText, p.bg);
    drawButton(*c_, v2ConnectActionRect(W, H), connectRetrying_ ? "Go to status" : "Fix issue", p, true);
  }
}

void TouchUIv2::renderHome() {
  const int W = c_->width(), H = c_->height();
  Pal p = palette(c_->mono());
  p.down = prevPressed_;
  p.downX = last_.x;
  p.downY = last_.y;
  const int16_t bodyH = (int16_t)(H - 36);
  char buf[56];

#if defined(FRY_HAS_SMOOTH_UI)
  if (c_->hasSmooth()) {
    switch (tab_) {
      case HomeTab::Status:
        DisplayRendererV2::draw(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, bodyH, true);
        break;
      case HomeTab::Network: {
        c_->drawStyledText(10, 6, "Network", disp::FontRole::HeadingMd, p.fg, p.bg);
        const char* ssid = status_.ssid[0] ? status_.ssid : snap_.ssid;
        drawCard(*c_, 8, 28, (int16_t)(W - 16), 62, smooth_pal::kS1, smooth_pal::kB0, 6);
        drawTruncStyled(*c_, 16, 34, (int16_t)(W - 60), ssid[0] ? ssid : "Not connected", disp::FontRole::HeadingMd,
                        p.fg, smooth_pal::kS1);
        const int8_t netRssi = externalBle0A_ ? ble0a_.rssi : status_.rssi;
        const bool netHasRssi = externalBle0A_ ? ble0a_.hasRssi : (status_.rssi < 0);
        const char* netIp = (externalBle0A_ && ble0a_.ip[0]) ? ble0a_.ip : (status_.ip[0] ? status_.ip : "n/a");
        DisplayRendererV2::drawSignalBars(*c_, (int16_t)(W - 32), 36, rssiBars(netRssi, netHasRssi),
                                          p.accent, smooth_pal::kB1);
        snprintf(buf, sizeof(buf), "IP  %s", netIp);
        drawTruncStyled(*c_, 16, 54, (int16_t)(W - 32), buf, disp::FontRole::MonoSm, p.dim, smooth_pal::kS1);
        snprintf(buf, sizeof(buf), "Signal  %d dBm (%s)", (int)netRssi,
                 rssiWord(netRssi, netHasRssi));
        drawTruncStyled(*c_, 16, 70, (int16_t)(W - 32), buf, disp::FontRole::MonoSm, p.dim, smooth_pal::kS1);

        drawCard(*c_, 8, 96, (int16_t)(W - 16), 64, smooth_pal::kS1, smooth_pal::kB0, 6);
        drawPill(*c_, 16, 104, 134, 20, ble0a_.vpn > 0 ? "dVPN Online" : (dvpn_ ? "Reconnecting" : "dVPN Off"),
                 ble0a_.vpn > 0, ble0a_.vpn > 0 ? p.accent : p.warn, p);
        char bStr[16];
        fmtBytes(ble0a_.relayed, bStr, sizeof(bStr));
        snprintf(buf, sizeof(buf), "Relayed %s  |  p50 %ums", bStr, (unsigned)ble0a_.p50);
        drawTruncStyled(*c_, 16, 134, (int16_t)(W - 32), buf, disp::FontRole::MonoSm, p.fg, smooth_pal::kS1);

        Rect chg = {8, (int16_t)(H - 72), (int16_t)(W - 16), 28};
        drawButton(*c_, chg, "Change Wi-Fi", p, false);
        break;
      }
      case HomeTab::Miner: {
        c_->drawStyledText(10, 6, "Miner", disp::FontRole::HeadingMd, p.fg, p.bg);
        drawCard(*c_, 8, 28, (int16_t)(W - 16), 104, smooth_pal::kS1, smooth_pal::kB0, 6);
        drawTruncStyled(*c_, 16, 34, (int16_t)(W - 114), status_.boardName[0] ? status_.boardName : "FRY Miner",
                        disp::FontRole::HeadingMd, p.fg, smooth_pal::kS1);
        drawPill(*c_, (int16_t)(W - 102), 33, 86, 18, ble0a_.kc ? "Verified" : "Pending", ble0a_.kc,
                 ble0a_.kc ? p.accent : p.warn, p);
        snprintf(buf, sizeof(buf), "Key     FEM-...%s", snap_.hasMinerKey ? snap_.minerKeyLast4 : "none");
        drawTruncStyled(*c_, 16, 56, (int16_t)(W - 32), buf, disp::FontRole::MonoSm, p.fg, smooth_pal::kS1);
        char sw[16];
        shortAlgorandAddress(snap_.wallet, sw, sizeof(sw));
        snprintf(buf, sizeof(buf), "Wallet  %s", sw[0] ? sw : "not set");
        drawTruncStyled(*c_, 16, 72, (int16_t)(W - 32), buf, disp::FontRole::MonoSm, p.dim, smooth_pal::kS1);
        snprintf(buf, sizeof(buf), "Chip    %s  |  v%s", ble0a_.chip[0] ? ble0a_.chip : "ESP32",
                 status_.fwVersion[0] ? status_.fwVersion : "?");
        drawTruncStyled(*c_, 16, 88, (int16_t)(W - 32), buf, disp::FontRole::MonoSm, p.dim, smooth_pal::kS1);
        drawTruncStyled(*c_, 16, 108, (int16_t)(W - 32), "dashboard.frynetworks.com", disp::FontRole::MonoSm, p.accent,
                        smooth_pal::kS1);

        Rect rDvpn = {8, (int16_t)(H - 102), (int16_t)(W - 16), 26};
        Rect rOlo = {8, (int16_t)(H - 70), (int16_t)(W - 16), 26};
        drawToggleRow(*c_, rDvpn, "Fry dVPN Relay", nullptr, dvpn_, p);
        drawToggleRow(*c_, rOlo, "Olostep Web Relay", nullptr, olostep_, p);
        break;
      }
      case HomeTab::Settings: {
        c_->drawStyledText(10, 6, "Settings", disp::FontRole::HeadingMd, p.fg, p.bg);
        snprintf(buf, sizeof(buf), "Brightness %u%%", (unsigned)bright_);
        c_->drawStyledText((int16_t)(W - 10), 8, buf, disp::FontRole::MonoSm, p.dim, p.bg, disp::TextAlign::Right);
        drawButton(*c_, v2SettingsDimRect(W, H), "Dimmer", p);
        drawButton(*c_, v2SettingsBrightRect(W, H), "Brighter", p);
        if (saverTimeoutS_ == 0) snprintf(buf, sizeof(buf), "Saver: Off");
        else if (saverTimeoutS_ < 60) snprintf(buf, sizeof(buf), "Saver: %us", (unsigned)saverTimeoutS_);
        else snprintf(buf, sizeof(buf), "Saver: %um", (unsigned)(saverTimeoutS_ / 60u));
        drawButton(*c_, v2SettingsTimeoutRect(W, H), buf, p);
        drawButton(*c_, v2SettingsSaverNowRect(W, H), "Saver now", p);
        drawButton(*c_, v2SettingsRotateRect(W, H), "Rotate", p);
        drawButton(*c_, v2SettingsOtaRect(W, H), "Check OTA", p);
        drawButton(*c_, v2SettingsRestartRect(W, H), "Restart", p);
        drawButton(*c_, v2SettingsRerunSetupRect(W, H), "Run setup", p);
        drawButton(*c_, v2SettingsCalibrateRect(W, H), "Calibrate", p);
        drawButton(*c_, v2SettingsResetRect(W, H), "Factory reset", p, true);
        snprintf(buf, sizeof(buf), "%s  |  docs.frynetworks.com",
                 status_.boardName[0] ? status_.boardName : "FRY Miner");
        drawTruncStyled(*c_, 10, 178, (int16_t)(W - 20), buf, disp::FontRole::MonoSm, p.dim, p.bg);
        break;
      }
    }

    // Smooth 4-tab bottom navigation bar
    static const char* kTabNames[4] = {"Status", "Network", "Miner", "Settings"};
    c_->fillRect(0, (int16_t)(H - 35), (int16_t)W, 1, smooth_pal::kB0);
    for (uint8_t i = 0; i < 4; i++) {
      const Rect tr = v2TabRect((HomeTab)i, W, H);
      const bool active = ((uint8_t)tab_ == i);
      const uint16_t bg = active ? smooth_pal::kS1 : smooth_pal::kS0;
      const uint16_t fg = active ? p.fg : p.dim;
      c_->fillRect(tr.x, tr.y, tr.w, tr.h, bg);
      if (active) {
        c_->fillRoundRect((int16_t)(tr.x + 8), tr.y, (int16_t)(tr.w - 16), 2, 1, p.primary);
      }
      drawCenteredStyled(*c_, tr, kTabNames[i], active ? disp::FontRole::BodyBold : disp::FontRole::BodySm, fg, bg);
    }
    return;
  }
#endif

  switch (tab_) {
    case HomeTab::Status: {
      DisplayRendererV2::draw(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, bodyH, true);
      break;
    }
    case HomeTab::Network: {
      c_->drawText(8, 6, "Network", 2, p.accent, p.bg);
      const char* ssid = status_.ssid[0] ? status_.ssid : snap_.ssid;
      c_->drawText(8, 32, ssid[0] ? ssid : "Not connected", 2, p.fg, p.bg);
      snprintf(buf, sizeof(buf), "IP: %s", status_.ip[0] ? status_.ip : "n/a");
      c_->drawText(8, 56, buf, 1, p.dim, p.bg);
      snprintf(buf, sizeof(buf), "Signal: %d dBm (%s)", (int)status_.rssi, rssiWord(status_.rssi, status_.rssi < 0));
      c_->drawText(8, 70, buf, 1, p.dim, p.bg);
      snprintf(buf, sizeof(buf), "dVPN: %s", ble0a_.vpn > 0 ? "Connected" : (dvpn_ ? "Reconnecting" : "Off"));
      c_->drawText(8, 86, buf, 1, ble0a_.vpn > 0 ? p.accent : p.warn, p.bg);
      char bStr[16];
      fmtBytes(ble0a_.relayed, bStr, sizeof(bStr));
      snprintf(buf, sizeof(buf), "Relayed: %s  p50: %ums", bStr, (unsigned)ble0a_.p50);
      c_->drawText(8, 100, buf, 1, p.dim, p.bg);
      Rect chg = {8, (int16_t)(H - 72), (int16_t)(W - 16), 28};
      drawButton(*c_, chg, "Change Wi-Fi", p, false);
      break;
    }
    case HomeTab::Miner: {
      c_->drawText(8, 6, "Miner", 2, p.accent, p.bg);
      c_->drawText(8, 30, status_.boardName[0] ? status_.boardName : "FRY Miner", 1, p.fg, p.bg);
      snprintf(buf, sizeof(buf), "Key: ...%s  %s", snap_.hasMinerKey ? snap_.minerKeyLast4 : "none",
               ble0a_.kc ? "Confirmed" : "Pending");
      c_->drawText(8, 43, buf, 1, p.dim, p.bg);
      char sw[16];
      shortAlgorandAddress(snap_.wallet, sw, sizeof(sw));
      snprintf(buf, sizeof(buf), "Wallet: %s", sw[0] ? sw : "not set");
      c_->drawText(8, 56, buf, 1, p.dim, p.bg);
      snprintf(buf, sizeof(buf), "Chip: %s  FW: v%s", ble0a_.chip[0] ? ble0a_.chip : "ESP32",
               status_.fwVersion[0] ? status_.fwVersion : "?");
      c_->drawText(8, 69, buf, 1, p.dim, p.bg);
      c_->drawText(8, 82, "dashboard.frynetworks.com", 1, p.accent, p.bg);
      Rect rDvpn = {8, (int16_t)(H - 102), (int16_t)(W - 16), 26};
      Rect rOlo = {8, (int16_t)(H - 70), (int16_t)(W - 16), 26};
      drawButton(*c_, rDvpn, dvpn_ ? "Fry dVPN: ON" : "Fry dVPN: OFF", p, dvpn_);
      drawButton(*c_, rOlo, olostep_ ? "Olostep: ON" : "Olostep: OFF", p, olostep_);
      break;
    }
    case HomeTab::Settings: {
      c_->drawText(8, 6, "Settings", 2, p.accent, p.bg);
      snprintf(buf, sizeof(buf), "Brightness %u%%", (unsigned)bright_);
      c_->drawText((int16_t)(W - textWidth(buf, 1) - 8), 10, buf, 1, p.dim, p.bg);
      drawButton(*c_, v2SettingsDimRect(W, H), "Dimmer", p);
      drawButton(*c_, v2SettingsBrightRect(W, H), "Brighter", p);
      if (saverTimeoutS_ == 0) snprintf(buf, sizeof(buf), "Saver: Off");
      else if (saverTimeoutS_ < 60) snprintf(buf, sizeof(buf), "Saver: %us", (unsigned)saverTimeoutS_);
      else snprintf(buf, sizeof(buf), "Saver: %um", (unsigned)(saverTimeoutS_ / 60u));
      drawButton(*c_, v2SettingsTimeoutRect(W, H), buf, p);
      drawButton(*c_, v2SettingsSaverNowRect(W, H), "Saver now", p);
      drawButton(*c_, v2SettingsRotateRect(W, H), "Rotate", p);
      drawButton(*c_, v2SettingsOtaRect(W, H), "Check OTA", p);
      drawButton(*c_, v2SettingsRestartRect(W, H), "Restart", p);
      drawButton(*c_, v2SettingsRerunSetupRect(W, H), "Run setup", p);
      drawButton(*c_, v2SettingsCalibrateRect(W, H), "Calibrate", p);
      drawButton(*c_, v2SettingsResetRect(W, H), "Factory reset", p, true);
      snprintf(buf, sizeof(buf), "About: %s v1.1", status_.boardName[0] ? status_.boardName : "FRY");
      c_->drawText(8, 172, buf, 1, p.dim, p.bg);
      c_->drawText(8, 184, "Guide: docs.frynetworks.com", 1, p.dim, p.bg);
      break;
    }
  }

  // Bottom 4-tab bar
  static const char* kTabNames[4] = {"Status", "Network", "Miner", "Settings"};
  for (uint8_t i = 0; i < 4; i++) {
    const Rect tr = v2TabRect((HomeTab)i, W, H);
    const bool active = ((uint8_t)tab_ == i);
    const uint16_t bg = active ? p.surface : p.bg;
    const uint16_t fg = active ? p.accent : p.dim;
    c_->fillRect(tr.x, tr.y, tr.w, tr.h, bg);
    c_->fillRect(tr.x, tr.y, tr.w, 2, active ? p.accent : p.border);
    drawCentered(*c_, tr, kTabNames[i], 1, fg, bg);
  }
}

void TouchUIv2::renderNetworkTelemetry() {
#if defined(FRY_HAS_SMOOTH_UI)
  if (!c_->hasSmooth()) return;
  const int W = c_->width();
  const Pal p = palette(c_->mono());
  const int8_t netRssi = externalBle0A_ ? ble0a_.rssi : status_.rssi;
  const bool netHasRssi = externalBle0A_ ? ble0a_.hasRssi : (status_.rssi < 0);
  char buf[56];

  // Signal bars sub-region inside top Network card (20x14 <= 128x128)
  const int16_t barsRx = (int16_t)(W - 34);
  if (barsRx >= 0) {
    const bool buffered = c_->beginRegion(barsRx, 34, 20, 14, smooth_pal::kS1);
    if (!buffered) {
      c_->beginBatch();
      c_->fillRect(barsRx, 34, 20, 14, smooth_pal::kS1);
    }
    DisplayRendererV2::drawSignalBars(*c_, (int16_t)(W - 32), 36, rssiBars(netRssi, netHasRssi), p.accent,
                                      smooth_pal::kB1);
    if (buffered) c_->endRegion();
    else c_->endBatch();
  }

  // IP line inside top Network card (tiled <= maxW x 16)
  const char* netIp = (externalBle0A_ && ble0a_.ip[0]) ? ble0a_.ip : (status_.ip[0] ? status_.ip : "n/a");
  snprintf(buf, sizeof(buf), "IP  %s", netIp);
  drawNetworkTextStrip(*c_, 16, 54, (int16_t)(W - 32), 16, smooth_pal::kS1, buf, disp::FontRole::MonoSm, p.dim);

  // Signal line inside top Network card (tiled <= maxW x 16)
  snprintf(buf, sizeof(buf), "Signal  %d dBm (%s)", (int)netRssi, rssiWord(netRssi, netHasRssi));
  drawNetworkTextStrip(*c_, 16, 70, (int16_t)(W - 32), 16, smooth_pal::kS1, buf, disp::FontRole::MonoSm, p.dim);

  // dVPN status pill inside second Network card (tiled <= maxW x 20)
  drawNetworkPillBuffered(*c_, 16, 104, 134, 20, smooth_pal::kS1,
                          ble0a_.vpn > 0 ? "dVPN Online" : (dvpn_ ? "Reconnecting" : "dVPN Off"), ble0a_.vpn > 0,
                          ble0a_.vpn > 0 ? p.accent : p.warn, p);

  // Relayed + p50 line inside second Network card (tiled <= maxW x 16)
  char bStr[16];
  fmtBytes(ble0a_.relayed, bStr, sizeof(bStr));
  snprintf(buf, sizeof(buf), "Relayed %s  |  p50 %ums", bStr, (unsigned)ble0a_.p50);
  drawNetworkTextStrip(*c_, 16, 134, (int16_t)(W - 32), 16, smooth_pal::kS1, buf, disp::FontRole::MonoSm, p.fg);
#endif
}

void TouchUIv2::renderPartial(uint8_t mask) {
#if defined(FRY_HAS_SMOOTH_UI)
  const int W = c_->width(), H = c_->height();
  bool drew = false;
  const bool storyHandlesBody =
      (mask & kDirtyStory) && (saverActive_ || (screen_ == V2Screen::Home && tab_ == HomeTab::Status));
  if ((mask & kDirtyCore) && !storyHandlesBody) {
    if (saverActive_) {
      DisplayRendererV2::drawCoreRegion(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, (int16_t)H, true);
      drew = true;
    } else if (screen_ == V2Screen::Home && tab_ == HomeTab::Status) {
      DisplayRendererV2::drawCoreRegion(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, (int16_t)(H - 36), true);
      drew = true;
    } else if (screen_ == V2Screen::Connect) {
      DisplayRendererV2::drawCoreRegion(*c_, ble0a_, animFrame_, 8, 30, 88, 120, false);
      drew = true;
    } else if (screen_ == V2Screen::Done) {
      DisplayRendererV2::drawCoreRegion(*c_, ble0a_, animFrame_, 8, 44, 90, 96, false);
      drew = true;
    } else if (screen_ == V2Screen::Update) {
      DisplayRendererV2::drawCoreRegion(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, (int16_t)H, true);
      drew = true;
    }
  }
  if (storyHandlesBody) {
    if (saverActive_) {
      DisplayRendererV2::drawStoryRegion(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, (int16_t)H, true);
      drew = true;
    } else {
      DisplayRendererV2::drawStoryRegion(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, (int16_t)(H - 36), true);
      drew = true;
    }
  } else if (mask & kDirtyTelemetry) {
    if (saverActive_) {
      DisplayRendererV2::drawTelemetryRegion(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, (int16_t)H, true);
      drew = true;
    } else if (screen_ == V2Screen::Home && tab_ == HomeTab::Status) {
      DisplayRendererV2::drawTelemetryRegion(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, (int16_t)(H - 36), true);
      drew = true;
    } else if (screen_ == V2Screen::Update) {
      DisplayRendererV2::drawTelemetryRegion(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, (int16_t)H, true);
      drew = true;
    } else if (screen_ == V2Screen::Home && tab_ == HomeTab::Network) {
      renderNetworkTelemetry();
      drew = true;
    } else if (screen_ == V2Screen::Connect || screen_ == V2Screen::Done) {
      drew = true;
    }
  }
  if ((mask & kDirtyHoldBar) && screen_ == V2Screen::ResetHold) {
    c_->beginBatch();
    renderHoldBarOnly();
    c_->endBatch();
    drew = true;
  }
  if ((mask & kDirtyInput) &&
      (screen_ == V2Screen::Key || screen_ == V2Screen::WifiSsid || screen_ == V2Screen::WifiPass ||
       screen_ == V2Screen::Wallet)) {
    const char* title = (screen_ == V2Screen::Key)        ? "FEM- miner key"
                        : (screen_ == V2Screen::WifiSsid) ? "Network SSID"
                        : (screen_ == V2Screen::WifiPass) ? "Wi-Fi password"
                                                          : "Algorand address";
    const bool maskChars = (screen_ == V2Screen::WifiPass);
    const bool valid = isEntryValid();
    const Pal p = palette(c_->mono());
    c_->beginBatch();
    renderKeyboardField(title, maskChars);
    const Rect okr = kbFn(kFnOk, W, H);
    const uint16_t bg = valid ? smooth_pal::kRedBtn : smooth_pal::kS1;
    const uint16_t fg = valid ? p.onPrimary : p.muted2;
    c_->fillRoundRect(okr.x, okr.y, okr.w, okr.h, 4, bg);
    if (!valid) c_->drawRoundRect(okr.x, okr.y, okr.w, okr.h, 4, smooth_pal::kB1);
    drawCenteredStyled(*c_, okr, "Next", disp::FontRole::BodyBold, fg, bg);
    c_->endBatch();
    drew = true;
  }
  if (drew) {
    c_->flush();
  }
  return;
#else
  (void)mask;
  render();
#endif
}

void TouchUIv2::render() {
  const int W = c_->width(), H = c_->height();
  Pal p = palette(c_->mono());
  p.down = prevPressed_;
  p.downX = last_.x;
  p.downY = last_.y;
  renderedOnce_ = true;

  if (saverActive_) {
    DisplayRendererV2::draw(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, (int16_t)H, true);
    c_->flush();
    return;
  }

#if defined(FRY_HAS_SMOOTH_UI)
  const bool smooth = c_->hasSmooth();
  if (smooth) c_->beginBatch();
#endif
  c_->clear(p.bg);
  switch (screen_) {
    case V2Screen::Boot:
    case V2Screen::Welcome:
#if defined(FRY_HAS_SMOOTH_UI)
      if (smooth) {
        c_->drawLogoMark(18, 13, 20, p.primary, p.bg);
        c_->drawStyledText(32, 6, "FRY", disp::FontRole::HeadingMd, p.fg, p.bg);
        if (status_.boardName[0]) {
          c_->drawStyledText((int16_t)(W - 8), 8, status_.boardName, disp::FontRole::MonoSm, p.dim, p.bg,
                             disp::TextAlign::Right);
        }
        c_->fillRect(8, 25, (int16_t)(W - 16), 1, smooth_pal::kB0);
        c_->drawStyledText(10, 33, "Set up miner", disp::FontRole::HeadingLg, p.fg, p.bg);
        drawChoiceCard(*c_, v2WelcomeScreenRect(W, H, true), "On this screen", "Type FEM- key, Wi-Fi & wallet",
                       p.primary, p);
        drawChoiceCard(*c_, v2WelcomeAppRect(W, H, true), "With Fry app", "Pair over Bluetooth & scan QR",
                       p.accent, p);
        drawTruncStyled(*c_, 10, (int16_t)(H - 22), (int16_t)(W - 20), "Need FEM- key, 2.4 GHz Wi-Fi & wallet",
                        disp::FontRole::BodySm, p.dim, p.bg);
        break;
      }
#endif
      c_->drawText(8, 6, "Set up miner", 2, p.accent, p.bg);
      drawButton(*c_, gridBtn(kChoiceScreen, 1, 3, W, H), "On this screen", p, true);
      drawButton(*c_, gridBtn(kChoiceApp, 1, 3, W, H), "With Fry app", p);
      c_->drawText(8, (int16_t)(H - 22), "Need FEM- key, 2.4G Wi-Fi & wallet", 1, p.dim, p.bg);
      break;

    case V2Screen::AppQr: {
      char payload[96];
      uint8_t m[256];
      const int16_t top = 32;
      const int16_t qs = 92;
#if defined(FRY_HAS_SMOOTH_UI)
      if (smooth) {
        c_->drawStyledText(10, 6, "Fry app setup", disp::FontRole::HeadingMd, p.blue, p.bg);
        c_->fillRoundRect(6, (int16_t)(top - 2), (int16_t)(qs + 4), (int16_t)(qs + 4), 5, 0xF79E);
        if (appQrPayload(status_, payload, sizeof(payload))) {
          const int n = qrEncode(payload, m, sizeof(m));
          if (n > 0) drawQrBitmap(*c_, m, n, 8, top, qs, qs);
        } else {
          drawQrGuideCached(*c_, 8, top, qs, qs);
        }
        const int16_t tx = (int16_t)(qs + 18);
        const int16_t tw = (int16_t)(W - tx - 8);
        drawTruncStyled(*c_, tx, (int16_t)(top + 2), tw, "1 Install Fry app", disp::FontRole::BodyBold, p.fg, p.bg);
        drawTruncStyled(*c_, tx, (int16_t)(top + 22), tw, "2 Tap Scan, pick:", disp::FontRole::BodyBold, p.fg, p.bg);
        drawTruncStyled(*c_, (int16_t)(tx + 10), (int16_t)(top + 37), (int16_t)(tw - 10),
                        status_.boardName[0] ? status_.boardName : "this board", disp::FontRole::MonoSm, p.accent,
                        p.bg);
        drawTruncStyled(*c_, tx, (int16_t)(top + 56), tw, "3 Enter FEM- key,", disp::FontRole::BodyBold, p.fg, p.bg);
        drawTruncStyled(*c_, (int16_t)(tx + 10), (int16_t)(top + 71), (int16_t)(tw - 10), "Wi-Fi & wallet",
                        disp::FontRole::BodySm, p.dim, p.bg);
        const bool busy = (ble0a_.s == 1);
        drawPill(*c_, 8, (int16_t)(top + qs + 10), (int16_t)(W - 16), 24,
                 busy ? "BLE: Receiving setup..." : "BLE: Waiting for Fry app", true, busy ? p.warn : p.blue, p);
        drawButton(*c_, backBtn(W, H), "Back", p);
        drawButton(*c_, v2AppQrUseScreenRect(W, H), "Set up on screen", p, false);
        break;
      }
#endif
      c_->drawText(8, 6, "Fry app setup", 2, p.blue, p.bg);
      if (appQrPayload(status_, payload, sizeof(payload))) {
        const int n = qrEncode(payload, m, sizeof(m));
        if (n > 0) drawQrBitmap(*c_, m, n, 8, top, qs, qs);
      } else {
        drawQrGuideCached(*c_, 8, top, qs, qs);
      }
      const int16_t tx = (int16_t)(qs + 14);
      c_->drawText(tx, (int16_t)(top + 2), "1 Install Fry app", 1, p.fg, p.bg);
      c_->drawText(tx, (int16_t)(top + 16), "2 Tap Scan, pick:", 1, p.fg, p.bg);
      c_->drawText((int16_t)(tx + 10), (int16_t)(top + 28), status_.boardName[0] ? status_.boardName : "this board", 1,
                   p.accent, p.bg);
      c_->drawText(tx, (int16_t)(top + 44), "3 Enter FEM- key,", 1, p.fg, p.bg);
      c_->drawText((int16_t)(tx + 10), (int16_t)(top + 56), "Wi-Fi & wallet", 1, p.dim, p.bg);
      const char* bleMsg = (ble0a_.s == 1) ? "BLE: Receiving setup..." : "BLE: Waiting for app";
      c_->drawText(8, (int16_t)(top + qs + 8), bleMsg, 1, p.blue, p.bg);
      drawButton(*c_, backBtn(W, H), "Back", p);
      drawButton(*c_, v2AppQrUseScreenRect(W, H), "Set up on screen", p, false);
      break;
    }

    case V2Screen::Key:
      if (snap_.hasMinerKey && !keyEditMode_) {
        char kept[32];
        snprintf(kept, sizeof(kept), "FEM-...%s", snap_.minerKeyLast4[0] ? snap_.minerKeyLast4 : "****");
#if defined(FRY_HAS_SMOOTH_UI)
        if (smooth) {
          c_->drawStyledText(10, 6, "Miner key", disp::FontRole::HeadingMd, p.accent, p.bg);
          drawWrapped(*c_, 10, 30, (int16_t)(W - 20), 3, "This board keeps its miner key through a reset.", p.dim,
                      p.bg);
          drawCard(*c_, 8, 66, (int16_t)(W - 16), 36, smooth_pal::kS1, smooth_pal::kB1, 6);
          drawCenteredStyled(*c_, Rect{8, 66, (int16_t)(W - 16), 36}, kept, disp::FontRole::MonoMd, p.fg,
                             smooth_pal::kS1);
          drawButton(*c_, v2KeepKeyRect(W, H), "Keep this key", p, true);
          drawButton(*c_, v2UseDiffKeyRect(W, H), "Use a different key", p, false);
          break;
        }
#endif
        c_->drawText(8, 6, "Miner key", 2, p.accent, p.bg);
        drawWrapped(*c_, 8, 34, (int16_t)(W - 16), 3,
                    "This board keeps its miner key through a reset.", p.dim, p.bg);
        c_->fillRect(8, 66, (int16_t)(W - 16), 34, p.surface);
        drawOutline(*c_, 8, 66, (int16_t)(W - 16), 34, p.border);
        drawCentered(*c_, Rect{8, 66, (int16_t)(W - 16), 34}, kept, 2, p.fg, p.surface);
        drawButton(*c_, v2KeepKeyRect(W, H), "Keep this key", p, true);
        drawButton(*c_, v2UseDiffKeyRect(W, H), "Use a different key", p, false);
      } else {
        renderKeyboard("FEM- miner key", false);
      }
      break;
    case V2Screen::WifiSsid:
      renderKeyboard("Network SSID", false);
      break;
    case V2Screen::WifiPass:
      renderKeyboard("Wi-Fi password", true);
      break;
    case V2Screen::Wallet:
      renderKeyboard("Algorand address", false);
      break;

    case V2Screen::WifiList: {
#if defined(FRY_HAS_SMOOTH_UI)
      if (smooth) {
        c_->drawStyledText(10, 6, "Pick 2.4G Wi-Fi", disp::FontRole::HeadingMd, p.fg, p.bg);
        if (scanning_) c_->drawStyledText(10, 32, "Scanning networks...", disp::FontRole::BodySm, p.dim, p.bg);
        for (int i = 0; i < 4 && i < nSsid_; i++) {
          const Rect r = gridBtn(i, 1, 6, W, H);
          const bool pressed = p.down && r.contains(p.downX, p.downY);
          const uint16_t bg = pressed ? smooth_pal::kS3 : smooth_pal::kS1;
          drawCard(*c_, r.x, r.y, r.w, r.h, bg, pressed ? p.accent : smooth_pal::kB1, 5);
          const int16_t fh = c_->styledFontHeight(disp::FontRole::BodyBold);
          drawTruncStyled(*c_, (int16_t)(r.x + 10), (int16_t)(r.y + (r.h - fh) / 2), (int16_t)(r.w - 64), ssids_[i],
                          disp::FontRole::BodyBold, p.fg, bg);
          if (secs_[i]) {
            c_->drawStyledText((int16_t)(r.x + r.w - 34), (int16_t)(r.y + (r.h - 11) / 2), "WPA",
                               disp::FontRole::MonoSm, p.dim, bg, disp::TextAlign::Right);
          }
          DisplayRendererV2::drawSignalBars(*c_, (int16_t)(r.x + r.w - 24), (int16_t)(r.y + (r.h - 9) / 2),
                                            rssiBars(rssis_[i], true), p.accent, smooth_pal::kB1);
        }
        if (nSsid_ == 0 && !scanning_) drawButton(*c_, gridBtn(0, 1, 6, W, H), "No networks - rescan", p);
        if (nSsid_ <= 4) drawButton(*c_, gridBtn(4, 1, 6, W, H), "Other network...", p);
        drawButton(*c_, gridBtn(kWifiBack, 1, 6, W, H), "Back", p);
        break;
      }
#endif
      c_->drawText(8, 6, "Pick 2.4G Wi-Fi", 2, p.accent, p.bg);
      if (scanning_) c_->drawText(8, 36, "Scanning...", 1, p.dim, p.bg);
      for (int i = 0; i < 4 && i < nSsid_; i++) {
        drawButton(*c_, gridBtn(i, 1, 6, W, H), ssids_[i], p);
      }
      if (nSsid_ == 0 && !scanning_) drawButton(*c_, gridBtn(0, 1, 6, W, H), "No networks - rescan", p);
      if (nSsid_ <= 4) drawButton(*c_, gridBtn(4, 1, 6, W, H), "Other network...", p);
      drawButton(*c_, gridBtn(kWifiBack, 1, 6, W, H), "Back", p);
      break;
    }

    case V2Screen::Earn:
#if defined(FRY_HAS_SMOOTH_UI)
      if (smooth) {
        c_->drawStyledText(10, 6, "Earning relays", disp::FontRole::HeadingMd, p.fg, p.bg);
        drawToggleRow(*c_, gridBtn(0, 1, 3, W, H), "Fry dVPN", "Core encrypted bandwidth relay", dvpn_, p);
        drawToggleRow(*c_, gridBtn(1, 1, 3, W, H), "Olostep", "Optional web relay (consent req.)", olostep_, p);
        drawButton(*c_, gridBtn(2, 1, 3, W, H), "Continue", p, true, dvpn_ || olostep_);
        break;
      }
#endif
      c_->drawText(8, 6, "Earning", 2, p.accent, p.bg);
      drawButton(*c_, gridBtn(0, 1, 3, W, H), dvpn_ ? "Fry dVPN: ON" : "Fry dVPN: OFF", p, dvpn_);
      drawButton(*c_, gridBtn(1, 1, 3, W, H), olostep_ ? "Olostep: ON" : "Olostep: OFF", p, olostep_);
      drawButton(*c_, gridBtn(2, 1, 3, W, H), "Next", p, true, dvpn_ || olostep_);
      break;

    case V2Screen::OlostepConsent:
      renderConsent();
      break;

    case V2Screen::Review: {
      char mk[16], sw[16], line[48];
      maskMinerKey(draftKey_[0] ? draftKey_ : "FEM-KEPT", mk, sizeof(mk));
      shortAlgorandAddress(draftWallet_, sw, sizeof(sw));
#if defined(FRY_HAS_SMOOTH_UI)
      if (smooth) {
        c_->drawStyledText(10, 6, "Review setup", disp::FontRole::HeadingMd, p.fg, p.bg);
        drawCard(*c_, 8, 30, (int16_t)(W - 16), 112, smooth_pal::kS1, smooth_pal::kB0, 6);
        snprintf(line, sizeof(line), "KEY     %s", mk);
        drawTruncStyled(*c_, 16, 40, (int16_t)(W - 32), line, disp::FontRole::MonoSm, p.fg, smooth_pal::kS1);
        snprintf(line, sizeof(line), "WI-FI   %s", draftSsid_);
        drawTruncStyled(*c_, 16, 62, (int16_t)(W - 32), line, disp::FontRole::MonoSm, p.fg, smooth_pal::kS1);
        snprintf(line, sizeof(line), "WALLET  %s", sw[0] ? sw : "not set");
        drawTruncStyled(*c_, 16, 84, (int16_t)(W - 32), line, disp::FontRole::MonoSm, p.fg, smooth_pal::kS1);
        snprintf(line, sizeof(line), "RELAYS  %s%s", dvpn_ ? "dVPN " : "", olostep_ ? "Olostep" : "");
        drawTruncStyled(*c_, 16, 106, (int16_t)(W - 32), line, disp::FontRole::MonoSm, p.accent, smooth_pal::kS1);
        drawButton(*c_, backBtn(W, H), "Back", p);
        drawButton(*c_, bottomRightBtn(W, H), "Start", p, true);
        break;
      }
#endif
      c_->drawText(8, 6, "Review", 2, p.accent, p.bg);
      snprintf(line, sizeof(line), "Key: %s", mk);
      c_->drawText(8, 36, line, 1, p.fg, p.bg);
      snprintf(line, sizeof(line), "Wi-Fi: %s", draftSsid_);
      c_->drawText(8, 52, line, 1, p.fg, p.bg);
      snprintf(line, sizeof(line), "Wallet: %s", sw);
      c_->drawText(8, 68, line, 1, p.fg, p.bg);
      snprintf(line, sizeof(line), "Relay: %s%s", dvpn_ ? "dVPN " : "", olostep_ ? "Olostep" : "");
      c_->drawText(8, 84, line, 1, p.dim, p.bg);
      drawButton(*c_, backBtn(W, H), "Back", p);
      drawButton(*c_, bottomRightBtn(W, H), "Start", p, true);
      break;
    }

    case V2Screen::Connect:
      renderConnect();
      break;

    case V2Screen::Done: {
      char sub[56];
      snprintf(sub, sizeof(sub), "%s is online and relaying.",
               status_.boardName[0] ? status_.boardName : (ble0a_.name[0] ? ble0a_.name : "Miner"));
#if defined(FRY_HAS_SMOOTH_UI)
      if (smooth) {
        c_->drawStyledText(10, 6, "YOU'RE MINING", disp::FontRole::BrandTitle, p.accent, p.bg);
        drawTruncStyled(*c_, 10, 26, (int16_t)(W - 20), sub, disp::FontRole::BodySm, p.fg, p.bg);
        DisplayRendererV2::draw(*c_, ble0a_, animFrame_, 8, 44, 90, 96, false);
        c_->fillRoundRect((int16_t)(W - 98), 42, 92, 92, 5, 0xF79E);
        drawQrDashboardCached(*c_, (int16_t)(W - 96), 44, 88, 88);
        drawWrapped(*c_, 104, 52, (int16_t)(W - 208), 5, "Register key on Fry dashboard.", p.dim, p.bg);
        c_->drawStyledText(10, (int16_t)(H - 58), "dashboard.frynetworks.com", disp::FontRole::MonoSm, p.accent, p.bg);
        drawButton(*c_, v2ConnectActionRect(W, H), "Open home", p, true);
        break;
      }
#endif
      c_->drawText(8, 6, "YOU'RE MINING", 2, p.accent, p.bg);
      c_->drawText(8, 28, sub, 1, p.fg, p.bg);
      DisplayRendererV2::draw(*c_, ble0a_, animFrame_, 8, 44, 90, 96, false);
      drawQrDashboardCached(*c_, (int16_t)(W - 96), 44, 88, 88);
      drawWrapped(*c_, 104, 52, (int16_t)(W - 204), 5, "Register key on Fry dashboard.", p.dim, p.bg);
      c_->drawText(8, (int16_t)(H - 54), "dashboard.frynetworks.com", 1, p.dim, p.bg);
      drawButton(*c_, v2ConnectActionRect(W, H), "Open home", p, true);
      break;
    }

    case V2Screen::Home:
      renderHome();
      break;

    case V2Screen::Update:
      DisplayRendererV2::draw(*c_, ble0a_, animFrame_, 0, 0, (int16_t)W, (int16_t)H, true);
      break;

    case V2Screen::ResetHold:
      renderHoldReset();
      break;

    case V2Screen::Calibrate: {
      int16_t tx = 0, ty = 0;
      if (calStep_ < 4) calTarget(calStep_, W, H, &tx, &ty);
#if defined(FRY_HAS_SMOOTH_UI)
      if (smooth) {
        c_->drawArc(tx, ty, 11, 9, 0.0f, 360.0f, p.accent, p.bg);
        c_->drawWideLine((int16_t)(tx - 14), ty, (int16_t)(tx + 14), ty, 0.8f, p.fg);
        c_->drawWideLine(tx, (int16_t)(ty - 14), tx, (int16_t)(ty + 14), 0.8f, p.fg);
        c_->fillCircle(tx, ty, 2, p.primary);
        char cmsg[32];
        snprintf(cmsg, sizeof(cmsg), "Tap target %u / 4", (unsigned)(calStep_ + 1));
        drawCenteredStyled(*c_, Rect{0, (int16_t)(H / 2 - 14), (int16_t)W, 28}, cmsg, disp::FontRole::HeadingMd, p.fg,
                           p.bg);
        break;
      }
#endif
      c_->fillRect((int16_t)(tx - 10), ty, 21, 1, p.accent);
      c_->fillRect(tx, (int16_t)(ty - 10), 1, 21, p.accent);
      drawOutline(*c_, (int16_t)(tx - 6), (int16_t)(ty - 6), 13, 13, p.fg);
      break;
    }
  }
#if defined(FRY_HAS_SMOOTH_UI)
  if (smooth) c_->endBatch();
#endif
  c_->flush();
}

bool TouchUIv2::tick(uint32_t now) {
  if (!c_) return false;
  if (!started_) {
    started_ = true;
    lastPollMs_ = now;
    lastFrameMs_ = now;
    screenSinceMs_ = now;
    lastInputMs_ = now;
    markDirty(kDirtyAll);
  }

  TouchPoint p = {0, 0, false};
  if (t_->read(p)) {
    if (p.pressed) {
      lastInputMs_ = now;
      if (!prevPressed_ && !saverActive_ && screenShowsPressFeedback(screen_, tab_, saverActive_, connectErrCode_)) {
        markDirty(kDirtyAll);
      }
      last_ = p;
      prevPressed_ = true;
      relCount_ = 0;

      // 3-second continuous hold-to-reset tracking
      if (!saverActive_ && screen_ == V2Screen::ResetHold) {
        const Rect holdBtn = v2HoldResetBtnRect(c_->width(), c_->height());
        if (holdBtn.contains(p.x, p.y)) {
          if (!holdReset_.holding) {
            holdReset_.holding = true;
            holdReset_.holdStartMs = now;
            holdReset_.elapsedMs = 0;
            holdReset_.progressPct = 0;
            markDirty(kDirtyHoldBar);
          } else {
            holdReset_.elapsedMs = (uint32_t)(now - holdReset_.holdStartMs);
            const uint32_t pct = (holdReset_.elapsedMs >= kHoldResetMs) ? 100u : (holdReset_.elapsedMs * 100u / kHoldResetMs);
            if ((uint8_t)pct != holdReset_.progressPct) {
              holdReset_.progressPct = (uint8_t)pct;
              markDirty(kDirtyHoldBar);
            }
            if (holdReset_.elapsedMs >= kHoldResetMs) {
              clearNetworkPreserveKey(now);
            }
          }
        } else if (holdReset_.holding) {
          memset(&holdReset_, 0, sizeof(holdReset_));
          markDirty(kDirtyHoldBar);
        }
      }
    } else if (prevPressed_) {
      if (++relCount_ >= 2) {
        const bool hadPressFeedback = screenShowsPressFeedback(screen_, tab_, saverActive_, connectErrCode_);
        prevPressed_ = false;
        relCount_ = 0;
        lastInputMs_ = now;

        // Release during hold-to-reset cancels cleanly without reset
        if (holdReset_.holding) {
          memset(&holdReset_, 0, sizeof(holdReset_));
          markDirty(kDirtyHoldBar);
        } else if (saverActive_) {
          // Consume wake tap: exit saver cleanly without triggering underlying Home control
          saverActive_ = false;
          markDirty(kDirtyAll);
        } else {
          if (hadPressFeedback) markDirty(kDirtyAll);
          onTap(last_.x, last_.y, now);
        }
      }
    }
  }

  // Idle screensaver transition (only on Home when timeout > 0)
  if (!saverActive_ && saverTimeoutS_ > 0 && screen_ == V2Screen::Home) {
    if ((uint32_t)(now - lastInputMs_) >= (uint32_t)saverTimeoutS_ * 1000u) {
      saverActive_ = true;
      markDirty(kDirtyAll);
    }
  }

  if (screen_ == V2Screen::WifiList && scanning_) {
    if ((uint32_t)(now - lastScanMs_) >= kScanPollMs) {
      lastScanMs_ = now;
      char tmp[6][33];
      int8_t r[6];
      bool sec[6];
      const int n = a_->scanResults(tmp, r, sec, 6);
      if (n >= 0) {
        nSsid_ = n > 6 ? 6 : n;
        for (int i = 0; i < nSsid_; i++) {
          copyStr(ssids_[i], sizeof(ssids_[i]), tmp[i]);
          rssis_[i] = r[i];
          secs_[i] = sec[i];
        }
        scanning_ = false;
        markDirty(kDirtyAll);
      } else if ((uint32_t)(now - screenSinceMs_) > kScanTimeoutMs) {
        scanning_ = false;
        nSsid_ = 0;
        markDirty(kDirtyAll);
      }
    }
  }

  if ((uint32_t)(now - lastPollMs_) >= kPollMs) {
    lastPollMs_ = now;
    poll(now);
  }

  if (isAnimatedV2(screen_, tab_, saverActive_) && (uint32_t)(now - lastFrameMs_) >= kFrameMs) {
    lastFrameMs_ = now;
    animFrame_++;
    markDirty(kDirtyCore);
  }

  if (dirtyMask_ == kDirtyNone) return false;
  const uint8_t mask = dirtyMask_;
  dirtyMask_ = kDirtyNone;
#if defined(FRY_UI_TEST_CMD)
  redraws_++;
#endif
#if defined(FRY_HAS_SMOOTH_UI)
  if (c_->hasSmooth() && renderedOnce_ && mask != kDirtyAll) {
#if defined(FRY_UI_TEST_CMD) || defined(PIO_UNIT_TESTING) || defined(UNIT_TEST)
    partialRedraws_++;
#endif
    renderPartial(mask);
    return true;
  }
#endif
#if defined(FRY_UI_TEST_CMD) || defined(PIO_UNIT_TESTING) || defined(UNIT_TEST)
  fullClears_++;
#endif
  render();
  return true;
}

}  // namespace ui
}  // namespace fry
