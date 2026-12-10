// RED->GREEN regression tests for R38 (Empirical Delayed-Onset CYD Touchscreen Flicker Root Cause)
// and R27 (Preferences.cpp:464 getString(): not enough space in value: 8 < 16).
//
// Proves:
// 1. Delayed non-structural flaps on Home::Status (kc, olo/vpn within Mining, WG1 403 retry backoff
//    while s==3, DHCP IP change, 60s OTA confirm ota="valid", SSID while Mining, lastHeartbeatOk)
//    produce 0 full-screen clears and 0 unbuffered direct-LCD fills.
// 2. VPN & IP flaps on Home::Network produce 0 full-screen clears and 0 unbuffered fills.
// 3. 60s idle transition into Saver + 30+ Saver ticks under live WG1/VPN/retry/heartbeat/IP/OTA
//    flaps produce 0 full-screen clears after initial Saver entry and 0 unbuffered direct-LCD wipes.
// 4. Tier 2b horizontal strip sprite (128x64) tiles core & telemetry regions cleanly with 0
//    unbuffered direct-LCD fallbacks and 0 oversized beginRegion calls.
// 5. R27 readWifiCreds(ssid, ssidLen, nullptr, 0) never calls store.getString("pass", ...) and
//    incurs 0 truncation errors against a strict ESP-IDF Preferences mock.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "../../include/fry_display_hal.h"
#include "../../include/fry_touch_ui.h"
#include "../../lib/fry_core/wifi_config_read.h"
#include "../../lib/fry_ui/display_model.h"
#include "../../lib/fry_ui/display_renderer_v2.h"
#include "../../lib/fry_ui/touch_layout.h"
#include "../../lib/fry_ui/touch_ui_v2.h"
#include "../../lib/fry_ui/ui_widgets.h"

namespace {

class RootCauseSpyCanvas : public fry::disp::Canvas {
 public:
  int16_t w_, h_;
  int16_t capW_, capH_;

  uint32_t clears = 0;
  uint32_t unbufferedFills = 0;
  uint32_t fullFills = 0;
  uint32_t batchesBegun = 0;
  uint32_t batchesEnded = 0;
  uint32_t regionsBegun = 0;
  uint32_t regionsEnded = 0;
  uint32_t regionOversized = 0;
  uint32_t spriteFallbacks = 0;
  uint32_t flushes = 0;
  bool inRegion = false;

  RootCauseSpyCanvas(int16_t w = 320, int16_t h = 240, int16_t capW = 128, int16_t capH = 128)
      : w_(w), h_(h), capW_(capW), capH_(capH) {}

  uint16_t width() const override { return (uint16_t)w_; }
  uint16_t height() const override { return (uint16_t)h_; }
  bool mono() const override { return false; }
  bool hasSmooth() const override { return true; }

  int16_t maxRegionW() const override { return capW_; }
  int16_t maxRegionH() const override { return capH_; }
  uint32_t spriteFallbackCount() const override { return spriteFallbacks; }

  void clear(uint16_t) override { clears++; }

  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t) override {
    if (!inRegion) {
      unbufferedFills++;
      if (x <= 0 && y <= 0 && w >= w_ && h >= (int16_t)(h_ - 40)) {
        fullFills++;
      }
    }
  }

  void drawPixel(int16_t, int16_t, uint16_t) override {}
  void drawText(int16_t, int16_t, const char*, uint8_t, uint16_t, uint16_t) override {}
  void drawBitmap1(int16_t, int16_t, const uint8_t*, int16_t, int16_t, uint16_t) override {}
  void flush() override { flushes++; }

  void beginBatch() override { batchesBegun++; }
  void endBatch() override { batchesEnded++; }

  bool beginRegion(int16_t, int16_t, int16_t w, int16_t h, uint16_t) override {
    if (w <= 0 || h <= 0) {
      spriteFallbacks++;
      return false;
    }
    if (w > capW_ || h > capH_) {
      regionOversized++;
      spriteFallbacks++;
      return false;
    }
    inRegion = true;
    regionsBegun++;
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
  void fillCircle(int16_t, int16_t, int16_t, uint16_t) override {}
  void fillTriangle(int16_t, int16_t, int16_t, int16_t, int16_t, int16_t, uint16_t) override {}
  void drawArc(int16_t, int16_t, int16_t, int16_t, float, float, uint16_t, uint16_t, bool) override {}
  void drawWideLine(int16_t, int16_t, int16_t, int16_t, float, uint16_t) override {}
  void drawStyledText(int16_t, int16_t, const char* s, fry::disp::FontRole, uint16_t, uint16_t, fry::disp::TextAlign,
                      int16_t) override {
    if (s && strstr(s, "IP  ")) {
      strncpy(lastIpText, s, sizeof(lastIpText) - 1);
      lastIpText[sizeof(lastIpText) - 1] = 0;
    }
  }
  char lastIpText[40] = {0};
  int16_t measureStyledText(const char* s, fry::disp::FontRole) const override {
    return s ? (int16_t)(strlen(s) * 7) : 0;
  }
  int16_t styledFontHeight(fry::disp::FontRole) const override { return 12; }
  void drawLogoMark(int16_t, int16_t, int16_t, uint16_t, uint16_t) override {}
  void drawLogoFull(int16_t, int16_t, uint16_t) override {}
};

// Full-primitive clipping framebuffer canvas emulating LgfxCanvas (128x128 or 128x64 sprite buffer)
// so Saver partial redraws can be proven bit-identical (FNV-1a + pixel-by-pixel) to DisplayRendererV2::draw().
class SaverPixelEquivCanvas : public fry::disp::Canvas {
 public:
  static constexpr int16_t kW = 320;
  static constexpr int16_t kH = 240;
  static constexpr int16_t kMaxReg = 128;

  int16_t capW_, capH_;
  uint32_t clears = 0;
  uint32_t unbufferedFills = 0;
  uint32_t regionsBegun = 0;
  uint32_t regionsEnded = 0;
  uint32_t regionOversized = 0;
  uint32_t spriteFallbacks = 0;
  uint32_t batchesBegun = 0;
  uint32_t batchesEnded = 0;

  uint16_t fb[kW * kH];
  uint16_t sprite[kMaxReg * kMaxReg];

  SaverPixelEquivCanvas(int16_t capW = 128, int16_t capH = 128) : capW_(capW), capH_(capH) { reset(); }

  void reset() {
    for (int i = 0; i < kW * kH; i++) fb[i] = 0x5A5Au;
    memset(sprite, 0xAA, sizeof(sprite));
    inRegion_ = false;
    regX_ = regY_ = regW_ = regH_ = 0;
    clipL_ = 0;
    clipT_ = 0;
    clipR_ = kW;
    clipB_ = kH;
    clears = unbufferedFills = regionsBegun = regionsEnded = regionOversized = spriteFallbacks = 0;
    batchesBegun = batchesEnded = 0;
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
  int16_t maxRegionW() const override { return capW_; }
  int16_t maxRegionH() const override { return capH_; }
  uint32_t spriteFallbackCount() const override { return spriteFallbacks; }

  void clear(uint16_t c) override {
    clears++;
    inRegion_ = false;
    clipL_ = 0;
    clipT_ = 0;
    clipR_ = kW;
    clipB_ = kH;
    for (int i = 0; i < kW * kH; i++) fb[i] = c;
  }
  void beginBatch() override { batchesBegun++; }
  void endBatch() override { batchesEnded++; }
  void flush() override {}

  bool beginRegion(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t bg) override {
    if (inRegion_) endRegion();
    if (w <= 0 || h <= 0) return false;
    if (w > capW_ || h > capH_) {
      regionOversized++;
      spriteFallbacks++;
      return false;
    }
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
    int32_t lx = inRegion_ ? ((int32_t)x - (int32_t)regX_) : (int32_t)x;
    int32_t ly = inRegion_ ? ((int32_t)y - (int32_t)regY_) : (int32_t)y;
    int32_t rx = lx + w, ry = ly + h;
    const int32_t limW = inRegion_ ? regW_ : kW;
    const int32_t limH = inRegion_ ? regH_ : kH;
    if (lx < 0) lx = 0;
    if (ly < 0) ly = 0;
    if (rx > limW) rx = limW;
    if (ry > limH) ry = limH;
    clipL_ = lx;
    clipT_ = ly;
    clipR_ = rx > lx ? rx : lx;
    clipB_ = ry > ly ? ry : ly;
  }

  void clearClip() override {
    clipL_ = 0;
    clipT_ = 0;
    clipR_ = inRegion_ ? regW_ : kW;
    clipB_ = inRegion_ ? regH_ : kH;
  }

  void drawPixel(int16_t x, int16_t y, uint16_t c) override { putLocal(toLx(x), toLy(y), c); }

  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) override {
    if (!inRegion_) unbufferedFills++;
    if (w <= 0 || h <= 0) return;
    const int32_t lx0 = toLx(x), ly0 = toLy(y);
    for (int32_t yy = ly0; yy < ly0 + h; yy++) {
      for (int32_t xx = lx0; xx < lx0 + w; xx++) putLocal(xx, yy, c);
    }
  }

  void fillRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t, uint16_t c) override {
    if (w <= 0 || h <= 0) return;
    const int32_t lx0 = toLx(x), ly0 = toLy(y);
    for (int32_t yy = ly0; yy < ly0 + h; yy++) {
      for (int32_t xx = lx0; xx < lx0 + w; xx++) putLocal(xx, yy, c);
    }
  }

  void drawRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t, uint16_t c) override {
    if (w < 2 || h < 2) return;
    const int32_t lx0 = toLx(x), ly0 = toLy(y);
    for (int32_t xx = lx0; xx < lx0 + w; xx++) {
      putLocal(xx, ly0, c);
      putLocal(xx, ly0 + h - 1, c);
    }
    for (int32_t yy = ly0; yy < ly0 + h; yy++) {
      putLocal(lx0, yy, c);
      putLocal(lx0 + w - 1, yy, c);
    }
  }

  void fillCircle(int16_t cx, int16_t cy, int16_t r, uint16_t c) override {
    const int32_t lcx = toLx(cx), lcy = toLy(cy);
    if (r <= 0) {
      putLocal(lcx, lcy, c);
      return;
    }
    for (int32_t dy = -r; dy <= r; dy++) {
      for (int32_t dx = -r; dx <= r; dx++) {
        if (dx * dx + dy * dy <= (int32_t)r * r) putLocal(lcx + dx, lcy + dy, c);
      }
    }
  }

  void fillTriangle(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint16_t c) override {
    const int32_t ax = toLx(x0), ay = toLy(y0), bx = toLx(x1), by = toLy(y1), cx = toLx(x2), cy = toLy(y2);
    int32_t minX = ax < bx ? (ax < cx ? ax : cx) : (bx < cx ? bx : cx);
    int32_t maxX = ax > bx ? (ax > cx ? ax : cx) : (bx > cx ? bx : cx);
    int32_t minY = ay < by ? (ay < cy ? ay : cy) : (by < cy ? by : cy);
    int32_t maxY = ay > by ? (ay > cy ? ay : cy) : (by > cy ? by : cy);
    if (minX < clipL_) minX = clipL_;
    if (minY < clipT_) minY = clipT_;
    if (maxX >= clipR_) maxX = clipR_ - 1;
    if (maxY >= clipB_) maxY = clipB_ - 1;
    auto edge = [](int32_t px, int32_t py, int32_t qx, int32_t qy, int32_t rx, int32_t ry) -> int64_t {
      return (int64_t)(rx - px) * (qy - py) - (int64_t)(ry - py) * (qx - px);
    };
    const int64_t area = edge(ax, ay, bx, by, cx, cy);
    if (area == 0) return;
    for (int32_t py = minY; py <= maxY; py++) {
      for (int32_t px = minX; px <= maxX; px++) {
        const int64_t w0 = edge(bx, by, cx, cy, px, py);
        const int64_t w1 = edge(cx, cy, ax, ay, px, py);
        const int64_t w2 = edge(ax, ay, bx, by, px, py);
        if (area > 0 ? (w0 >= 0 && w1 >= 0 && w2 >= 0) : (w0 <= 0 && w1 <= 0 && w2 <= 0)) putLocal(px, py, c);
      }
    }
  }

  void drawWideLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, float r, uint16_t c) override {
    drawWideLineLocal(toLx(x0), toLy(y0), toLx(x1), toLy(y1), r, c);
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
    const int steps = (int)(fabsf(span) / 12.0f) + 1;
    const float rm = 0.5f * (float)(rOut + rIn);
    float hw = 0.5f * (float)(rOut - rIn);
    if (hw < 0.6f) hw = 0.6f;
    constexpr float kDegToRad = 3.14159265f / 180.0f;
    const int32_t offX = inRegion_ ? (int32_t)regX_ : 0;
    const int32_t offY = inRegion_ ? (int32_t)regY_ : 0;
    int32_t px = (int32_t)lroundf((float)x + cosf(a0 * kDegToRad) * rm) - offX;
    int32_t py = (int32_t)lroundf((float)y + sinf(a0 * kDegToRad) * rm) - offY;
    for (int i = 1; i <= steps; i++) {
      const float curRad = (a0 + span * ((float)i / (float)steps)) * kDegToRad;
      const int32_t nx = (int32_t)lroundf((float)x + cosf(curRad) * rm) - offX;
      const int32_t ny = (int32_t)lroundf((float)y + sinf(curRad) * rm) - offY;
      drawWideLineLocal(px, py, nx, ny, hw, fg);
      px = nx;
      py = ny;
    }
  }

  void drawBitmap1(int16_t x, int16_t y, const uint8_t* bits, int16_t w, int16_t h, uint16_t fg) override {
    if (!bits || w <= 0 || h <= 0) return;
    const int32_t lx0 = toLx(x), ly0 = toLy(y);
    const int rowBytes = (w + 7) / 8;
    for (int16_t yy = 0; yy < h; yy++) {
      for (int16_t xx = 0; xx < w; xx++) {
        if (bits[yy * rowBytes + (xx >> 3)] & (0x80u >> (xx & 7))) putLocal(lx0 + xx, ly0 + yy, fg);
      }
    }
  }

  void drawText(int16_t x, int16_t y, const char* s, uint8_t sz, uint16_t fg, uint16_t bg) override {
    drawDeterministicText(x, y, s, (int16_t)(6 * sz), (int16_t)(8 * sz), fg, bg, fry::disp::TextAlign::Left);
  }

  void drawStyledText(int16_t x, int16_t y, const char* s, fry::disp::FontRole role, uint16_t fg, uint16_t bg,
                      fry::disp::TextAlign align, int16_t) override {
    const int16_t cw = (role == fry::disp::FontRole::BrandTitle || role == fry::disp::FontRole::HeadingLg) ? 8 : 6;
    const int16_t ch = styledFontHeight(role);
    drawDeterministicText(x, y, s, cw, ch, fg, bg, align);
  }

  int16_t measureStyledText(const char* s, fry::disp::FontRole role) const override {
    if (!s) return 0;
    const int16_t cw = (role == fry::disp::FontRole::BrandTitle || role == fry::disp::FontRole::HeadingLg) ? 8 : 6;
    return (int16_t)(strlen(s) * (size_t)cw);
  }

  int16_t styledFontHeight(fry::disp::FontRole role) const override {
    return (role == fry::disp::FontRole::BrandTitle || role == fry::disp::FontRole::HeadingLg) ? 14 : 11;
  }

  void drawLogoMark(int16_t cx, int16_t cy, int16_t size, uint16_t fg, uint16_t bg) override {
    const int16_t r = (int16_t)(size / 2);
    const int32_t lx0 = toLx((int16_t)(cx - r)), ly0 = toLy((int16_t)(cy - r));
    for (int32_t yy = 0; yy < size; yy++) {
      for (int32_t xx = 0; xx < size; xx++) {
        putLocal(lx0 + xx, ly0 + yy, ((xx + yy) & 1) ? fg : bg);
      }
    }
  }

  void drawLogoFull(int16_t, int16_t, uint16_t) override {}

 private:
  int32_t toLx(int16_t x) const { return inRegion_ ? ((int32_t)x - (int32_t)regX_) : (int32_t)x; }
  int32_t toLy(int16_t y) const { return inRegion_ ? ((int32_t)y - (int32_t)regY_) : (int32_t)y; }

  void putLocal(int32_t lx, int32_t ly, uint16_t c) {
    if (lx < clipL_ || lx >= clipR_ || ly < clipT_ || ly >= clipB_) return;
    if (inRegion_) sprite[ly * kMaxReg + lx] = c;
    else fb[ly * kW + lx] = c;
  }

  void drawWideLineLocal(int32_t x0, int32_t y0, int32_t x1, int32_t y1, float r, uint16_t c) {
    const int32_t rad = (int32_t)ceilf(r);
    int32_t minX = (x0 < x1 ? x0 : x1) - rad;
    int32_t maxX = (x0 > x1 ? x0 : x1) + rad;
    int32_t minY = (y0 < y1 ? y0 : y1) - rad;
    int32_t maxY = (y0 > y1 ? y0 : y1) + rad;
    if (minX < clipL_) minX = clipL_;
    if (minY < clipT_) minY = clipT_;
    if (maxX >= clipR_) maxX = clipR_ - 1;
    if (maxY >= clipB_) maxY = clipB_ - 1;
    const float dx = (float)(x1 - x0), dy = (float)(y1 - y0);
    const float len2 = dx * dx + dy * dy;
    const float r2 = r * r;
    for (int32_t py = minY; py <= maxY; py++) {
      for (int32_t px = minX; px <= maxX; px++) {
        float t = 0.0f;
        if (len2 > 0.0f) {
          t = ((float)(px - x0) * dx + (float)(py - y0) * dy) / len2;
          if (t < 0.0f) t = 0.0f;
          else if (t > 1.0f) t = 1.0f;
        }
        const float ex = (float)(px - x0) - t * dx;
        const float ey = (float)(py - y0) - t * dy;
        if (ex * ex + ey * ey <= r2) putLocal(px, py, c);
      }
    }
  }

  // Deterministic per-character bit pattern (so different strings/positions produce distinct pixels and clip identically).
  void drawDeterministicText(int16_t x, int16_t y, const char* s, int16_t cw, int16_t ch, uint16_t fg, uint16_t bg,
                             fry::disp::TextAlign align) {
    if (!s || !s[0]) return;
    const size_t n = strlen(s);
    const int32_t totalW = (int32_t)n * cw;
    int32_t sx0 = toLx(x);
    if (align == fry::disp::TextAlign::Center) sx0 -= totalW / 2;
    else if (align == fry::disp::TextAlign::Right) sx0 -= totalW;
    const int32_t sy0 = toLy(y);
    for (size_t i = 0; i < n; i++) {
      const uint8_t chByte = (uint8_t)s[i];
      for (int16_t py = 0; py < ch; py++) {
        for (int16_t px = 0; px < cw; px++) {
          const uint32_t mix = ((uint32_t)chByte * 131u) ^ ((uint32_t)(px + 1) * 17u) ^ ((uint32_t)(py + 1) * 31u);
          const bool on = (chByte != ' ') && (px > 0 && px < cw - 1 && py > 0 && py < ch - 1) && ((mix & 3u) != 0u);
          putLocal(sx0 + (int32_t)i * cw + px, sy0 + py, on ? fg : bg);
        }
      }
    }
  }

  bool inRegion_ = false;
  int16_t regX_ = 0, regY_ = 0, regW_ = 0, regH_ = 0;
  int32_t clipL_ = 0, clipT_ = 0, clipR_ = kW, clipB_ = kH;
};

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
    memcpy(snap.minerKeyLast4, "1Lss", 4);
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
    strncpy(st.ip, "192.168.5.2", sizeof(st.ip) - 1);
    st.rssi = -33;
    st.uptimeS = 30;
    st.lastHeartbeatOk = false;
    strncpy(st.boardName, "FRY-ESP32-4FEBF0", sizeof(st.boardName) - 1);
    strncpy(st.fwVersion, "0.4.35", sizeof(st.fwVersion) - 1);
    memcpy(st.minerKeyLast4, "1Lss", 4);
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

fry::ui::Ble0AStatus makeLiveCydBle0A() {
  fry::ui::Ble0AStatus ble;
  memset(&ble, 0, sizeof(ble));
  ble.boot = false;
  ble.upd = -1;
  ble.s = 3;
  ble.k = true;
  ble.kc = false;
  ble.reg = 200;
  ble.hb = 2;
  ble.vpn = 1;
  ble.olo = 1;
  ble.rssi = -33;
  ble.hasRssi = true;
  ble.up = 30;
  ble.relayed = 0;
  ble.p50 = 42;
  ble.p95 = 95;
  ble.retry = -1;
  ble.retryOf = 0;
  ble.epochS = 1733184000ULL;
  strncpy(ble.name, "FRY-ESP32-4FEBF0", sizeof(ble.name) - 1);
  strncpy(ble.chip, "ESP32", sizeof(ble.chip) - 1);
  strncpy(ble.fw, "0.4.35", sizeof(ble.fw) - 1);
  strncpy(ble.ota, "pending", sizeof(ble.ota) - 1);
  strncpy(ble.ssid, "FRY-Lab", sizeof(ble.ssid) - 1);
  strncpy(ble.ip, "192.168.5.2", sizeof(ble.ip) - 1);
  strncpy(ble.updTo, "0.4.36", sizeof(ble.updTo) - 1);
  return ble;
}

// Strict mock modeling ESP-IDF Preferences::getString(key, buf, maxLen) (Preferences.cpp:464):
// logs truncation error if maxLen < storedLen + 1 OR if called with buf==nullptr / maxLen==0.
class StrictPrefsMock {
 public:
  const char* storedSsid = "FRY-Lab-2G";
  const char* storedPass = "SuperSecret15Ch";  // 15 chars -> needs 16 bytes (reproduces 8 < 16!)
  uint32_t ssidCalls = 0;
  uint32_t passCalls = 0;
  uint32_t truncationErrors = 0;
  uint32_t nullBufErrors = 0;

  bool isKey(const char* key) const {
    return (strcmp(key, "ssid") == 0 && storedSsid != nullptr) ||
           (strcmp(key, "pass") == 0 && storedPass != nullptr);
  }

  size_t getString(const char* key, char* value, size_t maxLen) {
    const char* src = nullptr;
    if (strcmp(key, "ssid") == 0) {
      ssidCalls++;
      src = storedSsid;
    } else if (strcmp(key, "pass") == 0) {
      passCalls++;
      src = storedPass;
    } else {
      return 0;
    }
    if (!value || maxLen == 0) {
      nullBufErrors++;
      return 0;
    }
    const size_t needed = strlen(src) + 1;
    if (maxLen < needed) {
      truncationErrors++;
      value[0] = '\0';
      return 0;
    }
    memcpy(value, src, needed);
    return needed - 1;
  }
};

}  // namespace

void setUp() {}
void tearDown() {}

void test_r38_home_status_non_structural_flaps_zero_full_clear() {
  RootCauseSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeLiveCydBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  const uint32_t fc0 = ui.fullClearCount();
  const uint32_t clears0 = c.clears;
  const uint32_t uf0 = c.unbufferedFills;

  // 1. Delayed API key confirmation (kc: false -> true)
  ble.kc = true;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  // 2. Relay toggle while remaining in Mining (olo: 1 -> 0 while vpn == 1; then olo=1, vpn=0; then vpn=1)
  ble.olo = 0;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  ble.olo = 1;
  ble.vpn = 0;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  ble.vpn = 1;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  // 3. WG1 403 retry backoff starts/stops while s==3 (non-Retry mode)
  ble.retry = 600;
  ble.retryOf = 600;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  ble.retry = -1;
  ble.retryOf = 0;
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  // 4. DHCP IP renewal + 60s OTA confirm ("pending" -> "valid") + SSID change while Mining
  strncpy(ble.ip, "192.168.5.42", sizeof(ble.ip) - 1);
  strncpy(ble.ota, "valid", sizeof(ble.ota) - 1);
  strncpy(ble.ssid, "FRY-Lab-Alt", sizeof(ble.ssid) - 1);
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);

  // 5. Background statusChangeImpact flaps (lastHeartbeatOk, ip, ssid) across poll() intervals
  status.st.lastHeartbeatOk = true;
  strncpy(status.st.ip, "192.168.5.42", sizeof(status.st.ip) - 1);
  strncpy(status.st.ssid, "FRY-Lab-Alt", sizeof(status.st.ssid) - 1);
  now += 1000;
  ui.tick(now);

  status.st.lastHeartbeatOk = false;
  now += 1000;
  ui.tick(now);

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, ui.fullClearCount() - fc0,
                                   "Non-structural delayed flaps on Home::Status must produce full_clears_delta == 0");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(clears0, c.clears,
                                   "Non-structural delayed flaps on Home::Status must not call clear()");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(uf0, c.unbufferedFills,
                                   "Non-structural delayed flaps on Home::Status must not do unbuffered fills");
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);
}

void test_r38_home_network_vpn_and_ip_flaps_zero_full_clear() {
  RootCauseSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeLiveCydBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));

  ui.selectTab(fry::ui::HomeTab::Network);
  now += 20;
  TEST_ASSERT_TRUE(ui.tick(now));

  const uint32_t fc0 = ui.fullClearCount();
  const uint32_t clears0 = c.clears;
  const uint32_t uf0 = c.unbufferedFills;

  // VPN flap 1 -> 0 -> 1 and IP change on Network tab (verify ble0a_.ip takes precedence over status_.ip)
  ble.vpn = 0;
  strncpy(ble.ip, "192.168.5.88", sizeof(ble.ip) - 1);
  ui.setBle0AStatus(ble);
  now += 100;
  ui.tick(now);
  TEST_ASSERT_EQUAL_STRING_MESSAGE("IP  192.168.5.88", c.lastIpText,
                                   "Home::Network must prefer ble0a_.ip when externalBle0A_ is active");

  ble.vpn = 1;
  ui.setBle0AStatus(ble);
  strncpy(status.st.ip, "192.168.5.99", sizeof(status.st.ip) - 1);
  now += 1000;
  ui.tick(now);
  TEST_ASSERT_EQUAL_STRING_MESSAGE("IP  192.168.5.88", c.lastIpText,
                                   "Home::Network must keep ble0a_.ip precedence across poll()");

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, ui.fullClearCount() - fc0,
                                   "VPN/IP flaps on Home::Network must produce full_clears_delta == 0");
  TEST_ASSERT_EQUAL_UINT32(clears0, c.clears);
  TEST_ASSERT_EQUAL_UINT32(uf0, c.unbufferedFills);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
}

void test_r38_60s_idle_saver_activation_and_delayed_flaps_zero_full_clear() {
  RootCauseSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeLiveCydBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_FALSE(ui.saverActive());
  TEST_ASSERT_EQUAL_UINT16(60u, ui.saverTimeoutS());

  // Advance 60s idle without touch -> Saver activates cleanly on the 60s boundary
  for (int sec = 1; sec <= 60; sec++) {
    now += 1000;
    ble.up++;
    ble.epochS++;
    status.st.uptimeS++;
    ui.setBle0AStatus(ble);
    ui.tick(now);
  }
  TEST_ASSERT_TRUE_MESSAGE(ui.saverActive(), "Saver must activate after 60s idle on Home");

  const uint32_t sfc0 = ui.fullClearCount();
  const uint32_t sclears0 = c.clears;
  const uint32_t suf0 = c.unbufferedFills;
  const uint32_t spr0 = ui.partialRedrawCount();

  // Run 30+ Saver ticks while injecting live CYD delayed-onset flaps:
  // WG1 403 / VPN drop (Mining->Idle), Retry (Idle->Retry), countdown, recovery (Retry->Mining),
  // heartbeat flip, kc flip, IP change, OTA confirm.
  for (int i = 1; i <= 35; i++) {
    now += 100;
    if (i == 5) {
      ble.vpn = 0;
      ble.olo = 0;  // Mining -> Idle during Saver
      ui.setBle0AStatus(ble);
    } else if (i == 10) {
      ble.s = 4;
      ble.d = 13;
      ble.retry = 600;
      ble.retryOf = 600;  // Idle -> Retry during Saver
      ui.setBle0AStatus(ble);
    } else if (i == 15) {
      ble.retry = 599;
      ui.setBle0AStatus(ble);
    } else if (i == 20) {
      ble.s = 3;
      ble.d = 0;
      ble.retry = -1;
      ble.retryOf = 0;
      ble.vpn = 1;
      ble.kc = true;
      strncpy(ble.ip, "192.168.5.77", sizeof(ble.ip) - 1);
      strncpy(ble.ota, "valid", sizeof(ble.ota) - 1);
      ui.setBle0AStatus(ble);
    } else if (i == 25) {
      status.st.lastHeartbeatOk = !status.st.lastHeartbeatOk;
      strncpy(status.st.ip, "192.168.5.77", sizeof(status.st.ip) - 1);
    } else if (i % 10 == 0) {
      ble.up++;
      ble.epochS++;
      ble.hb++;
      ui.setBle0AStatus(ble);
    }
    ui.tick(now);
  }

  TEST_ASSERT_TRUE(ui.saverActive());
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, ui.fullClearCount() - sfc0,
                                   "Saver delayed flaps must produce full_clears_delta == 0 after initial entry");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(sclears0, c.clears, "Saver delayed flaps must perform 0 clear() calls");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(suf0, c.unbufferedFills,
                                   "Saver delayed flaps must perform 0 unbuffered direct-LCD fillRect wipes");
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(30u, ui.partialRedrawCount() - spr0);
  TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(0u, c.spriteFallbacks);
  TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);
}

void test_r38_tier2b_strip_sprite_tiling_zero_unbuffered_fallback() {
  // Simulate Tier 2b horizontal strip sprite (128x64) under heavy ESP32 heap fragmentation
  RootCauseSpyCanvas strip(320, 240, /*capW=*/128, /*capH=*/64);
  const fry::ui::Ble0AStatus ble = makeLiveCydBle0A();

  // 1. Home::Status / Saver full=true core (109x109) must tile into <=128x64 strips with 0 unbuffered fills
  fry::ui::DisplayRendererV2::drawCoreRegion(strip, ble, 7u, 0, 0, 320, 240, /*full=*/true);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, strip.unbufferedFills,
                                   "Tier 2b 128x64 strip sprite must tile 109x109 core with 0 unbuffered fills");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, strip.spriteFallbacks,
                                   "Tier 2b 128x64 strip sprite must report 0 sprite fallbacks");
  TEST_ASSERT_EQUAL_UINT32(0u, strip.regionOversized);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2u, strip.regionsBegun);
  TEST_ASSERT_EQUAL_UINT32(strip.regionsBegun, strip.regionsEnded);

  // 2. Compact 219x219 core (full=false) must also tile into <=128x64 strips with 0 unbuffered fills
  fry::ui::DisplayRendererV2::drawCoreRegion(strip, ble, 8u, 0, 0, 320, 240, /*full=*/false);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, strip.unbufferedFills,
                                   "Tier 2b 128x64 strip sprite must tile 219x219 core with 0 unbuffered fills");
  TEST_ASSERT_EQUAL_UINT32(0u, strip.spriteFallbacks);
  TEST_ASSERT_EQUAL_UINT32(0u, strip.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(strip.regionsBegun, strip.regionsEnded);
  TEST_ASSERT_EQUAL_UINT32(strip.batchesBegun, strip.batchesEnded);

  // 3. Telemetry region must also incur 0 fallbacks on a 128x64 strip sprite
  fry::ui::DisplayRendererV2::drawTelemetryRegion(strip, ble, 8u, 0, 0, 320, 240, /*full=*/true);
  TEST_ASSERT_EQUAL_UINT32(0u, strip.unbufferedFills);
  TEST_ASSERT_EQUAL_UINT32(0u, strip.spriteFallbacks);
  TEST_ASSERT_EQUAL_UINT32(0u, strip.regionOversized);
  TEST_ASSERT_EQUAL_UINT32(strip.regionsBegun, strip.regionsEnded);
}

void test_r27_wifi_config_read_nullptr_pass_zero_truncation_error() {
  StrictPrefsMock store;
  char ssid[33] = {0};

  // Call matching fixed src/ui/ui_glue.cpp:270: fry_config::getWifi(o.ssid, sizeof(o.ssid), nullptr, 0)
  const bool has = fry::readWifiCreds(store, ssid, sizeof(ssid), nullptr, 0);
  TEST_ASSERT_TRUE(has);
  TEST_ASSERT_EQUAL_STRING("FRY-Lab-2G", ssid);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(1u, store.ssidCalls, "ssid must be read once");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, store.passCalls,
                                   "pass must NEVER be read from Preferences when pass==nullptr or passLen==0");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, store.truncationErrors,
                                   "Preferences::getString must incur 0 truncation errors");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, store.nullBufErrors,
                                   "Preferences::getString must never be invoked with nullptr/0 buffer");

  // Full buffer call still reads both ssid and pass cleanly
  char ssid2[33] = {0};
  char pass2[65] = {0};
  const bool has2 = fry::readWifiCreds(store, ssid2, sizeof(ssid2), pass2, sizeof(pass2));
  TEST_ASSERT_TRUE(has2);
  TEST_ASSERT_EQUAL_STRING("FRY-Lab-2G", ssid2);
  TEST_ASSERT_EQUAL_STRING("SuperSecret15Ch", pass2);
  TEST_ASSERT_EQUAL_UINT32(0u, store.truncationErrors);
  TEST_ASSERT_EQUAL_UINT32(0u, store.nullBufErrors);

  // Null ssid / valid pass only reads pass
  char pass3[65] = {0};
  const uint32_t ssidCallsBefore = store.ssidCalls;
  TEST_ASSERT_TRUE(fry::readWifiCreds(store, nullptr, 0, pass3, sizeof(pass3)));
  TEST_ASSERT_EQUAL_STRING("SuperSecret15Ch", pass3);
  TEST_ASSERT_EQUAL_UINT32(ssidCallsBefore, store.ssidCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, store.nullBufErrors);
}

void assertSaverFramebufferMatchesFreshDraw(const SaverPixelEquivCanvas& live, const fry::ui::Ble0AStatus& ble,
                                            uint32_t frame, const char* label) {
  static SaverPixelEquivCanvas ref;
  ref.reset();
  fry::ui::DisplayRendererV2::draw(ref, ble, frame, 0, 0, 320, 240, /*full=*/true);
  const uint64_t liveHash = live.fnv1a64();
  const uint64_t refHash = ref.fnv1a64();
  if (liveHash != refHash) {
    for (int y = 0; y < SaverPixelEquivCanvas::kH; y++) {
      for (int x = 0; x < SaverPixelEquivCanvas::kW; x++) {
        const uint16_t lp = live.fb[y * SaverPixelEquivCanvas::kW + x];
        const uint16_t rp = ref.fb[y * SaverPixelEquivCanvas::kW + x];
        if (lp != rp) {
          char msg[192];
          snprintf(msg, sizeof(msg), "%s mismatch at (%d,%d): live=0x%04x ref=0x%04x", label, x, y, (unsigned)lp,
                   (unsigned)rp);
          TEST_FAIL_MESSAGE(msg);
        }
      }
    }
  }
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(refHash, liveHash, label);
}

void test_r38_saver_mode_transitions_and_identity_pixel_equivalent_to_fresh_draw() {
  // Test BOTH 128x128 full-tile sprite AND 128x64 Tier 2b horizontal strip sprite!
  const int16_t heights[2] = {128, 64};
  for (int hIdx = 0; hIdx < 2; hIdx++) {
    static SaverPixelEquivCanvas c;
    c.capW_ = 128;
    c.capH_ = heights[hIdx];
    c.reset();
    MockStore store;
    MockStatus status;
    ScriptTouch touch;
    MockActions actions;
    fry::ui::TouchUIv2 ui;

    fry::ui::Ble0AStatus ble = makeLiveCydBle0A();
    ui.begin(c, touch, store, status, actions);
    ui.setBle0AStatus(ble);

    uint32_t now = 1000;
    TEST_ASSERT_TRUE(ui.tick(now));
    ui.triggerSaverNow();
    now += 10;
    TEST_ASSERT_TRUE(ui.tick(now));
    TEST_ASSERT_TRUE(ui.saverActive());
    assertSaverFramebufferMatchesFreshDraw(c, ble, 0u, "Initial Saver Mining");

    const uint32_t sfc0 = ui.fullClearCount();
    const uint32_t sclears0 = c.clears;
    const uint32_t suf0 = c.unbufferedFills;

    // 1. Mining (35% core) -> Idle (40% core): dead-zone ghosting regression guard!
    ble.vpn = 0;
    ble.olo = 0;
    ui.setBle0AStatus(ble);
    now += 10;
    TEST_ASSERT_TRUE(ui.tick(now));
    assertSaverFramebufferMatchesFreshDraw(c, ble, 0u, "Saver Mining->Idle");

    // 2. Idle (40% core) -> Retry with countdown (retry=600)
    ble.s = 4;
    ble.d = 13;
    ble.retry = 600;
    ble.retryOf = 600;
    ui.setBle0AStatus(ble);
    now += 10;
    TEST_ASSERT_TRUE(ui.tick(now));
    assertSaverFramebufferMatchesFreshDraw(c, ble, 0u, "Saver Idle->Retry(600)");

    // 3. Retry(600) -> Retry(-1) (countdown hidden, shortHint shifts up!)
    ble.retry = -1;
    ble.retryOf = 0;
    ui.setBle0AStatus(ble);
    now += 10;
    TEST_ASSERT_TRUE(ui.tick(now));
    assertSaverFramebufferMatchesFreshDraw(c, ble, 0u, "Saver Retry(600)->Retry(-1)");

    // 4. Retry (40% core) -> Setup (31% core + QR 2px right backdrop margin!)
    ble.s = 0;
    ble.d = 0;
    ui.setBle0AStatus(ble);
    now += 10;
    TEST_ASSERT_TRUE(ui.tick(now));
    assertSaverFramebufferMatchesFreshDraw(c, ble, 0u, "Saver Retry->Setup");

    // 5. Setup (31% core) -> Mining (35% core) + identityChanged (st.name) + ota + ip!
    ble.s = 3;
    ble.vpn = 1;
    ble.olo = 1;
    strncpy(ble.name, "FRY-CYD-NEWNAME", sizeof(ble.name) - 1);
    strncpy(ble.ota, "valid", sizeof(ble.ota) - 1);
    strncpy(ble.ip, "192.168.5.77", sizeof(ble.ip) - 1);
    ui.setBle0AStatus(ble);
    now += 10;
    TEST_ASSERT_TRUE(ui.tick(now));
    assertSaverFramebufferMatchesFreshDraw(c, ble, 0u, "Saver Setup->Mining+Identity");

    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, ui.fullClearCount() - sfc0,
                                     "Saver transitions must have full_clears_delta == 0");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(sclears0, c.clears, "Saver transitions must have 0 clear() calls");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(suf0, c.unbufferedFills, "Saver transitions must have 0 unbuffered fills");
    TEST_ASSERT_EQUAL_UINT32(0u, c.regionOversized);
    TEST_ASSERT_EQUAL_UINT32(0u, c.spriteFallbacks);
    TEST_ASSERT_EQUAL_UINT32(c.regionsBegun, c.regionsEnded);
    TEST_ASSERT_EQUAL_UINT32(c.batchesBegun, c.batchesEnded);
  }
}

void test_r38_retry_visibility_toggle_and_mining_retry_noop() {
  RootCauseSpyCanvas c(320, 240);
  MockStore store;
  MockStatus status;
  ScriptTouch touch;
  MockActions actions;
  fry::ui::TouchUIv2 ui;

  fry::ui::Ble0AStatus ble = makeLiveCydBle0A();
  ui.begin(c, touch, store, status, actions);
  ui.setBle0AStatus(ble);

  uint32_t now = 1000;
  TEST_ASSERT_TRUE(ui.tick(now));
  const uint32_t fc0 = ui.fullClearCount();
  const uint32_t pr0 = ui.partialRedrawCount();

  // 1. In DisplayMode::Mining, WG1 403 retry backoff (-1 -> 600 -> 599 -> -1) must be DirtyImpact::None!
  ble.retry = 600;
  ble.retryOf = 600;
  ui.setBle0AStatus(ble);
  now += 10;
  TEST_ASSERT_FALSE_MESSAGE(ui.tick(now), "retry backoff start in Mining must be DirtyImpact::None");

  ble.retry = 599;
  ui.setBle0AStatus(ble);
  now += 10;
  TEST_ASSERT_FALSE_MESSAGE(ui.tick(now), "retry countdown tick in Mining must be DirtyImpact::None");

  ble.retry = -1;
  ble.retryOf = 0;
  ui.setBle0AStatus(ble);
  now += 10;
  TEST_ASSERT_FALSE_MESSAGE(ui.tick(now), "retry backoff clear in Mining must be DirtyImpact::None");
  TEST_ASSERT_EQUAL_UINT32(fc0, ui.fullClearCount());
  TEST_ASSERT_EQUAL_UINT32(pr0, ui.partialRedrawCount());

  // 2. Enter DisplayMode::Retry on Home::Status (non-Saver) with retry = -1
  ble.s = 4;
  ble.d = 13;
  ble.retry = -1;
  ble.retryOf = 0;
  ui.setBle0AStatus(ble);
  now += 10;
  TEST_ASSERT_TRUE(ui.tick(now));
  const uint32_t fcRetry = ui.fullClearCount();

  // Toggle retry -1 -> 600 within DisplayMode::Retry (non-Saver): MUST full clear to re-lay out shortHint
  ble.retry = 600;
  ble.retryOf = 600;
  ui.setBle0AStatus(ble);
  now += 10;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(fcRetry + 1u, ui.fullClearCount(),
                                   "Retry countdown appear (-1 -> 600) on Home::Status must full clear");

  // Numeric countdown tick 600 -> 599 within DisplayMode::Retry: partial telemetry only (0 full clears)
  ble.retry = 599;
  ui.setBle0AStatus(ble);
  now += 10;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(fcRetry + 1u, ui.fullClearCount(),
                                   "Retry countdown tick (600 -> 599) must NOT full clear");

  // Toggle retry 599 -> -1 within DisplayMode::Retry (non-Saver): MUST full clear to shift shortHint up
  ble.retry = -1;
  ble.retryOf = 0;
  ui.setBle0AStatus(ble);
  now += 10;
  TEST_ASSERT_TRUE(ui.tick(now));
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(fcRetry + 2u, ui.fullClearCount(),
                                   "Retry countdown disappear (599 -> -1) on Home::Status must full clear");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_r38_home_status_non_structural_flaps_zero_full_clear);
  RUN_TEST(test_r38_home_network_vpn_and_ip_flaps_zero_full_clear);
  RUN_TEST(test_r38_60s_idle_saver_activation_and_delayed_flaps_zero_full_clear);
  RUN_TEST(test_r38_tier2b_strip_sprite_tiling_zero_unbuffered_fallback);
  RUN_TEST(test_r27_wifi_config_read_nullptr_pass_zero_truncation_error);
  RUN_TEST(test_r38_saver_mode_transitions_and_identity_pixel_equivalent_to_fresh_draw);
  RUN_TEST(test_r38_retry_visibility_toggle_and_mining_retry_noop);
  return UNITY_END();
}
