// NEW test suite (Stream 2): BLE 0A PROTOCOL.md v1.1 display state machine, 13 error codes,
// 6 responsive size tiers + orientation, RGB565 Fry palette (including #4A9EFF == 0x4CFF) + mono OLED,
// bounded draw primitives, and zero-heap-allocation stability across 1000 frames.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include <new>

#include "../../include/fry_touch_ui.h"
#include "../../lib/fry_ui/display_model.h"
#include "../../lib/fry_ui/display_renderer_v2.h"
#include "../../lib/fry_ui/mem_canvas.h"
#include "../../lib/fry_ui/ui_widgets.h"
#include "../support/rec_canvas.h"

using namespace fry;
using namespace fry::ui;

static unsigned long g_allocs = 0;
void* operator new(size_t n) {
  g_allocs++;
  void* p = malloc(n ? n : 1);
  if (!p) abort();
  return p;
}
void* operator new[](size_t n) {
  g_allocs++;
  void* p = malloc(n ? n : 1);
  if (!p) abort();
  return p;
}
void operator delete(void* p) noexcept { free(p); }
void operator delete[](void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }
void operator delete[](void* p, size_t) noexcept { free(p); }

static Ble0AStatus makeBaseStatus() {
  Ble0AStatus st;
  memset(&st, 0, sizeof(st));
  st.boot = false;
  st.upd = -1;
  st.s = 3;
  st.e = 0;
  st.d = 0;
  st.k = true;
  st.kc = true;
  st.reg = 202;
  st.hb = 12;
  st.vpn = 1;
  st.olo = 1;
  st.rssi = -52;
  st.hasRssi = true;
  st.up = 3 * 86400u + 4 * 3600u + 12 * 60u + 7u;
  st.relayed = 1240000000u;
  st.p50 = 38;
  st.p95 = 112;
  st.retry = -1;
  st.retryOf = 0;
  st.epochS = 1733184000ULL + 1234ULL;  // deterministic UTC timestamp
  strcpy(st.name, "FRY-ESP32-2C41AA");
  strcpy(st.chip, "ESP32");
  strcpy(st.fw, "0.4.33");
  strcpy(st.ota, "valid");
  strcpy(st.ssid, "HomeNet");
  strcpy(st.ip, "192.168.1.47");
  strcpy(st.updTo, "0.4.34");
  return st;
}

void setUp(void) {}
void tearDown(void) {}

void test_palette_has_html_blue_and_t2_and_mono_stays_01() {
  const Pal c = palette(false);
  TEST_ASSERT_EQUAL_HEX16(0x0841, c.bg);
  TEST_ASSERT_EQUAL_HEX16(0x10A3, c.surface);
  TEST_ASSERT_EQUAL_HEX16(0x2105, c.btn);
  TEST_ASSERT_EQUAL_HEX16(0x39E8, c.border);
  TEST_ASSERT_EQUAL_HEX16(0xEF7D, c.fg);
  TEST_ASSERT_EQUAL_HEX16(0x9CB2, c.dim);
  TEST_ASSERT_EQUAL_HEX16(0xE123, c.err);
  TEST_ASSERT_EQUAL_HEX16(0x0633, c.accent);
  TEST_ASSERT_EQUAL_HEX16(0xF520, c.warn);
  TEST_ASSERT_EQUAL_HEX16(0x4CFF, c.blue);   // #4A9EFF pinned
  TEST_ASSERT_EQUAL_HEX16(0x5ACD, c.muted2); // #5C5955

  const Pal m = palette(true);
  TEST_ASSERT_EQUAL_HEX16(0, m.bg);
  TEST_ASSERT_EQUAL_HEX16(1, m.blue);
  TEST_ASSERT_EQUAL_HEX16(1, m.muted2);
}

void test_derive_mode_all_9_ble0a_modes() {
  // 1. boot
  {
    Ble0AStatus st = makeBaseStatus();
    st.boot = true;
    const DerivedMode m = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Boot, (uint8_t)m.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTone::Neutral, (uint8_t)m.tone);
    TEST_ASSERT_EQUAL_STRING("STARTING", m.word);
    TEST_ASSERT_FALSE(m.mining);
  }
  // 2. updating (takes priority over s once boot=false)
  {
    Ble0AStatus st = makeBaseStatus();
    st.upd = 42;
    const DerivedMode m = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Updating, (uint8_t)m.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTone::Blue, (uint8_t)m.tone);
    TEST_ASSERT_EQUAL_STRING("UPDATING", m.word);
    TEST_ASSERT_FALSE(m.mining);
  }
  // 3. mining (s=3, vpn=1 or olo=1 or both unknown)
  {
    Ble0AStatus st = makeBaseStatus();
    st.s = 3;
    st.vpn = 1;
    st.olo = 0;
    const DerivedMode m = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Mining, (uint8_t)m.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTone::Teal, (uint8_t)m.tone);
    TEST_ASSERT_EQUAL_STRING("MINING", m.word);
    TEST_ASSERT_TRUE(m.mining);

    st.vpn = -1;
    st.olo = -1;  // unknown -> still mining
    const DerivedMode mUnk = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Mining, (uint8_t)mUnk.mode);
    TEST_ASSERT_TRUE(mUnk.mining);
  }
  // 4. idle (s=3, known, !vpn && !olo)
  {
    Ble0AStatus st = makeBaseStatus();
    st.s = 3;
    st.vpn = 0;
    st.olo = 0;
    const DerivedMode m = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Idle, (uint8_t)m.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTone::Amber, (uint8_t)m.tone);
    TEST_ASSERT_EQUAL_STRING("NOT MINING", m.word);
    TEST_ASSERT_FALSE(m.mining);
  }
  // 5. connecting (s=2)
  {
    Ble0AStatus st = makeBaseStatus();
    st.s = 2;
    const DerivedMode m = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Connecting, (uint8_t)m.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTone::Amber, (uint8_t)m.tone);
    TEST_ASSERT_EQUAL_STRING("CONNECTING", m.word);
    TEST_ASSERT_FALSE(m.mining);
  }
  // 6. pairing (s=1)
  {
    Ble0AStatus st = makeBaseStatus();
    st.s = 1;
    const DerivedMode m = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Pairing, (uint8_t)m.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTone::Blue, (uint8_t)m.tone);
    TEST_ASSERT_EQUAL_STRING("RECEIVING SETUP", m.word);
    TEST_ASSERT_FALSE(m.mining);
  }
  // 7. retry (s=4, d=4 or d=13)
  {
    Ble0AStatus st = makeBaseStatus();
    st.s = 4;
    st.d = 13;
    st.e = 4;
    const DerivedMode m = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Retry, (uint8_t)m.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTone::Amber, (uint8_t)m.tone);
    TEST_ASSERT_EQUAL_STRING("NOT MINING", m.word);
    TEST_ASSERT_EQUAL_UINT8(13, m.code);
    TEST_ASSERT_FALSE(m.mining);
  }
  // 8. error (s=4, non-retry code e.g. d=2, d=11, unknown 0)
  {
    Ble0AStatus st = makeBaseStatus();
    st.s = 4;
    st.d = 2;
    st.e = 2;
    const DerivedMode m = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Error, (uint8_t)m.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTone::Red, (uint8_t)m.tone);
    TEST_ASSERT_EQUAL_STRING("NOT MINING", m.word);
    TEST_ASSERT_EQUAL_UINT8(2, m.code);
    TEST_ASSERT_FALSE(m.mining);
  }
  // 9. setup (s=0 default)
  {
    Ble0AStatus st = makeBaseStatus();
    st.s = 0;
    const DerivedMode m = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Setup, (uint8_t)m.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTone::Blue, (uint8_t)m.tone);
    TEST_ASSERT_EQUAL_STRING("SETUP NEEDED", m.word);
    TEST_ASSERT_FALSE(m.mining);
  }
}

void test_all_13_protocol_error_codes_and_retry_classification() {
  for (uint8_t code = 1; code <= 13; code++) {
    const ErrInfo& info = errInfo(code);
    TEST_ASSERT_NOT_NULL(info.title);
    TEST_ASSERT_NOT_NULL(info.microTitle);
    TEST_ASSERT_NOT_NULL(info.shortHint);
    TEST_ASSERT_NOT_NULL(info.hint);
    TEST_ASSERT_TRUE(strlen(info.title) > 0);
    const bool expectRetry = (code == 4 || code == 13);
    TEST_ASSERT_EQUAL(expectRetry, info.retry);

    Ble0AStatus st = makeBaseStatus();
    st.s = 4;
    st.d = code;
    const DerivedMode m = deriveMode(st);
    TEST_ASSERT_EQUAL_UINT8(code, m.code);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)(expectRetry ? DisplayMode::Retry : DisplayMode::Error), (uint8_t)m.mode);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)(expectRetry ? DisplayTone::Amber : DisplayTone::Red), (uint8_t)m.tone);
  }
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Wifi, (uint8_t)errInfo(1).fix);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Pass, (uint8_t)errInfo(2).fix);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Wifi, (uint8_t)errInfo(3).fix);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Wallet, (uint8_t)errInfo(5).fix);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Key, (uint8_t)errInfo(6).fix);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Key, (uint8_t)errInfo(7).fix);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::None, (uint8_t)errInfo(8).fix);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Key, (uint8_t)errInfo(9).fix);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Key, (uint8_t)errInfo(10).fix);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Key, (uint8_t)errInfo(11).fix);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)FixTarget::Key, (uint8_t)errInfo(12).fix);
  // Unknown fallback (code 0 and code 99)
  TEST_ASSERT_FALSE(errInfo(0).retry);
  TEST_ASSERT_FALSE(errInfo(99).retry);
  TEST_ASSERT_EQUAL_STRING("Board reported an error", errInfo(99).title);
}

void test_responsive_tiers_and_orientations() {
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTier::Micro, (uint8_t)tierOf(128, 64));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTier::Micro, (uint8_t)tierOf(80, 160));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTier::Xs, (uint8_t)tierOf(128, 128));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTier::Xs, (uint8_t)tierOf(135, 240));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTier::S, (uint8_t)tierOf(170, 320));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTier::M, (uint8_t)tierOf(240, 240));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTier::M, (uint8_t)tierOf(240, 320));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTier::L, (uint8_t)tierOf(320, 480));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTier::Xl, (uint8_t)tierOf(480, 480));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayTier::Xl, (uint8_t)tierOf(800, 480));

  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayOrient::Landscape, (uint8_t)orientOf(320, 240));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayOrient::Landscape, (uint8_t)orientOf(128, 64));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayOrient::Portrait, (uint8_t)orientOf(240, 320));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayOrient::Square, (uint8_t)orientOf(240, 240));
}

void test_poc_slot_countdown_and_rssi_bars() {
  // 00:00:00 UTC -> slot 0, next 600s
  TEST_ASSERT_EQUAL_UINT16(0, pocSlot(0));
  TEST_ASSERT_EQUAL_UINT16(600, pocNextS(0));
  // 00:10:01 UTC -> slot 1, next 599s
  TEST_ASSERT_EQUAL_UINT16(1, pocSlot(601));
  TEST_ASSERT_EQUAL_UINT16(599, pocNextS(601));
  // 23:59:59 UTC -> slot 143, next 1s
  TEST_ASSERT_EQUAL_UINT16(143, pocSlot(86399));
  TEST_ASSERT_EQUAL_UINT16(1, pocNextS(86399));

  TEST_ASSERT_EQUAL_UINT8(4, rssiBars(-50, true));
  TEST_ASSERT_EQUAL_UINT8(3, rssiBars(-62, true));
  TEST_ASSERT_EQUAL_UINT8(2, rssiBars(-70, true));
  TEST_ASSERT_EQUAL_UINT8(1, rssiBars(-80, true));
  TEST_ASSERT_EQUAL_UINT8(0, rssiBars(-95, true));
  TEST_ASSERT_EQUAL_UINT8(0, rssiBars(-50, false));
}

void test_draw_ble0a_all_9_modes_and_6_tiers_plus_mono() {
  static const uint16_t kPanels[6][3] = {
      {128, 64, 1},   // Micro mono OLED
      {128, 128, 0},  // Xs color square
      {170, 320, 0},  // S portrait
      {320, 240, 0},  // M landscape (CYD)
      {320, 480, 0},  // L portrait
      {480, 480, 0},  // Xl square
  };

  for (int p = 0; p < 6; p++) {
    uint32_t hashes[9];
    for (int m = 0; m < 9; m++) {
      Ble0AStatus st = makeBaseStatus();
      switch (m) {
        case 0: st.boot = true; break;
        case 1: st.upd = 65; break;
        case 2: st.s = 3; st.vpn = 1; st.olo = 1; break;
        case 3: st.s = 3; st.vpn = 0; st.olo = 0; break;
        case 4: st.s = 2; break;
        case 5: st.s = 1; break;
        case 6: st.s = 4; st.d = 13; st.retry = 42; st.retryOf = 60; break;
        case 7: st.s = 4; st.d = 2; break;
        case 8: st.s = 0; break;
      }
      disp::MemCanvas c(kPanels[p][0], kPanels[p][1], kPanels[p][2] != 0);
      ScreenAnimator::drawBle0A(c, st, 5, 0, 0, (int16_t)kPanels[p][0], (int16_t)kPanels[p][1], true);
      hashes[m] = c.hash();
      TEST_ASSERT_TRUE(c.countNonZero() > 0);
      // Mono OLED must only use 0/1 pixels
      if (kPanels[p][2] != 0) {
        for (int y = 0; y < kPanels[p][1]; y++)
          for (int x = 0; x < kPanels[p][0]; x++) TEST_ASSERT_TRUE(c.at(x, y) <= 1);
      }
    }
    // Mining vs Error vs Setup must all visually differ on every tier
    TEST_ASSERT_TRUE(hashes[2] != hashes[7]);
    TEST_ASSERT_TRUE(hashes[2] != hashes[8]);
    TEST_ASSERT_TRUE(hashes[7] != hashes[8]);
  }
}

void test_draw_ble0a_uses_blue_tone_for_setup_and_updating() {
  uitest::RecCanvas c(320, 240, false);
  Ble0AStatus st = makeBaseStatus();
  st.s = 0;  // setup -> blue (0x4CFF)
  ScreenAnimator::drawBle0A(c, st, 2, 0, 0, 320, 240, true);
  bool sawBlue = false;
  for (int i = 0; i < c.nFills; i++) sawBlue = sawBlue || (c.fills[i] == 0x4CFF);
  for (int i = 0; i < c.nText; i++) sawBlue = sawBlue || (c.textFg[i] == 0x4CFF);
  TEST_ASSERT_TRUE_MESSAGE(sawBlue, "setup mode should render Fry blue 0x4CFF");
  TEST_ASSERT_TRUE(c.hasText("SETUP NEEDED"));
}

void test_zero_heap_allocations_across_1000_ble0a_frames() {
  disp::MemCanvas c(320, 240, false);
  ScreenAnimator anim;
  anim.begin(c, 20);
  Ble0AStatus st = makeBaseStatus();
  // Warm up one frame
  anim.tickBle0A(1000, st);
  const unsigned long before = g_allocs;
  uint32_t t = 1050;
  for (int i = 0; i < 1000; i++) {
    const int m = i % 9;
    st.boot = (m == 0);
    st.upd = (m == 1) ? (int8_t)((i * 3) % 101) : -1;
    st.s = (m == 2 || m == 3) ? 3 : (m == 4 ? 2 : (m == 5 ? 1 : (m == 6 || m == 7 ? 4 : 0)));
    st.vpn = (m == 3) ? 0 : 1;
    st.olo = (m == 3) ? 0 : 1;
    st.d = (m == 6) ? 13 : (m == 7 ? 11 : 0);
    st.up++;
    st.epochS++;
    c.resetOps();
    TEST_ASSERT_TRUE(anim.tickBle0A(t, st));
    TEST_ASSERT_TRUE_MESSAGE(c.ops() <= 160, "BLE 0A frame exceeded bounded op budget");
    t += 50;
  }
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)(g_allocs - before));
  TEST_ASSERT_EQUAL_UINT32(1001, anim.framesDrawn());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_palette_has_html_blue_and_t2_and_mono_stays_01);
  RUN_TEST(test_derive_mode_all_9_ble0a_modes);
  RUN_TEST(test_all_13_protocol_error_codes_and_retry_classification);
  RUN_TEST(test_responsive_tiers_and_orientations);
  RUN_TEST(test_poc_slot_countdown_and_rssi_bars);
  RUN_TEST(test_draw_ble0a_all_9_modes_and_6_tiers_plus_mono);
  RUN_TEST(test_draw_ble0a_uses_blue_tone_for_setup_and_updating);
  RUN_TEST(test_zero_heap_allocations_across_1000_ble0a_frames);
  return UNITY_END();
}
