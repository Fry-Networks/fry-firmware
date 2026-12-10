// RED->GREEN regression tests for Track 1: Compact/Saver 219x219 Tiled Core Render,
// Tier 3 Direct Fallback, Steady-State Telemetry Counters, and Pixel-Equivalence Across Tile Seams.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "../../include/fry_display_hal.h"
#include "../../include/fry_touch_ui.h"
#include "../../lib/fry_ui/display_model.h"
#include "../../lib/fry_ui/display_renderer_v2.h"
#include "../../lib/fry_ui/touch_layout.h"
#include "../../lib/fry_ui/touch_ui_v2.h"
#include "../../lib/fry_ui/ui_widgets.h"

namespace {

struct TileRect {
  int16_t x;
  int16_t y;
  int16_t w;
  int16_t h;
};

class TileSpyCanvas : public fry::disp::Canvas {
 public:
  static constexpr int kMaxTiles = 16;

  int16_t w_, h_;
  int16_t refCx_, refCy_;
  bool allowSprite = true;

  uint32_t clears = 0;
  uint32_t unbufferedCoreFills = 0;
  uint32_t batchesBegun = 0;
  uint32_t batchesEnded = 0;
  uint32_t regionsBegun = 0;
  uint32_t regionsEnded = 0;
  uint32_t regionOversized = 0;
  uint32_t flushes = 0;

  bool inRegion = false;
  TileRect frameTiles[kMaxTiles];
  int frameTileCount = 0;

  int16_t lastUnbufFillX = 0;
  int16_t lastUnbufFillY = 0;
  int16_t lastUnbufFillW = 0;
  int16_t lastUnbufFillH = 0;

  double maxSpokeDist = 0.0;
  double maxTriDist = 0.0;
  int16_t maxArcROut = 0;

  TileSpyCanvas(int16_t w = 320, int16_t h = 240)
      : w_(w), h_(h), refCx_((int16_t)(w / 2)), refCy_((int16_t)(h / 2)) {}

  void beginFrameTrack() {
    frameTileCount = 0;
    maxSpokeDist = 0.0;
    maxTriDist = 0.0;
    maxArcROut = 0;
  }

  uint16_t width() const override { return (uint16_t)w_; }
  uint16_t height() const override { return (uint16_t)h_; }
  bool mono() const override { return false; }
  bool hasSmooth() const override { return true; }

  void clear(uint16_t) override { clears++; }

  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t) override {
    if (!inRegion) {
      unbufferedCoreFills++;
      lastUnbufFillX = x;
      lastUnbufFillY = y;
      lastUnbufFillW = w;
      lastUnbufFillH = h;
    }
  }

  void drawPixel(int16_t, int16_t, uint16_t) override {}
  void drawText(int16_t, int16_t, const char*, uint8_t, uint16_t, uint16_t) override {}
  void drawBitmap1(int16_t, int16_t, const uint8_t*, int16_t, int16_t, uint16_t) override {}
  void flush() override { flushes++; }

  void beginBatch() override { batchesBegun++; }
  void endBatch() override { batchesEnded++; }

  bool beginRegion(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t) override {
    if (w <= 0 || h <= 0) return false;
    if (w > 128 || h > 128) {
      regionOversized++;
      return false;
    }
    if (!allowSprite) return false;
    inRegion = true;
    regionsBegun++;
    if (frameTileCount < kMaxTiles) {
      frameTiles[frameTileCount++] = {x, y, w, h};
    }
    return true;
  }

  void endRegion() override {
    if (!inRegion) return;
    inRegion = false;
    regionsEnded++;
  }

  void setClip(int16_t, int16_t, int16_t, int16_t) override {}
  void clearClip() override {}
  void fillRoundRect(int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override {}
  void drawRoundRect(int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override {}

  void fillCircle(int16_t x, int16_t y, int16_t r, uint16_t) override {
    const double d = hypot((double)(x - refCx_), (double)(y - refCy_)) + (double)(r > 0 ? r : 0);
    if (d > maxSpokeDist) maxSpokeDist = d;
  }

  void fillTriangle(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint16_t) override {
    const double d0 = hypot((double)(x0 - refCx_), (double)(y0 - refCy_));
    const double d1 = hypot((double)(x1 - refCx_), (double)(y1 - refCy_));
    const double d2 = hypot((double)(x2 - refCx_), (double)(y2 - refCy_));
    if (d0 > maxTriDist) maxTriDist = d0;
    if (d1 > maxTriDist) maxTriDist = d1;
    if (d2 > maxTriDist) maxTriDist = d2;
  }

  void drawArc(int16_t, int16_t, int16_t rOut, int16_t rIn, float, float, uint16_t, uint16_t, bool) override {
    const int16_t r = rOut > rIn ? rOut : rIn;
    if (r > maxArcROut) maxArcROut = r;
  }

  void drawWideLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, float, uint16_t) override {
    const double d0 = hypot((double)(x0 - refCx_), (double)(y0 - refCy_));
    const double d1 = hypot((double)(x1 - refCx_), (double)(y1 - refCy_));
    if (d0 > maxSpokeDist) maxSpokeDist = d0;
    if (d1 > maxSpokeDist) maxSpokeDist = d1;
  }

  void drawStyledText(int16_t, int16_t, const char*, fry::disp::FontRole, uint16_t, uint16_t, fry::disp::TextAlign,
                      int16_t) override {}
  int16_t measureStyledText(const char* s, fry::disp::FontRole) const override {
    return s ? (int16_t)(strlen(s) * 7) : 0;
  }
  int16_t styledFontHeight(fry::disp::FontRole) const override { return 12; }
  void drawLogoMark(int16_t, int16_t, int16_t, uint16_t, uint16_t) override {}
  void drawLogoFull(int16_t, int16_t, uint16_t) override {}
};

// Clipping/offsetting MockCanvas emulating LgfxCanvas's 128x128 sprite buffer,
// exact tx = x - regX_, ty = y - regY_, sprite clip [0..regW_) x [0..regH_), and endRegion() blit.
class PixelEquivMockCanvas : public fry::disp::Canvas {
 public:
  static constexpr int16_t kW = 320;
  static constexpr int16_t kH = 240;
  static constexpr int16_t kMaxReg = 128;

  bool spriteEnabled = true;
  uint32_t regionsBegun = 0;
  uint32_t regionsEnded = 0;
  uint32_t regionOversized = 0;
  uint32_t unbufferedFills = 0;
  uint32_t negativeLocalCoordCalls = 0;

  uint16_t fb[kW * kH];
  uint16_t sprite[kMaxReg * kMaxReg];

  PixelEquivMockCanvas() { resetBuffers(); }

  void resetBuffers() {
    for (int y = 0; y < kH; y++) {
      for (int x = 0; x < kW; x++) {
        fb[y * kW + x] = ((x + y) & 1) ? 0x1A2Bu : 0x2B3Cu;
      }
    }
    memset(sprite, 0xAA, sizeof(sprite));
    inRegion_ = false;
    regX_ = regY_ = regW_ = regH_ = 0;
    clipL_ = 0;
    clipT_ = 0;
    clipR_ = kW;
    clipB_ = kH;
    regionsBegun = 0;
    regionsEnded = 0;
    regionOversized = 0;
    unbufferedFills = 0;
    negativeLocalCoordCalls = 0;
  }

  uint64_t fnv1a64() const {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < (size_t)(kW * kH); i++) {
      const uint16_t v = fb[i];
      h ^= (uint64_t)(v & 0xFFu);
      h *= 1099511628211ULL;
      h ^= (uint64_t)((v >> 8) & 0xFFu);
      h *= 1099511628211ULL;
    }
    return h;
  }

  uint16_t width() const override { return (uint16_t)kW; }
  uint16_t height() const override { return (uint16_t)kH; }
  bool mono() const override { return false; }
  bool hasSmooth() const override { return true; }

  void clear(uint16_t c) override {
    inRegion_ = false;
    clipL_ = 0;
    clipT_ = 0;
    clipR_ = kW;
    clipB_ = kH;
    for (int i = 0; i < kW * kH; i++) fb[i] = c;
  }

  void beginBatch() override {}
  void endBatch() override {}

  bool beginRegion(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t bg) override {
    if (inRegion_) endRegion();
    if (w <= 0 || h <= 0) return false;
    if (w > kMaxReg || h > kMaxReg) {
      regionOversized++;
      return false;
    }
    if (!spriteEnabled) return false;
    // Poison full 128x128 backing buffer first so any out-of-tile blit bug is caught immediately.
    for (int i = 0; i < kMaxReg * kMaxReg; i++) sprite[i] = 0xDEADu;
    regX_ = x;
    regY_ = y;
    regW_ = w;
    regH_ = h;
    clipL_ = 0;
    clipT_ = 0;
    clipR_ = regW_;
    clipB_ = regH_;
    for (int16_t sy = 0; sy < regH_; sy++) {
      for (int16_t sx = 0; sx < regW_; sx++) {
        sprite[sy * kMaxReg + sx] = bg;
      }
    }
    inRegion_ = true;
    regionsBegun++;
    return true;
  }

  void endRegion() override {
    if (!inRegion_) return;
    inRegion_ = false;
    regionsEnded++;
    clipL_ = 0;
    clipT_ = 0;
    clipR_ = kW;
    clipB_ = kH;
    for (int16_t sy = 0; sy < regH_; sy++) {
      const int32_t dy = (int32_t)regY_ + sy;
      if (dy < 0 || dy >= kH) continue;
      for (int16_t sx = 0; sx < regW_; sx++) {
        const int32_t dx = (int32_t)regX_ + sx;
        if (dx < 0 || dx >= kW) continue;
        fb[dy * kW + dx] = sprite[sy * kMaxReg + sx];
      }
    }
  }

  void setClip(int16_t x, int16_t y, int16_t w, int16_t h) override {
    if (inRegion_) {
      int32_t lx = (int32_t)x - (int32_t)regX_;
      int32_t ly = (int32_t)y - (int32_t)regY_;
      int32_t rx = lx + w;
      int32_t ry = ly + h;
      if (lx < 0) lx = 0;
      if (ly < 0) ly = 0;
      if (rx > regW_) rx = regW_;
      if (ry > regH_) ry = regH_;
      clipL_ = lx;
      clipT_ = ly;
      clipR_ = rx > lx ? rx : lx;
      clipB_ = ry > ly ? ry : ly;
      return;
    }
    int32_t lx = x, ly = y, rx = (int32_t)x + w, ry = (int32_t)y + h;
    if (lx < 0) lx = 0;
    if (ly < 0) ly = 0;
    if (rx > kW) rx = kW;
    if (ry > kH) ry = kH;
    clipL_ = lx;
    clipT_ = ly;
    clipR_ = rx > lx ? rx : lx;
    clipB_ = ry > ly ? ry : ly;
  }

  void clearClip() override {
    if (inRegion_) {
      clipL_ = 0;
      clipT_ = 0;
      clipR_ = regW_;
      clipB_ = regH_;
      return;
    }
    clipL_ = 0;
    clipT_ = 0;
    clipR_ = kW;
    clipB_ = kH;
  }

  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) override {
    if (w <= 0 || h <= 0) return;
    if (!inRegion_) unbufferedFills++;
    const int32_t lx0 = tx(x);
    const int32_t ly0 = ty(y);
    if (inRegion_ && (lx0 < 0 || ly0 < 0)) negativeLocalCoordCalls++;
    int32_t x0 = lx0 < clipL_ ? clipL_ : lx0;
    int32_t y0 = ly0 < clipT_ ? clipT_ : ly0;
    int32_t x1 = (lx0 + w) > clipR_ ? clipR_ : (lx0 + w);
    int32_t y1 = (ly0 + h) > clipB_ ? clipB_ : (ly0 + h);
    for (int32_t py = y0; py < y1; py++) {
      for (int32_t px = x0; px < x1; px++) {
        plotLocal(px, py, c);
      }
    }
  }

  void drawPixel(int16_t x, int16_t y, uint16_t c) override {
    const int32_t lx = tx(x);
    const int32_t ly = ty(y);
    if (inRegion_ && (lx < 0 || ly < 0)) negativeLocalCoordCalls++;
    plotLocal(lx, ly, c);
  }

  void drawText(int16_t, int16_t, const char*, uint8_t, uint16_t, uint16_t) override {}
  void drawBitmap1(int16_t, int16_t, const uint8_t*, int16_t, int16_t, uint16_t) override {}
  void flush() override {}

  void fillCircle(int16_t x, int16_t y, int16_t r, uint16_t c) override {
    const int32_t cx = tx(x);
    const int32_t cy = ty(y);
    if (inRegion_ && ((cx - r) < 0 || (cy - r) < 0)) negativeLocalCoordCalls++;
    if (r <= 0) {
      plotLocal(cx, cy, c);
      return;
    }
    const int32_t r2 = (int32_t)r * (int32_t)r;
    for (int32_t dy = -r; dy <= r; dy++) {
      for (int32_t dx = -r; dx <= r; dx++) {
        if (dx * dx + dy * dy <= r2) {
          plotLocal(cx + dx, cy + dy, c);
        }
      }
    }
  }

  void fillTriangle(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint16_t c) override {
    const int32_t ax = tx(x0), ay = ty(y0);
    const int32_t bx = tx(x1), by = ty(y1);
    const int32_t cx = tx(x2), cy = ty(y2);
    if (inRegion_ && (ax < 0 || ay < 0 || bx < 0 || by < 0 || cx < 0 || cy < 0)) negativeLocalCoordCalls++;
    int32_t minX = ax < bx ? (ax < cx ? ax : cx) : (bx < cx ? bx : cx);
    int32_t maxX = ax > bx ? (ax > cx ? ax : cx) : (bx > cx ? bx : cx);
    int32_t minY = ay < by ? (ay < cy ? ay : cy) : (by < cy ? by : cy);
    int32_t maxY = ay > by ? (ay > cy ? ay : cy) : (by > cy ? by : cy);
    if (minX < clipL_) minX = clipL_;
    if (minY < clipT_) minY = clipT_;
    if (maxX >= clipR_) maxX = clipR_ - 1;
    if (maxY >= clipB_) maxY = clipB_ - 1;
    for (int32_t py = minY; py <= maxY; py++) {
      for (int32_t px = minX; px <= maxX; px++) {
        const int64_t e0 = (int64_t)(bx - ax) * (py - ay) - (int64_t)(by - ay) * (px - ax);
        const int64_t e1 = (int64_t)(cx - bx) * (py - by) - (int64_t)(cy - by) * (px - bx);
        const int64_t e2 = (int64_t)(ax - cx) * (py - cy) - (int64_t)(ay - cy) * (px - cx);
        if ((e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0)) {
          plotLocal(px, py, c);
        }
      }
    }
  }

  void drawWideLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, float r, uint16_t c) override {
    const int32_t ax = tx(x0), ay = ty(y0);
    const int32_t bx = tx(x1), by = ty(y1);
    if (inRegion_ && (ax < 0 || ay < 0 || bx < 0 || by < 0)) negativeLocalCoordCalls++;
    const double rad = (r < 0.5f) ? 0.5 : (double)r;
    const double rad2 = rad * rad;
    const int32_t ir = (int32_t)ceil(rad) + 1;
    int32_t minX = (ax < bx ? ax : bx) - ir;
    int32_t maxX = (ax > bx ? ax : bx) + ir;
    int32_t minY = (ay < by ? ay : by) - ir;
    int32_t maxY = (ay > by ? ay : by) + ir;
    if (minX < clipL_) minX = clipL_;
    if (minY < clipT_) minY = clipT_;
    if (maxX >= clipR_) maxX = clipR_ - 1;
    if (maxY >= clipB_) maxY = clipB_ - 1;
    const double vx = (double)(bx - ax);
    const double vy = (double)(by - ay);
    const double len2 = vx * vx + vy * vy;
    for (int32_t py = minY; py <= maxY; py++) {
      for (int32_t px = minX; px <= maxX; px++) {
        const double dx = (double)(px - ax);
        const double dy = (double)(py - ay);
        double t = (len2 > 0.0) ? ((dx * vx + dy * vy) / len2) : 0.0;
        if (t < 0.0) t = 0.0;
        if (t > 1.0) t = 1.0;
        const double qx = dx - t * vx;
        const double qy = dy - t * vy;
        if (qx * qx + qy * qy <= rad2) {
          plotLocal(px, py, c);
        }
      }
    }
  }

  void drawArc(int16_t x, int16_t y, int16_t rOut, int16_t rIn, float a0, float a1, uint16_t fg, uint16_t,
               bool) override {
    if (rOut < rIn) {
      const int16_t t = rOut;
      rOut = rIn;
      rIn = t;
    }
    if (rOut <= 0 || a1 == a0) return;
    const float span = a1 - a0;
    const float absSpan = fabsf(span);
    const int steps = (int)(absSpan / 12.0f) + 1;
    const float rm = 0.5f * (float)(rOut + rIn);
    float hw = 0.5f * (float)(rOut - rIn);
    if (hw < 0.6f) hw = 0.6f;
    constexpr float kDegToRad = 3.14159265f / 180.0f;
    float prevRad = a0 * kDegToRad;
    int16_t sx0 = (int16_t)lroundf((float)x + cosf(prevRad) * rm);
    int16_t sy0 = (int16_t)lroundf((float)y + sinf(prevRad) * rm);
    for (int i = 1; i <= steps; i++) {
      const float curRad = (a0 + span * ((float)i / (float)steps)) * kDegToRad;
      const int16_t sx1 = (int16_t)lroundf((float)x + cosf(curRad) * rm);
      const int16_t sy1 = (int16_t)lroundf((float)y + sinf(curRad) * rm);
      drawWideLine(sx0, sy0, sx1, sy1, hw, fg);
      sx0 = sx1;
      sy0 = sy1;
    }
  }

  void drawLogoMark(int16_t cx, int16_t cy, int16_t size, uint16_t fg, uint16_t bg) override {
    const int16_t half = (int16_t)(size / 2);
    const int32_t lcx = tx(cx);
    const int32_t lcy = ty(cy);
    if (inRegion_ && ((lcx - half) < 0 || (lcy - half) < 0)) negativeLocalCoordCalls++;
    for (int32_t dy = -half; dy <= half; dy++) {
      for (int32_t dx = -half; dx <= half; dx++) {
        const int32_t manhattan = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
        if (manhattan <= half) {
          plotLocal(lcx + dx, lcy + dy, (manhattan <= half / 2) ? bg : fg);
        }
      }
    }
  }

 private:
  int32_t tx(int16_t x) const { return inRegion_ ? ((int32_t)x - (int32_t)regX_) : (int32_t)x; }
  int32_t ty(int16_t y) const { return inRegion_ ? ((int32_t)y - (int32_t)regY_) : (int32_t)y; }

  void plotLocal(int32_t lx, int32_t ly, uint16_t c) {
    if (lx < clipL_ || lx >= clipR_ || ly < clipT_ || ly >= clipB_) return;
    if (inRegion_) {
      sprite[ly * kMaxReg + lx] = c;
    } else {
      fb[ly * kW + lx] = c;
    }
  }

  bool inRegion_ = false;
  int16_t regX_ = 0, regY_ = 0, regW_ = 0, regH_ = 0;
  int32_t clipL_ = 0, clipT_ = 0, clipR_ = kW, clipB_ = kH;
};

fry::ui::Ble0AStatus makeMiningBle0A() {
  fry::ui::Ble0AStatus ble;
  memset(&ble, 0, sizeof(ble));
  ble.boot = false;
  ble.upd = -1;
  ble.s = 3;
  ble.k = true;
  ble.kc = true;
  ble.reg = 200;
  ble.hb = 2;
  ble.vpn = 1;
  ble.olo = 1;
  ble.rssi = -52;
  ble.hasRssi = true;
  ble.up = 3600;
  ble.relayed = 1240000;
  ble.p50 = 38;
  ble.p95 = 92;
  ble.retry = -1;
  ble.retryOf = 0;
  ble.epochS = 1733184000ULL;
  strncpy(ble.name, "FRY-ESP32-2C41AA", sizeof(ble.name) - 1);
  strncpy(ble.chip, "ESP32", sizeof(ble.chip) - 1);
  strncpy(ble.fw, "0.4.35", sizeof(ble.fw) - 1);
  strncpy(ble.ota, "valid", sizeof(ble.ota) - 1);
  strncpy(ble.ssid, "FRY-Lab", sizeof(ble.ssid) - 1);
  strncpy(ble.ip, "192.168.1.42", sizeof(ble.ip) - 1);
  strncpy(ble.updTo, "0.4.36", sizeof(ble.updTo) - 1);
  return ble;
}

void verifyExact4TilePartition(const TileRect* tiles, int count, int16_t expX, int16_t expY, int16_t expW,
                               int16_t expH) {
  static uint8_t cov[256 * 256];
  TEST_ASSERT_EQUAL_INT_MESSAGE(4, count, "219x219 compact core must partition into exactly 4 <=128x128 tiles");
  memset(cov, 0, (size_t)expW * (size_t)expH);
  for (int i = 0; i < count; i++) {
    const TileRect& t = tiles[i];
    TEST_ASSERT_GREATER_THAN_INT16(0, t.w);
    TEST_ASSERT_GREATER_THAN_INT16(0, t.h);
    TEST_ASSERT_LESS_OR_EQUAL_INT16(128, t.w);
    TEST_ASSERT_LESS_OR_EQUAL_INT16(128, t.h);
    TEST_ASSERT_GREATER_OR_EQUAL_INT16(expX, t.x);
    TEST_ASSERT_GREATER_OR_EQUAL_INT16(expY, t.y);
    TEST_ASSERT_LESS_OR_EQUAL_INT16((int16_t)(expX + expW), (int16_t)(t.x + t.w));
    TEST_ASSERT_LESS_OR_EQUAL_INT16((int16_t)(expY + expH), (int16_t)(t.y + t.h));
    for (int16_t y = t.y; y < (int16_t)(t.y + t.h); y++) {
      for (int16_t x = t.x; x < (int16_t)(t.x + t.w); x++) {
        cov[(y - expY) * expW + (x - expX)]++;
      }
    }
  }
  uint32_t gaps = 0, overlaps = 0;
  for (int i = 0; i < expW * expH; i++) {
    if (cov[i] == 0) gaps++;
    else if (cov[i] > 1) overlaps++;
  }
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, gaps, "Tile partition must leave 0 uncovered pixels");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, overlaps, "Tile partition must have 0 overlapping pixels");
}

class MockStore : public fry::cfg::Store {
 public:
  fry::cfg::Snapshot snap;
  MockStore() {
    memset(&snap, 0, sizeof(snap));
    snap.hasWifi = true;
    snap.hasPass = true;
    snap.hasMinerKey = true;
    snap.provDone = true;
    strncpy(snap.ssid, "FRY-Lab", sizeof(snap.ssid) - 1);
    memcpy(snap.minerKeyLast4, "ABCD", 4);
    snap.generation = 1;
  }
  bool load(fry::cfg::Snapshot& out) override {
    out = snap;
    return true;
  }
  bool saveWifi(const char*, const char*) override { return true; }
  bool saveMinerKey(const char*) override { return true; }
  bool saveWallet(const char*) override { return true; }
  bool saveDisplayMode(fry::cfg::DisplayMode, uint8_t) override { return true; }
  bool saveTouchCal(const int16_t[8]) override { return true; }
  bool loadTouchCal(int16_t cal[8]) override {
    memset(cal, 0, 16);
    return false;
  }
  bool factoryReset() override { return true; }
};

class MockStatus : public fry::ui::StatusSource {
 public:
  fry::ui::MinerStatus st;
  MockStatus() {
    memset(&st, 0, sizeof(st));
    st.state = fry::ui::MinerState::Mining;
    strncpy(st.ssid, "FRY-Lab", sizeof(st.ssid) - 1);
    strncpy(st.ip, "192.168.1.42", sizeof(st.ip) - 1);
    st.rssi = -52;
    st.uptimeS = 3600;
    st.lastHeartbeatOk = true;
    strncpy(st.boardName, "FRY-ESP32-2C41AA", sizeof(st.boardName) - 1);
    strncpy(st.fwVersion, "0.4.35", sizeof(st.fwVersion) - 1);
  }
  void read(fry::ui::MinerStatus& out) override { out = st; }
};

class ScriptTouch : public fry::ui::TouchHal {
 public:
  fry::ui::TouchPoint cur = {0, 0, false};
  bool read(fry::ui::TouchPoint& out) override {
    out = cur;
    return true;
  }
};

class MockActions : public fry::ui::Actions {
 public:
  bool startWifiScan() override { return true; }
  int scanResults(char[][33], int8_t*, bool*, int) override { return 0; }
  void requestConnect() override {}
  void requestOtaCheck() override {}
  void reboot() override {}
  void setBrightness(uint8_t) override {}
  void setRotation(uint8_t) override {}
  uint8_t bootRotation() override { return 1; }
  void applyTouchCal(const int16_t[8]) override {}
};

void tapPoint(fry::ui::TouchUIv2& ui, ScriptTouch& touch, int16_t x, int16_t y, uint32_t& now) {
  touch.cur = {x, y, true};
  now += 20;
  ui.tick(now);
  touch.cur = {0, 0, false};
  now += 20;
  ui.tick(now);
  now += 20;
  ui.tick(now);
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_saver_compact_core_219x219_tiled_zero_direct_fill_and_exact_geometry() {
  TileSpyCanvas spy(320, 240);
  const fry::ui::Ble0AStatus ble = makeMiningBle0A();

  for (uint32_t frame = 0; frame < 100; frame++) {
    spy.beginFrameTrack();
    fry::ui::DisplayRendererV2::drawCoreRegion(spy, ble, frame, 0, 0, 320, 240, /*full=*/false);
    verifyExact4TilePartition(spy.frameTiles, spy.frameTileCount, 51, 11, 219, 219);
    // Exact coreRad == 105 geometry preservation: rOuter = 105*80/100 = 84, rNode = 99 (+2 node radius), rHex = 48.
    TEST_ASSERT_EQUAL_INT16_MESSAGE(84, spy.maxArcROut, "coreRad=105 outer ring radius must remain exact (84)");
    TEST_ASSERT_TRUE_MESSAGE(spy.maxSpokeDist >= 98.0 && spy.maxSpokeDist <= 103.0,
                             "coreRad=105 spoke/node radial extent must remain exact (~99..101)");
    TEST_ASSERT_TRUE_MESSAGE(spy.maxTriDist >= 47.0 && spy.maxTriDist <= 49.0,
                             "coreRad=105 hex triangle radial extent must remain exact (48)");
  }

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, spy.unbufferedCoreFills,
                                   "Tiled 219x219 drawCoreRegion must perform 0 unbuffered direct-LCD fillRect calls");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, spy.regionOversized,
                                   "Tiled 219x219 drawCoreRegion must perform 0 oversized (>128x128) beginRegion calls");
  TEST_ASSERT_EQUAL_UINT32(400u, spy.regionsBegun);
  TEST_ASSERT_EQUAL_UINT32(spy.regionsBegun, spy.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(spy.batchesBegun, spy.batchesEnded);
}

void test_saver_compact_core_portrait_240x320_tiled_zero_direct_fill() {
  TileSpyCanvas spy(240, 320);
  const fry::ui::Ble0AStatus ble = makeMiningBle0A();

  for (uint32_t frame = 0; frame < 100; frame++) {
    spy.beginFrameTrack();
    fry::ui::DisplayRendererV2::drawCoreRegion(spy, ble, frame, 0, 0, 240, 320, /*full=*/false);
    verifyExact4TilePartition(spy.frameTiles, spy.frameTileCount, 11, 51, 219, 219);
    TEST_ASSERT_EQUAL_INT16(84, spy.maxArcROut);
    TEST_ASSERT_TRUE(spy.maxSpokeDist >= 98.0 && spy.maxSpokeDist <= 103.0);
    TEST_ASSERT_TRUE(spy.maxTriDist >= 47.0 && spy.maxTriDist <= 49.0);
  }

  TEST_ASSERT_EQUAL_UINT32(0u, spy.unbufferedCoreFills);
  TEST_ASSERT_EQUAL_UINT32(0u, spy.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(400u, spy.regionsBegun);
  TEST_ASSERT_EQUAL_UINT32(spy.regionsBegun, spy.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(spy.batchesBegun, spy.batchesEnded);
}

void test_tier3_direct_fallback_single_batch_when_sprite_unavailable() {
  TileSpyCanvas spy(320, 240);
  spy.allowSprite = false;
  const fry::ui::Ble0AStatus ble = makeMiningBle0A();

  for (uint32_t frame = 0; frame < 5; frame++) {
    const uint32_t fillsBefore = spy.unbufferedCoreFills;
    const uint32_t batchesBegBefore = spy.batchesBegun;
    const uint32_t batchesEndBefore = spy.batchesEnded;
    fry::ui::DisplayRendererV2::drawCoreRegion(spy, ble, frame, 0, 0, 320, 240, /*full=*/false);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1u, spy.batchesBegun - batchesBegBefore,
                                     "Tier 3 direct fallback must execute exactly ONE beginBatch per frame");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1u, spy.batchesEnded - batchesEndBefore,
                                     "Tier 3 direct fallback must execute exactly ONE endBatch per frame");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1u, spy.unbufferedCoreFills - fillsBefore,
                                     "Tier 3 direct fallback must execute exactly ONE fillRect per frame (not 4)");
    TEST_ASSERT_EQUAL_INT16(51, spy.lastUnbufFillX);
    TEST_ASSERT_EQUAL_INT16(11, spy.lastUnbufFillY);
    TEST_ASSERT_EQUAL_INT16(219, spy.lastUnbufFillW);
    TEST_ASSERT_EQUAL_INT16(219, spy.lastUnbufFillH);
  }

  TEST_ASSERT_EQUAL_UINT32(0u, spy.regionsBegun);
  TEST_ASSERT_EQUAL_UINT32(0u, spy.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(0u, spy.regionOversized);
}

void test_steady_state_10s_telemetry_counters_home_mining_and_saver() {
  TEST_ASSERT_LESS_OR_EQUAL_UINT(2048u, (unsigned)sizeof(fry::ui::TouchUIv2));

  TileSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeMiningBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(1u, ui.fullClearCount());
  TEST_ASSERT_EQUAL_UINT32(0u, ui.partialRedrawCount());
  TEST_ASSERT_EQUAL_UINT32(1u, c.clears);

  // 1. 10s steady-state Home::Status (Mining): fullClears_delta == 0, partialRedraws >= 90
  const uint32_t fc0 = ui.fullClearCount();
  const uint32_t pr0 = ui.partialRedrawCount();
  const uint32_t cl0 = c.clears;
  const uint32_t uf0 = c.unbufferedCoreFills;

  static const int8_t kRssis[4] = {-52, -100, -54, -51};
  for (int i = 1; i <= 100; i++) {
    now += 100;
    if (i % 10 == 0) {
      ble.up++;
      ble.epochS++;
      ble.hb++;
      status.st.uptimeS++;
      status.st.state = (ble.hb <= 3) ? fry::ui::MinerState::HeartbeatOk : fry::ui::MinerState::Mining;
    }
    if (i % 5 == 0) {
      const int8_t r = kRssis[(i / 5) % 4];
      ble.rssi = r;
      status.st.rssi = r;
      ble.p50 = (uint16_t)(38 + ((i / 5) % 4));
      ble.relayed += 4096u;
      ui.setBle0AStatus(ble);
    }
    ui.tick(now);
  }

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, ui.fullClearCount() - fc0,
                                   "Home::Status 10s steady state must report fullClears_delta == 0");
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32_MESSAGE(90u, ui.partialRedrawCount() - pr0,
                                              "Home::Status 10s steady state must report >= 90 partial redraws");
  TEST_ASSERT_EQUAL_UINT32(cl0, c.clears);
  TEST_ASSERT_EQUAL_UINT32(uf0, c.unbufferedCoreFills);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);

  // 2. Genuine tab transitions must increment fullClearCount() cleanly
  ui.selectTab(fry::ui::HomeTab::Network);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(fc0 + 1u, ui.fullClearCount());

  ui.selectTab(fry::ui::HomeTab::Status);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32(fc0 + 2u, ui.fullClearCount());

  // 3. Enter Saver and verify 10s steady-state Saver: fullClears_delta == 0, partialRedraws >= 90
  ui.triggerSaverNow();
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_TRUE(ui.saverActive());
  TEST_ASSERT_EQUAL_UINT32(fc0 + 3u, ui.fullClearCount());

  const uint32_t sfc0 = ui.fullClearCount();
  const uint32_t spr0 = ui.partialRedrawCount();
  const uint32_t scl0 = c.clears;
  const uint32_t suf0 = c.unbufferedCoreFills;

  for (int i = 1; i <= 100; i++) {
    now += 100;
    if (i % 10 == 0) {
      ble.up++;
      ble.epochS++;
      ble.hb++;
      status.st.uptimeS++;
    }
    if (i % 5 == 0) {
      ble.rssi = kRssis[(i / 5) % 4];
      status.st.rssi = ble.rssi;
      ui.setBle0AStatus(ble);
    }
    ui.tick(now);
  }

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, ui.fullClearCount() - sfc0,
                                   "Saver 10s steady state must report fullClears_delta == 0");
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32_MESSAGE(90u, ui.partialRedrawCount() - spr0,
                                              "Saver 10s steady state must report >= 90 partial redraws");
  TEST_ASSERT_EQUAL_UINT32(scl0, c.clears);
  TEST_ASSERT_EQUAL_UINT32(suf0, c.unbufferedCoreFills);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);

  // 4. Wake tap from Saver and genuine mode transitions (Mining -> Idle -> Mining) increment fullClearCount()
  tapPoint(ui, touch, 160, 120, now);
  TEST_ASSERT_FALSE(ui.saverActive());
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(sfc0 + 1u, ui.fullClearCount(), "Saver wake tap must increment fullClearCount()");

  ble.vpn = 0;
  ble.olo = 0;
  ui.setBle0AStatus(ble);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(sfc0 + 2u, ui.fullClearCount(), "Mining -> Idle transition must increment fullClearCount()");

  ble.vpn = 1;
  ble.olo = 1;
  ui.setBle0AStatus(ble);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(sfc0 + 3u, ui.fullClearCount(), "Idle -> Mining transition must increment fullClearCount()");
}

void test_tiled_saver_219x219_pixel_equivalent_to_untiled_direct_render() {
  static PixelEquivMockCanvas tiled;
  static PixelEquivMockCanvas direct;
  const fry::ui::Pal pal = fry::ui::palette(false);

  fry::ui::Ble0AStatus modes[4];
  modes[0] = makeMiningBle0A();  // Mining
  modes[1] = makeMiningBle0A();  // Connecting
  modes[1].s = 2;
  modes[2] = makeMiningBle0A();  // Updating
  modes[2].upd = 62;
  modes[3] = makeMiningBle0A();  // Error
  modes[3].s = 4;
  modes[3].d = 12;

  static const uint32_t kFrames[6] = {0u, 1u, 5u, 11u, 23u, 59u};
  uint32_t totalSeamNonBg = 0;

  for (int m = 0; m < 4; m++) {
    for (int fi = 0; fi < 6; fi++) {
      const uint32_t frame = kFrames[fi];
      tiled.resetBuffers();
      tiled.spriteEnabled = true;
      direct.resetBuffers();
      direct.spriteEnabled = false;

      fry::ui::DisplayRendererV2::drawCoreRegion(tiled, modes[m], frame, 0, 0, 320, 240, /*full=*/false);
      fry::ui::DisplayRendererV2::drawCoreRegion(direct, modes[m], frame, 0, 0, 320, 240, /*full=*/false);

      TEST_ASSERT_EQUAL_UINT32_MESSAGE(4u, tiled.regionsBegun, "Tiled render must use 4 sprite tiles");
      TEST_ASSERT_EQUAL_UINT32(4u, tiled.regionsEnded);
      TEST_ASSERT_EQUAL_UINT32(0u, tiled.regionOversized);
      TEST_ASSERT_EQUAL_UINT32(0u, tiled.unbufferedFills);
      TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(0u, tiled.negativeLocalCoordCalls,
                                              "Tiled 219x219 render must exercise negative sprite-local coordinates");

      TEST_ASSERT_EQUAL_UINT32(0u, direct.regionsBegun);
      TEST_ASSERT_EQUAL_UINT32(1u, direct.unbufferedFills);

      TEST_ASSERT_EQUAL_UINT64_MESSAGE(direct.fnv1a64(), tiled.fnv1a64(),
                                       "4-tile 219x219 render must produce identical FNV-1a framebuffer hash as untiled render");

      for (int y = 0; y < PixelEquivMockCanvas::kH; y++) {
        for (int x = 0; x < PixelEquivMockCanvas::kW; x++) {
          const uint16_t tp = tiled.fb[y * PixelEquivMockCanvas::kW + x];
          const uint16_t dp = direct.fb[y * PixelEquivMockCanvas::kW + x];
          if (tp != dp) {
            char msg[160];
            snprintf(msg, sizeof(msg), "Pixel mismatch mode=%d frame=%u at (%d,%d): tiled=0x%04x direct=0x%04x", m,
                     (unsigned)frame, x, y, (unsigned)tp, (unsigned)dp);
            TEST_FAIL_MESSAGE(msg);
          }
          const bool inBox = (x >= 51 && x < 270 && y >= 11 && y < 230);
          if (!inBox) {
            const uint16_t sentinel = ((x + y) & 1) ? 0x1A2Bu : 0x2B3Cu;
            TEST_ASSERT_EQUAL_HEX16_MESSAGE(sentinel, tp, "Tiled blit must not touch pixels outside [51..269]x[11..229]");
          } else if (x == 178 || x == 179 || y == 138 || y == 139) {
            if (tp != pal.bg) totalSeamNonBg++;
          }
        }
      }
    }
  }

  TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(0u, totalSeamNonBg,
                                          "Core geometry must actually cross tile seams (x=178..179, y=138..139)");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_saver_compact_core_219x219_tiled_zero_direct_fill_and_exact_geometry);
  RUN_TEST(test_saver_compact_core_portrait_240x320_tiled_zero_direct_fill);
  RUN_TEST(test_tier3_direct_fallback_single_batch_when_sprite_unavailable);
  RUN_TEST(test_steady_state_10s_telemetry_counters_home_mining_and_saver);
  RUN_TEST(test_tiled_saver_219x219_pixel_equivalent_to_untiled_direct_render);
  return UNITY_END();
}
