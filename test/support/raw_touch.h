// NEW support header (Track B): a TouchHal that behaves like the device LgfxTouch (canvas_lgfx.cpp): it is fed RAW panel
// coordinates + pressure, applies the pressure threshold, then the SAME calFit/calApply the device uses. A RigRaw
// drives the real TouchUI through that path, so a tap is raw ADC -> calibrated -> hit-test -> state.
#ifndef FRY_TEST_RAW_TOUCH_H
#define FRY_TEST_RAW_TOUCH_H

#include <string.h>

#include "ui_fakes.h"
#include "../../lib/fry_ui/touch_cal.h"

namespace fry {
namespace uitest {

struct RawSample {
  int16_t rx, ry;
  uint16_t z;
};

struct RawTouch : TouchHal {
  static const int kMinZ = 300;
  RawSample q[128];
  int head = 0, tail = 0;
  RawSample cur = {0, 0, 0};
  float A[6] = {1, 0, 0, 0, 1, 0};
  bool calOk = false;
  int W = 320, H = 240;
  int rawReads = 0;
  void push(int16_t rx, int16_t ry, uint16_t z) { q[tail++ % 128] = RawSample{rx, ry, z}; }
  bool read(TouchPoint& o) override {
    if (head != tail) cur = q[head++ % 128];
    rawReads++;
    o.pressed = cur.z >= kMinZ;
    if (o.pressed) {
      int16_t ix = cur.rx, iy = cur.ry;
      if (calOk) ui::calApply(A, &ix, &iy, W, H);
      o.x = ix;
      o.y = iy;
    }
    return true;
  }
};

// Synthetic panel: raw = affine of the screen position (what an uncalibrated XPT2046 reports).
inline void rawOf(int sx, int sy, int16_t* rx, int16_t* ry) {
  *rx = (int16_t)(300 + sx * 12);
  *ry = (int16_t)(200 + sy * 15);
}

struct RigRaw {
  disp::MemCanvas canvas;
  RawTouch touch;
  FakeStore store;
  FakeStatus status;
  FakeActions act;
  TouchUI ui;
  uint32_t now = 1000;
  int W, H;
  explicit RigRaw(uint16_t w = 320, uint16_t h = 240) : canvas(w, h, false), W(w), H(h) {
    // The four Calibrate-screen targets as this panel reports them.
    int16_t cal[8];
    for (int i = 0; i < 4; i++) {
      int16_t tx, ty;
      ui::calTarget(i, W, H, &tx, &ty);
      rawOf(tx, ty, &cal[i * 2], &cal[i * 2 + 1]);
    }
    touch.W = W;
    touch.H = H;
    touch.calOk = ui::calFit(cal, W, H, touch.A);
  }
  void begin() { ui.begin(canvas, touch, store, status, act); }
  void step(int ticks = 1, uint32_t dtMs = 20) {
    for (int i = 0; i < ticks; i++) {
      now += dtMs;
      ui.tick(now);
    }
  }
  // Raw-boundary tap at screen position (sx,sy): press x2, release x3, then settle.
  void tapXY(int sx, int sy) {
    int16_t rx, ry;
    rawOf(sx, sy, &rx, &ry);
    touch.push(rx, ry, 900);
    touch.push(rx, ry, 900);
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    step(6);
  }
  void tapRect(const ui::Rect& r) { tapXY(r.cx(), r.cy()); }
  void waitMs(uint32_t ms) { step((int)(ms / 20) + 1); }
  bool typeChar(char ch) {
    for (int attempt = 0; attempt < 3; attempt++) {
      for (int layer = 0; layer < 3; layer++) {
        for (int row = 0; row < 4; row++) {
          const char* r = ui::kbRow(layer, row);
          const char* f = strchr(r, ch);
          if (!f) continue;
          const char first[2] = {r[0], 0};
          if (row != 0 && !hasLine(canvas, first)) continue;
          tapRect(ui::kbKey(row, (int)(f - r), (int)strlen(r), W, H));
          return true;
        }
      }
      if (strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZ", ch)) tapRect(ui::kbFn(ui::kFnShift, W, H));
      else if (strchr("abcdefghijklmnopqrstuvwxyz", ch)) {
        if (hasLine(canvas, "!")) tapRect(ui::kbFn(ui::kFnLayer, W, H));
        else tapRect(ui::kbFn(ui::kFnShift, W, H));
      } else tapRect(ui::kbFn(ui::kFnLayer, W, H));
    }
    return false;
  }
  bool typeString(const char* s) {
    for (; *s; s++)
      if (!typeChar(*s)) return false;
    return true;
  }
};

}  // namespace uitest
}  // namespace fry

#endif
