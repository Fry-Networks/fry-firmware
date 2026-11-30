// Fry Networks palette on the touch UI / animator: the locked RGB565 table (frynetworks.com custom vars), WCAG contrast of every
// text/background pair the real render path produces, and the mono (OLED) palette staying 0/1.
#include <math.h>
#include <stdio.h>
#include <unity.h>

#include "../support/rec_canvas.h"
#include "../support/ui_fakes.h"
#include "../../lib/fry_ui/ui_widgets.h"

using namespace fry;
using namespace fry::uitest;
using fry::ui::MinerState;

void setUp(void) {}
void tearDown(void) {}

struct Locked {
  const char* name;
  uint32_t hex;  // 0xRRGGBB
  uint16_t rgb565;
};
static const Locked kLocked[] = {
    {"BG", 0x09090B, 0x0841},      {"SURFACE", 0x141418, 0x10A3}, {"CARD", 0x232328, 0x2105},
    {"BORDER", 0x3C3C45, 0x39E8},  {"PRIMARY", 0xE5271C, 0xE123}, {"PRESSED", 0xFF3324, 0xF984},
    {"ACCENT", 0x00C49A, 0x0633},  {"TEXT", 0xEFECEA, 0xEF7D},    {"MUTED", 0x9B9793, 0x9CB2},
    {"WARN", 0xF0A500, 0xF520},    {"INFO", 0x4A9EFF, 0x4CFF},    {"ON_PRIMARY", 0xFFFFFF, 0xFFFF},
};
static const int kNLocked = (int)(sizeof(kLocked) / sizeof(kLocked[0]));

static uint16_t to565(uint32_t hex) {
  const uint32_t r = (hex >> 16) & 0xFF, g = (hex >> 8) & 0xFF, b = hex & 0xFF;
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
static double lin(uint32_t c8) {
  const double c = c8 / 255.0;
  return c <= 0.03928 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
static double lum(uint32_t hex) {
  return 0.2126 * lin((hex >> 16) & 0xFF) + 0.7152 * lin((hex >> 8) & 0xFF) + 0.0722 * lin(hex & 0xFF);
}
static double contrast(uint32_t a, uint32_t b) {
  double x = lum(a), y = lum(b);
  if (x < y) {
    const double t = x;
    x = y;
    y = t;
  }
  return (x + 0.05) / (y + 0.05);
}
static const Locked* byRgb(uint16_t v) {
  for (int i = 0; i < kNLocked; i++)
    if (kLocked[i].rgb565 == v) return &kLocked[i];
  return nullptr;
}
static uint32_t hexOf(const char* name) {
  for (int i = 0; i < kNLocked; i++)
    if (strcmp(kLocked[i].name, name) == 0) return kLocked[i].hex;
  return 0;
}

void test_locked_table_rgb565_is_the_conversion_of_its_hex() {
  for (int i = 0; i < kNLocked; i++) TEST_ASSERT_EQUAL_HEX16_MESSAGE(to565(kLocked[i].hex), kLocked[i].rgb565, kLocked[i].name);
}

void test_color_palette_uses_the_locked_values() {
  const ui::Pal p = ui::palette(false);
  TEST_ASSERT_EQUAL_HEX16(0x0841, p.bg);
  TEST_ASSERT_EQUAL_HEX16(0xEF7D, p.fg);
  TEST_ASSERT_EQUAL_HEX16(0x0633, p.accent);
  TEST_ASSERT_EQUAL_HEX16(0x0633, p.ok);
  TEST_ASSERT_EQUAL_HEX16(0xE123, p.err);
  TEST_ASSERT_EQUAL_HEX16(0xF520, p.warn);
  TEST_ASSERT_EQUAL_HEX16(0x9CB2, p.dim);
  TEST_ASSERT_EQUAL_HEX16(0x2105, p.btn);
}

#if defined(FRY_PAL_V2)
void test_color_palette_extended_fields() {
  const ui::Pal p = ui::palette(false);
  TEST_ASSERT_EQUAL_HEX16(0xE123, p.primary);
  TEST_ASSERT_EQUAL_HEX16(0xFFFF, p.onPrimary);
  TEST_ASSERT_EQUAL_HEX16(0xF984, p.pressed);
  TEST_ASSERT_EQUAL_HEX16(0x0841, p.pressedText);
  TEST_ASSERT_EQUAL_HEX16(0xF984, p.errText);
  TEST_ASSERT_EQUAL_HEX16(0x10A3, p.surface);
  TEST_ASSERT_EQUAL_HEX16(0x39E8, p.border);
}
#endif

void test_mono_palette_stays_0_and_1() {
  const ui::Pal p = ui::palette(true);
  TEST_ASSERT_EQUAL_HEX16(0, p.bg);
  TEST_ASSERT_EQUAL_HEX16(0, p.btn);
  TEST_ASSERT_EQUAL_HEX16(1, p.fg);
  TEST_ASSERT_EQUAL_HEX16(1, p.accent);
  TEST_ASSERT_EQUAL_HEX16(1, p.ok);
  TEST_ASSERT_EQUAL_HEX16(1, p.err);
  TEST_ASSERT_EQUAL_HEX16(1, p.warn);
  TEST_ASSERT_EQUAL_HEX16(1, p.dim);
#if defined(FRY_PAL_V2)
  TEST_ASSERT_TRUE(p.primary <= 1 && p.onPrimary <= 1 && p.pressed <= 1 && p.pressedText <= 1 && p.errText <= 1);
#endif
}

void test_declared_text_pairs_meet_4_5() {
  struct Pair { const char* fg; const char* bg; };
  static const Pair pairs[] = {{"TEXT", "BG"},       {"MUTED", "BG"},   {"ON_PRIMARY", "PRIMARY"}, {"ACCENT", "BG"},
                               {"TEXT", "CARD"},     {"MUTED", "CARD"}, {"WARN", "CARD"},          {"BG", "ACCENT"},
                               {"PRESSED", "BG"},    {"BG", "PRESSED"}, {"TEXT", "SURFACE"},       {"WARN", "BG"}};
  for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
    const double c = contrast(hexOf(pairs[i].fg), hexOf(pairs[i].bg));
    char msg[64];
    snprintf(msg, sizeof msg, "%s on %s = %.2f", pairs[i].fg, pairs[i].bg, c);
    TEST_ASSERT_TRUE_MESSAGE(c >= 4.5, msg);
  }
}

static void checkRecorded(const RecCanvas& c, const char* where) {
  char msg[96];
  for (int i = 0; i < c.nFills; i++) {
    snprintf(msg, sizeof msg, "%s: fill 0x%04X not in the locked palette", where, c.fills[i]);
    TEST_ASSERT_NOT_NULL_MESSAGE(byRgb(c.fills[i]), msg);
  }
  for (int i = 0; i < c.nText; i++) {
    const Locked* f = byRgb(c.textFg[i]);
    const Locked* b = byRgb(c.textBg[i]);
    snprintf(msg, sizeof msg, "%s: text 0x%04X on 0x%04X not in the locked palette", where, c.textFg[i], c.textBg[i]);
    TEST_ASSERT_TRUE_MESSAGE(f && b, msg);
    const double k = contrast(f->hex, b->hex);
    snprintf(msg, sizeof msg, "%s: text %s on %s = %.2f < 4.5", where, f->name, b->name, k);
    TEST_ASSERT_TRUE_MESSAGE(k >= 4.5, msg);
  }
}

struct PRig {
  RecCanvas canvas;
  FakeTouch touch;
  FakeStore store;
  FakeStatus status;
  FakeActions act;
  ui::TouchUI ui;
  uint32_t now = 1000;
  int W = 320, H = 240;
  PRig() : canvas(320, 240, false) {}
  void begin() { ui.begin(canvas, touch, store, status, act); }
  void step(int n = 1) {
    for (int i = 0; i < n; i++) {
      now += 20;
      ui.tick(now);
    }
  }
  void tapRect(const ui::Rect& r) {
    touch.tap(r.cx(), r.cy());
    step(3);
  }
};

void test_every_touch_screen_renders_only_locked_colors_with_4_5_contrast() {
  PRig r;
  r.act.addAp("HomeNet", -48, true);
  r.act.addAp("CafeOpen", -70, false);
  r.begin();
  r.step();
  checkRecorded(r.canvas, "FirstBoot");
  r.tapRect(ui::gridBtn(ui::kFirstContinue, 1, 3, r.W, r.H));
  checkRecorded(r.canvas, "SetupChoice");
  r.tapRect(ui::gridBtn(ui::kChoiceApp, 1, 3, r.W, r.H));
  checkRecorded(r.canvas, "AppQr");
  r.tapRect(ui::backBtn(r.W, r.H));
  r.tapRect(ui::gridBtn(ui::kChoiceScreen, 1, 3, r.W, r.H));
  r.step(80);
  checkRecorded(r.canvas, "WifiList");
  r.tapRect(ui::gridBtn(0, 1, 6, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_Keyboard, r.ui.screenId());
  checkRecorded(r.canvas, "Keyboard");
  r.tapRect(ui::kbFn(ui::kFnShift, r.W, r.H));
  r.tapRect(ui::kbFn(ui::kFnLayer, r.W, r.H));
  r.tapRect(ui::kbFn(ui::kFnShow, r.W, r.H));
  checkRecorded(r.canvas, "Keyboard layers");
  r.tapRect(ui::kbFn(ui::kFnOk, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_MinerKey, r.ui.screenId());
  r.tapRect(ui::kbFn(ui::kFnOk, r.W, r.H));  // invalid key -> field outline in the error colour
  checkRecorded(r.canvas, "MinerKey");
}

void test_dashboard_settings_reset_calibrate_ota_and_connect_failed() {
  PRig r;
  r.store.externalWrite("HomeNet", "pw", "FEM-" "0123456789abcdef" "ABCDEF0123456789");
  r.status.s.state = MinerState::Mining;
  r.begin();
  r.step();
  checkRecorded(r.canvas, "Dashboard");
  r.status.s.state = MinerState::OtaUpdating;
  r.status.s.otaPct = 40;
  strcpy(r.status.s.otaStage, "download");
  r.step(100);
  TEST_ASSERT_EQUAL_UINT8(ui::S_Ota, r.ui.screenId());
  checkRecorded(r.canvas, "Ota");
  r.status.s.state = MinerState::Mining;
  r.step(100);
  TEST_ASSERT_EQUAL_UINT8(ui::S_Dashboard, r.ui.screenId());
  r.tapRect(ui::dashSettingsBtn(r.W, r.H));
  checkRecorded(r.canvas, "Settings");
  // Pressed state: finger down on a button, not yet released.
  r.touch.push(ui::gridBtn(ui::kSetCheckOta, 2, 4, r.W, r.H).cx(), ui::gridBtn(ui::kSetCheckOta, 2, 4, r.W, r.H).cy(), true);
  r.canvas.resetRec();
  r.step(2);
  checkRecorded(r.canvas, "Settings pressed");
  {
    bool havePressedFill = false, havePressedText = false;
    for (int i = 0; i < r.canvas.nFills; i++) havePressedFill = havePressedFill || r.canvas.fills[i] == 0xF984;
    for (int i = 0; i < r.canvas.nText; i++)
      havePressedText = havePressedText || (r.canvas.textFg[i] == 0x0841 && r.canvas.textBg[i] == 0xF984);
    TEST_ASSERT_TRUE_MESSAGE(havePressedFill, "button under the finger is drawn with the pressed fill 0xF984");
    TEST_ASSERT_TRUE_MESSAGE(havePressedText, "pressed label is BG 0x0841 on 0xF984");
  }
  r.touch.push(0, 0, false);
  r.step(4);
  r.tapRect(ui::gridBtn(ui::kSetReset, 2, 4, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_ConfirmReset, r.ui.screenId());
  checkRecorded(r.canvas, "ConfirmReset");
  r.tapRect(ui::gridBtn(ui::kResetConfirm, 1, 3, r.W, r.H));
  checkRecorded(r.canvas, "ConfirmReset armed");
  r.tapRect(ui::gridBtn(ui::kResetCancel, 1, 3, r.W, r.H));
  r.tapRect(ui::gridBtn(ui::kSetCalibrate, 2, 4, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_Calibrate, r.ui.screenId());
  checkRecorded(r.canvas, "Calibrate");
  r.step(10);
  checkRecorded(r.canvas, "Calibrate");
}

void test_connect_failed_text_meets_contrast() {
  PRig r;
  r.act.addAp("CafeOpen", -70, false);
  strcpy(r.store.key, "FEM-" "0123456789abcdef" "ABCDEF0123456789");  // key stored, Wi-Fi not: open AP goes straight to Connecting
  r.status.s.state = MinerState::WifiConnecting;
  r.begin();
  r.step();
  r.tapRect(ui::gridBtn(ui::kFirstContinue, 1, 3, r.W, r.H));
  r.tapRect(ui::gridBtn(ui::kChoiceScreen, 1, 3, r.W, r.H));
  r.step(80);
  r.tapRect(ui::gridBtn(0, 1, 6, r.W, r.H));
  TEST_ASSERT_EQUAL_UINT8(ui::S_Connecting, r.ui.screenId());
  r.step(2400);  // past the 45 s connect timeout
  TEST_ASSERT_TRUE(r.canvas.hasText("Connect failed"));
  checkRecorded(r.canvas, "Connecting failed");
  bool errPair = false;
  for (int i = 0; i < r.canvas.nText; i++) errPair = errPair || (r.canvas.textFg[i] == 0xF984 && r.canvas.textBg[i] == 0x0841);
  TEST_ASSERT_TRUE_MESSAGE(errPair, "error text is drawn 0xF984 on 0x0841 (5.45:1), not 0xE123 (4.39:1)");
}

void test_animator_states_render_locked_colors_with_4_5_contrast() {
  for (int st = 0; st <= (int)MinerState::Error; st++) {
    RecCanvas c(320, 240, false);
    FakeStatus s;
    s.s.state = (MinerState)st;
    s.s.otaPct = 50;
    strcpy(s.s.otaStage, "download");
    s.s.uptimeS = 7300;
    for (uint32_t f = 0; f < 12; f++) ui::ScreenAnimator::drawInto(c, s.s, f, 0, 0, 320, 240, true);
    char where[24];
    snprintf(where, sizeof where, "animator state %d", st);
    checkRecorded(c, where);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_locked_table_rgb565_is_the_conversion_of_its_hex);
  RUN_TEST(test_color_palette_uses_the_locked_values);
#if defined(FRY_PAL_V2)
  RUN_TEST(test_color_palette_extended_fields);
#endif
  RUN_TEST(test_mono_palette_stays_0_and_1);
  RUN_TEST(test_declared_text_pairs_meet_4_5);
  RUN_TEST(test_every_touch_screen_renders_only_locked_colors_with_4_5_contrast);
  RUN_TEST(test_dashboard_settings_reset_calibrate_ota_and_connect_failed);
  RUN_TEST(test_connect_failed_text_meets_contrast);
  RUN_TEST(test_animator_states_render_locked_colors_with_4_5_contrast);
  return UNITY_END();
}
