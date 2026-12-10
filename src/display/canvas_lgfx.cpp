#include "display_dev.h"

#if defined(FRY_HAS_DISPLAY) && defined(FRY_HAS_LGFX)

#include <math.h>

#include FRY_INC_SYS(LovyanGFX.hpp)
#include FRY_INC_LIB(touch_cal.h)
#include FRY_INC_LIB(xpt2046_seq.h)
#include "assets/fry_fonts_vlw.h"
#include "assets/fry_logo_assets.h"

namespace fry_dispdev {

namespace {

#if defined(CONFIG_IDF_TARGET_ESP32S3)
const spi_host_device_t kTftHost = SPI2_HOST;
const spi_host_device_t kTouchHost = SPI3_HOST;
#else
const spi_host_device_t kTftHost = SPI2_HOST;  // HSPI: CYD display pins 14/13/12
const spi_host_device_t kTouchHost = SPI3_HOST;  // VSPI: CYD touch pins 25/32/39
#endif

// Exposes the protected "init() succeeded" flag of a LovyanGFX touch driver (LovyanGFX itself ignores init()'s result).
template <class T>
struct Inited : public T {
  const bool* initedPtr() const { return &this->_inited; }
};

// One LovyanGFX device whose panel and touch driver are chosen at runtime from the probe result.
class Dev : public lgfx::LGFX_Device {
 public:
  lgfx::Panel_ILI9341 ili;
  lgfx::Panel_ST7789 st89;
  lgfx::Panel_ST7735S st35;
  lgfx::Bus_SPI bus;
  lgfx::Light_PWM light;
  Inited<lgfx::Touch_XPT2046> xpt;
  Inited<lgfx::Touch_FT5x06> ft;
  Inited<lgfx::Touch_CST816S> cst;
  Inited<lgfx::Touch_GT911> gt;
  const bool* touchInited = nullptr;  // points at the active touch driver's init flag

  bool setup(const fry::disp::Info& info, const fry::disp::BoardPins& p, const DevPins& dev) {
    using fry::disp::Panel;
    using fry::disp::Touch;
    {
      auto cfg = bus.config();
      cfg.spi_host = kTftHost;
      cfg.spi_mode = 0;
      cfg.freq_write = 40000000;
      cfg.freq_read = 16000000;
      cfg.spi_3wire = false;
      cfg.use_lock = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = p.spiSck;
      cfg.pin_mosi = p.spiMosi;
      cfg.pin_miso = p.spiMiso;
      cfg.pin_dc = p.tftDc;
      bus.config(cfg);
    }
    lgfx::Panel_Device* panel = nullptr;
    switch (info.panel) {
      case Panel::ILI9341_240x320: panel = &ili; break;
      case Panel::ST7789_240x240:
      case Panel::ST7789_135x240: panel = &st89; break;
      case Panel::ST7735_128x160:
      case Panel::ST7735_80x160: panel = &st35; break;
      default: return false;
    }
    panel->setBus(&bus);
    {
      auto cfg = panel->config();
      cfg.pin_cs = p.tftCs;
      cfg.pin_rst = p.tftRst;
      cfg.pin_busy = -1;
      cfg.panel_width = info.width;
      cfg.panel_height = info.height;
      cfg.memory_width = info.width;
      cfg.memory_height = info.height;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      cfg.offset_rotation = 0;
      cfg.readable = true;
      cfg.invert = info.panel == Panel::ST7789_240x240 || info.panel == Panel::ST7789_135x240;
      cfg.rgb_order = false;
      cfg.dlen_16bit = false;
      cfg.bus_shared = false;
      panel->config(cfg);
    }
    if (p.tftBl >= 0) {
      auto cfg = light.config();
      cfg.pin_bl = p.tftBl;
      cfg.invert = false;
      cfg.freq = 12000;
      cfg.pwm_channel = 7;
      light.config(cfg);
      panel->setLight(&light);
    }
    if (info.touch == Touch::XPT2046) {
      auto cfg = xpt.config();
      cfg.x_min = 300;
      cfg.x_max = 3900;
      cfg.y_min = 200;
      cfg.y_max = 3700;
      cfg.pin_int = p.touchIrq;
      cfg.bus_shared = false;
      cfg.offset_rotation = 6;
      cfg.spi_host = kTouchHost;
      cfg.freq = 1000000;
      cfg.pin_sclk = dev.xptClk >= 0 ? dev.xptClk : p.spiSck;
      cfg.pin_mosi = dev.xptMosi >= 0 ? dev.xptMosi : p.spiMosi;
      cfg.pin_miso = dev.xptMiso >= 0 ? dev.xptMiso : p.spiMiso;
      cfg.pin_cs = p.touchCs;
      xpt.config(cfg);
      panel->setTouch(&xpt);
      touchInited = xpt.initedPtr();
    } else if (info.touch != Touch::None) {
      const int sda = p.touchSda >= 0 ? p.touchSda : p.sda;
      const int scl = p.touchScl >= 0 ? p.touchScl : p.scl;
      lgfx::ITouch* t = nullptr;
      if (info.touch == Touch::FT6236) {
        auto cfg = ft.config();
        cfg.i2c_addr = info.touchAddr ? info.touchAddr : 0x38;
        cfg.i2c_port = 1;
        cfg.pin_sda = sda;
        cfg.pin_scl = scl;
        cfg.pin_int = p.touchIrq;
        cfg.freq = 400000;
        cfg.x_min = 0;
        cfg.x_max = info.width - 1;
        cfg.y_min = 0;
        cfg.y_max = info.height - 1;
        cfg.bus_shared = false;
        ft.config(cfg);
        t = &ft;
        touchInited = ft.initedPtr();
      } else if (info.touch == Touch::CST816S) {
        auto cfg = cst.config();
        cfg.i2c_addr = info.touchAddr ? info.touchAddr : 0x15;
        cfg.i2c_port = 1;
        cfg.pin_sda = sda;
        cfg.pin_scl = scl;
        cfg.pin_int = p.touchIrq;
        cfg.pin_rst = p.touchRst;
        cfg.freq = 400000;
        cfg.x_min = 0;
        cfg.x_max = info.width - 1;
        cfg.y_min = 0;
        cfg.y_max = info.height - 1;
        cfg.bus_shared = false;
        cst.config(cfg);
        t = &cst;
        touchInited = cst.initedPtr();
      } else {
        auto cfg = gt.config();
        cfg.i2c_addr = info.touchAddr ? info.touchAddr : 0x5D;
        cfg.i2c_port = 1;
        cfg.pin_sda = sda;
        cfg.pin_scl = scl;
        cfg.pin_int = p.touchIrq;
        cfg.pin_rst = p.touchRst;
        cfg.freq = 400000;
        cfg.x_min = 0;
        cfg.x_max = info.width - 1;
        cfg.y_min = 0;
        cfg.y_max = info.height - 1;
        cfg.bus_shared = false;
        gt.config(cfg);
        t = &gt;
        touchInited = gt.initedPtr();
      }
      panel->setTouch(t);
    }
    setPanel(panel);
    return true;
  }
};

class LgfxCanvas : public fry::disp::Canvas {
 public:
  explicit LgfxCanvas(Dev& d) : d_(d), regionSprite_(&d) {
    d_.setTextWrap(false, false);
    d_.setTextDatum(lgfx::top_left);
    for (size_t i = 0; i < kFontCount; i++) {
      vlwWrappers_[i].set(kFryVlwFonts[i].data, kFryVlwFonts[i].len);
      vlwLoaded_[i] = vlwFonts_[i].loadFont(&vlwWrappers_[i]);
    }
  }
  void initRegionSprite() {
    spriteReady_ = false;
    spriteDepth_ = 0;
    spriteW_ = 0;
    spriteH_ = 0;
    spriteFallbacks_ = 0;

    // Tiered init-only sprite allocation (zero runtime heap churn).
    // Classic ESP32 DRAM0 caps max contiguous block near ~110-120 KiB at boot (live CYD measured
    // heap=130036 blk=77812 post-Wi-Fi), so Tier 1 clears >=64 KiB contiguous + >=112 KiB total
    // headroom for Wi-Fi/TLS/NimBLE, and Tier 2b/2c horizontal strip sprites (6-16 KiB) prevent
    // silent degradation to Tier 3 unbuffered direct-LCD fillRect flicker under heap fragmentation.
    struct SpriteTier {
      int16_t w;
      int16_t h;
      uint8_t depth;
      uint32_t minMaxAllocHeadroom;
      uint32_t minFreeHeadroom;
    };
    static const SpriteTier kTiers[] = {
        {128, 128, 16, 65536u, 114688u},  // Tier 1:  32,768 B (RGB565 full tile)
        {128, 128,  8, 40960u,  57344u},  // Tier 2:  16,384 B (RGB332 full tile)
        {128,  64, 16, 32768u,  49152u},  // Tier 2b: 16,384 B (RGB565 horizontal strip)
        {128,  64,  8, 24576u,  32768u},  // Tier 2b:  8,192 B (RGB332 horizontal strip)
        {128,  48,  8, 16384u,  24576u},  // Tier 2c:  6,144 B (RGB332 compact strip)
    };

    for (size_t i = 0; i < sizeof(kTiers) / sizeof(kTiers[0]) && !spriteReady_; i++) {
      const SpriteTier& t = kTiers[i];
      const uint32_t bytes = (uint32_t)t.w * (uint32_t)t.h * (uint32_t)(t.depth / 8u);
      const uint32_t freeNow = ESP.getFreeHeap();
      const uint32_t maxAllocNow = ESP.getMaxAllocHeap();
      if (maxAllocNow >= (bytes + t.minMaxAllocHeadroom) && freeNow >= (bytes + t.minFreeHeadroom)) {
        regionSprite_.setColorDepth(t.depth);
        if (regionSprite_.createSprite(t.w, t.h) != nullptr) {
          spriteReady_ = true;
          spriteDepth_ = t.depth;
          spriteW_ = t.w;
          spriteH_ = t.h;
        } else {
          regionSprite_.deleteSprite();
        }
      }
    }

    // Tier 3: Direct fallback (no sprite allocation).
    if (!spriteReady_) {
      regionSprite_.deleteSprite();
      spriteDepth_ = 0;
      spriteW_ = 0;
      spriteH_ = 0;
    } else {
      regionSprite_.setTextWrap(false, false);
      regionSprite_.setTextDatum(lgfx::top_left);
    }

    const uint32_t freePost = ESP.getFreeHeap();
    const uint32_t minFreePost = ESP.getMinFreeHeap();
    const uint32_t maxAllocPost = ESP.getMaxAllocHeap();
    if (spriteReady_) {
      const uint32_t bytes = (uint32_t)spriteW_ * (uint32_t)spriteH_ * (uint32_t)(spriteDepth_ / 8u);
      Serial.printf("[ui] region sprite ready depth=%d w=%d h=%d bytes=%u free_heap=%u min_free_heap=%u max_alloc=%u\n",
                    (int)spriteDepth_, (int)spriteW_, (int)spriteH_, (unsigned)bytes,
                    (unsigned)freePost, (unsigned)minFreePost, (unsigned)maxAllocPost);
    } else {
      Serial.printf("[ui] region sprite fallback=direct free_heap=%u min_free_heap=%u max_alloc=%u\n",
                    (unsigned)freePost, (unsigned)minFreePost, (unsigned)maxAllocPost);
    }
  }
  uint16_t width() const override { return d_.width(); }
  uint16_t height() const override { return d_.height(); }
  bool mono() const override { return false; }
  bool hasSmooth() const override { return true; }
  uint8_t spriteDepth() const { return spriteDepth_; }
  int16_t maxRegionW() const override { return spriteReady_ ? spriteW_ : kMaxRegionW; }
  int16_t maxRegionH() const override { return spriteReady_ ? spriteH_ : kMaxRegionH; }
  uint32_t spriteFallbackCount() const override { return spriteFallbacks_; }
  uint16_t spriteW() const { return (uint16_t)spriteW_; }
  uint16_t spriteH() const { return (uint16_t)spriteH_; }
  void beginBatch() override {
    batchDepth_++;
  }
  void endBatch() override {
    if (batchDepth_ > 0) {
      batchDepth_--;
      if (batchDepth_ == 0 && spiBatchActive_) {
        d_.endWrite();
        spiBatchActive_ = false;
      }
    }
  }
  bool beginRegion(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t bg) override {
    if (inRegion_) endRegion();
    if (w <= 0 || h <= 0) return false;
    if (!spriteReady_ || w > spriteW_ || h > spriteH_) {
      spriteFallbacks_++;
      return false;
    }
    regX_ = x;
    regY_ = y;
    regW_ = w;
    regH_ = h;
    regionSprite_.clearClipRect();
    regionSprite_.setClipRect(0, 0, regW_, regH_);
    regionSprite_.fillRect(0, 0, regW_, regH_, col(bg));
    inRegion_ = true;
    return true;
  }
  void endRegion() override {
    if (!inRegion_) return;
    regionSprite_.clearClipRect();
    inRegion_ = false;
    const bool batched = (batchDepth_ > 0);
    if (batched) ensureSpiBatch();
    else d_.startWrite();
    d_.setClipRect(regX_, regY_, regW_, regH_);
    regionSprite_.pushSprite(&d_, regX_, regY_);
    d_.waitDMA();
    d_.clearClipRect();
    if (!batched) d_.endWrite();
  }
  void setClip(int16_t x, int16_t y, int16_t w, int16_t h) override {
    if (inRegion_) {
      int16_t lx = (int16_t)(x - regX_);
      int16_t ly = (int16_t)(y - regY_);
      int16_t rx = (int16_t)(lx + w);
      int16_t ry = (int16_t)(ly + h);
      if (lx < 0) lx = 0;
      if (ly < 0) ly = 0;
      if (rx > regW_) rx = regW_;
      if (ry > regH_) ry = regH_;
      const int16_t cw = (rx > lx) ? (int16_t)(rx - lx) : 0;
      const int16_t ch = (ry > ly) ? (int16_t)(ry - ly) : 0;
      regionSprite_.setClipRect(lx, ly, cw, ch);
      return;
    }
    d_.setClipRect(x, y, w, h);
  }
  void clearClip() override {
    if (inRegion_) {
      regionSprite_.setClipRect(0, 0, regW_, regH_);
      return;
    }
    d_.clearClipRect();
  }
  void clear(uint16_t c) override {
    if (inRegion_) {
      regionSprite_.clearClipRect();
      inRegion_ = false;
    }
    ensureSpiBatch();
    d_.fillScreen(col(c));
  }
  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) override {
    target().fillRect(tx(x), ty(y), w, h, col(c));
  }
  void drawPixel(int16_t x, int16_t y, uint16_t c) override { target().drawPixel(tx(x), ty(y), col(c)); }
  void drawText(int16_t x, int16_t y, const char* s, uint8_t size, uint16_t fg, uint16_t bg) override {
    auto& t = target();
    t.setFont(&fonts::Font0);  // 6x8 cell, the metric legacy V1 layout assumes
    t.setTextSize(size);
    t.setTextColor(col(fg), col(bg));
    t.setCursor(tx(x), ty(y));
    t.print(s);
  }
  void drawBitmap1(int16_t x, int16_t y, const uint8_t* bits, int16_t w, int16_t h, uint16_t fg) override {
    target().drawBitmap(tx(x), ty(y), bits, w, h, col(fg));
  }
  void fillRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint16_t c) override {
    if (w <= 0 || h <= 0) return;
    auto& t = target();
    if (r <= 0) {
      t.fillRect(tx(x), ty(y), w, h, col(c));
      return;
    }
    t.fillSmoothRoundRect(tx(x), ty(y), w, h, r, col(c));
  }
  void drawRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint16_t c) override {
    if (w < 2 || h < 2) return;
    auto& t = target();
    if (r <= 0) {
      t.drawRect(tx(x), ty(y), w, h, col(c));
      return;
    }
    t.drawRoundRect(tx(x), ty(y), w, h, r, col(c));
  }
  void fillCircle(int16_t x, int16_t y, int16_t r, uint16_t c) override {
    auto& t = target();
    if (r <= 0) {
      t.drawPixel(tx(x), ty(y), col(c));
      return;
    }
    t.fillSmoothCircle(tx(x), ty(y), r, col(c));
  }
  void fillTriangle(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint16_t c) override {
    target().fillTriangle(tx(x0), ty(y0), tx(x1), ty(y1), tx(x2), ty(y2), col(c));
  }
  void drawArc(int16_t x, int16_t y, int16_t rOut, int16_t rIn, float a0, float a1, uint16_t fg, uint16_t bg,
               bool roundEnds = true) override {
    (void)bg;
    (void)roundEnds;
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
    const lgfx::rgb565_t fgCol = col(fg);
    constexpr float kDegToRad = 3.14159265f / 180.0f;
    const int32_t offX = inRegion_ ? (int32_t)regX_ : 0;
    const int32_t offY = inRegion_ ? (int32_t)regY_ : 0;
    float prevRad = a0 * kDegToRad;
    int32_t px = (int32_t)lroundf((float)x + cosf(prevRad) * rm) - offX;
    int32_t py = (int32_t)lroundf((float)y + sinf(prevRad) * rm) - offY;
    auto& t = target();
    const bool direct = !inRegion_ && (batchDepth_ == 0);
    if (direct) d_.startWrite();
    for (int i = 1; i <= steps; i++) {
      const float curRad = (a0 + span * ((float)i / (float)steps)) * kDegToRad;
      const int32_t nx = (int32_t)lroundf((float)x + cosf(curRad) * rm) - offX;
      const int32_t ny = (int32_t)lroundf((float)y + sinf(curRad) * rm) - offY;
      t.drawWideLine(px, py, nx, ny, hw, fgCol);
      px = nx;
      py = ny;
    }
    if (direct) d_.endWrite();
  }
  void drawWideLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, float r, uint16_t c) override {
    target().drawWideLine(tx(x0), ty(y0), tx(x1), ty(y1), r, col(c));
  }
  void drawStyledText(int16_t x, int16_t y, const char* s, fry::disp::FontRole role, uint16_t fg, uint16_t bg,
                      fry::disp::TextAlign align = fry::disp::TextAlign::Left, int16_t padW = 0) override {
    if (!s) return;
    auto& t = target();
    selectRole(t, role);
    const int16_t tw = (int16_t)t.textWidth(s);
    int16_t dx = tx(x);
    if (align == fry::disp::TextAlign::Center) dx = (int16_t)(dx - tw / 2);
    else if (align == fry::disp::TextAlign::Right) dx = (int16_t)(dx - tw);
    t.setTextColor(col(fg), col(bg));
    if (padW > 0) t.setTextPadding((uint16_t)padW);
    t.drawString(s, dx, ty(y));
    if (padW > 0) t.setTextPadding(0);
  }
  int16_t measureStyledText(const char* s, fry::disp::FontRole role) const override {
    if (!s) return 0;
    selectRole(d_, role);
    return (int16_t)d_.textWidth(s);
  }
  int16_t styledFontHeight(fry::disp::FontRole role) const override {
    selectRole(d_, role);
    const int16_t h = (int16_t)d_.fontHeight();
    return h > 0 ? h : 12;
  }
  void drawAlphaMask(int16_t x, int16_t y, const uint8_t* a8, int16_t w, int16_t h, uint16_t fg,
                     uint16_t bg) override {
    if (!a8 || w <= 0 || h <= 0) return;
    lgfx::rgb565_t row[64];
    auto& t = target();
    const int16_t dx = tx(x);
    const int16_t dy = ty(y);
    const bool direct = !inRegion_ && (batchDepth_ == 0);
    if (direct) d_.startWrite();
    for (int16_t yy = 0; yy < h; yy++) {
      int16_t rem = w;
      int16_t off = 0;
      while (rem > 0) {
        const int16_t chunk = rem > 64 ? 64 : rem;
        for (int16_t i = 0; i < chunk; i++) {
          const uint8_t a = pgm_read_byte(a8 + (size_t)yy * (size_t)w + (size_t)(off + i));
          row[i] = col(blend565(fg, bg, a));
        }
        t.pushImage(dx + off, dy + yy, chunk, 1, row);
        off += chunk;
        rem -= chunk;
      }
    }
    if (direct) d_.endWrite();
  }
  void drawLogoMark(int16_t cx, int16_t cy, int16_t size, uint16_t fg, uint16_t bg) override {
    (void)fg;
    const RleLogoAsset& asset = (size <= 22) ? kFryLogoMark20 : kFryLogoMark28;
    drawRleLogo((int16_t)(cx - asset.w / 2), (int16_t)(cy - asset.h / 2), asset, bg);
  }
  void drawLogoFull(int16_t x, int16_t y, uint16_t bg) override {
    drawRleLogo(x, y, kFryLogoFull120, bg);
  }
  void flush() override {}

 private:
  static constexpr size_t kFontCount = (size_t)fry::disp::FontRole::Count;
  static constexpr int16_t kMaxRegionW = 128;
  static constexpr int16_t kMaxRegionH = 128;
  void ensureSpiBatch() {
    if (batchDepth_ > 0 && !spiBatchActive_) {
      d_.startWrite();
      spiBatchActive_ = true;
    }
  }
  lgfx::LovyanGFX& target() {
    if (!inRegion_) {
      ensureSpiBatch();
      return static_cast<lgfx::LovyanGFX&>(d_);
    }
    return static_cast<lgfx::LovyanGFX&>(regionSprite_);
  }
  int16_t tx(int16_t x) const { return inRegion_ ? (int16_t)(x - regX_) : x; }
  int16_t ty(int16_t y) const { return inRegion_ ? (int16_t)(y - regY_) : y; }
  static lgfx::rgb565_t col(uint16_t c) {
    lgfx::rgb565_t v;
    v.raw = c;
    return v;
  }
  static uint16_t blend565(uint16_t fg, uint16_t bg, uint8_t a8) {
    if (a8 == 0) return bg;
    if (a8 == 255) return fg;
    const uint32_t fr = (fg >> 11) & 0x1Fu, fg6 = (fg >> 5) & 0x3Fu, fb = fg & 0x1Fu;
    const uint32_t br = (bg >> 11) & 0x1Fu, bg6 = (bg >> 5) & 0x3Fu, bb = bg & 0x1Fu;
    const uint32_t inv = 255u - a8;
    const uint32_t r = (fr * a8 + br * inv + 127u) / 255u;
    const uint32_t g = (fg6 * a8 + bg6 * inv + 127u) / 255u;
    const uint32_t b = (fb * a8 + bb * inv + 127u) / 255u;
    return (uint16_t)((r << 11) | (g << 5) | b);
  }
  static uint16_t blend565A4(uint16_t fg, uint16_t bg, uint8_t a4) {
    if (a4 == 0) return bg;
    if (a4 >= 15) return fg;
    const uint32_t fr = (fg >> 11) & 0x1Fu, fg6 = (fg >> 5) & 0x3Fu, fb = fg & 0x1Fu;
    const uint32_t br = (bg >> 11) & 0x1Fu, bg6 = (bg >> 5) & 0x3Fu, bb = bg & 0x1Fu;
    const uint32_t inv = 15u - a4;
    const uint32_t r = (fr * a4 + br * inv + 7u) / 15u;
    const uint32_t g = (fg6 * a4 + bg6 * inv + 7u) / 15u;
    const uint32_t b = (fb * a4 + bb * inv + 7u) / 15u;
    return (uint16_t)((r << 11) | (g << 5) | b);
  }
  void drawRleLogo(int16_t x, int16_t y, const RleLogoAsset& asset, uint16_t bg) {
    if (asset.w == 0 || asset.h == 0 || asset.w > 128) return;
    lgfx::rgb565_t rowBuf[128];
    const lgfx::rgb565_t bgCol = col(bg);
    uint32_t pos = 0;
    int16_t rx = 0, ry = 0;
    auto& t = target();
    const int16_t dx = tx(x);
    const int16_t dy = ty(y);
    const bool direct = !inRegion_ && (batchDepth_ == 0);
    if (direct) d_.startWrite();
    while (pos < asset.len && ry < (int16_t)asset.h) {
      const uint8_t tag = pgm_read_byte(asset.data + pos++);
      uint16_t count = 0;
      lgfx::rgb565_t px = bgCol;
      if (tag < 0x80u) {
        count = (uint16_t)(tag + 1u);
        px = bgCol;
      } else if (tag >= 0xC0u) {
        if (pos + 1 >= asset.len) break;
        const uint16_t c565 = (uint16_t)((pgm_read_byte(asset.data + pos) << 8) | pgm_read_byte(asset.data + pos + 1));
        pos += 2;
        count = (uint16_t)((tag & 0x3Fu) + 1u);
        px = col(c565);
      } else {
        if (pos + 1 >= asset.len) break;
        const uint16_t c565 = (uint16_t)((pgm_read_byte(asset.data + pos) << 8) | pgm_read_byte(asset.data + pos + 1));
        pos += 2;
        count = 1u;
        px = col(blend565A4(c565, bg, (uint8_t)(tag & 0x0Fu)));
      }
      while (count > 0 && ry < (int16_t)asset.h) {
        const int16_t room = (int16_t)asset.w - rx;
        const int16_t take = (int16_t)(count < (uint16_t)room ? count : (uint16_t)room);
        for (int16_t k = 0; k < take; k++) rowBuf[rx + k] = px;
        rx += take;
        count -= (uint16_t)take;
        if (rx >= (int16_t)asset.w) {
          t.pushImage(dx, dy + ry, asset.w, 1, rowBuf);
          rx = 0;
          ry++;
        }
      }
    }
    if (direct) d_.endWrite();
  }
  void selectRole(lgfx::LovyanGFX& t, fry::disp::FontRole role) const {
    const size_t idx = ((size_t)role < kFontCount) ? (size_t)role : 0u;
    if (vlwLoaded_[idx]) {
      t.setFont(&vlwFonts_[idx]);
      t.setTextSize(1);
    } else {
      t.setFont(&fonts::Font0);
      t.setTextSize(role == fry::disp::FontRole::HeadingLg ? 2 : 1);
    }
  }
  Dev& d_;
  lgfx::LGFX_Sprite regionSprite_;
  bool spriteReady_ = false;
  uint8_t spriteDepth_ = 0;
  int16_t spriteW_ = 0;
  int16_t spriteH_ = 0;
  uint32_t spriteFallbacks_ = 0;
  uint8_t batchDepth_ = 0;
  bool spiBatchActive_ = false;
  bool inRegion_ = false;
  int16_t regX_ = 0, regY_ = 0, regW_ = 0, regH_ = 0;
  lgfx::PointerWrapper vlwWrappers_[kFontCount];
  lgfx::VLWfont vlwFonts_[kFontCount];
  bool vlwLoaded_[kFontCount] = {};
};

#if defined(FRY_UI_TEST_CMD)
// Bench-image test injection (src/ui/ui_test_cmd.cpp). A scripted press/release replaces the XPT2046 read at the TouchHal boundary:
// the injected point goes through the SAME software calibration, debounce, hit test, state change and redraw as a finger would.
struct Inject {
  bool active = false, hold = false, screenSpace = false, done = false;
  int16_t x = 0, y = 0;
  uint16_t z = 0;
  uint8_t pressLeft = 0, releaseLeft = 0;
};
Inject g_inj;
uint32_t g_edges = 0;  // rising edges of the real (non-injected) panel
bool g_lastDown = false;
const uint16_t kMinZ = 300;  // injected pressure below this is "no touch" (the panel's own threshold is inside LovyanGFX)
#endif

class LgfxTouch : public fry::ui::TouchHal {
 public:
  explicit LgfxTouch(Dev& d) : d_(d) {}
  bool read(fry::ui::TouchPoint& o) override {
#if defined(FRY_UI_TEST_CMD)
    if (g_inj.active) {
      bool press = false;
      if (g_inj.hold || g_inj.pressLeft > 0) {
        press = g_inj.z >= kMinZ;
        if (!g_inj.hold) g_inj.pressLeft--;
      } else if (g_inj.releaseLeft > 0) {
        if (--g_inj.releaseLeft == 0) {
          g_inj.active = false;
          g_inj.done = true;
        }
      } else {
        g_inj.active = false;
        g_inj.done = true;
      }
      o.pressed = press;
      if (press) {
        int16_t ix = g_inj.x, iy = g_inj.y;
        if (!g_inj.screenSpace && calOk_) fry::ui::calApply(A_, &ix, &iy, d_.width(), d_.height());
        o.x = ix;
        o.y = iy;
      }
      return true;
    }
#endif
    int32_t x = 0, y = 0;
    const bool rawDown = d_.getTouch(&x, &y);
    bool down = false;
    if (!hwPressed_) {
      if (rawDown) {
        if (++hwPressStreak_ >= 2) {
          hwPressed_ = true;
          hwReleaseStreak_ = 0;
          down = true;
        }
      } else {
        hwPressStreak_ = 0;
      }
    } else {
      if (rawDown) {
        hwReleaseStreak_ = 0;
        down = true;
      } else {
        down = false;
        if (++hwReleaseStreak_ >= 2) {
          hwPressed_ = false;
          hwPressStreak_ = 0;
          hwReleaseStreak_ = 0;
        }
      }
    }
#if defined(FRY_UI_TEST_CMD)
    if (down && !g_lastDown) g_edges++;
    g_lastDown = down;
#endif
    o.pressed = down;
    if (down) {
      int16_t ix = (int16_t)x, iy = (int16_t)y;
      if (calOk_) fry::ui::calApply(A_, &ix, &iy, d_.width(), d_.height());
      o.x = ix;
      o.y = iy;
    }
    return true;
  }
  void setCal(const int16_t cal[8], int W, int H) { calOk_ = fry::ui::calFit(cal, W, H, A_); }
#if defined(FRY_UI_TEST_CMD)
  bool mapThroughCal(int16_t* x, int16_t* y) const {
    if (calOk_) fry::ui::calApply(A_, x, y, d_.width(), d_.height());
    return calOk_;
  }
#endif

 private:
  Dev& d_;
  float A_[6] = {1, 0, 0, 0, 1, 0};
  bool calOk_ = false;
  uint8_t hwPressStreak_ = 0;
  uint8_t hwReleaseStreak_ = 0;
  bool hwPressed_ = false;
};

Dev* s_dev = nullptr;
LgfxCanvas* s_canvas = nullptr;
LgfxTouch* s_touch = nullptr;
bool s_hasTouch = false;
bool s_touchInitOk = false;

}  // namespace

bool lgfxInit(const fry::disp::Info& info, const fry::disp::BoardPins& pins, const DevPins& dev) {
  if (s_canvas) return true;
  s_dev = new Dev();
  if (!s_dev->setup(info, pins, dev)) return false;
  if (!s_dev->init()) return false;
  // Landscape on the tall panels; the UI layout follows width()/height().
  if (info.height > info.width) s_dev->setRotation(1);
  s_dev->setBrightness(255);
  {
    lgfx::rgb565_t bg;
    bg.raw = 0x0841;  // Fry background (#09090B), not pure black
    s_dev->fillScreen(bg);
  }
  s_canvas = new LgfxCanvas(*s_dev);
  s_canvas->initRegionSprite();
  s_hasTouch = info.touch != fry::disp::Touch::None;
  if (s_hasTouch) {
    s_touch = new LgfxTouch(*s_dev);
    // LovyanGFX runs the touch driver's init() inside s_dev->init() and drops its result; read the driver's own flag so a dead touch
    // controller shows up in the boot log instead of as a UI that silently never answers.
    s_touchInitOk = s_dev->touchInited && *s_dev->touchInited;
    Serial.printf("[ui] touch init %s controller=%s\n", s_touchInitOk ? "OK" : "FAIL", fry::disp::touchName(info.touch));
  }
  return true;
}

fry::disp::Canvas* lgfxCanvas() { return s_canvas; }
fry::ui::TouchHal* lgfxTouch() { return s_hasTouch ? s_touch : nullptr; }
void lgfxSetBrightness(uint8_t pct) {
  if (s_dev) s_dev->setBrightness((uint8_t)((uint32_t)pct * 255 / 100));
}
void lgfxSetRotation(uint8_t rot) {
  if (s_dev) s_dev->setRotation(rot);
}
void lgfxApplyCal(const int16_t cal[8]) {
  if (s_touch && s_dev) s_touch->setCal(cal, s_dev->width(), s_dev->height());
}

#if defined(FRY_UI_TEST_CMD)
bool lgfxTouchInitOk() { return s_touchInitOk; }
uint8_t lgfxSpriteDepth() { return s_canvas ? s_canvas->spriteDepth() : 0u; }
uint32_t lgfxSpriteFallbacks() { return s_canvas ? s_canvas->spriteFallbackCount() : 0u; }
uint16_t lgfxSpriteW() { return s_canvas ? s_canvas->spriteW() : 0u; }
uint16_t lgfxSpriteH() { return s_canvas ? s_canvas->spriteH() : 0u; }

void lgfxTestTap(int16_t x, int16_t y, uint16_t z, bool screenSpace) {
  g_inj = Inject();
  g_inj.active = true;
  g_inj.screenSpace = screenSpace;
  g_inj.x = x;
  g_inj.y = y;
  g_inj.z = z;
  g_inj.pressLeft = 4;
  g_inj.releaseLeft = 4;
}
void lgfxTestPress(int16_t x, int16_t y, uint16_t z, bool screenSpace) {
  lgfxTestTap(x, y, z, screenSpace);
  g_inj.hold = true;
}
void lgfxTestRelease() {
  if (!g_inj.active) return;
  g_inj.hold = false;
  g_inj.pressLeft = 0;
  g_inj.releaseLeft = 4;
}
bool lgfxTestInjectActive() { return g_inj.active; }
bool lgfxTestInjectDone() {
  const bool d = g_inj.done;
  return d;
}
void lgfxTestInjectClear() { g_inj.done = false; }
void lgfxTestInjectAbort() { g_inj = Inject(); }
uint32_t lgfxTestEdges() { return g_edges; }
bool lgfxTestMapCal(int16_t* x, int16_t* y) { return s_touch ? s_touch->mapThroughCal(x, y) : false; }
bool lgfxTestPixel(int16_t x, int16_t y, uint8_t* r, uint8_t* g, uint8_t* b) {
  if (!s_dev) return false;
  const lgfx::bgr888_t c = s_dev->readPixelRGB(x, y);
  *r = c.r;
  *g = c.g;
  *b = c.b;
  return true;
}

bool lgfxTestReadRow565(int16_t y, uint16_t* out, int16_t w) {
  if (!s_dev || !out || y < 0 || y >= s_dev->height() || w <= 0 || w > s_dev->width()) return false;
  for (int16_t x = 0; x < w; x++) {
    const lgfx::bgr888_t c = s_dev->readPixelRGB(x, y);
    out[x] = (uint16_t)(((uint16_t)(c.r & 0xF8u) << 8) | ((uint16_t)(c.g & 0xFCu) << 3) | ((uint16_t)c.b >> 3));
  }
  return true;
}

// One XPT2046 read cycle over the SAME SPI3 host / pins LovyanGFX uses (lgfx::spi, CS toggled here): no pin is re-muxed. Two bytes per
// command (the result of command i shifts out during bytes 2i+1 / 2i+2, exactly like Touch_XPT2046::getTouchRaw), last command 0x80.
bool lgfxTestTouchHw(TestTouchHw& o) {
  memset(&o, 0, sizeof(o));
  o.penirqBefore = o.penirqAfter = -1;
  if (!s_dev || !s_dev->touchInited || s_dev->touchInited != s_dev->xpt.initedPtr() || !*s_dev->touchInited) return false;
  const auto cfg = s_dev->xpt.config();
  if (cfg.pin_int >= 0) o.penirqBefore = lgfx::gpio_in(cfg.pin_int) ? 1 : 0;
  // Y, Z1, X, Z2, then 10 TEMP0 conversions (the first two after the reference comes on are settling and discarded, the other 8 are reduced
  // to their median: one conversion is noisy), VBAT, then the power-down command. Result of the command at index c is v(c+1).
  constexpr int kTemp = 10, kT0 = 8, kVb = kT0 + 2 * kTemp, kLast = kVb + 2;
  uint8_t b[kLast + 1] = {0x91, 0, 0xB1, 0, 0xD1, 0, 0xC1, 0};
  for (int i = 0; i < kTemp; i++) b[kT0 + 2 * i] = 0x87;
  b[kVb] = 0xA7;
  b[kLast] = 0x80;
  o.lastCmd = b[kLast];
  lgfx::spi::beginTransaction(cfg.spi_host, cfg.freq, 0);
  if (cfg.pin_cs >= 0) lgfx::gpio_lo(cfg.pin_cs);
  lgfx::spi::readBytes(cfg.spi_host, b, sizeof(b));
  if (cfg.pin_cs >= 0) lgfx::gpio_hi(cfg.pin_cs);
  lgfx::spi::endTransaction(cfg.spi_host);
  if (cfg.pin_int >= 0) o.penirqAfter = lgfx::gpio_in(cfg.pin_int) ? 1 : 0;
  auto v = [&](int i) { return (uint16_t)(((b[i] << 8) | b[i + 1]) >> 3); };
  o.y = v(1);
  o.z1 = v(3);
  o.x = v(5);
  o.z2 = v(7);
  uint16_t temps[kTemp - 2];
  for (int i = 2; i < kTemp; i++) temps[i - 2] = v(kT0 + 2 * i + 1);
  o.temp0 = fry_xpt::median(temps, kTemp - 2);
  o.vbat = v(kVb + 1);
  o.z = 0x3200 + (int)o.y - (int)o.x + (((b[3] << 8 | b[4]) - (b[7] << 8 | b[8])) >> 1);
  o.ok = true;
  return true;
}
#endif

}  // namespace fry_dispdev

#endif
