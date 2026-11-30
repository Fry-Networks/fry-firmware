// NEW support header (Track B): a MemCanvas that records every colour a screen draws, so the palette
// tests can check the REAL render path (fill colours and text fg/bg pairs), not the palette() table alone.
#ifndef FRY_TEST_REC_CANVAS_H
#define FRY_TEST_REC_CANVAS_H

#include <stdint.h>

#include "../../lib/fry_ui/mem_canvas.h"

namespace fry {
namespace uitest {

class RecCanvas : public disp::MemCanvas {
 public:
  RecCanvas(uint16_t w, uint16_t h, bool mono) : disp::MemCanvas(w, h, mono) {}
  static const int kMax = 64;
  uint16_t fills[kMax];
  int nFills = 0;
  uint16_t textFg[kMax], textBg[kMax];
  int nText = 0;

  void clear(uint16_t c) override {
    addFill(c);
    disp::MemCanvas::clear(c);
  }
  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) override {
    addFill(c);
    disp::MemCanvas::fillRect(x, y, w, h, c);
  }
  void drawText(int16_t x, int16_t y, const char* s, uint8_t size, uint16_t fg, uint16_t bg) override {
    for (int i = 0; i < nText; i++)
      if (textFg[i] == fg && textBg[i] == bg) goto have;
    if (nText < kMax) {
      textFg[nText] = fg;
      textBg[nText] = bg;
      nText++;
    }
  have:
    disp::MemCanvas::drawText(x, y, s, size, fg, bg);
  }
  void resetRec() { nFills = nText = 0; }

 private:
  void addFill(uint16_t c) {
    for (int i = 0; i < nFills; i++)
      if (fills[i] == c) return;
    if (nFills < kMax) fills[nFills++] = c;
  }
};

}  // namespace uitest
}  // namespace fry

#endif
