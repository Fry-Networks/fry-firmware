#include "display_renderer_v2.h"

#include <stdio.h>
#include <string.h>

namespace fry {
namespace ui {

namespace {

// 8x8 1-bit monochrome center glyphs (MSB-first, PROGMEM-safe static const arrays).
// Drawn via disp::Canvas::drawBitmap1 so every Canvas backend (U8g2, LovyanGFX, MemCanvas) renders them.
static const uint8_t kGlyphMark[8] = {0x18, 0x3C, 0x7E, 0x66, 0x7E, 0x3C, 0x18, 0x18};
static const uint8_t kGlyphWifi[8] = {0x00, 0x7E, 0x81, 0x3C, 0x42, 0x18, 0x00, 0x18};
static const uint8_t kGlyphBle[8] = {0x18, 0x54, 0x38, 0x10, 0x38, 0x54, 0x18, 0x00};
static const uint8_t kGlyphAlert[8] = {0x18, 0x18, 0x18, 0x18, 0x18, 0x00, 0x18, 0x18};
static const uint8_t kGlyphRetry[8] = {0x3C, 0x42, 0x81, 0x80, 0x81, 0x42, 0x3E, 0x04};
static const uint8_t kGlyphDown[8] = {0x18, 0x18, 0x18, 0x7E, 0x3C, 0x18, 0x00, 0xFF};

// 12-point unit circle table scaled by 100 (sin/cos approximations, zero float math).
static const int8_t kCos12[12] = {100, 87, 50, 0, -50, -87, -100, -87, -50, 0, 50, 87};
static const int8_t kSin12[12] = {0, 50, 87, 100, 87, 50, 0, -50, -87, -100, -87, -50};

static const uint8_t* glyphForMode(DisplayMode mode) {
  switch (mode) {
    case DisplayMode::Boot:
    case DisplayMode::Mining: return kGlyphMark;
    case DisplayMode::Connecting: return kGlyphWifi;
    case DisplayMode::Setup:
    case DisplayMode::Pairing: return kGlyphBle;
    case DisplayMode::Retry: return kGlyphRetry;
    case DisplayMode::Updating: return kGlyphDown;
    case DisplayMode::Idle:
    case DisplayMode::Error:
    default: return kGlyphAlert;
  }
}

static const char* displayWordForMode(const DerivedMode& m) {
  if (m.mode == DisplayMode::Pairing) return "SETTING UP";
  return m.word ? m.word : "";
}

static void drawTruncText(disp::Canvas& c, int16_t x, int16_t y, int16_t maxW, const char* s, uint8_t sz, uint16_t fg,
                          uint16_t bg) {
  if (!s || !s[0] || maxW < (int16_t)(6 * sz)) return;
  const int maxChars = maxW / (6 * sz);
  const int len = (int)strlen(s);
  if (len <= maxChars) {
    c.drawText(x, y, s, sz, fg, bg);
    return;
  }
  char tmp[48];
  int copyN = maxChars < (int)(sizeof(tmp) - 1) ? maxChars : (int)(sizeof(tmp) - 1);
  if (copyN < 1) return;
  memcpy(tmp, s, (size_t)copyN);
  tmp[copyN] = 0;
  c.drawText(x, y, tmp, sz, fg, bg);
}

}  // namespace

uint16_t DisplayRendererV2::toneColor(DisplayTone tone, const Pal& p) {
  switch (tone) {
    case DisplayTone::Teal: return p.accent;
    case DisplayTone::Amber: return p.warn;
    case DisplayTone::Red: return p.err;
    case DisplayTone::Blue: return p.blue;
    case DisplayTone::Neutral:
    default: return p.fg;
  }
}

void DisplayRendererV2::drawSignalBars(disp::Canvas& c, int16_t x, int16_t y, uint8_t bars, uint16_t onCol,
                                       uint16_t offCol) {
  for (uint8_t i = 0; i < 4; i++) {
    const int16_t bh = (int16_t)(2 + i * 2);
    const int16_t bx = (int16_t)(x + i * 4);
    const int16_t by = (int16_t)(y + (8 - bh));
    c.fillRect(bx, by, 3, bh, i < bars ? onCol : offCol);
  }
}

void DisplayRendererV2::drawHexCore(disp::Canvas& c, DisplayMode mode, DisplayTone tone, uint8_t progPct,
                                    uint32_t frame, int16_t cx, int16_t cy, int16_t radius, const Pal& p) {
  if (radius < 8) radius = 8;
  const uint16_t col = toneColor(tone, p);
  const uint16_t dimCol = c.mono() ? p.bg : p.muted2;
  const uint16_t innerFill = c.mono() ? p.bg : p.surface;

  // Outer segmented 12-dot ring (rotates for active modes; broken gaps for error/idle; progress arc for OTA/retry).
  const int16_t rOuter = radius;
  const int activeIdx = (int)(frame % 12u);
  const int progSegs = (mode == DisplayMode::Updating || mode == DisplayMode::Retry)
                           ? (int)((uint32_t)(progPct > 100 ? 100 : progPct) * 12u / 100u)
                           : 12;
  const int16_t segSz = radius >= 36 ? 4 : (radius >= 20 ? 3 : 2);
  for (int i = 0; i < 12; i++) {
    if ((mode == DisplayMode::Error || mode == DisplayMode::Idle) && (i % 3 == 1)) continue;
    const int16_t px = (int16_t)(cx + (rOuter * kCos12[i]) / 100 - segSz / 2);
    const int16_t py = (int16_t)(cy + (rOuter * kSin12[i]) / 100 - segSz / 2);
    uint16_t sc = col;
    if (mode == DisplayMode::Updating || mode == DisplayMode::Retry) {
      sc = (i < progSegs) ? col : dimCol;
    } else if (mode == DisplayMode::Connecting || mode == DisplayMode::Pairing) {
      const int dist = (i - activeIdx + 12) % 12;
      sc = (dist < 4) ? col : dimCol;
    } else if (mode == DisplayMode::Mining) {
      if (i == activeIdx) sc = p.fg;
      else if (i == ((activeIdx + 6) % 12) && !c.mono()) sc = p.err;  // brand red accent segment
      else sc = col;
    } else if (mode == DisplayMode::Error && ((frame / 2u) % 2u == 1u)) {
      sc = dimCol;
    }
    if (!c.mono() || sc != p.bg) c.fillRect(px, py, segSz, segSz, sc);
  }

  // Inner hexagon rendered via 5 bounded horizontal scanline bands (no drawLine needed).
  const int16_t hr = (int16_t)(radius * 58 / 100);
  const int16_t pulse = (mode == DisplayMode::Mining || mode == DisplayMode::Setup || mode == DisplayMode::Pairing)
                            ? (int16_t)((frame % 4u == 0u) ? 1 : 0)
                            : 0;
  const int16_t rHex = (int16_t)(hr + pulse);
  if (rHex >= 6) {
    // 5 bands approximating a flat-sided hex (top cap, upper slope, mid body, lower slope, bottom cap)
    const int16_t wMid = (int16_t)(rHex * 2);
    const int16_t wSlp = (int16_t)(rHex * 14 / 10);
    const int16_t wCap = (int16_t)(rHex * 8 / 10);
    const int16_t hMid = (int16_t)(rHex * 8 / 10);
    const int16_t hSlp = (int16_t)(rHex * 35 / 100);
    const int16_t hCap = (int16_t)(rHex * 25 / 100);
    // Outer tone border bands
    c.fillRect((int16_t)(cx - wCap / 2), (int16_t)(cy - hMid / 2 - hSlp - hCap), wCap, hCap, col);
    c.fillRect((int16_t)(cx - wSlp / 2), (int16_t)(cy - hMid / 2 - hSlp), wSlp, hSlp, col);
    c.fillRect((int16_t)(cx - wMid / 2), (int16_t)(cy - hMid / 2), wMid, hMid, col);
    c.fillRect((int16_t)(cx - wSlp / 2), (int16_t)(cy + hMid / 2), wSlp, hSlp, col);
    c.fillRect((int16_t)(cx - wCap / 2), (int16_t)(cy + hMid / 2 + hSlp), wCap, hCap, col);
    // Inner dark surface core (gives hollow hex rim look)
    if (rHex >= 10) {
      const int16_t iwMid = (int16_t)(wMid - 4);
      const int16_t iwSlp = (int16_t)(wSlp - 4);
      const int16_t ihMid = (int16_t)(hMid - 2);
      const int16_t ihSlp = (int16_t)(hSlp - 1);
      if (iwSlp > 4 && ihSlp > 0) {
        c.fillRect((int16_t)(cx - iwSlp / 2), (int16_t)(cy - ihMid / 2 - ihSlp), iwSlp, ihSlp, innerFill);
        c.fillRect((int16_t)(cx - iwSlp / 2), (int16_t)(cy + ihMid / 2), iwSlp, ihSlp, innerFill);
      }
      if (iwMid > 4 && ihMid > 0) {
        c.fillRect((int16_t)(cx - iwMid / 2), (int16_t)(cy - ihMid / 2), iwMid, ihMid, innerFill);
      }
    }
  }

  // Center 8x8 state glyph
  const uint16_t glyphCol = c.mono() ? p.fg : (mode == DisplayMode::Mining ? p.fg : col);
  c.drawBitmap1((int16_t)(cx - 4), (int16_t)(cy - 4), glyphForMode(mode), 8, 8, glyphCol);
}

void DisplayRendererV2::draw(disp::Canvas& c, const Ble0AStatus& st, uint32_t frame, int16_t x, int16_t y, int16_t w,
                             int16_t h, bool full) {
  const Pal p = palette(c.mono());
  const DerivedMode m = deriveMode(st);
  const DisplayTier tier = tierOf((uint16_t)(w > 0 ? w : 1), (uint16_t)(h > 0 ? h : 1));
  const DisplayOrient orient = orientOf((uint16_t)(w > 0 ? w : 1), (uint16_t)(h > 0 ? h : 1));
  const uint16_t tCol = toneColor(m.tone, p);

  c.fillRect(x, y, w, h, p.bg);

  uint8_t progPct = 0;
  if (m.mode == DisplayMode::Updating) {
    progPct = (uint8_t)(st.upd < 0 ? 0 : (st.upd > 100 ? 100 : st.upd));
  } else if (m.mode == DisplayMode::Retry && st.retry >= 0 && st.retryOf > 0) {
    progPct = (uint8_t)((uint32_t)st.retry * 100u / (uint32_t)st.retryOf);
  }

  // Compact widget mode (used inside TouchUI Status hero card)
  if (!full) {
    const int16_t rad = (int16_t)((w < h ? w : h) * 42 / 100);
    drawHexCore(c, m.mode, m.tone, progPct, frame, (int16_t)(x + w / 2), (int16_t)(y + h / 2), rad, p);
    return;
  }

  char buf[56];
  const bool showHead = (tier != DisplayTier::Micro);
  const bool showFoot = (tier >= DisplayTier::M);
  const bool showId = (tier >= DisplayTier::M);
  const int16_t pad = (tier == DisplayTier::Micro) ? 2 : (tier >= DisplayTier::L ? 10 : 6);
  const int16_t headH = showHead ? (tier >= DisplayTier::L ? 22 : 16) : 0;
  const int16_t footH = showFoot ? (tier >= DisplayTier::L ? 20 : 14) : 0;

  // ---- Header (hidden on Micro) ----
  if (showHead) {
    c.drawText((int16_t)(x + pad), (int16_t)(y + 3), "FRY", 1, p.fg, p.bg);
    if (showId && st.name[0]) {
      drawTruncText(c, (int16_t)(x + pad + 26), (int16_t)(y + 3), (int16_t)(w - pad * 2 - 52), st.name, 1, p.dim, p.bg);
    }
    const bool online = (st.s == 3) || (st.s == 4 && m.code >= 4 && m.code != 5);
    const uint8_t bars = online ? rssiBars(st.rssi, st.hasRssi) : 0;
    drawSignalBars(c, (int16_t)(x + w - pad - 16), (int16_t)(y + 3), bars, online ? tCol : p.dim,
                   c.mono() ? p.bg : p.muted2);
    c.fillRect((int16_t)(x + pad), (int16_t)(y + headH - 1), (int16_t)(w - pad * 2), 1, c.mono() ? p.fg : p.border);
  }

  // ---- Body layout: Landscape = core left + story right; Portrait/Square = core top + story bottom ----
  const int16_t bodyY = (int16_t)(y + headH + 2);
  const int16_t bodyH = (int16_t)(h - headH - footH - 4);
  int16_t coreCx, coreCy, coreRad;
  int16_t mainX, mainY, mainW, mainH;

  if (orient == DisplayOrient::Landscape) {
    int16_t coreW = (int16_t)(w * 42 / 100);
    if (coreW > bodyH) coreW = bodyH;
    if (coreW < 28) coreW = 28;
    coreCx = (int16_t)(x + pad + coreW / 2);
    coreCy = (int16_t)(bodyY + bodyH / 2);
    coreRad = (int16_t)(coreW * 42 / 100);
    mainX = (int16_t)(x + pad + coreW + pad);
    mainY = (int16_t)(bodyY + 2);
    mainW = (int16_t)(x + w - pad - mainX);
    mainH = (int16_t)(bodyH - 4);
  } else {
    const int16_t coreH = (int16_t)(bodyH * (tier == DisplayTier::Micro ? 44 : 42) / 100);
    coreCx = (int16_t)(x + w / 2);
    coreCy = (int16_t)(bodyY + coreH / 2);
    const int16_t minC = w < coreH ? w : coreH;
    coreRad = (int16_t)(minC * 40 / 100);
    mainX = (int16_t)(x + pad);
    mainY = (int16_t)(bodyY + coreH + 2);
    mainW = (int16_t)(w - pad * 2);
    mainH = (int16_t)(bodyH - coreH - 4);
  }

  drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);

  // ---- Main story panel ----
  const char* word = displayWordForMode(m);
  const uint8_t wordSz = (mainW >= 150 && mainH >= 70 && textWidth(word, 2) <= mainW) ? 2 : 1;
  const uint16_t wordCol = (m.tone == DisplayTone::Red && !c.mono()) ? p.errText : tCol;
  int16_t ty = mainY;
  drawTruncText(c, mainX, ty, mainW, word, wordSz, wordCol, p.bg);
  ty = (int16_t)(ty + 8 * wordSz + 4);

  // Mode-specific subtitle & telemetry
  switch (m.mode) {
    case DisplayMode::Boot:
      snprintf(buf, sizeof(buf), "v%s %s", st.fw[0] ? st.fw : "?", st.chip[0] ? st.chip : "");
      drawTruncText(c, mainX, ty, mainW, buf, 1, p.dim, p.bg);
      ty += 12;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "Starting relay...", 1, p.fg, p.bg);
      break;

    case DisplayMode::Setup:
      drawTruncText(c, mainX, ty, mainW, st.name[0] ? st.name : "Fry board", 1, p.fg, p.bg);
      ty += 12;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "Open Fry app -> Scan", 1, p.dim, p.bg);
      ty += 11;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "Key, Wi-Fi & wallet", 1, p.dim, p.bg);
      break;

    case DisplayMode::Pairing:
      drawTruncText(c, mainX, ty, mainW, "From the Fry app", 1, p.fg, p.bg);
      ty += 12;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "Keep phone close", 1, p.dim, p.bg);
      break;

    case DisplayMode::Connecting:
      snprintf(buf, sizeof(buf), "Joining %s", st.ssid[0] ? st.ssid : "Wi-Fi");
      drawTruncText(c, mainX, ty, mainW, buf, 1, p.fg, p.bg);
      ty += 12;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "2.4 GHz Wi-Fi", 1, p.dim, p.bg);
      break;

    case DisplayMode::Mining: {
      char upBuf[20];
      fmtUptimeV2(st.up, tier <= DisplayTier::S ? UptimeStyle::Compact : UptimeStyle::Full, upBuf, sizeof(upBuf));
      snprintf(buf, sizeof(buf), "Up %s", upBuf);
      drawTruncText(c, mainX, ty, mainW, buf, 1, p.fg, p.bg);
      ty += 12;
      if (ty + 8 <= mainY + mainH) {
        char clk[16];
        fmtClock(pocNextS(st.epochS), clk, sizeof(clk));
        snprintf(buf, sizeof(buf), "PoC %s #%u", clk, (unsigned)pocSlot(st.epochS));
        drawTruncText(c, mainX, ty, mainW, buf, 1, p.dim, p.bg);
        ty += 11;
      }
      if (ty + 8 <= mainY + mainH) {
        char bStr[16];
        fmtBytes(st.relayed, bStr, sizeof(bStr));
        if (st.p50 > 0) snprintf(buf, sizeof(buf), "%ums %s", (unsigned)st.p50, bStr);
        else snprintf(buf, sizeof(buf), "Relayed %s", bStr);
        drawTruncText(c, mainX, ty, mainW, buf, 1, p.dim, p.bg);
        ty += 12;
      }
      // Integration badges (dVPN / Olostep)
      if (ty + 12 <= mainY + mainH && tier >= DisplayTier::M) {
        const uint16_t vpnBg = (st.vpn > 0) ? (c.mono() ? p.fg : p.surface) : p.bg;
        const uint16_t vpnFg = (st.vpn > 0) ? (c.mono() ? p.bg : p.accent) : p.dim;
        c.fillRect(mainX, ty, 52, 11, vpnBg);
        c.drawText((int16_t)(mainX + 3), (int16_t)(ty + 2), "dVPN", 1, vpnFg, vpnBg);
        if (mainW >= 112) {
          const uint16_t oloBg = (st.olo > 0) ? (c.mono() ? p.fg : p.surface) : p.bg;
          const uint16_t oloFg = (st.olo > 0) ? (c.mono() ? p.bg : p.blue) : p.dim;
          c.fillRect((int16_t)(mainX + 56), ty, 54, 11, oloBg);
          c.drawText((int16_t)(mainX + 59), (int16_t)(ty + 2), "Olostep", 1, oloFg, oloBg);
        }
      }
      break;
    }

    case DisplayMode::Idle:
      drawTruncText(c, mainX, ty, mainW, "Relay offline", 1, p.fg, p.bg);
      ty += 12;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "Reconnecting relay", 1, p.dim, p.bg);
      break;

    case DisplayMode::Retry:
      drawTruncText(c, mainX, ty, mainW, tier == DisplayTier::Micro ? m.err->microTitle : m.err->title, 1, p.fg, p.bg);
      ty += 12;
      if (st.retry >= 0 && ty + 8 <= mainY + mainH) {
        char clk[16];
        fmtClock((uint32_t)st.retry, clk, sizeof(clk));
        snprintf(buf, sizeof(buf), "Next try %s", clk);
        drawTruncText(c, mainX, ty, mainW, buf, 1, p.warn, p.bg);
        ty += 11;
      }
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, m.err->shortHint, 1, p.dim, p.bg);
      break;

    case DisplayMode::Error:
      drawTruncText(c, mainX, ty, mainW, tier == DisplayTier::Micro ? m.err->microTitle : m.err->title, 1, p.fg, p.bg);
      ty += 12;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, m.err->shortHint, 1, p.dim, p.bg);
      ty += 11;
      if (ty + 8 <= mainY + mainH) {
        drawTruncText(c, mainX, ty, mainW, m.err->fix != FixTarget::None ? "Fix in Fry app" : "Use USB flasher", 1,
                      c.mono() ? p.fg : p.errText, p.bg);
      }
      break;

    case DisplayMode::Updating: {
      snprintf(buf, sizeof(buf), "%s %u%%", st.updTo[0] ? st.updTo : "OTA", (unsigned)progPct);
      drawTruncText(c, mainX, ty, mainW, buf, 1, p.fg, p.bg);
      ty += 12;
      if (ty + 10 <= mainY + mainH) {
        Rect pr = {mainX, ty, (int16_t)(mainW - 2), 9};
        drawProgress(c, pr, progPct, p);
        ty += 13;
      }
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "Keep it powered", 1, p.dim, p.bg);
      break;
    }
  }

  // ---- Footer (M / L / Xl panels) ----
  if (showFoot) {
    const int16_t fy = (int16_t)(y + h - footH);
    c.fillRect((int16_t)(x + pad), fy, (int16_t)(w - pad * 2), 1, c.mono() ? p.fg : p.border);
    snprintf(buf, sizeof(buf), "v%s %s", st.fw[0] ? st.fw : "?", st.chip[0] ? st.chip : "ESP32");
    drawTruncText(c, (int16_t)(x + pad), (int16_t)(fy + 4), (int16_t)(w / 2 - pad), buf, 1, p.dim, p.bg);
    const char* right = st.ip[0] ? st.ip : (st.s == 3 ? "" : "offline");
    const int16_t rw = textWidth(right, 1);
    c.drawText((int16_t)(x + w - pad - rw), (int16_t)(fy + 4), right, 1, p.dim, p.bg);
  }
}

}  // namespace ui
}  // namespace fry
