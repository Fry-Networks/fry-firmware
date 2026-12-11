#include "display_renderer_v2.h"

#include <stdio.h>
#include <string.h>
#if defined(FRY_HAS_SMOOTH_UI)
#include <math.h>
#endif

#include "qr_draw.h"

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
#if defined(FRY_HAS_SMOOTH_UI)
  if (c.hasSmooth()) {
    for (uint8_t i = 0; i < 4; i++) {
      const int16_t bh = (int16_t)(3 + i * 2);
      const int16_t bx = (int16_t)(x + i * 4);
      const int16_t by = (int16_t)(y + (9 - bh));
      c.fillRoundRect(bx, by, 3, bh, 1, i < bars ? onCol : offCol);
    }
    return;
  }
#endif
  for (uint8_t i = 0; i < 4; i++) {
    const int16_t bh = (int16_t)(2 + i * 2);
    const int16_t bx = (int16_t)(x + i * 4);
    const int16_t by = (int16_t)(y + (8 - bh));
    c.fillRect(bx, by, 3, bh, i < bars ? onCol : offCol);
  }
}

#if defined(FRY_HAS_SMOOTH_UI)
namespace {

static void drawSmoothModeIcon(disp::Canvas& c, DisplayMode mode, int16_t cx, int16_t cy, int16_t rHex, uint16_t col,
                               const Pal& p) {
  switch (mode) {
    case DisplayMode::Boot:
    case DisplayMode::Mining:
      c.drawLogoMark(cx, cy, rHex >= 18 ? 28 : 20, col, smooth_pal::kS1);
      break;
    case DisplayMode::Connecting:
      c.drawArc(cx, (int16_t)(cy + 5), 11, 9, -135.0f, -45.0f, col, smooth_pal::kS1);
      c.drawArc(cx, (int16_t)(cy + 5), 7, 5, -135.0f, -45.0f, col, smooth_pal::kS1);
      c.fillCircle(cx, (int16_t)(cy + 4), 2, col);
      break;
    case DisplayMode::Setup:
    case DisplayMode::Pairing: {
      // Crisp Bluetooth vector rune
      const int16_t h = (rHex >= 18) ? 9 : 6;
      const int16_t w = (rHex >= 18) ? 5 : 4;
      c.drawWideLine(cx, (int16_t)(cy - h), cx, (int16_t)(cy + h), 0.9f, col);
      c.drawWideLine(cx, (int16_t)(cy - h), (int16_t)(cx + w), (int16_t)(cy - h / 2), 0.9f, col);
      c.drawWideLine((int16_t)(cx + w), (int16_t)(cy - h / 2), (int16_t)(cx - w), (int16_t)(cy + h / 2), 0.9f, col);
      c.drawWideLine(cx, (int16_t)(cy + h), (int16_t)(cx + w), (int16_t)(cy + h / 2), 0.9f, col);
      c.drawWideLine((int16_t)(cx + w), (int16_t)(cy + h / 2), (int16_t)(cx - w), (int16_t)(cy - h / 2), 0.9f, col);
      break;
    }
    case DisplayMode::Retry:
      c.drawArc(cx, cy, 8, 6, -40.0f, 240.0f, col, smooth_pal::kS1);
      c.drawWideLine((int16_t)(cx + 5), (int16_t)(cy - 7), (int16_t)(cx + 8), (int16_t)(cy - 3), 0.9f, col);
      c.drawWideLine((int16_t)(cx + 3), (int16_t)(cy - 3), (int16_t)(cx + 8), (int16_t)(cy - 3), 0.9f, col);
      break;
    case DisplayMode::Updating:
      c.drawWideLine(cx, (int16_t)(cy - 7), cx, (int16_t)(cy + 3), 1.0f, col);
      c.drawWideLine((int16_t)(cx - 4), (int16_t)(cy - 1), cx, (int16_t)(cy + 4), 1.0f, col);
      c.drawWideLine((int16_t)(cx + 4), (int16_t)(cy - 1), cx, (int16_t)(cy + 4), 1.0f, col);
      c.drawWideLine((int16_t)(cx - 6), (int16_t)(cy + 7), (int16_t)(cx + 6), (int16_t)(cy + 7), 1.0f, col);
      break;
    case DisplayMode::Idle:
    case DisplayMode::Error:
    default:
      c.drawWideLine(cx, (int16_t)(cy - 7), cx, (int16_t)(cy + 1), 1.2f, p.errText);
      c.fillCircle(cx, (int16_t)(cy + 6), 2, p.errText);
      break;
  }
}

static void computeCoreLayout(const DerivedMode& m, DisplayTier tier, DisplayOrient orient, int16_t x, int16_t y,
                              int16_t w, int16_t h, bool full, int16_t* coreCx, int16_t* coreCy, int16_t* coreRad,
                              int16_t* mainX, int16_t* mainY, int16_t* mainW, int16_t* mainH, int16_t* padOut,
                              int16_t* headHOut, int16_t* footHOut) {
  if (!full) {
    *coreCx = (int16_t)(x + w / 2);
    *coreCy = (int16_t)(y + h / 2);
    *coreRad = (int16_t)((w < h ? w : h) * 44 / 100);
    *mainX = x;
    *mainY = y;
    *mainW = w;
    *mainH = h;
    *padOut = 4;
    *headHOut = 0;
    *footHOut = 0;
    return;
  }
  const bool showHead = (tier != DisplayTier::Micro);
  const bool showFoot = (tier >= DisplayTier::M || h >= 200);
  const int16_t pad = (tier == DisplayTier::Micro) ? 2 : (w >= 280 ? 8 : 6);
  const int16_t headH = showHead ? (w >= 280 ? 22 : 16) : 0;
  const int16_t footH = showFoot ? 18 : 0;
  const int16_t bodyY = (int16_t)(y + headH + 2);
  const int16_t bodyH = (int16_t)(h - headH - footH - 4);
  if (orient == DisplayOrient::Landscape) {
    const int pct = (m.mode == DisplayMode::Setup && w >= 240) ? 31 : ((m.mode == DisplayMode::Mining && w >= 240) ? 35 : 40);
    int16_t coreW = (int16_t)(w * pct / 100);
    if (coreW > bodyH) coreW = bodyH;
    if (coreW < 28) coreW = 28;
    *coreCx = (int16_t)(x + pad + coreW / 2);
    *coreCy = (int16_t)(bodyY + bodyH / 2);
    *coreRad = (int16_t)(coreW * 45 / 100);
    *mainX = (int16_t)(x + pad + coreW + pad);
    *mainY = (int16_t)(bodyY + 2);
    *mainW = (int16_t)(x + w - pad - *mainX);
    *mainH = (int16_t)(bodyH - 4);
  } else {
    const int16_t coreH = (int16_t)(bodyH * (tier == DisplayTier::Micro ? 44 : 38) / 100);
    *coreCx = (int16_t)(x + w / 2);
    *coreCy = (int16_t)(bodyY + coreH / 2);
    const int16_t minC = w < coreH ? w : coreH;
    *coreRad = (int16_t)(minC * 42 / 100);
    *mainX = (int16_t)(x + pad);
    *mainY = (int16_t)(bodyY + coreH + 2);
    *mainW = (int16_t)(w - pad * 2);
    *mainH = (int16_t)(bodyH - coreH - 4);
  }
  *padOut = pad;
  *headHOut = headH;
  *footHOut = footH;
}

static void computeHeaderTelemetryBox(int16_t x, int16_t y, int16_t w, int16_t pad, int16_t headH, int16_t* boxX,
                                      int16_t* boxY, int16_t* boxW, int16_t* boxH) {
  int16_t bw = (int16_t)(w / 3);
  if (bw > 84) bw = 84;
  const int16_t maxAvail = (int16_t)(w - pad * 2);
  if (bw < 20) bw = (maxAvail < 20) ? maxAvail : 20;
  if (bw > maxAvail) bw = maxAvail;
  if (bw < 0) bw = 0;
  int16_t bh = (int16_t)(headH - 2);
  if (bh < 0) bh = 0;
  if (bh > 128) bh = 128;
  *boxW = bw;
  *boxH = bh;
  *boxX = (int16_t)(x + w - pad - bw);
  *boxY = (int16_t)(y + 1);
}

static void drawSmoothHeaderTelemetry(disp::Canvas& c, const Ble0AStatus& st, const DerivedMode& m, uint16_t tCol,
                                      const Pal& p, int16_t x, int16_t y, int16_t w, int16_t pad, int16_t hdrBoxX) {
  char buf[24];
  const bool online = (st.s == 3) || (st.s == 4 && m.code >= 4 && m.code != 5);
  const bool showDbm = (w >= 240 && online && st.hasRssi && st.rssi != 0);
  int16_t rightUsed = 20;
  if (showDbm) {
    snprintf(buf, sizeof(buf), "%d dBm", (int)st.rssi);
    const int16_t dw = c.measureStyledText(buf, disp::FontRole::MonoSm);
    c.drawStyledText((int16_t)(x + w - pad), (int16_t)(y + 5), buf, disp::FontRole::MonoSm, p.dim, p.bg,
                     disp::TextAlign::Right);
    rightUsed = (int16_t)(dw + 24);
  }
  int16_t barsX = (int16_t)(x + w - pad - rightUsed + 2);
  if (barsX < hdrBoxX) barsX = hdrBoxX;
  const uint8_t bars = online ? rssiBars(st.rssi, st.hasRssi) : 0;
  DisplayRendererV2::drawSignalBars(c, barsX, (int16_t)(y + 6), bars, online ? tCol : p.dim, smooth_pal::kB1);
}

static int16_t clampTileDim(int16_t d) {
  if (d <= 0) return 128;
  return d > 128 ? 128 : d;
}

static void drawSmoothTextStrip(disp::Canvas& c, int16_t rx, int16_t ry, int16_t rw, int16_t rh, uint16_t bg,
                                const char* text, disp::FontRole role, uint16_t fg) {
  if (rw <= 0 || rh <= 0) return;
  const int16_t maxW = clampTileDim(c.maxRegionW());
  const int16_t maxH = clampTileDim(c.maxRegionH());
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

static void drawSmoothProgressStrip(disp::Canvas& c, const Rect& pr, uint8_t progPct, const Pal& p) {
  if (pr.w <= 0 || pr.h <= 0) return;
  const int16_t maxW = clampTileDim(c.maxRegionW());
  const int16_t maxH = clampTileDim(c.maxRegionH());
  const int16_t firstH = pr.h > maxH ? maxH : pr.h;
  const int16_t firstW = pr.w > maxW ? maxW : pr.w;
  if (c.beginRegion(pr.x, pr.y, firstW, firstH, p.bg)) {
    c.beginBatch();
    drawProgress(c, pr, progPct, p);
    c.endRegion();
    for (int16_t oy = 0; oy < pr.h; oy = (int16_t)(oy + maxH)) {
      const int16_t th = (int16_t)((pr.h - oy) > maxH ? maxH : (pr.h - oy));
      const int16_t ty = (int16_t)(pr.y + oy);
      for (int16_t ox = 0; ox < pr.w; ox = (int16_t)(ox + maxW)) {
        if (ox == 0 && oy == 0) continue;
        const int16_t tw = (int16_t)((pr.w - ox) > maxW ? maxW : (pr.w - ox));
        const int16_t tx = (int16_t)(pr.x + ox);
        if (c.beginRegion(tx, ty, tw, th, p.bg)) {
          drawProgress(c, pr, progPct, p);
          c.endRegion();
        } else {
          c.fillRect(tx, ty, tw, th, p.bg);
          c.setClip(tx, ty, tw, th);
          drawProgress(c, pr, progPct, p);
          c.clearClip();
        }
      }
    }
    c.endBatch();
    return;
  }
  c.beginBatch();
  c.fillRect(pr.x, pr.y, pr.w, pr.h, p.bg);
  drawProgress(c, pr, progPct, p);
  c.endBatch();
}

static void drawSmoothFooterContent(disp::Canvas& c, const Ble0AStatus& st, int16_t x, int16_t y, int16_t w, int16_t h,
                                    int16_t pad, int16_t footH, const Pal& p) {
  char buf[56];
  const int16_t fy = (int16_t)(y + h - footH);
  c.fillRect((int16_t)(x + pad), fy, (int16_t)(w - pad * 2), 1, smooth_pal::kB0);
  const bool otaExtra = (st.ota[0] != 0 && strcmp(st.ota, "valid") != 0);
  if (otaExtra) {
    snprintf(buf, sizeof(buf), "v%s %s - OTA %s", st.fw[0] ? st.fw : "?", st.chip[0] ? st.chip : "ESP32", st.ota);
  } else {
    snprintf(buf, sizeof(buf), "v%s %s", st.fw[0] ? st.fw : "?", st.chip[0] ? st.chip : "ESP32");
  }
  const char* right = st.ip[0] ? st.ip : (st.s == 3 ? "" : "offline");
  const int16_t rw = right[0] ? c.measureStyledText(right, disp::FontRole::MonoSm) : 0;
  const int16_t leftMaxW = (int16_t)(w - pad * 2 - rw - 8);
  drawTruncStyled(c, (int16_t)(x + pad), (int16_t)(fy + 4), leftMaxW, buf, disp::FontRole::MonoSm, p.dim, p.bg);
  if (rw > 0) {
    c.drawStyledText((int16_t)(x + w - pad), (int16_t)(fy + 4), right, disp::FontRole::MonoSm, p.dim, p.bg,
                     disp::TextAlign::Right);
  }
}

static void drawSmoothFooterRegion(disp::Canvas& c, const Ble0AStatus& st, int16_t x, int16_t y, int16_t w, int16_t h,
                                   int16_t pad, int16_t footH, const Pal& p) {
  if (footH <= 0 || w <= pad * 2) return;
  const int16_t fx = (int16_t)(x + pad);
  const int16_t fy = (int16_t)(y + h - footH);
  const int16_t fw = (int16_t)(w - pad * 2);
  const int16_t maxW = clampTileDim(c.maxRegionW());
  const int16_t maxH = clampTileDim(c.maxRegionH());
  const int16_t firstH = footH > maxH ? maxH : footH;
  const int16_t firstW = fw > maxW ? maxW : fw;
  if (c.beginRegion(fx, fy, firstW, firstH, p.bg)) {
    c.beginBatch();
    drawSmoothFooterContent(c, st, x, y, w, h, pad, footH, p);
    c.endRegion();
    for (int16_t oy = 0; oy < footH; oy = (int16_t)(oy + maxH)) {
      const int16_t th = (int16_t)((footH - oy) > maxH ? maxH : (footH - oy));
      const int16_t ty = (int16_t)(fy + oy);
      for (int16_t ox = 0; ox < fw; ox = (int16_t)(ox + maxW)) {
        if (ox == 0 && oy == 0) continue;
        const int16_t tw = (int16_t)((fw - ox) > maxW ? maxW : (fw - ox));
        const int16_t tx = (int16_t)(fx + ox);
        if (c.beginRegion(tx, ty, tw, th, p.bg)) {
          drawSmoothFooterContent(c, st, x, y, w, h, pad, footH, p);
          c.endRegion();
        } else {
          c.fillRect(tx, ty, tw, th, p.bg);
          c.setClip(tx, ty, tw, th);
          drawSmoothFooterContent(c, st, x, y, w, h, pad, footH, p);
          c.clearClip();
        }
      }
    }
    c.endBatch();
    return;
  }
  c.beginBatch();
  c.fillRect(fx, fy, fw, footH, p.bg);
  drawSmoothFooterContent(c, st, x, y, w, h, pad, footH, p);
  c.endBatch();
}

static void drawSmoothStoryContent(disp::Canvas& c, const Ble0AStatus& st, const DerivedMode& m, DisplayTier tier,
                                   uint16_t tCol, uint8_t progPct, int16_t w, int16_t mainX, int16_t mainY,
                                   int16_t mainW, int16_t mainH, const Pal& p) {
  char buf[56];
  const char* word = displayWordForMode(m);
  const disp::FontRole wordRole =
      (c.measureStyledText(word, disp::FontRole::BrandTitle) <= mainW) ? disp::FontRole::BrandTitle
                                                                       : disp::FontRole::HeadingMd;
  const uint16_t wordCol = (m.tone == DisplayTone::Red) ? p.errText : tCol;
  int16_t ty = mainY;
  drawTruncStyled(c, mainX, ty, mainW, word, wordRole, wordCol, p.bg);
  ty = (int16_t)(ty + c.styledFontHeight(wordRole) + 4);

  switch (m.mode) {
    case DisplayMode::Boot:
      snprintf(buf, sizeof(buf), "Fry miner v%s", st.fw[0] ? st.fw : "?");
      drawTruncStyled(c, mainX, ty, mainW, buf, disp::FontRole::MonoSm, p.dim, p.bg);
      ty += 16;
      if (ty + 14 <= mainY + mainH)
        drawTruncStyled(c, mainX, ty, mainW, "Starting the relay...", disp::FontRole::BodySm, p.fg, p.bg);
      break;

    case DisplayMode::Setup:
      drawTruncStyled(c, mainX, ty, mainW, st.name[0] ? st.name : "Fry board", disp::FontRole::MonoMd, p.fg, p.bg);
      ty += 16;
      if (w >= 240 && mainW >= 150 && mainY + mainH - ty >= 74) {
        const int16_t availH = (int16_t)(mainY + mainH - ty);
        int16_t qSz = availH < 84 ? availH : 84;
        if (qSz > mainW / 2 - 2) qSz = (int16_t)(mainW / 2 - 2);
        if (qSz < 68) qSz = 68;
        const int16_t qx = (int16_t)(mainX + mainW - qSz);
        const int16_t stepW = (int16_t)(qx - mainX - 6);
        c.fillRoundRect((int16_t)(qx - 2), (int16_t)(ty - 2), (int16_t)(qSz + 4), (int16_t)(qSz + 4), 4, 0xF79E);
        drawQrGuideCached(c, qx, ty, qSz, qSz);
        drawTruncStyled(c, mainX, ty, stepW, "1 Scan Fry app", disp::FontRole::BodyBold, p.fg, p.bg);
        drawTruncStyled(c, (int16_t)(mainX + 8), (int16_t)(ty + 13), (int16_t)(stepW - 8), "and setup guide",
                        disp::FontRole::BodySm, p.dim, p.bg);
        drawTruncStyled(c, mainX, (int16_t)(ty + 29), stepW, "2 Tap Scan", disp::FontRole::BodyBold, p.fg, p.bg);
        drawTruncStyled(c, (int16_t)(mainX + 8), (int16_t)(ty + 42), (int16_t)(stepW - 8),
                        st.name[0] ? st.name : "this board", disp::FontRole::MonoSm, p.blue, p.bg);
        drawTruncStyled(c, mainX, (int16_t)(ty + 57), stepW, "3 Key, Wi-Fi", disp::FontRole::BodyBold, p.fg, p.bg);
        drawTruncStyled(c, (int16_t)(mainX + 8), (int16_t)(ty + 70), (int16_t)(stepW - 8), "& wallet",
                        disp::FontRole::BodySm, p.dim, p.bg);
      } else {
        drawTruncStyled(c, mainX, ty, mainW, "1 Open Fry app", disp::FontRole::BodySm, p.dim, p.bg);
        ty += 14;
        drawTruncStyled(c, mainX, ty, mainW, "2 Tap Scan", disp::FontRole::BodySm, p.dim, p.bg);
        ty += 14;
        drawTruncStyled(c, mainX, ty, mainW, "3 Key, Wi-Fi, wallet", disp::FontRole::BodySm, p.dim, p.bg);
      }
      break;

    case DisplayMode::Pairing:
      drawTruncStyled(c, mainX, ty, mainW, "Receiving from Fry app", disp::FontRole::BodyBold, p.fg, p.bg);
      ty += 18;
      drawTruncStyled(c, mainX, ty, mainW, "Keep your phone close", disp::FontRole::BodySm, p.dim, p.bg);
      ty += 16;
      drawTruncStyled(c, mainX, ty, mainW, "Wi-Fi joins next", disp::FontRole::BodySm, p.dim, p.bg);
      break;

    case DisplayMode::Connecting:
      snprintf(buf, sizeof(buf), "Joining %s", st.ssid[0] ? st.ssid : "Wi-Fi");
      drawTruncStyled(c, mainX, ty, mainW, buf, disp::FontRole::BodyBold, p.fg, p.bg);
      ty += 18;
      drawTruncStyled(c, mainX, ty, mainW, "2.4 GHz Wi-Fi network", disp::FontRole::BodySm, p.dim, p.bg);
      ty += 16;
      drawTruncStyled(c, mainX, ty, mainW, "Registers with Fry next", disp::FontRole::BodySm, p.dim, p.bg);
      break;

    case DisplayMode::Mining: {
      char upBuf[20];
      fmtUptimeV2(st.up, tier <= DisplayTier::S ? UptimeStyle::Compact : UptimeStyle::Full, upBuf, sizeof(upBuf));
      snprintf(buf, sizeof(buf), "Up %s", upBuf);
      drawTruncStyled(c, mainX, ty, mainW, buf, disp::FontRole::BodyBold, p.fg, p.bg);
      ty += 16;

      char clk[16];
      fmtClock(pocNextS(st.epochS), clk, sizeof(clk));
      char hbStr[16];
      fmtAgo(st.hb, hbStr, sizeof(hbStr));
      char* agoPos = strstr(hbStr, " ago");
      if (agoPos) *agoPos = 0;

      if (tier >= DisplayTier::S && mainW >= 120 && mainY + mainH - ty >= 82) {
        const int16_t gap = 5;
        const int16_t cw = (int16_t)((mainW - gap) / 2);
        const int16_t ch = (mainY + mainH - ty >= 104) ? 35 : 31;
        const char* labels[4] = {"NEXT POC", "CHECK-IN", "SIGNAL", "RELAY"};
        char vals[4][24];
        snprintf(vals[0], sizeof(vals[0]), "%s #%u", clk, (unsigned)pocSlot(st.epochS));
        snprintf(vals[1], sizeof(vals[1]), "%s", hbStr);
        if (st.hasRssi) snprintf(vals[2], sizeof(vals[2]), "%d dBm", (int)st.rssi);
        else snprintf(vals[2], sizeof(vals[2]), "n/a");
        if (st.vpn > 0 && st.p50 > 0) snprintf(vals[3], sizeof(vals[3]), "%ums p50", (unsigned)st.p50);
        else if (st.vpn > 0) snprintf(vals[3], sizeof(vals[3]), "Online");
        else if (st.olo > 0) snprintf(vals[3], sizeof(vals[3]), "Olostep");
        else snprintf(vals[3], sizeof(vals[3]), "Off");

        for (int i = 0; i < 4; i++) {
          const int16_t cx0 = (int16_t)(mainX + (i % 2) * (cw + gap));
          const int16_t cy0 = (int16_t)(ty + (i / 2) * (ch + gap));
          drawCard(c, cx0, cy0, cw, ch, smooth_pal::kS1, smooth_pal::kB0, 5);
          drawTruncStyled(c, (int16_t)(cx0 + 5), (int16_t)(cy0 + 3), (int16_t)(cw - 10), labels[i],
                          disp::FontRole::MonoSm, p.dim, smooth_pal::kS1);
          drawTruncStyled(c, (int16_t)(cx0 + 5), (int16_t)(cy0 + (ch >= 34 ? 16 : 14)), (int16_t)(cw - 10), vals[i],
                          disp::FontRole::MonoMd, p.fg, smooth_pal::kS1);
        }
        ty = (int16_t)(ty + 2 * (ch + gap) + 2);

        if (ty + 18 <= mainY + mainH) {
          const int16_t chipW = (int16_t)((mainW - gap) / 2);
          const int16_t chipH = (mainY + mainH - ty >= 22) ? 20 : 18;
          drawPill(c, mainX, ty, chipW, chipH, "Fry dVPN", st.vpn > 0, p.accent, p);
          drawPill(c, (int16_t)(mainX + chipW + gap), ty, chipW, chipH, "Olostep", st.olo > 0, p.accent, p);
        }
      } else {
        snprintf(buf, sizeof(buf), "PoC %s #%u", clk, (unsigned)pocSlot(st.epochS));
        drawTruncStyled(c, mainX, ty, mainW, buf, disp::FontRole::MonoSm, p.dim, p.bg);
        ty += 14;
        snprintf(buf, sizeof(buf), "Check-in %s", hbStr);
        drawTruncStyled(c, mainX, ty, mainW, buf, disp::FontRole::MonoSm, p.dim, p.bg);
      }
      break;
    }

    case DisplayMode::Idle: {
      drawTruncStyled(c, mainX, ty, mainW, "Relay offline", disp::FontRole::HeadingMd, p.fg, p.bg);
      ty += 18;
      drawTruncStyled(c, mainX, ty, mainW, "Reconnecting relay...", disp::FontRole::BodySm, p.dim, p.bg);
      ty += 16;
      char hbStr[16];
      fmtAgo(st.hb, hbStr, sizeof(hbStr));
      snprintf(buf, sizeof(buf), "Check-in: %s", hbStr);
      drawTruncStyled(c, mainX, ty, mainW, buf, disp::FontRole::MonoSm, p.dim, p.bg);
      ty += 22;
      if (tier >= DisplayTier::S && mainW >= 120 && ty + 18 <= mainY + mainH) {
        const int16_t gap = 5;
        const int16_t chipW = (int16_t)((mainW - gap) / 2);
        const int16_t chipH = (mainY + mainH - ty >= 22) ? 20 : 18;
        drawPill(c, mainX, ty, chipW, chipH, "Fry dVPN", false, p.accent, p);
        drawPill(c, (int16_t)(mainX + chipW + gap), ty, chipW, chipH, "Olostep", false, p.accent, p);
      }
      break;
    }

    case DisplayMode::Retry:
      drawTruncStyled(c, mainX, ty, mainW, m.err->title, disp::FontRole::HeadingMd, p.fg, p.bg);
      ty += 18;
      if (st.retry >= 0) {
        char clk[16];
        fmtClock((uint32_t)st.retry, clk, sizeof(clk));
        snprintf(buf, sizeof(buf), "Next try in %s", clk);
        drawTruncStyled(c, mainX, ty, mainW, buf, disp::FontRole::MonoMd, p.warn, p.bg);
        ty += 18;
      }
      drawTruncStyled(c, mainX, ty, mainW, m.err->shortHint, disp::FontRole::BodySm, p.dim, p.bg);
      break;

    case DisplayMode::Error:
      drawTruncStyled(c, mainX, ty, mainW, m.err->title, disp::FontRole::HeadingMd, p.fg, p.bg);
      ty += 18;
      drawTruncStyled(c, mainX, ty, mainW, m.err->shortHint, disp::FontRole::BodySm, p.dim, p.bg);
      ty += 18;
      if (m.err->fix != FixTarget::None) {
        drawTruncStyled(c, mainX, ty, mainW, "Fix it in the Fry app", disp::FontRole::BodyBold, p.errText, p.bg);
        ty += 18;
        if (st.name[0] && ty + 20 <= mainY + mainH) {
          drawCard(c, mainX, ty, mainW, 20, smooth_pal::kS1, smooth_pal::kB1, 4);
          drawTruncStyled(c, (int16_t)(mainX + 6), (int16_t)(ty + 4), (int16_t)(mainW - 12), st.name,
                          disp::FontRole::MonoSm, p.fg, smooth_pal::kS1);
        }
      } else {
        drawTruncStyled(c, mainX, ty, mainW, "Use the web flasher", disp::FontRole::BodyBold, p.errText, p.bg);
        ty += 16;
        drawTruncStyled(c, mainX, ty, mainW, "over USB", disp::FontRole::BodySm, p.dim, p.bg);
      }
      break;

    case DisplayMode::Updating: {
      snprintf(buf, sizeof(buf), "Firmware %s (%u%%)", st.updTo[0] ? st.updTo : "update", (unsigned)progPct);
      drawTruncStyled(c, mainX, ty, mainW, buf, disp::FontRole::BodyBold, p.fg, p.bg);
      ty += 18;
      if (ty + 12 <= mainY + mainH) {
        Rect pr = {mainX, ty, (int16_t)(mainW - 2), 10};
        drawProgress(c, pr, progPct, p);
        ty += 18;
      }
      drawTruncStyled(c, mainX, ty, mainW, "Keep the miner powered", disp::FontRole::BodySm, p.dim, p.bg);
      ty += 16;
      drawTruncStyled(c, mainX, ty, mainW, "Restarts when done", disp::FontRole::BodySm, p.dim, p.bg);
      break;
    }
  }
}

}  // namespace
#endif

void DisplayRendererV2::drawHexCore(disp::Canvas& c, DisplayMode mode, DisplayTone tone, uint8_t progPct,
                                    uint32_t frame, int16_t cx, int16_t cy, int16_t radius, const Pal& p) {
  if (radius < 8) radius = 8;
  const uint16_t col = toneColor(tone, p);
  const uint16_t dimCol = c.mono() ? p.bg : p.muted2;
  const uint16_t innerFill = c.mono() ? p.bg : p.surface;
  const bool broken = (mode == DisplayMode::Error || mode == DisplayMode::Idle);

#if defined(FRY_HAS_SMOOTH_UI)
  if (c.hasSmooth()) {
    constexpr float kDegToRad = 3.14159265f / 180.0f;
    static const int16_t kSpokeDeg[6] = {-84, -24, 32, 92, 148, 212};
    const int16_t rNode = (int16_t)(radius * 95 / 100);
    const int16_t rOuter = (int16_t)(radius * 80 / 100);
    const int16_t rMid = (int16_t)(radius * 64 / 100);
    const int16_t rHex = (int16_t)(radius * 46 / 100);
    const int16_t rSpokeIn = (int16_t)(rHex + 3);
    const uint16_t accentCol = (mode == DisplayMode::Mining) ? p.primary : col;

    // 1. 6 anti-aliased radial spokes + edge nodes + animated relay packets
    if (radius >= 20) {
      for (int k = 0; k < 6; k++) {
        const float rad = (float)kSpokeDeg[k] * kDegToRad;
        const float ca = cosf(rad), sa = sinf(rad);
        const uint16_t sCol = broken ? smooth_pal::kB2 : ((k % 2 == 0) ? col : accentCol);
        const int16_t nx = (int16_t)(cx + lroundf(ca * (float)rNode));
        const int16_t ny = (int16_t)(cy + lroundf(sa * (float)rNode));
        const int16_t ix = (int16_t)(cx + lroundf(ca * (float)rSpokeIn));
        const int16_t iy = (int16_t)(cy + lroundf(sa * (float)rSpokeIn));
        if (broken) {
          const int16_t mid1x = (int16_t)(ix + (nx - ix) * 28 / 100);
          const int16_t mid1y = (int16_t)(iy + (ny - iy) * 28 / 100);
          const int16_t mid2x = (int16_t)(ix + (nx - ix) * 72 / 100);
          const int16_t mid2y = (int16_t)(iy + (ny - iy) * 72 / 100);
          c.drawWideLine(ix, iy, mid1x, mid1y, 0.7f, sCol);
          c.drawWideLine(mid2x, mid2y, nx, ny, 0.7f, sCol);
        } else {
          c.drawWideLine(ix, iy, nx, ny, 0.75f, sCol);
        }
        c.fillCircle(nx, ny, radius >= 36 ? 2 : 1, sCol);
      }
      if (!broken && mode != DisplayMode::Setup && mode != DisplayMode::Boot) {
        const int k0 = (int)((frame / 6u) % 6u);
        const int k1 = (k0 + 3) % 6;
        const float t0 = (float)(frame % 6u) / 6.0f;
        const float t1 = 1.0f - t0;
        const int ks[2] = {k0, k1};
        const float ts[2] = {t0, t1};
        for (int i = 0; i < 2; i++) {
          const float rad = (float)kSpokeDeg[ks[i]] * kDegToRad;
          const float rPos = (float)rSpokeIn + (float)(rNode - rSpokeIn) * (0.12f + 0.76f * ts[i]);
          const int16_t px = (int16_t)(cx + lroundf(cosf(rad) * rPos));
          const int16_t py = (int16_t)(cy + lroundf(sinf(rad) * rPos));
          c.fillCircle(px, py, 2, p.fg);
        }
      }
    }

    // 2. Subtle middle track ring
    if (rMid >= 12) {
      c.drawArc(cx, cy, rMid, (int16_t)(rMid - 1), 0.0f, 360.0f, smooth_pal::kB1, p.bg);
    }

    // 3. Outer segmented / chasing / progress ring
    const int16_t ringW = (radius >= 36) ? 3 : 2;
    if (mode == DisplayMode::Updating || mode == DisplayMode::Retry) {
      c.drawArc(cx, cy, rOuter, (int16_t)(rOuter - ringW), 0.0f, 360.0f, smooth_pal::kS3, p.bg);
      const float sweep = 360.0f * (float)(progPct > 100 ? 100 : progPct) / 100.0f;
      if (sweep >= 4.0f) {
        c.drawArc(cx, cy, rOuter, (int16_t)(rOuter - ringW), -90.0f, -90.0f + sweep, col, p.bg);
      }
    } else if (mode == DisplayMode::Connecting || mode == DisplayMode::Pairing) {
      c.drawArc(cx, cy, rOuter, (int16_t)(rOuter - ringW), 0.0f, 360.0f, smooth_pal::kB0, p.bg);
      const float a0 = (float)((frame * 24u) % 360u) - 90.0f;
      c.drawArc(cx, cy, rOuter, (int16_t)(rOuter - ringW), a0, a0 + 82.0f, col, p.bg);
      c.drawArc(cx, cy, rMid, (int16_t)(rMid - 1), -a0 + 180.0f, -a0 + 235.0f, col, p.bg);
    } else {
      const int activeIdx = (int)(frame % 12u);
      const float rotOff = (mode == DisplayMode::Mining) ? (float)((frame * 3u) % 360u) : 0.0f;
      for (int i = 0; i < 12; i++) {
        if (broken && (i % 3 == 1)) continue;
        const float aStart = rotOff + (float)i * 30.0f + 4.0f;
        const float aEnd = aStart + 20.0f;
        uint16_t sc = col;
        if (mode == DisplayMode::Mining) {
          if (i == activeIdx) sc = p.fg;
          else if (i == ((activeIdx + 6) % 12)) sc = p.primary;
          else sc = col;
        } else if (mode == DisplayMode::Error && ((frame / 3u) % 2u == 1u)) {
          sc = smooth_pal::kB2;
        } else if (mode == DisplayMode::Setup) {
          sc = (i % 2 == 0) ? col : smooth_pal::kB1;
        }
        c.drawArc(cx, cy, rOuter, (int16_t)(rOuter - ringW), aStart, aEnd, sc, p.bg);
      }
    }

    // 4. Smooth anti-aliased hexagonal core (pointy-top matching FryCore HTML)
    int16_t vx[6], vy[6];
    for (int i = 0; i < 6; i++) {
      const float rad = (-90.0f + (float)i * 60.0f) * kDegToRad;
      vx[i] = (int16_t)(cx + lroundf(cosf(rad) * (float)rHex));
      vy[i] = (int16_t)(cy + lroundf(sinf(rad) * (float)rHex));
    }
    for (int i = 0; i < 6; i++) {
      const int j = (i + 1) % 6;
      c.fillTriangle(cx, cy, vx[i], vy[i], vx[j], vy[j], smooth_pal::kS1);
    }
    for (int i = 0; i < 6; i++) {
      const int j = (i + 1) % 6;
      c.drawWideLine(vx[i], vy[i], vx[j], vy[j], 1.25f, col);
    }

    // 5. Center Fry logo mark or smooth vector icon
    drawSmoothModeIcon(c, mode, cx, cy, rHex, col, p);
    return;
  }
#endif

  // 6 integer-table radial spokes + 6 edge-node dots + 2 animated packet dots (D4).
  if (radius >= 16) {
    const int16_t rNode = radius;
    const int16_t rIn = (int16_t)(radius * 62 / 100);
    const int16_t nodeSz = radius >= 36 ? 4 : 3;
    const int16_t dotSz = radius >= 36 ? 3 : 2;
    for (int k = 0; k < 6; k++) {
      const int idx = k * 2;
      const int16_t cosV = kCos12[idx];
      const int16_t sinV = kSin12[idx];
      const uint16_t sCol = broken ? dimCol : ((k % 2 == 0) ? col : (c.mono() ? p.fg : p.primary));
      if (!c.mono() || sCol != p.bg) {
        if (idx == 0) {
          if (broken) {
            c.fillRect((int16_t)(cx + rIn), (int16_t)(cy - 1), (int16_t)((rNode - rIn) / 3), 2, sCol);
          } else {
            c.fillRect((int16_t)(cx + rIn), (int16_t)(cy - 1), (int16_t)(rNode - rIn), 2, sCol);
          }
        } else if (idx == 6) {
          if (broken) {
            const int16_t stub = (int16_t)((rNode - rIn) / 3);
            c.fillRect((int16_t)(cx - rIn - stub), (int16_t)(cy - 1), stub, 2, sCol);
          } else {
            c.fillRect((int16_t)(cx - rNode), (int16_t)(cy - 1), (int16_t)(rNode - rIn), 2, sCol);
          }
        } else {
          // 3 stepped segments along diagonal spoke (middle omitted on broken/severed state)
          static const int8_t kFrac[3] = {20, 55, 85};
          for (int s = 0; s < 3; s++) {
            if (broken && s == 1) continue;
            const int16_t rPos = (int16_t)(rIn + ((rNode - rIn) * kFrac[s]) / 100);
            const int16_t sx = (int16_t)(cx + (rPos * cosV) / 100 - dotSz / 2);
            const int16_t sy = (int16_t)(cy + (rPos * sinV) / 100 - dotSz / 2);
            c.fillRect(sx, sy, dotSz, dotSz, sCol);
          }
        }
        // Edge-node dot
        const int16_t nx = (int16_t)(cx + (rNode * cosV) / 100 - nodeSz / 2);
        const int16_t ny = (int16_t)(cy + (rNode * sinV) / 100 - nodeSz / 2);
        c.fillRect(nx, ny, nodeSz, nodeSz, sCol);
      }
    }
    // 2 animated packet dots moving along opposite spokes on active modes
    if (!broken && mode != DisplayMode::Setup) {
      const int k0 = (int)((frame / 4u) % 6u);
      const int k1 = (k0 + 3) % 6;
      const int pct0 = (int)((frame % 4u) * 25u + 15u);
      const int pct1 = 100 - pct0;
      const int spokeKs[2] = {k0, k1};
      const int spokePcts[2] = {pct0, pct1};
      for (int pIdx = 0; pIdx < 2; pIdx++) {
        const int idx = spokeKs[pIdx] * 2;
        const int16_t rPos = (int16_t)(rIn + ((rNode - rIn) * spokePcts[pIdx]) / 100);
        const int16_t px = (int16_t)(cx + (rPos * kCos12[idx]) / 100 - dotSz / 2);
        const int16_t py = (int16_t)(cy + (rPos * kSin12[idx]) / 100 - dotSz / 2);
        c.fillRect(px, py, dotSz, dotSz, p.fg);
      }
    }
  }

  // Outer segmented 12-dot ring (rotates for active modes; broken gaps for error/idle; progress arc for OTA/retry).
  const int16_t rOuter = (radius >= 16) ? (int16_t)(radius * 82 / 100) : radius;
  const int activeIdx = (int)(frame % 12u);
  const int progSegs = (mode == DisplayMode::Updating || mode == DisplayMode::Retry)
                           ? (int)((uint32_t)(progPct > 100 ? 100 : progPct) * 12u / 100u)
                           : 12;
  const int16_t segSz = radius >= 36 ? 4 : (radius >= 20 ? 3 : 2);
  for (int i = 0; i < 12; i++) {
    if (broken && (i % 3 == 1)) continue;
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
  const int16_t hr = (int16_t)(radius * 54 / 100);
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

  uint8_t progPct = 0;
  if (m.mode == DisplayMode::Updating) {
    progPct = (uint8_t)(st.upd < 0 ? 0 : (st.upd > 100 ? 100 : st.upd));
  } else if (m.mode == DisplayMode::Retry && st.retry >= 0 && st.retryOf > 0) {
    progPct = (uint8_t)((uint32_t)st.retry * 100u / (uint32_t)st.retryOf);
  }

#if defined(FRY_HAS_SMOOTH_UI)
  if (c.hasSmooth()) {
    c.beginBatch();
    c.fillRect(x, y, w, h, p.bg);

    int16_t coreCx, coreCy, coreRad, mainX, mainY, mainW, mainH, pad, headH, footH;
    computeCoreLayout(m, tier, orient, x, y, w, h, full, &coreCx, &coreCy, &coreRad, &mainX, &mainY, &mainW, &mainH,
                      &pad, &headH, &footH);

    if (!full) {
      drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);
      c.endBatch();
      return;
    }

    const bool showHead = (headH > 0);
    const bool showFoot = (footH > 0);
    const bool showId = (tier >= DisplayTier::M || w >= 240);

    // ---- Smooth Header ----
    if (showHead) {
      int16_t hdrBoxX = 0, hdrBoxY = 0, hdrBoxW = 0, hdrBoxH = 0;
      computeHeaderTelemetryBox(x, y, w, pad, headH, &hdrBoxX, &hdrBoxY, &hdrBoxW, &hdrBoxH);
      c.drawLogoMark((int16_t)(x + pad + 10), (int16_t)(y + headH / 2 - 1), 20, p.primary, p.bg);
      c.drawStyledText((int16_t)(x + pad + 24), (int16_t)(y + 4), "FRY", disp::FontRole::HeadingMd, p.fg, p.bg);
      drawSmoothHeaderTelemetry(c, st, m, tCol, p, x, y, w, pad, hdrBoxX);
      if (showId && st.name[0]) {
        const int16_t idX = (int16_t)(x + pad + 54);
        const int16_t idMaxW = (int16_t)(hdrBoxX - 4 - idX);
        if (idMaxW > 4) {
          drawTruncStyled(c, idX, (int16_t)(y + 5), idMaxW, st.name, disp::FontRole::MonoSm, p.dim, p.bg);
        }
      }
      c.fillRect((int16_t)(x + pad), (int16_t)(y + headH - 1), (int16_t)(w - pad * 2), 1, smooth_pal::kB0);
    }

    // ---- Smooth Hex Core ----
    drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);

    // ---- Smooth Main Story Panel ----
    drawSmoothStoryContent(c, st, m, tier, tCol, progPct, w, mainX, mainY, mainW, mainH, p);

    // ---- Smooth Footer ----
    if (showFoot) {
      drawSmoothFooterContent(c, st, x, y, w, h, pad, footH, p);
    }
    c.endBatch();
    return;
  }
#endif

  c.fillRect(x, y, w, h, p.bg);

  // Compact widget mode (used inside TouchUI Status hero card)
  if (!full) {
    const int16_t rad = (int16_t)((w < h ? w : h) * 42 / 100);
    drawHexCore(c, m.mode, m.tone, progPct, frame, (int16_t)(x + w / 2), (int16_t)(y + h / 2), rad, p);
    return;
  }

  char buf[56];
  const bool showHead = (tier != DisplayTier::Micro);
  const bool showFoot = (tier >= DisplayTier::M);
  const bool showId = (tier >= DisplayTier::M || w >= 240);
  const int16_t pad = (tier == DisplayTier::Micro) ? 2 : (tier >= DisplayTier::L ? 10 : 6);
  const int16_t headH = showHead ? (tier >= DisplayTier::L ? 22 : 16) : 0;
  const int16_t footH = showFoot ? (tier >= DisplayTier::L ? 20 : 14) : 0;

  // ---- Header (hidden on Micro) ----
  if (showHead) {
    // D3: Fry red brand mark before FRY + numeric dBm beside signal bars when w >= 240 && st.rssi != 0
    c.fillRect((int16_t)(x + pad), (int16_t)(y + 3), 6, 7, c.mono() ? p.fg : p.primary);
    c.drawText((int16_t)(x + pad + 9), (int16_t)(y + 3), "FRY", 1, p.fg, p.bg);
    const bool online = (st.s == 3) || (st.s == 4 && m.code >= 4 && m.code != 5);
    const bool showDbm = (w >= 240 && online && st.hasRssi && st.rssi != 0);
    int16_t rightUsed = 20;
    if (showDbm) {
      snprintf(buf, sizeof(buf), "%d dBm", (int)st.rssi);
      const int16_t dw = textWidth(buf, 1);
      c.drawText((int16_t)(x + w - pad - dw), (int16_t)(y + 3), buf, 1, p.dim, p.bg);
      rightUsed = (int16_t)(dw + 22);
    }
    const uint8_t bars = online ? rssiBars(st.rssi, st.hasRssi) : 0;
    drawSignalBars(c, (int16_t)(x + w - pad - rightUsed + 2), (int16_t)(y + 3), bars, online ? tCol : p.dim,
                   c.mono() ? p.bg : p.muted2);
    if (showId && st.name[0]) {
      const int16_t idX = (int16_t)(x + pad + 33);
      const int16_t idMaxW = (int16_t)(w - pad * 2 - 35 - rightUsed);
      drawTruncText(c, idX, (int16_t)(y + 3), idMaxW, st.name, 1, p.dim, p.bg);
    }
    c.fillRect((int16_t)(x + pad), (int16_t)(y + headH - 1), (int16_t)(w - pad * 2), 1, c.mono() ? p.fg : p.border);
  }

  // ---- Body layout: Landscape = core left + story right; Portrait/Square = core top + story bottom ----
  const int16_t bodyY = (int16_t)(y + headH + 2);
  const int16_t bodyH = (int16_t)(h - headH - footH - 4);
  int16_t coreCx, coreCy, coreRad;
  int16_t mainX, mainY, mainW, mainH;

  if (orient == DisplayOrient::Landscape) {
    const int pct = (m.mode == DisplayMode::Setup && w >= 240) ? 30 : ((m.mode == DisplayMode::Mining && w >= 240) ? 36 : 42);
    int16_t coreW = (int16_t)(w * pct / 100);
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
    const int16_t coreH = (int16_t)(bodyH * (tier == DisplayTier::Micro ? 44 : 38) / 100);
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
      snprintf(buf, sizeof(buf), "Fry miner v%s", st.fw[0] ? st.fw : "?");
      drawTruncText(c, mainX, ty, mainW, buf, 1, p.dim, p.bg);
      ty += 12;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "Starting the relay", 1, p.fg, p.bg);
      break;

    case DisplayMode::Setup:
      drawTruncText(c, mainX, ty, mainW, st.name[0] ? st.name : "Fry board", 1, p.fg, p.bg);
      ty += 12;
      // D1: Setup QR (2 Canvas ops via drawQrBitmap) + 3 numbered steps when w >= 240
      if (w >= 240 && mainW >= 150 && mainY + mainH - ty >= 72) {
        const int16_t availH = (int16_t)(mainY + mainH - ty);
        int16_t qSz = availH < 88 ? availH : 88;
        if (qSz > mainW / 2) qSz = (int16_t)(mainW / 2);
        if (qSz < 70) qSz = 70;
        const int16_t qx = (int16_t)(mainX + mainW - qSz);
        const int16_t stepW = (int16_t)(qx - mainX - 4);
        drawQrGuideCached(c, qx, ty, qSz, qSz);
        drawTruncText(c, mainX, ty, stepW, "1 Scan for Fry app", 1, p.fg, p.bg);
        drawTruncText(c, mainX, (int16_t)(ty + 10), stepW, "  and guide", 1, p.dim, p.bg);
        drawTruncText(c, mainX, (int16_t)(ty + 24), stepW, "2 In app tap Scan", 1, p.fg, p.bg);
        snprintf(buf, sizeof(buf), "  %s", st.name[0] ? st.name : "this board");
        drawTruncText(c, mainX, (int16_t)(ty + 34), stepW, buf, 1, p.dim, p.bg);
        drawTruncText(c, mainX, (int16_t)(ty + 48), stepW, "3 Key, Wi-Fi and", 1, p.fg, p.bg);
        drawTruncText(c, mainX, (int16_t)(ty + 58), stepW, "  wallet", 1, p.dim, p.bg);
      } else {
        if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "1 Open Fry app", 1, p.dim, p.bg);
        ty += 11;
        if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "2 Tap Scan", 1, p.dim, p.bg);
        ty += 11;
        if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "3 Key, Wi-Fi, wallet", 1, p.dim, p.bg);
      }
      break;

    case DisplayMode::Pairing:
      drawTruncText(c, mainX, ty, mainW, "From the Fry app", 1, p.fg, p.bg);
      ty += 12;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "Keep the phone close", 1, p.dim, p.bg);
      ty += 11;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "Wi-Fi joins next", 1, p.dim, p.bg);
      break;

    case DisplayMode::Connecting:
      snprintf(buf, sizeof(buf), "Joining %s", st.ssid[0] ? st.ssid : "Wi-Fi");
      drawTruncText(c, mainX, ty, mainW, buf, 1, p.fg, p.bg);
      ty += 12;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "2.4 GHz Wi-Fi", 1, p.dim, p.bg);
      ty += 11;
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "Registers next", 1, p.dim, p.bg);
      break;

    case DisplayMode::Mining: {
      char upBuf[20];
      fmtUptimeV2(st.up, tier <= DisplayTier::S ? UptimeStyle::Compact : UptimeStyle::Full, upBuf, sizeof(upBuf));
      snprintf(buf, sizeof(buf), "Up %s", upBuf);
      drawTruncText(c, mainX, ty, mainW, buf, 1, p.fg, p.bg);
      ty += 12;

      char clk[16];
      fmtClock(pocNextS(st.epochS), clk, sizeof(clk));
      char hbStr[16];
      fmtAgo(st.hb, hbStr, sizeof(hbStr));
      // Strip trailing " ago" for compact stat card display
      char* agoPos = strstr(hbStr, " ago");
      if (agoPos) *agoPos = 0;

      // D2: 2x2 bordered stat cards (Next PoC, Check-in, Signal, Relay) + teal chips on S+ panels when layout fits
      if (tier >= DisplayTier::S && mainW >= 120 && mainY + mainH - ty >= 74) {
        const int16_t gap = 4;
        const int16_t cw = (int16_t)((mainW - gap) / 2);
        const int16_t ch = 26;
        const char* labels[4] = {"Next PoC", "Check-in", "Signal", "Relay"};
        char vals[4][24];
        snprintf(vals[0], sizeof(vals[0]), "%s #%u", clk, (unsigned)pocSlot(st.epochS));
        snprintf(vals[1], sizeof(vals[1]), "%s", hbStr);
        if (st.hasRssi) snprintf(vals[2], sizeof(vals[2]), "%d dBm", (int)st.rssi);
        else snprintf(vals[2], sizeof(vals[2]), "n/a");
        if (st.vpn > 0 && st.p50 > 0) snprintf(vals[3], sizeof(vals[3]), "%ums p50", (unsigned)st.p50);
        else if (st.vpn > 0) snprintf(vals[3], sizeof(vals[3]), "on");
        else if (st.olo > 0) snprintf(vals[3], sizeof(vals[3]), "Olostep");
        else snprintf(vals[3], sizeof(vals[3]), "off");

        const uint16_t cardBg = c.mono() ? p.bg : p.surface;
        const uint16_t cardBd = c.mono() ? p.fg : p.border;
        for (int i = 0; i < 4; i++) {
          const int16_t cx0 = (int16_t)(mainX + (i % 2) * (cw + gap));
          const int16_t cy0 = (int16_t)(ty + (i / 2) * (ch + gap));
          // Border + surface fill in 2 ops instead of 5
          c.fillRect(cx0, cy0, cw, ch, cardBd);
          c.fillRect((int16_t)(cx0 + 1), (int16_t)(cy0 + 1), (int16_t)(cw - 2), (int16_t)(ch - 2), cardBg);
          drawTruncText(c, (int16_t)(cx0 + 4), (int16_t)(cy0 + 3), (int16_t)(cw - 8), labels[i], 1, p.dim, cardBg);
          drawTruncText(c, (int16_t)(cx0 + 4), (int16_t)(cy0 + 14), (int16_t)(cw - 8), vals[i], 1, p.fg, cardBg);
        }
        ty = (int16_t)(ty + 2 * (ch + gap) + 2);

        // Integration chips: BOTH active Fry dVPN and Olostep render with teal p.accent (0x0633)
        if (ty + 14 <= mainY + mainH) {
          const int16_t chipW = (int16_t)((mainW - gap) / 2);
          const bool onFlags[2] = {st.vpn > 0, st.olo > 0};
          const char* chipNames[2] = {"Fry dVPN", "Olostep"};
          for (int k = 0; k < 2; k++) {
            const int16_t chX = (int16_t)(mainX + k * (chipW + gap));
            const bool on = onFlags[k];
            const uint16_t bdCol = on ? p.accent : (c.mono() ? p.fg : p.border);
            const uint16_t bgCol = on ? (c.mono() ? p.fg : p.surface) : p.bg;
            const uint16_t fgCol = on ? (c.mono() ? p.bg : p.accent) : p.dim;
            c.fillRect(chX, ty, chipW, 13, bdCol);
            c.fillRect((int16_t)(chX + 1), (int16_t)(ty + 1), (int16_t)(chipW - 2), 11, bgCol);
            c.fillRect((int16_t)(chX + 4), (int16_t)(ty + 5), 3, 3, fgCol);
            drawTruncText(c, (int16_t)(chX + 10), (int16_t)(ty + 3), (int16_t)(chipW - 12), chipNames[k], 1, fgCol, bgCol);
          }
        }
      } else {
        if (ty + 8 <= mainY + mainH) {
          snprintf(buf, sizeof(buf), "PoC %s #%u", clk, (unsigned)pocSlot(st.epochS));
          drawTruncText(c, mainX, ty, mainW, buf, 1, p.dim, p.bg);
          ty += 11;
        }
        if (ty + 8 <= mainY + mainH) {
          snprintf(buf, sizeof(buf), "Check-in %s", hbStr);
          drawTruncText(c, mainX, ty, mainW, buf, 1, p.dim, p.bg);
          ty += 11;
        }
        if (ty + 8 <= mainY + mainH) {
          char bStr[16];
          fmtBytes(st.relayed, bStr, sizeof(bStr));
          if (st.p50 > 0) snprintf(buf, sizeof(buf), "%ums %s", (unsigned)st.p50, bStr);
          else snprintf(buf, sizeof(buf), "Relayed %s", bStr);
          drawTruncText(c, mainX, ty, mainW, buf, 1, p.dim, p.bg);
        }
      }
      break;
    }

    case DisplayMode::Idle: {
      drawTruncText(c, mainX, ty, mainW, "Relay offline", 1, p.fg, p.bg);
      ty += 12;
      if (ty + 8 <= mainY + mainH) {
        drawTruncText(c, mainX, ty, mainW, "Reconnecting relay", 1, p.dim, p.bg);
        ty += 11;
      }
      if (ty + 8 <= mainY + mainH) {
        char hbStr[16];
        fmtAgo(st.hb, hbStr, sizeof(hbStr));
        snprintf(buf, sizeof(buf), "Check-in: %s", hbStr);
        drawTruncText(c, mainX, ty, mainW, buf, 1, p.dim, p.bg);
        ty += 12;
      }
      if (tier >= DisplayTier::S && mainW >= 120 && ty + 14 <= mainY + mainH) {
        const int16_t gap = 4;
        const int16_t chipW = (int16_t)((mainW - gap) / 2);
        const char* chipNames[2] = {"Fry dVPN", "Olostep"};
        const uint16_t bdCol = c.mono() ? p.fg : p.border;
        for (int k = 0; k < 2; k++) {
          const int16_t chX = (int16_t)(mainX + k * (chipW + gap));
          c.fillRect(chX, ty, chipW, 13, bdCol);
          c.fillRect((int16_t)(chX + 1), (int16_t)(ty + 1), (int16_t)(chipW - 2), 11, p.bg);
          c.fillRect((int16_t)(chX + 4), (int16_t)(ty + 5), 3, 3, p.dim);
          drawTruncText(c, (int16_t)(chX + 10), (int16_t)(ty + 3), (int16_t)(chipW - 12), chipNames[k], 1, p.dim, p.bg);
        }
      }
      break;
    }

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
      if (ty + 8 <= mainY + mainH) {
        drawTruncText(c, mainX, ty, mainW, m.err->shortHint, 1, p.dim, p.bg);
        ty += 12;
      }
      if (ty + 8 <= mainY + mainH) {
        if (m.err->fix != FixTarget::None) {
          drawTruncText(c, mainX, ty, mainW, "Fix it in the Fry app", 1, c.mono() ? p.fg : p.errText, p.bg);
          ty += 11;
          if (st.name[0] && ty + 8 <= mainY + mainH) {
            drawTruncText(c, mainX, ty, mainW, st.name, 1, p.fg, p.bg);
          }
        } else {
          drawTruncText(c, mainX, ty, mainW, "Use the web flasher", 1, c.mono() ? p.fg : p.errText, p.bg);
          ty += 11;
          if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "over USB", 1, p.dim, p.bg);
        }
      }
      break;

    case DisplayMode::Updating: {
      snprintf(buf, sizeof(buf), "Firmware %s %u%%", st.updTo[0] ? st.updTo : "update", (unsigned)progPct);
      drawTruncText(c, mainX, ty, mainW, buf, 1, p.fg, p.bg);
      ty += 12;
      if (ty + 10 <= mainY + mainH) {
        Rect pr = {mainX, ty, (int16_t)(mainW - 2), 9};
        drawProgress(c, pr, progPct, p);
        ty += 13;
      }
      if (ty + 8 <= mainY + mainH) {
        drawTruncText(c, mainX, ty, mainW, "Keep it powered", 1, p.dim, p.bg);
        ty += 11;
      }
      if (ty + 8 <= mainY + mainH) drawTruncText(c, mainX, ty, mainW, "Restarts when done", 1, p.dim, p.bg);
      break;
    }
  }

  // ---- Footer (M / L / Xl panels) ----
  if (showFoot) {
    const int16_t fy = (int16_t)(y + h - footH);
    c.fillRect((int16_t)(x + pad), fy, (int16_t)(w - pad * 2), 1, c.mono() ? p.fg : p.border);
    // D5: Append OTA suffix when st.ota is non-empty and != "valid"
    const bool otaExtra = (st.ota[0] != 0 && strcmp(st.ota, "valid") != 0);
    if (otaExtra) {
      snprintf(buf, sizeof(buf), "v%s %s - OTA %s", st.fw[0] ? st.fw : "?", st.chip[0] ? st.chip : "ESP32", st.ota);
    } else {
      snprintf(buf, sizeof(buf), "v%s %s", st.fw[0] ? st.fw : "?", st.chip[0] ? st.chip : "ESP32");
    }
    const char* right = st.ip[0] ? st.ip : (st.s == 3 ? "" : "offline");
    const int16_t rw = textWidth(right, 1);
    const int16_t leftMaxW = (int16_t)(w - pad * 2 - rw - 6);
    drawTruncText(c, (int16_t)(x + pad), (int16_t)(fy + 4), leftMaxW, buf, 1, p.dim, p.bg);
    if (rw > 0) c.drawText((int16_t)(x + w - pad - rw), (int16_t)(fy + 4), right, 1, p.dim, p.bg);
  }
}

#if defined(FRY_HAS_SMOOTH_UI)
void DisplayRendererV2::drawCoreRegion(disp::Canvas& c, const Ble0AStatus& st, uint32_t frame, int16_t x, int16_t y,
                                       int16_t w, int16_t h, bool full) {
  if (!c.hasSmooth()) {
    draw(c, st, frame, x, y, w, h, full);
    return;
  }
  const Pal p = palette(c.mono());
  const DerivedMode m = deriveMode(st);
  const DisplayTier tier = tierOf((uint16_t)(w > 0 ? w : 1), (uint16_t)(h > 0 ? h : 1));
  const DisplayOrient orient = orientOf((uint16_t)(w > 0 ? w : 1), (uint16_t)(h > 0 ? h : 1));
  uint8_t progPct = 0;
  if (m.mode == DisplayMode::Updating) {
    progPct = (uint8_t)(st.upd < 0 ? 0 : (st.upd > 100 ? 100 : st.upd));
  } else if (m.mode == DisplayMode::Retry && st.retry >= 0 && st.retryOf > 0) {
    progPct = (uint8_t)((uint32_t)st.retry * 100u / (uint32_t)st.retryOf);
  }
  int16_t coreCx, coreCy, coreRad, mainX, mainY, mainW, mainH, pad, headH, footH;
  computeCoreLayout(m, tier, orient, x, y, w, h, full, &coreCx, &coreCy, &coreRad, &mainX, &mainY, &mainW, &mainH, &pad,
                    &headH, &footH);
  const int16_t clearR = (int16_t)(coreRad + 4);
  int16_t bx = (int16_t)(coreCx - clearR);
  int16_t by = (int16_t)(coreCy - clearR);
  int16_t bw = (int16_t)(clearR * 2 + 1);
  int16_t bh = (int16_t)(clearR * 2 + 1);
  if (bx < x) { bw -= (x - bx); bx = x; }
  if (by < y + headH) { bh -= (y + headH - by); by = (int16_t)(y + headH); }
  if (bx + bw > x + w) bw = (int16_t)(x + w - bx);
  if (by + bh > y + h - footH) bh = (int16_t)(y + h - footH - by);

  if (bw <= 0 || bh <= 0) return;
  const int16_t maxW = clampTileDim(c.maxRegionW());
  const int16_t maxH = clampTileDim(c.maxRegionH());
  if (bw <= maxW && bh <= maxH) {
    const bool buffered = c.beginRegion(bx, by, bw, bh, p.bg);
    if (!buffered) {
      c.beginBatch();
      c.fillRect(bx, by, bw, bh, p.bg);
    }
    drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);
    if (buffered) {
      c.endRegion();
    } else {
      c.endBatch();
    }
    return;
  }

  // Oversized core box (e.g. Saver / !full 219x219 > 128x128, or Tier 2b 128x64 strip sprite):
  // tile cleanly into <=maxW x maxH sprite passes wrapped in one SPI transaction batch.
  const int16_t firstW = bw > maxW ? maxW : bw;
  const int16_t firstH = bh > maxH ? maxH : bh;
  if (c.beginRegion(bx, by, firstW, firstH, p.bg)) {
    c.beginBatch();
    drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);
    c.endRegion();
    for (int16_t oy = 0; oy < bh; oy = (int16_t)(oy + maxH)) {
      const int16_t th = (int16_t)((bh - oy) > maxH ? maxH : (bh - oy));
      for (int16_t ox = 0; ox < bw; ox = (int16_t)(ox + maxW)) {
        if (ox == 0 && oy == 0) continue;  // tile (0,0) already drawn above
        const int16_t tw = (int16_t)((bw - ox) > maxW ? maxW : (bw - ox));
        const int16_t tx = (int16_t)(bx + ox);
        const int16_t ty = (int16_t)(by + oy);
        if (c.beginRegion(tx, ty, tw, th, p.bg)) {
          drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);
          c.endRegion();
        } else {
          c.fillRect(tx, ty, tw, th, p.bg);
          c.setClip(tx, ty, tw, th);
          drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);
          c.clearClip();
        }
      }
    }
    c.endBatch();
    return;
  }

  // Tier 3 direct fallback when spriteReady_ == false (low boot heap): single batched wipe + draw.
  c.beginBatch();
  c.fillRect(bx, by, bw, bh, p.bg);
  drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);
  c.endBatch();
}

void DisplayRendererV2::drawTelemetryRegion(disp::Canvas& c, const Ble0AStatus& st, uint32_t frame, int16_t x,
                                            int16_t y, int16_t w, int16_t h, bool full) {
  (void)frame;
  if (!c.hasSmooth()) {
    draw(c, st, frame, x, y, w, h, full);
    return;
  }
  if (!full) return;

  const Pal p = palette(c.mono());
  const DerivedMode m = deriveMode(st);
  const DisplayTier tier = tierOf((uint16_t)(w > 0 ? w : 1), (uint16_t)(h > 0 ? h : 1));
  const DisplayOrient orient = orientOf((uint16_t)(w > 0 ? w : 1), (uint16_t)(h > 0 ? h : 1));
  const uint16_t tCol = toneColor(m.tone, p);

  uint8_t progPct = 0;
  if (m.mode == DisplayMode::Updating) {
    progPct = (uint8_t)(st.upd < 0 ? 0 : (st.upd > 100 ? 100 : st.upd));
  } else if (m.mode == DisplayMode::Retry && st.retry >= 0 && st.retryOf > 0) {
    progPct = (uint8_t)((uint32_t)st.retry * 100u / (uint32_t)st.retryOf);
  }

  int16_t coreCx, coreCy, coreRad, mainX, mainY, mainW, mainH, pad, headH, footH;
  computeCoreLayout(m, tier, orient, x, y, w, h, true, &coreCx, &coreCy, &coreRad, &mainX, &mainY, &mainW, &mainH,
                    &pad, &headH, &footH);

  // 1. Header RSSI/bars fixed telemetry box (<= maxW x maxH)
  const int16_t maxW = clampTileDim(c.maxRegionW());
  const int16_t maxH = clampTileDim(c.maxRegionH());
  if (headH > 0) {
    int16_t hdrBoxX = 0, hdrBoxY = 0, hdrBoxW = 0, hdrBoxH = 0;
    computeHeaderTelemetryBox(x, y, w, pad, headH, &hdrBoxX, &hdrBoxY, &hdrBoxW, &hdrBoxH);
    if (hdrBoxW > 0 && hdrBoxH > 0) {
      const bool buf = (hdrBoxW <= maxW && hdrBoxH <= maxH) && c.beginRegion(hdrBoxX, hdrBoxY, hdrBoxW, hdrBoxH, p.bg);
      if (!buf) {
        c.beginBatch();
        c.fillRect(hdrBoxX, hdrBoxY, hdrBoxW, hdrBoxH, p.bg);
      }
      drawSmoothHeaderTelemetry(c, st, m, tCol, p, x, y, w, pad, hdrBoxX);
      if (buf) c.endRegion();
      else c.endBatch();
    }
  }

  const char* word = displayWordForMode(m);
  const disp::FontRole wordRole =
      (c.measureStyledText(word, disp::FontRole::BrandTitle) <= mainW) ? disp::FontRole::BrandTitle
                                                                       : disp::FontRole::HeadingMd;
  int16_t ty = (int16_t)(mainY + c.styledFontHeight(wordRole) + 4);
  char buf[56];

  switch (m.mode) {
    case DisplayMode::Mining: {
      char upBuf[20];
      fmtUptimeV2(st.up, tier <= DisplayTier::S ? UptimeStyle::Compact : UptimeStyle::Full, upBuf, sizeof(upBuf));
      snprintf(buf, sizeof(buf), "Up %s", upBuf);
      drawSmoothTextStrip(c, mainX, ty, mainW, 16, p.bg, buf, disp::FontRole::BodyBold, p.fg);
      ty += 16;

      char clk[16];
      fmtClock(pocNextS(st.epochS), clk, sizeof(clk));
      char hbStr[16];
      fmtAgo(st.hb, hbStr, sizeof(hbStr));
      char* agoPos = strstr(hbStr, " ago");
      if (agoPos) *agoPos = 0;

      if (tier >= DisplayTier::S && mainW >= 120 && mainY + mainH - ty >= 82) {
        const int16_t gap = 5;
        const int16_t cw = (int16_t)((mainW - gap) / 2);
        const int16_t ch = (mainY + mainH - ty >= 104) ? 35 : 31;
        const char* labels[4] = {"NEXT POC", "CHECK-IN", "SIGNAL", "RELAY"};
        char vals[4][24];
        snprintf(vals[0], sizeof(vals[0]), "%s #%u", clk, (unsigned)pocSlot(st.epochS));
        snprintf(vals[1], sizeof(vals[1]), "%s", hbStr);
        if (st.hasRssi) snprintf(vals[2], sizeof(vals[2]), "%d dBm", (int)st.rssi);
        else snprintf(vals[2], sizeof(vals[2]), "n/a");
        if (st.vpn > 0 && st.p50 > 0) snprintf(vals[3], sizeof(vals[3]), "%ums p50", (unsigned)st.p50);
        else if (st.vpn > 0) snprintf(vals[3], sizeof(vals[3]), "Online");
        else if (st.olo > 0) snprintf(vals[3], sizeof(vals[3]), "Olostep");
        else snprintf(vals[3], sizeof(vals[3]), "Off");

        for (int i = 0; i < 4; i++) {
          const int16_t cx0 = (int16_t)(mainX + (i % 2) * (cw + gap));
          const int16_t cy0 = (int16_t)(ty + (i / 2) * (ch + gap));
          const bool buffered = (cw <= maxW && ch <= maxH) && c.beginRegion(cx0, cy0, cw, ch, p.bg);
          if (!buffered) {
            c.beginBatch();
            c.fillRect(cx0, cy0, cw, ch, p.bg);
          }
          drawCard(c, cx0, cy0, cw, ch, smooth_pal::kS1, smooth_pal::kB0, 5);
          drawTruncStyled(c, (int16_t)(cx0 + 5), (int16_t)(cy0 + 3), (int16_t)(cw - 10), labels[i],
                          disp::FontRole::MonoSm, p.dim, smooth_pal::kS1);
          drawTruncStyled(c, (int16_t)(cx0 + 5), (int16_t)(cy0 + (ch >= 34 ? 16 : 14)), (int16_t)(cw - 10), vals[i],
                          disp::FontRole::MonoMd, p.fg, smooth_pal::kS1);
          if (buffered) c.endRegion();
          else c.endBatch();
        }
        ty = (int16_t)(ty + 2 * (ch + gap) + 2);
        if (ty + 18 <= mainY + mainH) {
          const int16_t chipW = (int16_t)((mainW - gap) / 2);
          const int16_t chipH = (mainY + mainH - ty >= 22) ? 20 : 18;
          const int16_t chipXs[2] = {mainX, (int16_t)(mainX + chipW + gap)};
          const char* chipLbls[2] = {"Fry dVPN", "Olostep"};
          const bool chipOn[2] = {st.vpn > 0, st.olo > 0};
          for (int k = 0; k < 2; k++) {
            const bool buffered = (chipW <= maxW && chipH <= maxH) && c.beginRegion(chipXs[k], ty, chipW, chipH, p.bg);
            if (!buffered) {
              c.beginBatch();
              c.fillRect(chipXs[k], ty, chipW, chipH, p.bg);
            }
            drawPill(c, chipXs[k], ty, chipW, chipH, chipLbls[k], chipOn[k], p.accent, p);
            if (buffered) c.endRegion();
            else c.endBatch();
          }
        }
      } else {
        snprintf(buf, sizeof(buf), "PoC %s #%u", clk, (unsigned)pocSlot(st.epochS));
        drawSmoothTextStrip(c, mainX, ty, mainW, 14, p.bg, buf, disp::FontRole::MonoSm, p.dim);
        ty += 14;
        snprintf(buf, sizeof(buf), "Check-in %s", hbStr);
        drawSmoothTextStrip(c, mainX, ty, mainW, 14, p.bg, buf, disp::FontRole::MonoSm, p.dim);
      }
      break;
    }

    case DisplayMode::Updating: {
      snprintf(buf, sizeof(buf), "Firmware %s (%u%%)", st.updTo[0] ? st.updTo : "update", (unsigned)progPct);
      drawSmoothTextStrip(c, mainX, ty, mainW, 18, p.bg, buf, disp::FontRole::BodyBold, p.fg);
      ty += 18;
      if (ty + 12 <= mainY + mainH) {
        Rect pr = {mainX, ty, (int16_t)(mainW - 2), 10};
        drawSmoothProgressStrip(c, pr, progPct, p);
      }
      break;
    }

    case DisplayMode::Retry: {
      ty += 18;
      if (st.retry >= 0) {
        char clk[16];
        fmtClock((uint32_t)st.retry, clk, sizeof(clk));
        snprintf(buf, sizeof(buf), "Next try in %s", clk);
        drawSmoothTextStrip(c, mainX, ty, mainW, 18, p.bg, buf, disp::FontRole::MonoMd, p.warn);
      }
      break;
    }

    case DisplayMode::Idle: {
      ty += 34;
      char hbStr[16];
      fmtAgo(st.hb, hbStr, sizeof(hbStr));
      snprintf(buf, sizeof(buf), "Check-in: %s", hbStr);
      drawSmoothTextStrip(c, mainX, ty, mainW, 16, p.bg, buf, disp::FontRole::MonoSm, p.dim);
      break;
    }

    default:
      break;
  }

  // Footer strip (IP / OTA state updates cleanly without full-screen clear)
  if (footH > 0) {
    drawSmoothFooterRegion(c, st, x, y, w, h, pad, footH, p);
  }
}

void DisplayRendererV2::drawStoryRegion(disp::Canvas& c, const Ble0AStatus& st, uint32_t frame, int16_t x, int16_t y,
                                        int16_t w, int16_t h, bool full) {
  if (!c.hasSmooth()) {
    draw(c, st, frame, x, y, w, h, full);
    return;
  }
  if (!full) return;

  const Pal p = palette(c.mono());
  const DerivedMode m = deriveMode(st);
  const DisplayTier tier = tierOf((uint16_t)(w > 0 ? w : 1), (uint16_t)(h > 0 ? h : 1));
  const DisplayOrient orient = orientOf((uint16_t)(w > 0 ? w : 1), (uint16_t)(h > 0 ? h : 1));
  const uint16_t tCol = toneColor(m.tone, p);

  uint8_t progPct = 0;
  if (m.mode == DisplayMode::Updating) {
    progPct = (uint8_t)(st.upd < 0 ? 0 : (st.upd > 100 ? 100 : st.upd));
  } else if (m.mode == DisplayMode::Retry && st.retry >= 0 && st.retryOf > 0) {
    progPct = (uint8_t)((uint32_t)st.retry * 100u / (uint32_t)st.retryOf);
  }

  int16_t coreCx, coreCy, coreRad, mainX, mainY, mainW, mainH, pad, headH, footH;
  computeCoreLayout(m, tier, orient, x, y, w, h, true, &coreCx, &coreCy, &coreRad, &mainX, &mainY, &mainW, &mainH,
                    &pad, &headH, &footH);

  const int16_t maxW = clampTileDim(c.maxRegionW());
  const int16_t maxH = clampTileDim(c.maxRegionH());

  // 1. Header identity strip (st.name) + header telemetry box
  if (headH > 0) {
    int16_t hdrBoxX = 0, hdrBoxY = 0, hdrBoxW = 0, hdrBoxH = 0;
    computeHeaderTelemetryBox(x, y, w, pad, headH, &hdrBoxX, &hdrBoxY, &hdrBoxW, &hdrBoxH);
    const bool showId = (tier >= DisplayTier::M || w >= 240);
    const int16_t idX = (int16_t)(x + pad + 54);
    const int16_t idStripW = (int16_t)(hdrBoxX - idX);
    const int16_t idStripH = (int16_t)(headH - 2);
    if (showId && idStripW > 0 && idStripH > 0) {
      const int16_t idMaxW = (int16_t)(hdrBoxX - 4 - idX);
      const int16_t idY = (int16_t)(y + 1);
      const int16_t firstW = idStripW > maxW ? maxW : idStripW;
      const int16_t firstH = idStripH > maxH ? maxH : idStripH;
      if (c.beginRegion(idX, idY, firstW, firstH, p.bg)) {
        c.beginBatch();
        if (st.name[0] && idMaxW > 4) {
          drawTruncStyled(c, idX, (int16_t)(y + 5), idMaxW, st.name, disp::FontRole::MonoSm, p.dim, p.bg);
        }
        c.endRegion();
        for (int16_t oy = 0; oy < idStripH; oy = (int16_t)(oy + maxH)) {
          const int16_t th = (int16_t)((idStripH - oy) > maxH ? maxH : (idStripH - oy));
          const int16_t ty = (int16_t)(idY + oy);
          for (int16_t ox = 0; ox < idStripW; ox = (int16_t)(ox + maxW)) {
            if (ox == 0 && oy == 0) continue;
            const int16_t tw = (int16_t)((idStripW - ox) > maxW ? maxW : (idStripW - ox));
            const int16_t tx = (int16_t)(idX + ox);
            if (c.beginRegion(tx, ty, tw, th, p.bg)) {
              if (st.name[0] && idMaxW > 4) {
                drawTruncStyled(c, idX, (int16_t)(y + 5), idMaxW, st.name, disp::FontRole::MonoSm, p.dim, p.bg);
              }
              c.endRegion();
            } else {
              c.fillRect(tx, ty, tw, th, p.bg);
              if (st.name[0] && idMaxW > 4) {
                c.setClip(tx, ty, tw, th);
                drawTruncStyled(c, idX, (int16_t)(y + 5), idMaxW, st.name, disp::FontRole::MonoSm, p.dim, p.bg);
                c.clearClip();
              }
            }
          }
        }
        c.endBatch();
      } else {
        c.beginBatch();
        c.fillRect(idX, idY, idStripW, idStripH, p.bg);
        if (st.name[0] && idMaxW > 4) {
          drawTruncStyled(c, idX, (int16_t)(y + 5), idMaxW, st.name, disp::FontRole::MonoSm, p.dim, p.bg);
        }
        c.endBatch();
      }
    }
    if (hdrBoxW > 0 && hdrBoxH > 0) {
      const bool buf = (hdrBoxW <= maxW && hdrBoxH <= maxH) && c.beginRegion(hdrBoxX, hdrBoxY, hdrBoxW, hdrBoxH, p.bg);
      if (!buf) {
        c.beginBatch();
        c.fillRect(hdrBoxX, hdrBoxY, hdrBoxW, hdrBoxH, p.bg);
      }
      drawSmoothHeaderTelemetry(c, st, m, tCol, p, x, y, w, pad, hdrBoxX);
      if (buf) c.endRegion();
      else c.endBatch();
    }
  }

  // 2. Full body band [x, y + headH, w, h - headH - footH] tiled in <=maxW x maxH buffered sprite passes.
  // Repaints BOTH hex core and story panel across the full width so mode transitions with different
  // coreW ratios (Setup 31% / Mining 35% / Idle|Retry|Error|Connecting 40%) leave zero dead-zone ghosts
  // and DisplayMode::Setup's 2px QR backdrop margin is never clipped.
  const int16_t bandY = (int16_t)(y + headH);
  const int16_t bandH = (int16_t)(h - headH - footH);
  if (w > 0 && bandH > 0) {
    const int16_t firstW = w > maxW ? maxW : w;
    const int16_t firstH = bandH > maxH ? maxH : bandH;
    if (c.beginRegion(x, bandY, firstW, firstH, p.bg)) {
      c.beginBatch();
      drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);
      drawSmoothStoryContent(c, st, m, tier, tCol, progPct, w, mainX, mainY, mainW, mainH, p);
      c.endRegion();
      for (int16_t oy = 0; oy < bandH; oy = (int16_t)(oy + maxH)) {
        const int16_t th = (int16_t)((bandH - oy) > maxH ? maxH : (bandH - oy));
        for (int16_t ox = 0; ox < w; ox = (int16_t)(ox + maxW)) {
          if (ox == 0 && oy == 0) continue;
          const int16_t tw = (int16_t)((w - ox) > maxW ? maxW : (w - ox));
          const int16_t tx = (int16_t)(x + ox);
          const int16_t ty = (int16_t)(bandY + oy);
          if (c.beginRegion(tx, ty, tw, th, p.bg)) {
            drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);
            drawSmoothStoryContent(c, st, m, tier, tCol, progPct, w, mainX, mainY, mainW, mainH, p);
            c.endRegion();
          } else {
            c.fillRect(tx, ty, tw, th, p.bg);
            c.setClip(tx, ty, tw, th);
            drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);
            drawSmoothStoryContent(c, st, m, tier, tCol, progPct, w, mainX, mainY, mainW, mainH, p);
            c.clearClip();
          }
        }
      }
      c.endBatch();
    } else {
      c.beginBatch();
      c.fillRect(x, bandY, w, bandH, p.bg);
      drawHexCore(c, m.mode, m.tone, progPct, frame, coreCx, coreCy, coreRad, p);
      drawSmoothStoryContent(c, st, m, tier, tCol, progPct, w, mainX, mainY, mainW, mainH, p);
      c.endBatch();
    }
  }

  // 3. Footer strip
  if (footH > 0) {
    drawSmoothFooterRegion(c, st, x, y, w, h, pad, footH, p);
  }
}
#endif

}  // namespace ui
}  // namespace fry
