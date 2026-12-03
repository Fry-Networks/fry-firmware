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

}  // namespace ui
}  // namespace fry
