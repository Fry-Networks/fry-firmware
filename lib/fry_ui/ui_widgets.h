// Small drawing helpers shared by ScreenAnimator and TouchUI. Fixed storage, no heap.
#ifndef FRY_UI_WIDGETS_H
#define FRY_UI_WIDGETS_H

#include <stdint.h>

#include "../../include/fry_display_hal.h"
#include "touch_layout.h"

namespace fry {
namespace ui {

// Fry Networks palette (RGB565 of the frynetworks.com custom vars; mono OLED stays 0/1). Text pairs rendered from here are >= 4.5:1:
// fg/bg, dim/bg, dim/btn, accent/bg, bg/accent, onPrimary/primary, pressedText/pressed, errText/bg. `err` is for outlines and fills.
struct Pal {
  uint16_t bg, fg, accent, ok, err, warn, dim, btn;
  uint16_t primary, onPrimary, pressed, pressedText, errText, surface, border;
  // Additive HTML display/touch v2 tones (unused by legacy drawInto/TouchUI::begin):
  // blue = #4A9EFF (0x4CFF), muted2 = #5C5955 (0x5ACD); mono stays 1.
  uint16_t blue, muted2;
  // The finger that is currently down (set by TouchUI before drawing): a button under it is drawn pressed.
  bool down;
  int16_t downX, downY;
};
#define FRY_PAL_V2 1
Pal palette(bool mono);

void drawOutline(disp::Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t col);
void drawProgress(disp::Canvas& c, const Rect& r, uint8_t pct, const Pal& p);
void drawButton(disp::Canvas& c, const Rect& r, const char* label, const Pal& p, bool emphasised = false,
                bool enabled = true);
// Text of size `sz` horizontally centred in `r`.
void drawCentered(disp::Canvas& c, const Rect& r, const char* s, uint8_t sz, uint16_t fg, uint16_t bg);
int16_t textWidth(const char* s, uint8_t sz);

}  // namespace ui
}  // namespace fry

#endif  // FRY_UI_WIDGETS_H
