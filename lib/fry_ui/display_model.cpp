#include "display_model.h"

#include <stdio.h>
#include <string.h>

namespace fry {
namespace ui {

namespace {

static const ErrInfo kErrTable[13] = {
    // 1
    {"Wi-Fi network not found", "No such Wi-Fi", "Use 2.4 GHz Wi-Fi",
     "Use a 2.4 GHz network. Names are case-sensitive.", false, FixTarget::Wifi},
    // 2
    {"Wi-Fi password not accepted", "Wrong password", "Re-enter the password",
     "Check the password and try again.", false, FixTarget::Pass},
    // 3
    {"No IP address from the router", "No IP address", "Router gave no IP",
     "Check the router's device limit or MAC filtering.", false, FixTarget::Wifi},
    // 4
    {"Registration not accepted yet", "Not registered", "Retrying by itself",
     "The board keeps retrying by itself.", true, FixTarget::None},
    // 5
    {"Wallet address rejected", "Bad wallet", "Re-enter the wallet",
     "Enter the full 58-character Algorand address.", false, FixTarget::Wallet},
    // 6
    {"Miner key needed", "Key needed", "Add your FEM- key",
     "Add your FEM- key to finish setup.", false, FixTarget::Key},
    // 7
    {"Miner key rejected", "Bad key", "Check the FEM- key",
     "FEM- then 32 letters and digits.", false, FixTarget::Key},
    // 8
    {"Miner key cannot be replaced", "Key locked", "Change it over USB",
     "Change a confirmed key over USB.", false, FixTarget::None},
    // 9
    {"Miner key not recognised", "Key unknown", "Check key on dashboard",
     "Check the key on the dashboard.", false, FixTarget::Key},
    // 10
    {"Registration refused", "Key refused", "Key on another wallet?",
     "The key may belong to another wallet.", false, FixTarget::Key},
    // 11
    {"Miner key active elsewhere", "Key in use", "Stop the other miner",
     "One key runs on one install at a time.", false, FixTarget::Key},
    // 12
    {"Registration rejected", "Key rejected", "Check key and wallet",
     "Check the key and wallet on the dashboard.", false, FixTarget::Key},
    // 13
    {"Fry not reachable", "Fry unreachable", "Retrying by itself",
     "Retrying by itself. Leave it powered.", true, FixTarget::None},
};

static const ErrInfo kErrUnknown = {
    "Board reported an error",
    "Board error",
    "Restart the board",
    "Restart the board and try again.",
    false,
    FixTarget::Wifi,
};

}  // namespace

const ErrInfo& errInfo(uint8_t code) {
  if (code >= 1 && code <= 13) return kErrTable[code - 1];
  return kErrUnknown;
}

DerivedMode deriveMode(const Ble0AStatus& st) {
  DerivedMode m;
  memset(&m, 0, sizeof(m));
  if (st.boot) {
    m.mode = DisplayMode::Boot;
    m.tone = DisplayTone::Neutral;
    m.word = "STARTING";
    m.mining = false;
    return m;
  }
  if (st.upd >= 0) {
    m.mode = DisplayMode::Updating;
    m.tone = DisplayTone::Blue;
    m.word = "UPDATING";
    m.mining = false;
    return m;
  }
  switch (st.s) {
    case 3: {
      const bool known = (st.vpn >= 0 || st.olo >= 0);
      if (known && st.vpn <= 0 && st.olo <= 0) {
        m.mode = DisplayMode::Idle;
        m.tone = DisplayTone::Amber;
        m.word = "NOT MINING";
        m.mining = false;
        m.reason = "Relay offline, reconnecting";
        return m;
      }
      m.mode = DisplayMode::Mining;
      m.tone = DisplayTone::Teal;
      m.word = "MINING";
      m.mining = true;
      return m;
    }
    case 2:
      m.mode = DisplayMode::Connecting;
      m.tone = DisplayTone::Amber;
      m.word = "CONNECTING";
      m.mining = false;
      return m;
    case 1:
      m.mode = DisplayMode::Pairing;
      m.tone = DisplayTone::Blue;
      m.word = "RECEIVING SETUP";
      m.mining = false;
      return m;
    case 4: {
      const uint8_t code = st.d ? st.d : st.e;
      const ErrInfo& ei = errInfo(code);
      m.code = code;
      m.err = &ei;
      m.mode = ei.retry ? DisplayMode::Retry : DisplayMode::Error;
      m.tone = ei.retry ? DisplayTone::Amber : DisplayTone::Red;
      m.word = "NOT MINING";
      m.mining = false;
      return m;
    }
    default:
      m.mode = DisplayMode::Setup;
      m.tone = DisplayTone::Blue;
      m.word = "SETUP NEEDED";
      m.mining = false;
      return m;
  }
}

DisplayTier tierOf(uint16_t w, uint16_t h) {
  const uint16_t m = w < h ? w : h;
  if (m < 100) return DisplayTier::Micro;
  if (m < 150) return DisplayTier::Xs;
  if (m < 210) return DisplayTier::S;
  if (m < 300) return DisplayTier::M;
  if (m < 440) return DisplayTier::L;
  return DisplayTier::Xl;
}

DisplayOrient orientOf(uint16_t w, uint16_t h) {
  if (h == 0) return DisplayOrient::Square;
  if ((uint32_t)w * 10u > (uint32_t)h * 12u) return DisplayOrient::Landscape;
  if ((uint32_t)w * 100u < (uint32_t)h * 83u) return DisplayOrient::Portrait;
  return DisplayOrient::Square;
}

uint16_t pocSlot(uint64_t epochS) { return (uint16_t)(((epochS % 86400ULL) / 600ULL) % 144ULL); }

uint16_t pocNextS(uint64_t epochS) { return (uint16_t)(600ULL - ((epochS % 86400ULL) % 600ULL)); }

uint8_t rssiBars(int8_t rssi, bool hasRssi) {
  if (!hasRssi) return 0;
  if (rssi >= -55) return 4;
  if (rssi >= -67) return 3;
  if (rssi >= -75) return 2;
  if (rssi >= -85) return 1;
  return 0;
}

const char* rssiWord(int8_t rssi, bool hasRssi) {
  if (!hasRssi) return "No signal";
  if (rssi >= -55) return "Excellent";
  if (rssi >= -67) return "Good";
  if (rssi >= -75) return "Fair";
  if (rssi >= -85) return "Weak";
  return "Very weak";
}

void fmtUptimeV2(uint32_t sec, UptimeStyle style, char* out, size_t cap) {
  if (!out || cap == 0) return;
  const unsigned d = (unsigned)(sec / 86400u);
  const unsigned h = (unsigned)((sec % 86400u) / 3600u);
  const unsigned m = (unsigned)((sec % 3600u) / 60u);
  const unsigned s = (unsigned)(sec % 60u);
  if (style == UptimeStyle::Tiny) {
    if (d) snprintf(out, cap, "%ud%02uh", d, h);
    else if (h) snprintf(out, cap, "%uh%02um", h, m);
    else snprintf(out, cap, "%um%02us", m, s);
  } else if (style == UptimeStyle::Compact) {
    if (d) snprintf(out, cap, "%ud %uh", d, h);
    else if (h) snprintf(out, cap, "%uh %02um", h, m);
    else snprintf(out, cap, "%um %02us", m, s);
  } else {
    if (d) snprintf(out, cap, "%ud %02u:%02u:%02u", d, h, m, s);
    else snprintf(out, cap, "%02u:%02u:%02u", h, m, s);
  }
}

void fmtBytes(uint32_t bytes, char* out, size_t cap) {
  if (!out || cap == 0) return;
  if (bytes < 1000u) {
    snprintf(out, cap, "%u B", (unsigned)bytes);
  } else if (bytes < 1000000u) {
    snprintf(out, cap, "%u.%u KB", (unsigned)(bytes / 1000u), (unsigned)((bytes % 1000u) / 100u));
  } else if (bytes < 1000000000u) {
    snprintf(out, cap, "%u.%u MB", (unsigned)(bytes / 1000000u), (unsigned)((bytes % 1000000u) / 100000u));
  } else {
    snprintf(out, cap, "%u.%02u GB", (unsigned)(bytes / 1000000000u), (unsigned)((bytes % 1000000000u) / 10000000u));
  }
}

void fmtAgo(int32_t sec, char* out, size_t cap) {
  if (!out || cap == 0) return;
  if (sec < 0) {
    snprintf(out, cap, "not yet");
  } else if (sec < 60) {
    snprintf(out, cap, "%ds ago", (int)sec);
  } else if (sec < 3600) {
    snprintf(out, cap, "%dm ago", (int)(sec / 60));
  } else {
    snprintf(out, cap, "%dh%02dm ago", (int)(sec / 3600), (int)((sec % 3600) / 60));
  }
}

void fmtClock(uint32_t sec, char* out, size_t cap) {
  if (!out || cap == 0) return;
  const unsigned h = (unsigned)(sec / 3600u);
  const unsigned m = (unsigned)((sec % 3600u) / 60u);
  const unsigned s = (unsigned)(sec % 60u);
  if (h) snprintf(out, cap, "%u:%02u:%02u", h, m, s);
  else snprintf(out, cap, "%u:%02u", m, s);
}

Ble0AStatus ble0AFromMinerStatus(const MinerStatus& ms) {
  Ble0AStatus st;
  memset(&st, 0, sizeof(st));
  st.upd = -1;
  st.hb = ms.lastHeartbeatOk ? 0 : -1;
  st.vpn = -1;
  st.olo = -1;
  st.retry = -1;
  st.rssi = ms.rssi;
  st.hasRssi = (ms.rssi < 0);
  st.up = ms.uptimeS;
  strncpy(st.name, ms.boardName, sizeof(st.name) - 1);
  strncpy(st.fw, ms.fwVersion, sizeof(st.fw) - 1);
  strncpy(st.ssid, ms.ssid, sizeof(st.ssid) - 1);
  strncpy(st.ip, ms.ip, sizeof(st.ip) - 1);
  strcpy(st.ota, "valid");
  strcpy(st.chip, "ESP32");
  st.k = ms.minerKeyLast4[0] != 0;
  switch (ms.state) {
    case MinerState::Boot:
      st.boot = true;
      st.s = 0;
      break;
    case MinerState::SetupAP:
      st.s = 0;
      break;
    case MinerState::WifiConnecting:
      st.s = 2;
      break;
    case MinerState::Mining:
    case MinerState::HeartbeatOk:
      st.s = 3;
      st.vpn = 1;
      st.kc = true;
      break;
    case MinerState::OtaUpdating:
      st.upd = (int8_t)(ms.otaPct > 100 ? 100 : ms.otaPct);
      st.s = 3;
      break;
    case MinerState::Error:
      st.s = 4;
      st.d = (uint8_t)(ms.errCode & 0xFFu);
      st.e = st.d <= 5 ? st.d : 4;
      break;
  }
  return st;
}

}  // namespace ui
}  // namespace fry
