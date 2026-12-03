#include "display_dev.h"

#if defined(FRY_HAS_DISPLAY) && defined(FRY_HAS_LGFX)

#include FRY_INC_SYS(LovyanGFX.hpp)
#include FRY_INC_LIB(touch_cal.h)
#include FRY_INC_LIB(xpt2046_seq.h)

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
  explicit LgfxCanvas(Dev& d) : d_(d) {}
  uint16_t width() const override { return d_.width(); }
  uint16_t height() const override { return d_.height(); }
  bool mono() const override { return false; }
  void clear(uint16_t c) override { d_.fillScreen(col(c)); }
  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) override { d_.fillRect(x, y, w, h, col(c)); }
  void drawPixel(int16_t x, int16_t y, uint16_t c) override { d_.drawPixel(x, y, col(c)); }
  void drawText(int16_t x, int16_t y, const char* s, uint8_t size, uint16_t fg, uint16_t bg) override {
    d_.setFont(&fonts::Font0);  // 6x8 cell, the metric the layout assumes
    d_.setTextSize(size);
    d_.setTextColor(col(fg), col(bg));
    d_.setCursor(x, y);
    d_.print(s);
  }
  void drawBitmap1(int16_t x, int16_t y, const uint8_t* bits, int16_t w, int16_t h, uint16_t fg) override {
    d_.drawBitmap(x, y, bits, w, h, col(fg));
  }
  void flush() override {}

 private:
  static lgfx::rgb565_t col(uint16_t c) {
    lgfx::rgb565_t v;
    v.raw = c;
    return v;
  }
  Dev& d_;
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
    const bool down = d_.getTouch(&x, &y);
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
