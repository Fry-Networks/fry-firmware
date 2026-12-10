// Additive HTML-ported BLE 0A display renderer (Fry Miner Display.html).
// Renders strictly via bounded Canvas fillRect / drawBitmap1 / drawText primitives with zero heap.
#ifndef FRY_UI_DISPLAY_RENDERER_V2_H
#define FRY_UI_DISPLAY_RENDERER_V2_H

#include <stdint.h>

#include "../../include/fry_display_hal.h"
#include "display_model.h"
#include "ui_widgets.h"

namespace fry {
namespace ui {

class DisplayRendererV2 {
 public:
  // Draws one frame of the BLE 0A status display inside [x, y, w, h].
  static void draw(disp::Canvas& c, const Ble0AStatus& st, uint32_t frame, int16_t x, int16_t y, int16_t w, int16_t h,
                   bool full = true);

  // Maps a DisplayTone to its RGB565 (or mono 0/1) color from Pal.
  static uint16_t toneColor(DisplayTone tone, const Pal& p);

  // Renders the lightweight integer-math hexagonal edge core + state glyph via fillRect/drawBitmap1.
  static void drawHexCore(disp::Canvas& c, DisplayMode mode, DisplayTone tone, uint8_t progPct, uint32_t frame,
                          int16_t cx, int16_t cy, int16_t radius, const Pal& p);

  // Renders 4 Wi-Fi signal strength bars inside [x, y, 16, 10].
  static void drawSignalBars(disp::Canvas& c, int16_t x, int16_t y, uint8_t bars, uint16_t onCol, uint16_t offCol);

#if defined(FRY_HAS_SMOOTH_UI)
  // Partial dirty-rect redraw: redraws ONLY the animated hex core box without clearing headers/cards/footer.
  static void drawCoreRegion(disp::Canvas& c, const Ble0AStatus& st, uint32_t frame, int16_t x, int16_t y, int16_t w,
                             int16_t h, bool full = true);

  // Partial dirty-rect redraw: redraws ONLY live numeric telemetry sub-regions (<= 128x128 each) without clearing
  // the full screen or touching the animated hex core.
  static void drawTelemetryRegion(disp::Canvas& c, const Ble0AStatus& st, uint32_t frame, int16_t x, int16_t y,
                                  int16_t w, int16_t h, bool full = true);

  // Partial dirty-rect redraw: redraws the main story panel, header telemetry, and footer through <=maxRegionW x
  // maxRegionH buffered sprite tiles so Saver mode/status transitions never trigger a full-screen clear.
  static void drawStoryRegion(disp::Canvas& c, const Ble0AStatus& st, uint32_t frame, int16_t x, int16_t y, int16_t w,
                              int16_t h, bool full = true);
#endif
};

}  // namespace ui
}  // namespace fry

#endif  // FRY_UI_DISPLAY_RENDERER_V2_H
