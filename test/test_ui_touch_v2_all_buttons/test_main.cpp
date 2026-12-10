// Additive Layer 1 Host Simulator Test Suite: 100% TouchUIv2 Touch-Target Coverage.
// Exercises ALL 45 non-keyboard interactive controls across ALL 17 V2Screen states + Screensaver
// AND ALL 99 distinct on-screen keyboard keys (119 key-layer slots) across key_kb, wifi_pass,
// wifi_ssid, and wallet via synthetic touch-coordinate injection (RawTouch + calibrated coordinates)
// on BOTH smooth (CYD live) and legacy (non-smooth) canvases, plus zero-overlap rect invariants.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include <unity.h>

#include "../../include/fry_display_hal.h"
#include "../../include/fry_touch_ui.h"
#include "../../lib/fry_ui/algo_address.h"
#include "../../lib/fry_ui/display_model.h"
#include "../../lib/fry_ui/fry_validators.h"
#include "../../lib/fry_ui/touch_cal.h"
#include "../../lib/fry_ui/touch_layout.h"
#include "../../lib/fry_ui/touch_ui_v2.h"
#include "../support/raw_touch.h"
#include "../support/ui_fakes.h"

using namespace fry;
using namespace fry::ui;
using namespace fry::uitest;

namespace {

static const char* kValidKey = "FEM-" "0123456789abcdef" "ABCDEF0123456789";
static const char* kValidWallet = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAY5HFKQ";

// Smooth MemCanvas matching live CYD (LgfxCanvas::hasSmooth() == true) while recording every
// rendered text call (both full renders and partial kDirtyInput / kDirtyHoldBar batches) so tests
// can inspect exact typed characters, counters, masked asterisks, and function labels.
class SmoothMemCanvas : public disp::MemCanvas {
 public:
  uint32_t clearCount = 0;
  std::string fieldText;
  std::string fieldCount;
  std::string fieldLabel;
  std::vector<std::string> frameTexts;

  explicit SmoothMemCanvas(uint16_t w = 320, uint16_t h = 240) : disp::MemCanvas(w, h, false) {}

  bool hasSmooth() const override { return true; }

  void clear(uint16_t c) override {
    clearCount++;
    frameTexts.clear();
    fieldText.clear();
    fieldCount.clear();
    fieldLabel.clear();
    disp::MemCanvas::clear(c);
  }

  void beginBatch() override {
    // Reset field capture before each smooth render / partial input batch so empty fields read "".
    fieldText.clear();
    fieldCount.clear();
    fieldLabel.clear();
  }

  void drawText(int16_t x, int16_t y, const char* s, uint8_t size, uint16_t fg, uint16_t bg) override {
    if (s) frameTexts.push_back(s);
    disp::MemCanvas::drawText(x, y, s, size, fg, bg);
  }

  void drawStyledText(int16_t x, int16_t y, const char* s, disp::FontRole role, uint16_t fg, uint16_t bg,
                      disp::TextAlign align = disp::TextAlign::Left, int16_t padW = 0) override {
    if (s) {
      // TouchUIv2::renderKeyboardField() geometry at kbField = {6, 4, W-12, 28}:
      //   cnt      -> (W-12, 6)  MonoSm Right
      //   topLabel -> (12,   6)  BodySm Left
      //   shown    -> (12,  19)  MonoMd Left
      if (y == 19 && x == 12 && role == disp::FontRole::MonoMd) {
        fieldText = s;
      } else if (y == 6 && align == disp::TextAlign::Right && role == disp::FontRole::MonoSm) {
        fieldCount = s;
      } else if (y == 6 && x == 12 && role == disp::FontRole::BodySm) {
        fieldLabel = s;
      }
    }
    disp::Canvas::drawStyledText(x, y, s, role, fg, bg, align, padW);
  }

  bool hasFrameText(const char* needle) const {
    for (size_t i = 0; i < frameTexts.size(); i++) {
      if (frameTexts[i].find(needle) != std::string::npos) return true;
    }
    return false;
  }

  bool hasExactFrameLine(const char* exact) const {
    for (size_t i = 0; i < frameTexts.size(); i++) {
      if (frameTexts[i] == exact) return true;
    }
    return false;
  }
};

struct RecordingActions : FakeActions {
  int integrationCalls = 0;
  bool lastDvpn = true;
  bool lastOlostep = false;
  bool initialOlostep = false;
  int calApplies = 0;
  int16_t appliedCal[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  uint8_t bootRot = 1;  // CYD ILI9341 boots in landscape rotation 1
  RawTouch* linkedTouch = nullptr;

  uint8_t bootRotation() override { return bootRot; }
  bool getOlostepOptIn() override { return initialOlostep; }
  void setIntegrations(bool dvpn, bool olostep) override {
    integrationCalls++;
    lastDvpn = dvpn;
    lastOlostep = olostep;
  }
  void applyTouchCal(const int16_t cal[8]) override {
    calApplies++;
    memcpy(appliedCal, cal, sizeof(appliedCal));
    if (linkedTouch) {
      linkedTouch->calOk = ui::calFit(cal, linkedTouch->W, linkedTouch->H, linkedTouch->A);
    }
  }
};

struct SmoothRawV2Rig {
  SmoothMemCanvas canvas;
  RawTouch touch;
  FakeStore store;
  FakeStatus status;
  RecordingActions act;
  TouchUI ui;
  uint32_t now = 1000;
  int W, H;

  explicit SmoothRawV2Rig(uint16_t w = 320, uint16_t h = 240) : canvas(w, h), W(w), H(h) {
    int16_t cal[8];
    for (int i = 0; i < 4; i++) {
      int16_t tx = 0, ty = 0;
      ui::calTarget(i, W, H, &tx, &ty);
      rawOf(tx, ty, &cal[i * 2], &cal[i * 2 + 1]);
    }
    touch.W = W;
    touch.H = H;
    touch.calOk = ui::calFit(cal, W, H, touch.A);
    act.linkedTouch = &touch;
  }

  void beginV2() { ui.beginV2(canvas, touch, store, status, act); }

  TouchUIv2* v2() {
    TouchUIv2* p = ui.v2();
    TEST_ASSERT_NOT_NULL(p);
    return p;
  }

  void step(int ticks = 1, uint32_t dtMs = 20) {
    for (int i = 0; i < ticks; i++) {
      now += dtMs;
      ui.tick(now);
    }
  }

  // Raw-boundary tap at screen coordinate (sx, sy) -> affine raw ADC -> RawTouch::read() -> TouchUIv2.
  void tapXY(int16_t sx, int16_t sy) {
    int16_t rx = 0, ry = 0;
    rawOf(sx, sy, &rx, &ry);
    touch.push(rx, ry, 900);
    touch.push(rx, ry, 900);
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    step(6);
  }

  void tapRect(const Rect& r) { tapXY(r.cx(), r.cy()); }

  // Direct raw ADC tap (used during uncalibrated V2Screen::Calibrate flow).
  void tapRawXY(int16_t rx, int16_t ry) {
    touch.push(rx, ry, 900);
    touch.push(rx, ry, 900);
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    step(6);
  }

  void holdStartXY(int16_t sx, int16_t sy) {
    int16_t rx = 0, ry = 0;
    rawOf(sx, sy, &rx, &ry);
    touch.push(rx, ry, 900);
    now += 20;
    ui.tick(now);
  }

  void holdAdvance(uint32_t dtMs) {
    now += dtMs;
    ui.tick(now);
  }

  void holdMoveXY(int16_t sx, int16_t sy) {
    int16_t rx = 0, ry = 0;
    rawOf(sx, sy, &rx, &ry);
    touch.push(rx, ry, 900);
    now += 20;
    ui.tick(now);
  }

  void holdRelease() {
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    step(4);
  }

  void waitScanComplete() {
    for (int i = 0; i < 6; i++) {
      now += 260;
      ui.tick(now);
    }
  }

  // Type a single character on the smooth V2 keyboard using only synthetic taps on kbKey / kbFn.
  bool typeCharOnKeyboard(char ch, uint8_t* curLayer) {
    int wantLayer = -1;
    int wantRow = -1;
    int wantCol = -1;
    int wantN = 0;
    // Prefer current layer if digit matches, else search layers 0, 1, 2.
    for (int pass = 0; pass < 2 && wantLayer < 0; pass++) {
      for (int layer = 0; layer < 3 && wantLayer < 0; layer++) {
        if (pass == 0 && layer != (int)*curLayer) continue;
        for (int row = 0; row < 4; row++) {
          const char* r = kbRow(layer, row);
          const char* f = strchr(r, ch);
          if (f) {
            wantLayer = layer;
            wantRow = row;
            wantCol = (int)(f - r);
            wantN = (int)strlen(r);
            break;
          }
        }
      }
    }
    if (wantLayer < 0) return false;
    // Switch layer deterministically using Shift / Layer fn keys.
    while (*curLayer != (uint8_t)wantLayer) {
      if (wantLayer == kLayerSym) {
        tapRect(kbFn(kFnLayer, W, H));
        *curLayer = kLayerSym;
      } else if (wantLayer == kLayerUpper) {
        tapRect(kbFn(kFnShift, W, H));
        *curLayer = (*curLayer == kLayerUpper) ? kLayerLower : kLayerUpper;
      } else {  // kLayerLower
        if (*curLayer == kLayerSym) {
          tapRect(kbFn(kFnLayer, W, H));
          *curLayer = kLayerLower;
        } else {
          tapRect(kbFn(kFnShift, W, H));
          *curLayer = kLayerLower;
        }
      }
    }
    tapRect(kbKey(wantRow, wantCol, wantN, W, H));
    return true;
  }

  bool typeStringOnKeyboard(const char* s, uint8_t* curLayer) {
    for (; *s; s++) {
      if (*s == ' ') {
        tapRect(kbFn(kFnSpace, W, H));
      } else if (!typeCharOnKeyboard(*s, curLayer)) {
        return false;
      }
    }
    return true;
  }
};

struct LegacyRawV2Rig {
  disp::MemCanvas canvas;
  RawTouch touch;
  FakeStore store;
  FakeStatus status;
  RecordingActions act;
  TouchUI ui;
  uint32_t now = 1000;
  int W, H;

  explicit LegacyRawV2Rig(uint16_t w = 320, uint16_t h = 240) : canvas(w, h, false), W(w), H(h) {
    int16_t cal[8];
    for (int i = 0; i < 4; i++) {
      int16_t tx = 0, ty = 0;
      ui::calTarget(i, W, H, &tx, &ty);
      rawOf(tx, ty, &cal[i * 2], &cal[i * 2 + 1]);
    }
    touch.W = W;
    touch.H = H;
    touch.calOk = ui::calFit(cal, W, H, touch.A);
    act.linkedTouch = &touch;
  }

  void beginV2() { ui.beginV2(canvas, touch, store, status, act); }
  TouchUIv2* v2() {
    TouchUIv2* p = ui.v2();
    TEST_ASSERT_NOT_NULL(p);
    return p;
  }
  void step(int ticks = 1, uint32_t dtMs = 20) {
    for (int i = 0; i < ticks; i++) {
      now += dtMs;
      ui.tick(now);
    }
  }
  void tapXY(int16_t sx, int16_t sy) {
    int16_t rx = 0, ry = 0;
    rawOf(sx, sy, &rx, &ry);
    touch.push(rx, ry, 900);
    touch.push(rx, ry, 900);
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    touch.push(0, 0, 0);
    step(6);
  }
};

static bool rectsOverlap(const Rect& a, const Rect& b) {
  return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

static void assertRectSetValidAndDisjoint(const char* screenName, const std::vector<Rect>& rects, int W, int H) {
  char msg[160];
  for (size_t i = 0; i < rects.size(); i++) {
    const Rect& r = rects[i];
    snprintf(msg, sizeof(msg), "%s rect[%u] (%d,%d,%d,%d) out of bounds %dx%d", screenName, (unsigned)i, r.x, r.y, r.w,
             r.h, W, H);
    TEST_ASSERT_TRUE_MESSAGE(r.x >= 0 && r.y >= 0 && r.w > 0 && r.h > 0 && r.x + r.w <= W && r.y + r.h <= H, msg);
    for (size_t j = i + 1; j < rects.size(); j++) {
      const Rect& o = rects[j];
      snprintf(msg, sizeof(msg), "%s rect[%u] (%d,%d,%d,%d) overlaps rect[%u] (%d,%d,%d,%d)", screenName, (unsigned)i,
               r.x, r.y, r.w, r.h, (unsigned)j, o.x, o.y, o.w, o.h);
      TEST_ASSERT_FALSE_MESSAGE(rectsOverlap(r, o), msg);
    }
  }
}

// Helper to verify ALL 112 character-layer slots (36 Lower + 36 Upper + 40 Symbols) on a keyboard
// screen that accepts all printable ASCII characters (key_kb, wifi_ssid, wifi_pass).
static void sweepAll112CharSlotsAccepted(SmoothRawV2Rig& r, int startLayer, int maxBatchChars, int prefixLen,
                                         int capShown) {
  const int order[3] = {startLayer, (startLayer == kLayerUpper) ? kLayerLower : kLayerUpper, kLayerSym};
  int curLayer = startLayer;
  int totalTyped = 0;

  for (int li = 0; li < 3; li++) {
    const int targetLayer = order[li];
    if (curLayer != targetLayer) {
      if (targetLayer == kLayerSym) {
        r.tapRect(kbFn(kFnLayer, r.W, r.H));
      } else {
        r.tapRect(kbFn(kFnShift, r.W, r.H));
      }
      curLayer = targetLayer;
    }

    int batchLen = 0;
    for (int row = 0; row < 4; row++) {
      const char* rowStr = kbRow(targetLayer, row);
      const int n = (int)strlen(rowStr);
      for (int col = 0; col < n; col++) {
        if (batchLen >= maxBatchChars) {
          for (int d = 0; d < batchLen; d++) r.tapRect(kbFn(kFnBack, r.W, r.H));
          batchLen = 0;
        }
        const char ch = rowStr[col];
        const Rect kr = kbKey(row, col, n, r.W, r.H);
        r.tapRect(kr);
        batchLen++;
        totalTyped++;

        char expCnt[24];
        snprintf(expCnt, sizeof(expCnt), "%d/%d", batchLen, capShown);
        char msg[128];
        snprintf(msg, sizeof(msg), "layer=%d row=%d col=%d ch='%c' expected cnt=%s got=%s field='%s'", targetLayer, row,
                 col, ch, expCnt, r.canvas.fieldCount.c_str(), r.canvas.fieldText.c_str());
        TEST_ASSERT_EQUAL_STRING_MESSAGE(expCnt, r.canvas.fieldCount.c_str(), msg);
        TEST_ASSERT_FALSE_MESSAGE(r.canvas.fieldText.empty(), msg);
        TEST_ASSERT_EQUAL_CHAR_MESSAGE(ch, r.canvas.fieldText[r.canvas.fieldText.size() - 1], msg);
        (void)prefixLen;
      }
    }
    // Clear batch before switching layer so next layer starts clean at 0.
    for (int d = 0; d < batchLen; d++) r.tapRect(kbFn(kFnBack, r.W, r.H));
  }
  TEST_ASSERT_EQUAL_INT(36 + 36 + 40, totalTyped);
}

}  // namespace

void setUp(void) {}
void tearDown(void) {}

// =================================================================================================
// 1. Boot, Welcome (BOTH smooth & legacy rects), and AppQr
// =================================================================================================
void test_v2_boot_welcome_and_app_qr_smooth_and_legacy_rects() {
  // 1A. Smooth CYD canvas (hasSmooth() == true): Welcome uses (10,62,300,66) & (10,140,300,66)
  {
    SmoothRawV2Rig r;
    r.beginV2();
    r.step();
    TouchUIv2* v2 = r.v2();
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());
    TEST_ASSERT_EQUAL_UINT8(S_FirstBoot, v2->legacyCompatibleScreenId());

    const Rect smoothScreen = v2WelcomeScreenRect(320, 240, true);
    const Rect smoothApp = v2WelcomeAppRect(320, 240, true);
    TEST_ASSERT_TRUE(smoothScreen.x == 10 && smoothScreen.y == 62 && smoothScreen.w == 300 && smoothScreen.h == 66);
    TEST_ASSERT_TRUE(smoothApp.x == 10 && smoothApp.y == 140 && smoothApp.w == 300 && smoothApp.h == 66);
    TEST_ASSERT_EQUAL_INT16(160, smoothScreen.cx());
    TEST_ASSERT_EQUAL_INT16(95, smoothScreen.cy());
    TEST_ASSERT_EQUAL_INT16(160, smoothApp.cx());
    TEST_ASSERT_EQUAL_INT16(173, smoothApp.cy());

    // Dead-zone gap (160, 134) AND legacy app center (157, 130) MUST be no-ops on smooth Welcome
    r.tapXY(160, 134);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());
    r.tapXY(157, 130);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());

    // Smooth welcome.app (160, 173) -> AppQr
    r.tapXY(160, 173);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::AppQr, (uint8_t)v2->v2Screen());
    TEST_ASSERT_EQUAL_UINT8(S_AppQr, v2->legacyCompatibleScreenId());

    // AppQr.back (48, 220) -> Welcome
    r.tapXY(48, 220);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());

    // Re-enter AppQr -> AppQr.use_screen (206, 220) -> Key
    r.tapXY(160, 173);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::AppQr, (uint8_t)v2->v2Screen());
    r.tapXY(206, 220);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Key, (uint8_t)v2->v2Screen());
    TEST_ASSERT_EQUAL_UINT8(S_MinerKey, v2->legacyCompatibleScreenId());

    // Cancel Key -> Welcome -> smooth welcome.screen (160, 95) -> Key
    r.tapXY(246, 206);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());
    r.tapXY(160, 95);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Key, (uint8_t)v2->v2Screen());
  }

  // 1B. Non-smooth legacy MemCanvas (hasSmooth() == false): Welcome uses (6,34,302,60) & (6,100,302,60)
  {
    LegacyRawV2Rig r;
    r.beginV2();
    r.step();
    TouchUIv2* v2 = r.v2();
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());

    const Rect legScreen = v2WelcomeScreenRect(320, 240, false);
    const Rect legApp = v2WelcomeAppRect(320, 240, false);
    TEST_ASSERT_TRUE(legScreen.x == 6 && legScreen.y == 34 && legScreen.w == 302 && legScreen.h == 60);
    TEST_ASSERT_TRUE(legApp.x == 6 && legApp.y == 100 && legApp.w == 302 && legApp.h == 60);

    // Legacy welcome.app (157, 130) -> AppQr -> Back (48, 220) -> Welcome
    r.tapXY(157, 130);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::AppQr, (uint8_t)v2->v2Screen());
    r.tapXY(48, 220);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());

    // Legacy welcome.screen (157, 64) -> Key
    r.tapXY(157, 64);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Key, (uint8_t)v2->v2Screen());
  }

  // 1C. Provisioned boot goes directly to Home::Status
  {
    SmoothRawV2Rig r;
    r.store.externalWrite("HomeNet", "correct-horse", kValidKey);
    r.beginV2();
    r.step();
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)r.v2()->v2Screen());
    TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Status, (uint8_t)r.v2()->homeTab());
  }
}

// =================================================================================================
// 2. Key Keep-Choice + ALL 99 Distinct Keys (119 Layer Slots) on key_kb
// =================================================================================================
void test_v2_key_keep_choice_and_all_119_keyboard_slots_on_key_kb() {
  SmoothRawV2Rig r;
  // Provisioned miner key ONLY (no Wi-Fi yet -> boots to Welcome, Key shows Keep/Change choice)
  strncpy(r.store.key, kValidKey, sizeof(r.store.key) - 1);
  r.beginV2();
  r.step();
  TouchUIv2* v2 = r.v2();
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());

  // Enter Key keep-choice
  r.tapXY(160, 95);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Key, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(r.canvas.hasFrameText("Keep this key"));

  // Test key.keep_key (160, 173) -> WifiList + starts Wi-Fi scan
  r.tapXY(160, 173);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_INT(1, r.act.scans);

  // Return to Welcome -> Key -> test key.use_diff_key (160, 215) -> keyboard edit mode ("FEM-")
  r.tapXY(157, 212);  // WifiList.back
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());
  r.tapXY(160, 95);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Key, (uint8_t)v2->v2Screen());
  r.tapXY(160, 215);  // Use a different key
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Key, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_STRING("FEM-", r.canvas.fieldText.c_str());
  TEST_ASSERT_EQUAL_STRING("0/32", r.canvas.fieldCount.c_str());

  // Sweep ALL 112 char-layer slots (36 Upper + 36 Lower + 40 Symbols) in batches <= 28 (cap=36, prefix=4)
  sweepAll112CharSlotsAccepted(r, kLayerUpper, 28, 4, 32);

  // Verify Sym -> Shift -> Upper AND Layer transitions
  r.tapXY(21, 206);  // kFnShift from Sym -> Upper
  TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Q"));
  r.tapXY(66, 206);  // kFnLayer from Upper -> Sym
  TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("!"));
  r.tapXY(66, 206);  // kFnLayer from Sym -> Lower
  TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("q"));
  r.tapXY(21, 206);  // kFnShift from Lower -> Upper
  TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Q"));

  // kFnSpace (111, 206) is an intentional NO-OP on key_kb
  TEST_ASSERT_EQUAL_STRING("0/32", r.canvas.fieldCount.c_str());
  r.tapXY(111, 206);
  TEST_ASSERT_EQUAL_STRING("0/32", r.canvas.fieldCount.c_str());
  TEST_ASSERT_EQUAL_STRING("FEM-", r.canvas.fieldText.c_str());

  // kFnShow (156, 206) toggles "Hide" <-> "Show"
  TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Hide"));
  r.tapXY(156, 206);
  TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Show"));
  r.tapXY(156, 206);
  TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Hide"));

  // kFnBack (201, 206) enforces floor=4 ("FEM-" protected!)
  r.tapXY(201, 206);
  r.tapXY(201, 206);
  r.tapXY(201, 206);
  TEST_ASSERT_EQUAL_STRING("FEM-", r.canvas.fieldText.c_str());
  TEST_ASSERT_EQUAL_STRING("0/32", r.canvas.fieldCount.c_str());

  // kFnOk (291, 206) on incomplete key rejects and stays on Key
  r.tapXY(291, 206);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Key, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(r.canvas.fieldLabel.find("FEM-") != std::string::npos);

  // Type full 32-char valid key body via synthetic taps & verify cap=36 ignores 37th+ chars
  uint8_t layer = kLayerUpper;
  TEST_ASSERT_TRUE(r.typeStringOnKeyboard(kValidKey + 4, &layer));
  TEST_ASSERT_EQUAL_STRING("32/32", r.canvas.fieldCount.c_str());
  const std::string atCap = r.canvas.fieldText;
  r.tapRect(kbKey(0, 0, 10, r.W, r.H));  // extra '1' must be ignored at cap=36
  r.tapRect(kbKey(1, 0, 10, r.W, r.H));  // extra letter must be ignored at cap=36
  TEST_ASSERT_EQUAL_STRING("32/32", r.canvas.fieldCount.c_str());
  TEST_ASSERT_EQUAL_STRING(atCap.c_str(), r.canvas.fieldText.c_str());

  // kFnOk (291, 206) on valid 36-char key advances to WifiList
  r.tapXY(291, 206);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());

  // Also test kFnCancel (246, 206) from key_kb -> Welcome
  r.tapXY(157, 212);  // WifiList.back -> Welcome
  r.tapXY(160, 95);   // Welcome.screen -> Key keep-choice
  r.tapXY(160, 215);  // Use a different key -> key_kb
  r.tapXY(246, 206);  // kFnCancel -> Welcome
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());
}

// =================================================================================================
// 3. WifiList (all 6 rows: rescan, AP 0..3 secured/open, other, back) & WifiSsid (all 119 slots)
// =================================================================================================
void test_v2_wifi_list_all_controls_and_wifi_ssid_all_119_slots() {
  // 3A. Empty scan: rescan (row 0), Other network (row 4), Back (row 5), and full WifiSsid keyboard
  {
    SmoothRawV2Rig r;
    strncpy(r.store.key, kValidKey, sizeof(r.store.key) - 1);
    r.beginV2();
    r.step();
    TouchUIv2* v2 = r.v2();

    r.tapXY(160, 95);   // Welcome -> Key keep-choice
    r.tapXY(160, 173);  // Keep key -> WifiList (scan #1)
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());
    TEST_ASSERT_EQUAL_INT(1, r.act.scans);
    r.waitScanComplete();
    TEST_ASSERT_TRUE(r.canvas.hasFrameText("No networks - rescan"));

    // wifi_list.rescan (157, 47) triggers scan #2
    r.tapXY(157, 47);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());
    TEST_ASSERT_EQUAL_INT(2, r.act.scans);
    r.waitScanComplete();

    // wifi_list.other (157, 179) -> WifiSsid
    r.tapXY(157, 179);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiSsid, (uint8_t)v2->v2Screen());
    TEST_ASSERT_EQUAL_STRING("0/32", r.canvas.fieldCount.c_str());

    // Sweep ALL 112 char-layer slots on WifiSsid (starts layer=0, cap=32, floor=0)
    sweepAll112CharSlotsAccepted(r, kLayerLower, 28, 0, 32);

    // kFnSpace (111, 206) IS accepted on WifiSsid
    r.tapXY(111, 206);
    TEST_ASSERT_EQUAL_STRING("1/32", r.canvas.fieldCount.c_str());
    TEST_ASSERT_EQUAL_STRING(" ", r.canvas.fieldText.c_str());

    // kFnShow (156, 206) toggles Hide <-> Show
    TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Hide"));
    r.tapXY(156, 206);
    TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Show"));
    r.tapXY(156, 206);
    TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Hide"));

    // kFnBack (201, 206) deletes down to 0 (and extra Del at 0 is safe)
    r.tapXY(201, 206);
    r.tapXY(201, 206);
    TEST_ASSERT_EQUAL_STRING("0/32", r.canvas.fieldCount.c_str());
    TEST_ASSERT_EQUAL_STRING("", r.canvas.fieldText.c_str());

    // kFnOk (291, 206) on empty SSID stays on WifiSsid with error
    r.tapXY(291, 206);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiSsid, (uint8_t)v2->v2Screen());
    TEST_ASSERT_TRUE(r.canvas.fieldLabel.find("SSID") != std::string::npos);

    // cap=32 boundary check on WifiSsid
    uint8_t layer = kLayerSym;  // sweep ended on Sym; switch to Lower
    r.tapXY(66, 206);           // Sym -> Lower
    layer = kLayerLower;
    TEST_ASSERT_TRUE(r.typeStringOnKeyboard("abcdefghijklmnopqrstuvwxyz012345", &layer));
    TEST_ASSERT_EQUAL_STRING("32/32", r.canvas.fieldCount.c_str());
    r.tapRect(kbKey(0, 0, 10, r.W, r.H));  // 33rd char ignored
    TEST_ASSERT_EQUAL_STRING("32/32", r.canvas.fieldCount.c_str());

    // kFnCancel (246, 206) -> WifiList
    r.tapXY(246, 206);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());
    r.waitScanComplete();

    // Re-enter WifiSsid -> type valid SSID with space -> Ok -> WifiPass (draftOpenWifi_=true allows empty Ok -> Wallet)
    r.tapXY(157, 179);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiSsid, (uint8_t)v2->v2Screen());
    layer = kLayerLower;
    TEST_ASSERT_TRUE(r.typeStringOnKeyboard("Cafe Net", &layer));
    TEST_ASSERT_EQUAL_STRING("8/32", r.canvas.fieldCount.c_str());
    r.tapXY(291, 206);  // Ok -> WifiPass
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiPass, (uint8_t)v2->v2Screen());
    r.tapXY(291, 206);  // Empty pass allowed on manual SSID -> Wallet
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Wallet, (uint8_t)v2->v2Screen());

    // Wallet Cancel -> WifiList -> wifi_list.back (157, 212) -> Welcome
    r.tapXY(246, 206);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());
    r.tapXY(157, 212);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());
  }

  // 3B. Populated scan (4 APs: mix of secured & open): rows 0, 1, 2, 3, and row 4 (Other)
  {
    SmoothRawV2Rig r;
    strncpy(r.store.key, kValidKey, sizeof(r.store.key) - 1);
    r.act.addAp("AP0-WPA", -42, true);
    r.act.addAp("AP1-Open", -55, false);
    r.act.addAp("AP2-WPA", -64, true);
    r.act.addAp("AP3-Open", -71, false);
    r.beginV2();
    r.step();
    TouchUIv2* v2 = r.v2();

    const int16_t rowCy[4] = {47, 80, 113, 146};
    const V2Screen expected[4] = {V2Screen::WifiPass, V2Screen::Wallet, V2Screen::WifiPass, V2Screen::Wallet};

    for (int i = 0; i < 4; i++) {
      r.tapXY(160, 95);   // Welcome -> Key
      r.tapXY(160, 173);  // Keep -> WifiList
      r.waitScanComplete();
      r.tapXY(157, rowCy[i]);
      TEST_ASSERT_EQUAL_UINT8((uint8_t)expected[i], (uint8_t)v2->v2Screen());
      r.tapXY(246, 206);  // Cancel -> WifiList
      TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());
      r.tapXY(157, 212);  // Back -> Welcome
      TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());
    }

    // With 4 APs, row 4 (Other network) is still active
    r.tapXY(160, 95);
    r.tapXY(160, 173);
    r.waitScanComplete();
    r.tapXY(157, 179);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiSsid, (uint8_t)v2->v2Screen());

    // With 5 APs, row 4 (Other network) is hidden/inactive per touch_ui_v2.cpp:850
    r.act.addAp("AP4-Extra", -78, true);
    r.tapXY(246, 206);  // Cancel -> WifiList (re-scans 5 APs)
    r.waitScanComplete();
    r.tapXY(157, 179);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());
  }
}

// =================================================================================================
// 4. WifiPass: ALL 99 Distinct Keys (119 Layer Slots), Masking, Space, cap=63, Validation
// =================================================================================================
void test_v2_wifi_pass_all_119_slots_masking_cap63_and_validation() {
  SmoothRawV2Rig r;
  strncpy(r.store.key, kValidKey, sizeof(r.store.key) - 1);
  r.act.addAp("HomeNet", -45, true);
  r.beginV2();
  r.step();
  TouchUIv2* v2 = r.v2();

  r.tapXY(160, 95);   // Welcome -> Key
  r.tapXY(160, 173);  // Keep -> WifiList
  r.waitScanComplete();
  r.tapXY(157, 47);   // AP0-secured -> WifiPass
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiPass, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_STRING("0/63", r.canvas.fieldCount.c_str());

  // Default show_=false masks typed characters with '*'
  uint8_t layer = kLayerLower;
  TEST_ASSERT_TRUE(r.typeStringOnKeyboard("ab1", &layer));
  TEST_ASSERT_EQUAL_STRING("3/63", r.canvas.fieldCount.c_str());
  TEST_ASSERT_EQUAL_STRING("***", r.canvas.fieldText.c_str());

  // kFnShow (156, 206) reveals plaintext and flips label Show -> Hide
  r.tapXY(156, 206);
  TEST_ASSERT_EQUAL_STRING("ab1", r.canvas.fieldText.c_str());
  TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Hide"));

  // Toggle Show back OFF -> masks again
  r.tapXY(156, 206);
  TEST_ASSERT_EQUAL_STRING("***", r.canvas.fieldText.c_str());
  TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Show"));

  // Reveal plaintext and delete to 0, then sweep ALL 112 char-layer slots
  r.tapXY(156, 206);
  for (int i = 0; i < 3; i++) r.tapXY(201, 206);
  TEST_ASSERT_EQUAL_STRING("0/63", r.canvas.fieldCount.c_str());

  sweepAll112CharSlotsAccepted(r, kLayerLower, 50, 0, 63);

  // Switch back to Lower from Sym
  r.tapXY(66, 206);
  layer = kLayerLower;

  // kFnSpace (111, 206) inserts ' '
  r.tapXY(111, 206);
  TEST_ASSERT_EQUAL_STRING("1/63", r.canvas.fieldCount.c_str());
  TEST_ASSERT_EQUAL_STRING(" ", r.canvas.fieldText.c_str());

  // kFnBack deletes down to 0
  r.tapXY(201, 206);
  TEST_ASSERT_EQUAL_STRING("0/63", r.canvas.fieldCount.c_str());

  // cap=63 enforcement
  for (int i = 0; i < 65; i++) r.tapRect(kbKey(0, i % 10, 10, r.W, r.H));
  TEST_ASSERT_EQUAL_STRING("63/63", r.canvas.fieldCount.c_str());
  for (int i = 0; i < 63; i++) r.tapXY(201, 206);
  TEST_ASSERT_EQUAL_STRING("0/63", r.canvas.fieldCount.c_str());

  // Short secured password (<8 chars) rejected by kFnOk (291, 206)
  TEST_ASSERT_TRUE(r.typeStringOnKeyboard("short77", &layer));
  TEST_ASSERT_EQUAL_STRING("7/63", r.canvas.fieldCount.c_str());
  r.tapXY(291, 206);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiPass, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(r.canvas.fieldLabel.find("WPA2") != std::string::npos);

  // kFnCancel (246, 206) returns to WifiList
  r.tapXY(246, 206);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());
  r.waitScanComplete();

  // Re-enter WifiPass, type valid >=8 char password (including space & symbol), tap Ok -> Wallet
  r.tapXY(157, 47);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiPass, (uint8_t)v2->v2Screen());
  layer = kLayerLower;
  TEST_ASSERT_TRUE(r.typeStringOnKeyboard("P@ss w0rd!", &layer));
  TEST_ASSERT_EQUAL_STRING("10/63", r.canvas.fieldCount.c_str());
  r.tapXY(291, 206);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Wallet, (uint8_t)v2->v2Screen());
}

// =================================================================================================
// 5. Wallet Keyboard: ALL 119 Layer Slots (Base32 [A-Z2-7] Accept & [0,1,8,9,Sym,Space] Reject)
// =================================================================================================
void test_v2_wallet_all_119_slots_base32_accept_and_reject() {
  SmoothRawV2Rig r;
  strncpy(r.store.key, kValidKey, sizeof(r.store.key) - 1);
  r.act.addAp("OpenNet", -45, false);
  r.beginV2();
  r.step();
  TouchUIv2* v2 = r.v2();

  r.tapXY(160, 95);   // Welcome -> Key
  r.tapXY(160, 173);  // Keep -> WifiList
  r.waitScanComplete();
  r.tapXY(157, 47);   // Open AP -> Wallet (starts layer=1 Upper, show=true, cap=58)
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Wallet, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_STRING("0/58", r.canvas.fieldCount.c_str());

  int acceptedSlots = 0;
  int rejectedSlots = 0;
  const int layerOrder[3] = {kLayerUpper, kLayerLower, kLayerSym};
  int curLayer = kLayerUpper;

  for (int li = 0; li < 3; li++) {
    const int targetLayer = layerOrder[li];
    if (curLayer != targetLayer) {
      if (targetLayer == kLayerSym) r.tapRect(kbFn(kFnLayer, r.W, r.H));
      else r.tapRect(kbFn(kFnShift, r.W, r.H));
      curLayer = targetLayer;
    }

    int batchLen = 0;
    for (int row = 0; row < 4; row++) {
      const char* rowStr = kbRow(targetLayer, row);
      const int n = (int)strlen(rowStr);
      for (int col = 0; col < n; col++) {
        if (batchLen >= 40) {
          for (int d = 0; d < batchLen; d++) r.tapXY(201, 206);
          batchLen = 0;
        }
        const char ch = rowStr[col];
        const char upper = (ch >= 'a' && ch <= 'z') ? (char)(ch - 32) : ch;
        const bool expectAccept = (upper >= 'A' && upper <= 'Z') || (upper >= '2' && upper <= '7');

        r.tapRect(kbKey(row, col, n, r.W, r.H));
        if (expectAccept) {
          batchLen++;
          acceptedSlots++;
          char expCnt[24];
          snprintf(expCnt, sizeof(expCnt), "%d/58", batchLen);
          TEST_ASSERT_EQUAL_STRING(expCnt, r.canvas.fieldCount.c_str());
          TEST_ASSERT_EQUAL_CHAR(upper, r.canvas.fieldText[r.canvas.fieldText.size() - 1]);
        } else {
          rejectedSlots++;
          char expCnt[24];
          snprintf(expCnt, sizeof(expCnt), "%d/58", batchLen);
          TEST_ASSERT_EQUAL_STRING(expCnt, r.canvas.fieldCount.c_str());
        }
      }
    }
    for (int d = 0; d < batchLen; d++) r.tapXY(201, 206);
  }

  // Layer1: 26 letters + 6 digits (2-7) = 32 accepted, 4 rejected (0,1,8,9)
  // Layer0: 26 lower->upper + 6 digits (2-7) = 32 accepted, 4 rejected (0,1,8,9)
  // Layer2: 6 digits (2-7) = 6 accepted, 4 digits + 30 symbols = 34 rejected
  TEST_ASSERT_EQUAL_INT(32 + 32 + 6, acceptedSlots);
  TEST_ASSERT_EQUAL_INT(4 + 4 + 34, rejectedSlots);
  TEST_ASSERT_EQUAL_INT(112, acceptedSlots + rejectedSlots);

  // kFnSpace (111, 206) MUST be rejected on Wallet
  TEST_ASSERT_EQUAL_STRING("0/58", r.canvas.fieldCount.c_str());
  r.tapXY(111, 206);
  TEST_ASSERT_EQUAL_STRING("0/58", r.canvas.fieldCount.c_str());

  // kFnShow (156, 206) toggles Hide <-> Show
  r.tapXY(156, 206);
  TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Show"));
  r.tapXY(156, 206);
  TEST_ASSERT_TRUE(r.canvas.hasExactFrameLine("Hide"));

  // kFnCancel (246, 206) returns to WifiList; re-enter Wallet for checksum validation
  r.tapXY(246, 206);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());
  r.waitScanComplete();
  r.tapXY(157, 47);  // Open AP -> Wallet (layer=1 Upper)
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Wallet, (uint8_t)v2->v2Screen());

  // Type INVALID 58-char Algorand address -> Ok rejects
  uint8_t layer = kLayerUpper;
  char badWallet[59];
  strcpy(badWallet, kValidWallet);
  badWallet[57] = 'A';  // corrupted checksum
  TEST_ASSERT_TRUE(r.typeStringOnKeyboard(badWallet, &layer));
  TEST_ASSERT_EQUAL_STRING("58/58", r.canvas.fieldCount.c_str());
  r.tapXY(291, 206);  // Ok -> rejected
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Wallet, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(r.canvas.fieldLabel.find("Algorand") != std::string::npos);

  // Fix last char via Del + 'Q' -> verify cap=58 -> Ok accepts -> Earn
  r.tapXY(201, 206);  // Del 'A'
  TEST_ASSERT_EQUAL_STRING("57/58", r.canvas.fieldCount.c_str());
  TEST_ASSERT_TRUE(r.typeCharOnKeyboard('Q', &layer));
  TEST_ASSERT_EQUAL_STRING("58/58", r.canvas.fieldCount.c_str());
  // Extra char at cap=58 ignored
  TEST_ASSERT_TRUE(r.typeCharOnKeyboard('A', &layer));
  TEST_ASSERT_EQUAL_STRING("58/58", r.canvas.fieldCount.c_str());
  r.tapXY(291, 206);  // Ok -> Earn
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Earn, (uint8_t)v2->v2Screen());
}

// =================================================================================================
// 6. Earn, OlostepConsent, Review, Connect (all 5 FixTargets + retrying + ok), Done, and Update
// =================================================================================================
void test_v2_earn_olostep_review_connect_done_and_update_all_buttons() {
  // 6A. Negative path on Review: empty draftSsid_ MUST refuse commitSetup() with zero store writes
  {
    SmoothRawV2Rig neg;
    neg.beginV2();
    neg.step();
    TouchUIv2* nv2 = neg.v2();
    TEST_ASSERT_TRUE(nv2->submitWallet(kValidWallet, neg.now));  // jumps straight to Earn with empty draftSsid_
    neg.step();
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Earn, (uint8_t)nv2->v2Screen());
    neg.tapXY(157, 196);  // Earn.continue -> Review
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Review, (uint8_t)nv2->v2Screen());
    neg.tapXY(272, 220);  // Review.start -> MUST safely refuse (empty draftSsid_)
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Review, (uint8_t)nv2->v2Screen());
    TEST_ASSERT_EQUAL_INT(0, neg.store.wifiSaves);
    TEST_ASSERT_EQUAL_INT(0, neg.act.connects);
  }

  // 6B. Full positive onboarding flow through Earn -> OlostepConsent -> Review -> Connect -> Done -> Update
  SmoothRawV2Rig r;
  r.act.addAp("HomeNet", -45, true);
  r.beginV2();
  r.step();
  TouchUIv2* v2 = r.v2();

  // Drive full touch-only onboarding through Key -> WifiList -> WifiPass -> Wallet -> Earn
  r.tapXY(160, 95);  // Welcome.screen -> Key keyboard
  uint8_t layer = kLayerUpper;
  TEST_ASSERT_TRUE(r.typeStringOnKeyboard(kValidKey + 4, &layer));
  r.tapXY(291, 206);  // Key Ok -> WifiList
  r.waitScanComplete();
  r.tapXY(157, 47);   // AP0 -> WifiPass
  layer = kLayerLower;
  TEST_ASSERT_TRUE(r.typeStringOnKeyboard("correct-horse", &layer));
  r.tapXY(291, 206);  // WifiPass Ok -> Wallet
  layer = kLayerUpper;
  TEST_ASSERT_TRUE(r.typeStringOnKeyboard(kValidWallet, &layer));
  r.tapXY(291, 206);  // Wallet Ok -> Earn
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Earn, (uint8_t)v2->v2Screen());

  // Earn: toggle dVPN OFF -> Continue MUST be blocked while both relays OFF
  TEST_ASSERT_TRUE(v2->dvpnEnabled());
  TEST_ASSERT_FALSE(v2->olostepEnabled());
  const int itg0 = r.act.integrationCalls;
  r.tapXY(157, 64);  // earn.dvpn
  TEST_ASSERT_FALSE(v2->dvpnEnabled());
  TEST_ASSERT_EQUAL_INT(itg0 + 1, r.act.integrationCalls);
  r.tapXY(157, 196);  // earn.continue (blocked!)
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Earn, (uint8_t)v2->v2Screen());

  // Earn: tap Olostep -> OlostepConsent -> Cancel (82, 215) -> returns to Earn with olostep=false
  r.tapXY(157, 130);  // earn.olostep
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::OlostepConsent, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(v2->consentModalOpen());
  r.tapXY(82, 215);   // olostep.decline
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Earn, (uint8_t)v2->v2Screen());
  TEST_ASSERT_FALSE(v2->olostepEnabled());

  // Earn: re-open OlostepConsent -> Enable (238, 215) -> returns to Earn with olostep=true
  r.tapXY(157, 130);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::OlostepConsent, (uint8_t)v2->v2Screen());
  r.tapXY(238, 215);  // olostep.accept
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Earn, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(v2->olostepEnabled());
  TEST_ASSERT_TRUE(r.act.lastOlostep);

  // Reversible OFF directly without modal
  r.tapXY(157, 130);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Earn, (uint8_t)v2->v2Screen());
  TEST_ASSERT_FALSE(v2->olostepEnabled());

  // Re-enable dVPN -> Continue (157, 196) -> Review
  r.tapXY(157, 64);
  TEST_ASSERT_TRUE(v2->dvpnEnabled());
  r.tapXY(157, 196);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Review, (uint8_t)v2->v2Screen());

  // Review: Back (48, 220) -> Earn -> Continue -> Review
  r.tapXY(48, 220);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Earn, (uint8_t)v2->v2Screen());
  r.tapXY(157, 196);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Review, (uint8_t)v2->v2Screen());

  // Review: Start (272, 220) -> commitSetup() -> saves to store + requests connect -> Connect
  r.tapXY(272, 220);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Connect, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_STRING("HomeNet", r.store.ssid);
  TEST_ASSERT_EQUAL_STRING("correct-horse", r.store.pass);
  TEST_ASSERT_EQUAL_STRING(kValidKey, r.store.key);
  TEST_ASSERT_EQUAL_STRING(kValidWallet, r.store.wallet);
  TEST_ASSERT_EQUAL_INT(1, r.act.connects);

  // Connect: test connect.action (160, 216) across ALL FixTargets + retrying + no-error
  struct FixCase {
    uint8_t errCode;
    bool retrying;
    V2Screen expected;
  };
  const FixCase fixCases[] = {
      {1, false, V2Screen::WifiList},  // FixTarget::Wifi
      {2, false, V2Screen::WifiPass},  // FixTarget::Pass
      {5, false, V2Screen::Wallet},    // FixTarget::Wallet
      {11, false, V2Screen::Key},      // FixTarget::Key
      {8, false, V2Screen::Home},      // FixTarget::None
      {13, true, V2Screen::Home},      // retrying -> Go to status (Home)
      {0, false, V2Screen::Home},      // no error -> Home
  };
  for (size_t i = 0; i < sizeof(fixCases) / sizeof(fixCases[0]); i++) {
    // Re-commit cleanly into Connect (with stored draft SSID & password)
    TEST_ASSERT_TRUE(v2->submitWifi("HomeNet", "correct-horse", false, r.now));
    TEST_ASSERT_TRUE(v2->commitSetup(r.now));
    r.step();
    TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Connect, (uint8_t)v2->v2Screen());
    if (fixCases[i].errCode != 0) {
      v2->setConnectError(ConnectStage::Wifi, fixCases[i].errCode, fixCases[i].retrying);
      r.step();
    }
    r.tapXY(160, 216);  // v2ConnectActionRect center
    TEST_ASSERT_EQUAL_UINT8((uint8_t)fixCases[i].expected, (uint8_t)v2->v2Screen());
  }

  // Done: Connect transitions to Done when MinerState::Mining arrives on 1s poll
  TEST_ASSERT_TRUE(v2->submitWifi("HomeNet", "correct-horse", false, r.now));
  TEST_ASSERT_TRUE(v2->commitSetup(r.now));
  r.step();
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Connect, (uint8_t)v2->v2Screen());
  r.status.s.state = MinerState::Mining;
  r.now += 1050;
  r.ui.tick(r.now);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Done, (uint8_t)v2->v2Screen());
  for (int stg = 0; stg < 5; stg++) {
    TEST_ASSERT_EQUAL_UINT8((uint8_t)StageState::Done, (uint8_t)v2->connectStageState((ConnectStage)stg));
  }

  // Done.open_home (160, 216) -> Home::Status
  r.tapXY(160, 216);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Status, (uint8_t)v2->homeTab());

  // Update: Home -> OtaUpdating on 1s poll -> Update; tap is no-op; Mining restores Home
  r.status.s.state = MinerState::OtaUpdating;
  r.status.s.otaPct = 42;
  r.now += 1050;
  r.ui.tick(r.now);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Update, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_UINT8(S_Ota, v2->legacyCompatibleScreenId());
  r.tapXY(160, 120);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Update, (uint8_t)v2->v2Screen());
  r.status.s.state = MinerState::Mining;
  r.now += 1050;
  r.ui.tick(r.now);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
}

// =================================================================================================
// 7. Home (All 4 Tabs + Status No-Op + Network + Miner + ALL 10 Settings incl. OTA #40),
//    Screensaver Wake-Tap Consumption, 4-Step RawTouch Calibrate, and ResetHold Full Flow
// =================================================================================================
void test_v2_home_all_tabs_network_miner_all_10_settings_saver_calibrate_reset_hold() {
  SmoothRawV2Rig r;
  r.store.externalWrite("HomeNet", "correct-horse", kValidKey);
  r.store.saveWallet(kValidWallet);
  r.status.s.state = MinerState::Mining;
  strcpy(r.status.s.ssid, "HomeNet");
  strcpy(r.status.s.ip, "192.168.1.47");
  r.act.addAp("HomeNet", -44, true);
  r.act.addAp("GuestOpen", -60, false);
  r.act.bootRot = 1;
  r.beginV2();
  r.step();
  TouchUIv2* v2 = r.v2();

  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Status, (uint8_t)v2->homeTab());

  // Home::Status body no-op tap (160, 100) must keep Home::Status AND cause ZERO full-screen clears
  const uint32_t clearsBeforeBody = r.canvas.clearCount;
  r.tapXY(160, 100);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Status, (uint8_t)v2->homeTab());
  TEST_ASSERT_EQUAL_UINT32(clearsBeforeBody, r.canvas.clearCount);

  // All 4 bottom nav tabs: Network (120,223) -> Miner (200,223) -> Settings (280,223) -> Status (40,223)
  r.tapXY(120, 223);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Network, (uint8_t)v2->homeTab());
  r.tapXY(200, 223);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Miner, (uint8_t)v2->homeTab());
  r.tapXY(280, 223);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Settings, (uint8_t)v2->homeTab());
  TEST_ASSERT_EQUAL_UINT8(S_Settings, v2->legacyCompatibleScreenId());
  r.tapXY(40, 223);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Status, (uint8_t)v2->homeTab());

  // Home::Network -> Change Wi-Fi (160, 182) -> WifiList -> scan -> pick AP -> WifiPass
  r.tapXY(120, 223);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Network, (uint8_t)v2->homeTab());
  r.tapXY(160, 182);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiList, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_INT(1, r.act.scans);
  r.waitScanComplete();
  r.tapXY(157, 47);  // AP0 (secured) -> WifiPass
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::WifiPass, (uint8_t)v2->v2Screen());
  // Return to Home via WifiList -> Back -> Welcome (provDone=true redirects to Home on 1s poll)
  r.tapXY(246, 206);  // Cancel -> WifiList
  r.tapXY(157, 212);  // Back -> Welcome
  r.now += 1050;
  r.ui.tick(r.now);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());

  // Home::Miner -> toggle_dvpn (160, 151) & toggle_olostep (160, 183)
  r.tapXY(200, 223);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Miner, (uint8_t)v2->homeTab());
  TEST_ASSERT_TRUE(v2->dvpnEnabled());
  r.tapXY(160, 151);  // dVPN OFF
  TEST_ASSERT_FALSE(v2->dvpnEnabled());
  r.tapXY(160, 151);  // dVPN ON
  TEST_ASSERT_TRUE(v2->dvpnEnabled());

  TEST_ASSERT_FALSE(v2->olostepEnabled());
  r.tapXY(160, 183);  // Olostep -> opens OlostepConsent
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::OlostepConsent, (uint8_t)v2->v2Screen());
  r.tapXY(82, 215);   // Cancel -> back to Home::Miner, olostep=false
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Miner, (uint8_t)v2->homeTab());
  TEST_ASSERT_FALSE(v2->olostepEnabled());
  r.tapXY(160, 183);  // Re-open OlostepConsent
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::OlostepConsent, (uint8_t)v2->v2Screen());
  r.tapXY(238, 215);  // Enable -> back to Home::Miner, olostep=true
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  TEST_ASSERT_TRUE(v2->olostepEnabled());
  r.tapXY(160, 183);  // Reversible OFF without modal
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  TEST_ASSERT_FALSE(v2->olostepEnabled());

  // Home::Settings -> ALL 10 BUTTONS
  r.tapXY(280, 223);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Settings, (uint8_t)v2->homeTab());

  // Settings #1: bright_minus (82, 42) — step down & clamp at 10
  TEST_ASSERT_EQUAL_UINT8(90, v2->brightnessPct());
  const uint8_t expDown[] = {75, 60, 45, 30, 15, 10, 10};
  for (size_t i = 0; i < sizeof(expDown); i++) {
    r.tapXY(82, 42);
    TEST_ASSERT_EQUAL_UINT8(expDown[i], v2->brightnessPct());
    TEST_ASSERT_EQUAL_UINT8(expDown[i], r.act.brightness);
  }

  // Settings #2: bright_plus (238, 42) — step up & clamp at 100
  const uint8_t expUp[] = {25, 40, 55, 70, 85, 100, 100};
  for (size_t i = 0; i < sizeof(expUp); i++) {
    r.tapXY(238, 42);
    TEST_ASSERT_EQUAL_UINT8(expUp[i], v2->brightnessPct());
    TEST_ASSERT_EQUAL_UINT8(expUp[i], r.act.brightness);
  }

  // Settings #3: timeout (82, 70) — full 4-state cycle 60 -> 300 -> 0 -> 30 -> 60
  TEST_ASSERT_EQUAL_UINT16(60, v2->saverTimeoutS());
  const uint16_t expTimeout[] = {300, 0, 30, 60};
  for (size_t i = 0; i < 4; i++) {
    r.tapXY(82, 70);
    TEST_ASSERT_EQUAL_UINT16(expTimeout[i], v2->saverTimeoutS());
  }

  // Settings #4: saver_now (238, 70) -> Saver active -> wake-tap over Status tab (40, 223) consumed!
  TEST_ASSERT_FALSE(v2->saverActive());
  r.tapXY(238, 70);
  TEST_ASSERT_TRUE(v2->saverActive());
  r.tapXY(40, 223);  // Directly over Status tab -> MUST only wake saver, staying on Settings!
  TEST_ASSERT_FALSE(v2->saverActive());
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Settings, (uint8_t)v2->homeTab());

  // Settings #5: rotate — cycle all 4 orientations 1 -> 2 -> 3 -> 0 -> 1 using both (82,98) and portrait-safe (62,98)
  TEST_ASSERT_EQUAL_UINT8(1, v2->rotationState());
  r.tapXY(82, 98);
  TEST_ASSERT_EQUAL_UINT8(2, v2->rotationState());
  TEST_ASSERT_EQUAL_UINT8(2, r.act.rotation);
  r.tapXY(62, 98);
  TEST_ASSERT_EQUAL_UINT8(3, v2->rotationState());
  TEST_ASSERT_EQUAL_UINT8(3, r.act.rotation);
  r.tapXY(62, 98);
  TEST_ASSERT_EQUAL_UINT8(0, v2->rotationState());
  TEST_ASSERT_EQUAL_UINT8(0, r.act.rotation);
  r.tapXY(62, 98);
  TEST_ASSERT_EQUAL_UINT8(1, v2->rotationState());
  TEST_ASSERT_EQUAL_UINT8(1, r.act.rotation);

  // Settings #6 (R2 #40, W-R2-1): home_settings.ota ("Check OTA", (238, 98))
  TEST_ASSERT_EQUAL_INT(0, r.act.otaChecks);
  r.tapXY(238, 98);
  TEST_ASSERT_EQUAL_INT(1, r.act.otaChecks);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Settings, (uint8_t)v2->homeTab());

  // Settings #7: restart (82, 126)
  TEST_ASSERT_EQUAL_INT(0, r.act.reboots);
  r.tapXY(82, 126);
  TEST_ASSERT_EQUAL_INT(1, r.act.reboots);

  // Settings #8: run_setup (238, 126) -> Welcome (align right after 1s poll so redirect does not race)
  r.now += 1050;
  r.ui.tick(r.now);
  r.tapXY(238, 126);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());
  // Provisioned 1s poll returns to Home, then switch back to Settings tab
  r.now += 1050;
  r.ui.tick(r.now);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  r.tapXY(280, 223);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Settings, (uint8_t)v2->homeTab());

  // Settings #9: calibrate (82, 154) -> full 4-step RawTouch calibration flow!
  const int calSaves0 = r.store.calSaves;
  const int calApplies0 = r.act.calApplies;
  r.tapXY(82, 154);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Calibrate, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_UINT8(S_Calibrate, v2->legacyCompatibleScreenId());
  TEST_ASSERT_EQUAL_INT(calSaves0 + 1, r.store.calSaves);      // zeroed before raw capture
  TEST_ASSERT_EQUAL_INT(calApplies0 + 1, r.act.calApplies);
  TEST_ASSERT_FALSE(r.touch.calOk);  // RawTouch now outputs raw ADC coordinates

  int16_t expCal[8];
  for (int step = 0; step < 4; step++) {
    int16_t tx = 0, ty = 0, rx = 0, ry = 0;
    calTarget(step, r.W, r.H, &tx, &ty);
    rawOf(tx, ty, &rx, &ry);
    expCal[step * 2] = rx;
    expCal[step * 2 + 1] = ry;
    r.tapRawXY(rx, ry);
    if (step < 3) {
      TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Calibrate, (uint8_t)v2->v2Screen());
    }
  }
  // Step 4 persists calibration, re-fits RawTouch, and returns to Home::Settings
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Settings, (uint8_t)v2->homeTab());
  TEST_ASSERT_EQUAL_INT(calSaves0 + 2, r.store.calSaves);
  TEST_ASSERT_EQUAL_INT(calApplies0 + 2, r.act.calApplies);
  TEST_ASSERT_TRUE(r.touch.calOk);
  TEST_ASSERT_EQUAL_INT16_ARRAY(expCal, r.store.cal, 8);
  // Prove calibrated tap works immediately after calibration
  r.tapXY(40, 223);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Status, (uint8_t)v2->homeTab());
  r.tapXY(280, 223);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)HomeTab::Settings, (uint8_t)v2->homeTab());

  // Settings #10: factory_reset (238, 154) -> ResetHold
  r.tapXY(238, 154);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::ResetHold, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_UINT8(S_ConfirmReset, v2->legacyCompatibleScreenId());

  // ResetHold.cancel (82, 213) -> returns to Home with 0 resets
  r.tapXY(82, 213);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Home, (uint8_t)v2->v2Screen());
  TEST_ASSERT_EQUAL_INT(0, r.store.resets);

  // Re-enter ResetHold via Settings
  r.tapXY(280, 223);
  r.tapXY(238, 154);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::ResetHold, (uint8_t)v2->v2Screen());

  // ResetHold.hold_3s (238, 213): partial hold + drag-off into neutral space -> cancels cleanly
  r.holdStartXY(238, 213);
  TEST_ASSERT_TRUE(v2->holdResetState().holding);
  r.holdAdvance(1000);
  TEST_ASSERT_TRUE(v2->holdResetState().progressPct > 0 && v2->holdResetState().progressPct < 100);
  r.holdMoveXY(160, 100);  // dragged off hold button into neutral space (not Cancel)
  TEST_ASSERT_FALSE(v2->holdResetState().holding);
  TEST_ASSERT_EQUAL_UINT8(0, v2->holdResetState().progressPct);
  r.holdRelease();
  TEST_ASSERT_EQUAL_INT(0, r.store.resets);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::ResetHold, (uint8_t)v2->v2Screen());

  // ResetHold.hold_3s: partial hold 2999ms + release -> aborts cleanly
  r.holdStartXY(238, 213);
  TEST_ASSERT_TRUE(v2->holdResetState().holding);
  r.holdAdvance(2999);
  TEST_ASSERT_TRUE(v2->holdResetState().progressPct < 100);
  TEST_ASSERT_EQUAL_INT(0, r.store.resets);
  r.holdRelease();
  TEST_ASSERT_FALSE(v2->holdResetState().holding);
  TEST_ASSERT_EQUAL_UINT8(0, v2->holdResetState().progressPct);
  TEST_ASSERT_EQUAL_INT(0, r.store.resets);
  TEST_ASSERT_EQUAL_STRING("HomeNet", r.store.ssid);

  // ResetHold.hold_3s: full >= 3000ms hold -> executes factory reset preserving miner key!
  const int rebootsBeforeReset = r.act.reboots;
  r.holdStartXY(238, 213);
  r.holdAdvance(1500);
  TEST_ASSERT_EQUAL_UINT8(50, v2->holdResetState().progressPct);
  TEST_ASSERT_EQUAL_INT(0, r.store.resets);
  r.holdAdvance(1500);  // total 3000ms
  TEST_ASSERT_EQUAL_INT(1, r.store.resets);
  TEST_ASSERT_EQUAL_INT(rebootsBeforeReset + 1, r.act.reboots);
  TEST_ASSERT_EQUAL_STRING("", r.store.ssid);
  TEST_ASSERT_EQUAL_STRING("", r.store.pass);
  TEST_ASSERT_EQUAL_STRING("", r.store.wallet);
  TEST_ASSERT_FALSE(r.store.provDone);
  TEST_ASSERT_EQUAL_STRING(kValidKey, r.store.key);  // Miner key preserved!
  TEST_ASSERT_EQUAL_UINT8((uint8_t)V2Screen::Welcome, (uint8_t)v2->v2Screen());
}

// =================================================================================================
// 8. Zero-Overlap & In-Bounds Hit-Rect Invariant Across EVERY Screen + Bench Center Pins
// =================================================================================================
void test_v2_zero_overlap_hit_rect_invariants_all_screens() {
  const int W = 320, H = 240;

  // Welcome (smooth & legacy)
  assertRectSetValidAndDisjoint("Welcome_smooth", {v2WelcomeScreenRect(W, H, true), v2WelcomeAppRect(W, H, true)}, W, H);
  assertRectSetValidAndDisjoint("Welcome_legacy", {v2WelcomeScreenRect(W, H, false), v2WelcomeAppRect(W, H, false)}, W,
                                H);

  // AppQr
  assertRectSetValidAndDisjoint("AppQr", {backBtn(W, H), v2AppQrUseScreenRect(W, H)}, W, H);

  // Key keep-choice
  assertRectSetValidAndDisjoint("Key_choice", {v2KeepKeyRect(W, H), v2UseDiffKeyRect(W, H)}, W, H);

  // WifiList (6 rows)
  {
    std::vector<Rect> rows;
    for (int i = 0; i < 6; i++) rows.push_back(gridBtn(i, 1, 6, W, H));
    assertRectSetValidAndDisjoint("WifiList", rows, W, H);
  }

  // Earn (3 rows)
  assertRectSetValidAndDisjoint("Earn", {gridBtn(0, 1, 3, W, H), gridBtn(1, 1, 3, W, H), gridBtn(2, 1, 3, W, H)}, W, H);

  // OlostepConsent
  assertRectSetValidAndDisjoint("OlostepConsent", {v2ConsentDeclineRect(W, H), v2ConsentAcceptRect(W, H)}, W, H);

  // Review
  assertRectSetValidAndDisjoint("Review", {backBtn(W, H), bottomRightBtn(W, H)}, W, H);

  // Connect & Done action button
  assertRectSetValidAndDisjoint("Connect_Done", {v2ConnectActionRect(W, H)}, W, H);

  // Home tabs
  std::vector<Rect> tabs = {
      v2TabRect(HomeTab::Status, W, H),
      v2TabRect(HomeTab::Network, W, H),
      v2TabRect(HomeTab::Miner, W, H),
      v2TabRect(HomeTab::Settings, W, H),
  };
  assertRectSetValidAndDisjoint("Home_tabs", tabs, W, H);

  // Home::Network (Change Wi-Fi + 4 tabs)
  {
    std::vector<Rect> rects = tabs;
    rects.push_back(Rect{8, (int16_t)(H - 72), (int16_t)(W - 16), 28});
    assertRectSetValidAndDisjoint("Home_Network", rects, W, H);
  }

  // Home::Miner (dVPN + Olostep + 4 tabs)
  {
    std::vector<Rect> rects = tabs;
    rects.push_back(Rect{8, (int16_t)(H - 102), (int16_t)(W - 16), 26});
    rects.push_back(Rect{8, (int16_t)(H - 70), (int16_t)(W - 16), 26});
    assertRectSetValidAndDisjoint("Home_Miner", rects, W, H);
  }

  // Home::Settings (all 10 buttons + 4 tabs)
  {
    std::vector<Rect> rects = tabs;
    rects.push_back(v2SettingsDimRect(W, H));
    rects.push_back(v2SettingsBrightRect(W, H));
    rects.push_back(v2SettingsTimeoutRect(W, H));
    rects.push_back(v2SettingsSaverNowRect(W, H));
    rects.push_back(v2SettingsRotateRect(W, H));
    rects.push_back(v2SettingsOtaRect(W, H));
    rects.push_back(v2SettingsRestartRect(W, H));
    rects.push_back(v2SettingsRerunSetupRect(W, H));
    rects.push_back(v2SettingsCalibrateRect(W, H));
    rects.push_back(v2SettingsResetRect(W, H));
    assertRectSetValidAndDisjoint("Home_Settings", rects, W, H);
  }

  // Verify portrait-safe rotate tap coordinate (62, 98) is inside v2SettingsRotateRect in BOTH 320x240 and 240x320!
  TEST_ASSERT_TRUE(v2SettingsRotateRect(320, 240).contains(62, 98));
  TEST_ASSERT_TRUE(v2SettingsRotateRect(240, 320).contains(62, 98));
  TEST_ASSERT_TRUE(v2SettingsOtaRect(320, 240).contains(238, 98));

  // ResetHold
  assertRectSetValidAndDisjoint("ResetHold", {v2HoldCancelBtnRect(W, H), v2HoldResetBtnRect(W, H)}, W, H);

  // On-screen keyboard across all 3 layers (field + all char keys + all 7 fn keys)
  for (int layer = 0; layer < 3; layer++) {
    std::vector<Rect> rects;
    rects.push_back(kbField(W, H));
    for (int row = 0; row < 4; row++) {
      const int n = (int)strlen(kbRow(layer, row));
      for (int col = 0; col < n; col++) {
        rects.push_back(kbKey(row, col, n, W, H));
      }
    }
    for (int fn = 0; fn < kFnCount; fn++) {
      rects.push_back(kbFn(fn, W, H));
    }
    char name[32];
    snprintf(name, sizeof(name), "Keyboard_layer%d", layer);
    assertRectSetValidAndDisjoint(name, rects, W, H);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_v2_boot_welcome_and_app_qr_smooth_and_legacy_rects);
  RUN_TEST(test_v2_key_keep_choice_and_all_119_keyboard_slots_on_key_kb);
  RUN_TEST(test_v2_wifi_list_all_controls_and_wifi_ssid_all_119_slots);
  RUN_TEST(test_v2_wifi_pass_all_119_slots_masking_cap63_and_validation);
  RUN_TEST(test_v2_wallet_all_119_slots_base32_accept_and_reject);
  RUN_TEST(test_v2_earn_olostep_review_connect_done_and_update_all_buttons);
  RUN_TEST(test_v2_home_all_tabs_network_miner_all_10_settings_saver_calibrate_reset_hold);
  RUN_TEST(test_v2_zero_overlap_hit_rect_invariants_all_screens);
  return UNITY_END();
}
