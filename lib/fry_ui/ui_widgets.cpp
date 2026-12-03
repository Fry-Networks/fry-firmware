#include "ui_widgets.h"

#include <string.h>

namespace fry {
namespace ui {

Pal palette(bool mono) {
  Pal p;
  if (mono) {
    p.bg = 0;
    p.fg = p.accent = p.ok = p.err = p.warn = p.dim = 1;
    p.btn = 0;
    p.primary = p.pressed = p.errText = p.border = 1;
    p.onPrimary = p.pressedText = p.surface = 0;
    p.blue = p.muted2 = 1;
  } else {
    p.bg = 0x0841;          // #09090B
    p.fg = 0xEF7D;          // #EFECEA
    p.accent = 0x0633;      // #00C49A
    p.ok = 0x0633;
    p.err = 0xE123;         // #E5271C  outlines / fills only: as text on bg it is 4.39:1
    p.warn = 0xF520;        // #F0A500
    p.dim = 0x9CB2;         // #9B9793
    p.btn = 0x2105;         // #232328 card
    p.primary = 0xE123;     // #E5271C
    p.onPrimary = 0xFFFF;   // 4.53:1 on primary
    p.pressed = 0xF984;     // #FF3324
    p.pressedText = 0x0841; // 5.45:1 on pressed (white would be 3.65:1)
    p.errText = 0xF984;     // 5.45:1 on bg
    p.surface = 0x10A3;     // #141418
    p.border = 0x39E8;      // #3C3C45
    p.blue = 0x4CFF;        // #4A9EFF
    p.muted2 = 0x5ACD;      // #5C5955
  }
  p.down = false;
  p.downX = p.downY = 0;
  return p;
}

int16_t textWidth(const char* s, uint8_t sz) { return (int16_t)(strlen(s) * 6 * sz); }

void drawOutline(disp::Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t col) {
  if (w < 2 || h < 2) return;
  c.fillRect(x, y, w, 1, col);
  c.fillRect(x, (int16_t)(y + h - 1), w, 1, col);
  c.fillRect(x, y, 1, h, col);
  c.fillRect((int16_t)(x + w - 1), y, 1, h, col);
}

void drawProgress(disp::Canvas& c, const Rect& r, uint8_t pct, const Pal& p) {
  if (pct > 100) pct = 100;
#if defined(FRY_HAS_SMOOTH_UI)
  if (c.hasSmooth()) {
    const int16_t rad = (int16_t)(r.h / 2);
    c.fillRoundRect(r.x, r.y, r.w, r.h, rad, smooth_pal::kS3);
    const int16_t fill = (int16_t)((int32_t)r.w * pct / 100);
    if (fill >= 2) {
      const int16_t fr = (fill / 2 < rad) ? (int16_t)(fill / 2) : rad;
      c.fillRoundRect(r.x, r.y, fill, r.h, fr, p.accent);
    }
    return;
  }
#endif
  drawOutline(c, r.x, r.y, r.w, r.h, p.fg);
  const int16_t inner = (int16_t)(r.w - 4);
  const int16_t fill = (int16_t)((int32_t)inner * pct / 100);
  if (fill > 0) c.fillRect((int16_t)(r.x + 2), (int16_t)(r.y + 2), fill, (int16_t)(r.h - 4), p.accent);
}

void drawCentered(disp::Canvas& c, const Rect& r, const char* s, uint8_t sz, uint16_t fg, uint16_t bg) {
  const int16_t tw = textWidth(s, sz);
  const int16_t th = (int16_t)(8 * sz);
  c.drawText((int16_t)(r.x + (r.w - tw) / 2), (int16_t)(r.y + (r.h - th) / 2), s, sz, fg, bg);
}

void drawButton(disp::Canvas& c, const Rect& r, const char* label, const Pal& p, bool emphasised, bool enabled) {
#if defined(FRY_HAS_SMOOTH_UI)
  if (c.hasSmooth()) {
    const bool pressed = enabled && p.down && r.contains(p.downX, p.downY);
    uint16_t fill = emphasised ? smooth_pal::kRedBtn : (enabled ? smooth_pal::kS2 : smooth_pal::kS1);
    uint16_t bd = emphasised ? smooth_pal::kRedBtn : (enabled ? smooth_pal::kB2 : smooth_pal::kB0);
    uint16_t txt = emphasised ? p.onPrimary : (enabled ? p.fg : p.muted2);
    if (!enabled) {
      fill = smooth_pal::kS3;
      bd = smooth_pal::kB1;
      txt = p.muted2;
    } else if (pressed) {
      fill = emphasised ? smooth_pal::kRedPress : p.pressed;
      bd = p.pressed;
      txt = emphasised ? p.onPrimary : p.pressedText;
    }
    const int16_t rad = (r.h >= 24) ? 6 : 4;
    c.fillRoundRect(r.x, r.y, r.w, r.h, rad, fill);
    if (!emphasised || !enabled) c.drawRoundRect(r.x, r.y, r.w, r.h, rad, bd);
    const disp::FontRole role =
        (r.h >= 26 && c.measureStyledText(label, disp::FontRole::HeadingMd) <= r.w - 10) ? disp::FontRole::HeadingMd
                                                                                          : disp::FontRole::BodyBold;
    drawCenteredStyled(c, r, label, role, txt, fill);
    return;
  }
#endif
  uint16_t fill = emphasised ? p.primary : p.btn;
  uint16_t txt = emphasised ? p.onPrimary : (enabled ? p.fg : p.dim);
  if (enabled && p.down && r.contains(p.downX, p.downY)) {
    fill = p.pressed;
    txt = p.pressedText;
  }
  c.fillRect(r.x, r.y, r.w, r.h, fill);
  drawOutline(c, r.x, r.y, r.w, r.h, enabled ? p.border : p.dim);
  const uint8_t sz = (r.h >= 28 && textWidth(label, 2) <= r.w - 4) ? 2 : 1;
  drawCentered(c, r, label, sz, txt, fill);
}

#if defined(FRY_HAS_SMOOTH_UI)
void drawCenteredStyled(disp::Canvas& c, const Rect& r, const char* s, disp::FontRole role, uint16_t fg, uint16_t bg) {
  if (!s) return;
  const int16_t fh = c.styledFontHeight(role);
  const int16_t ty = (int16_t)(r.y + (r.h - fh) / 2);
  c.drawStyledText((int16_t)(r.x + r.w / 2), ty, s, role, fg, bg, disp::TextAlign::Center);
}

void drawCard(disp::Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t fill, uint16_t border,
              int16_t radius) {
  c.fillRoundRect(x, y, w, h, radius, fill);
  c.drawRoundRect(x, y, w, h, radius, border);
}

void drawPill(disp::Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, const char* label, bool on, uint16_t onCol,
              const Pal& p) {
  const int16_t rad = (int16_t)(h / 2);
  const uint16_t bg = on ? smooth_pal::kS1 : smooth_pal::kS0;
  const uint16_t bd = on ? onCol : smooth_pal::kB1;
  const uint16_t fg = on ? p.fg : p.dim;
  c.fillRoundRect(x, y, w, h, rad, bg);
  c.drawRoundRect(x, y, w, h, rad, bd);
  const int16_t dotR = (h >= 16) ? 3 : 2;
  c.fillCircle((int16_t)(x + 8), (int16_t)(y + h / 2), dotR, on ? onCol : p.muted2);
  const int16_t fh = c.styledFontHeight(disp::FontRole::BodyBold);
  drawTruncStyled(c, (int16_t)(x + 15), (int16_t)(y + (h - fh) / 2), (int16_t)(w - 19), label, disp::FontRole::BodyBold,
                  fg, bg);
}

void drawToggleRow(disp::Canvas& c, const Rect& r, const char* title, const char* sub, bool on, const Pal& p) {
  const bool pressed = p.down && r.contains(p.downX, p.downY);
  const uint16_t bg = pressed ? smooth_pal::kS3 : smooth_pal::kS1;
  const uint16_t bd = on ? p.accent : smooth_pal::kB1;
  drawCard(c, r.x, r.y, r.w, r.h, bg, bd, 6);
  // Left text
  const int16_t trackW = 30;
  const int16_t trackH = 16;
  const int16_t tx = (int16_t)(r.x + r.w - trackW - 8);
  const int16_t ty = (int16_t)(r.y + (r.h - trackH) / 2);
  const int16_t textMaxW = (int16_t)(tx - r.x - 14);
  if (sub && sub[0] && r.h >= 34) {
    drawTruncStyled(c, (int16_t)(r.x + 10), (int16_t)(r.y + 4), textMaxW, title, disp::FontRole::HeadingMd, p.fg, bg);
    drawTruncStyled(c, (int16_t)(r.x + 10), (int16_t)(r.y + 20), textMaxW, sub, disp::FontRole::BodySm, p.dim, bg);
  } else {
    const int16_t fh = c.styledFontHeight(disp::FontRole::BodyBold);
    drawTruncStyled(c, (int16_t)(r.x + 10), (int16_t)(r.y + (r.h - fh) / 2), textMaxW, title, disp::FontRole::BodyBold,
                    p.fg, bg);
  }
  // Right smooth toggle switch
  const uint16_t trackCol = on ? smooth_pal::kTealTint : smooth_pal::kS3;
  const uint16_t trackBd = on ? p.accent : smooth_pal::kB1;
  c.fillRoundRect(tx, ty, trackW, trackH, (int16_t)(trackH / 2), trackCol);
  c.drawRoundRect(tx, ty, trackW, trackH, (int16_t)(trackH / 2), trackBd);
  const int16_t knobR = 5;
  const int16_t knobX = on ? (int16_t)(tx + trackW - knobR - 3) : (int16_t)(tx + knobR + 3);
  c.fillCircle(knobX, (int16_t)(ty + trackH / 2), knobR, on ? p.accent : p.dim);
}

void drawTruncStyled(disp::Canvas& c, int16_t x, int16_t y, int16_t maxW, const char* s, disp::FontRole role,
                     uint16_t fg, uint16_t bg, int16_t padW) {
  if (!s || !s[0] || maxW <= 4) return;
  if (c.measureStyledText(s, role) <= maxW) {
    c.drawStyledText(x, y, s, role, fg, bg, disp::TextAlign::Left, padW);
    return;
  }
  char tmp[64];
  size_t len = strlen(s);
  if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
  memcpy(tmp, s, len);
  tmp[len] = 0;
  // Shrink until string + "..." fits inside maxW
  while (len > 1) {
    tmp[len] = 0;
    if (len + 3 < sizeof(tmp)) {
      memcpy(tmp + len, "...", 4);
      if (c.measureStyledText(tmp, role) <= maxW) {
        c.drawStyledText(x, y, tmp, role, fg, bg, disp::TextAlign::Left, padW);
        return;
      }
    }
    len--;
  }
  tmp[1] = 0;
  c.drawStyledText(x, y, tmp, role, fg, bg, disp::TextAlign::Left, padW);
}
#endif

}  // namespace ui
}  // namespace fry
