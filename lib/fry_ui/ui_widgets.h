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

#if defined(FRY_HAS_SMOOTH_UI)
// Extended HTML surface/border tokens (used strictly on smooth color-TFT paths; kLocked stays intact on V1/non-smooth).
namespace smooth_pal {
constexpr uint16_t kBg = 0x0841;        // #09090B
constexpr uint16_t kS0 = 0x0862;        // #0E0E11
constexpr uint16_t kS1 = 0x10A3;        // #141418
constexpr uint16_t kS2 = 0x18E4;        // #1B1B20
constexpr uint16_t kS3 = 0x2105;        // #232328
constexpr uint16_t kB0 = 0x2104;        // #202025
constexpr uint16_t kB1 = 0x2966;        // #2C2C33
constexpr uint16_t kB2 = 0x39E8;        // #3C3C45
constexpr uint16_t kRedBtn = 0xD103;    // #D4231A
constexpr uint16_t kRedPress = 0xB0E2;  // #B81E15
constexpr uint16_t kTealTint = 0x01C5;  // dark teal pill tint
constexpr uint16_t kRedTint = 0x2862;   // dark red tint
constexpr uint16_t kBlueTint = 0x0947;  // dark blue tint
constexpr uint16_t kAmbTint = 0x2960;   // dark amber tint
}  // namespace smooth_pal

void drawCenteredStyled(disp::Canvas& c, const Rect& r, const char* s, disp::FontRole role, uint16_t fg, uint16_t bg);
void drawCard(disp::Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t fill, uint16_t border,
              int16_t radius = 6);
void drawPill(disp::Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, const char* label, bool on, uint16_t onCol,
              const Pal& p);
void drawToggleRow(disp::Canvas& c, const Rect& r, const char* title, const char* sub, bool on, const Pal& p);
void drawTruncStyled(disp::Canvas& c, int16_t x, int16_t y, int16_t maxW, const char* s, disp::FontRole role,
                     uint16_t fg, uint16_t bg, int16_t padW = 0);
#endif

}  // namespace ui
}  // namespace fry

#endif  // FRY_UI_WIDGETS_H
