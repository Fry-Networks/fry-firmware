// ScreenAnimator liveness (v0.4.33): every state keeps visible motion even in the header (orbit spinner + pulse dot) and shows a
// ticking uptime string; frames stay distinct at a slow 150 ms tick; only palette colours are used; no heap after begin(); bounded ops.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include <new>

#include "../../include/fry_touch_ui.h"
#include "../../lib/fry_ui/mem_canvas.h"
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

static const MinerState kStates[7] = {MinerState::Boot,        MinerState::SetupAP,     MinerState::WifiConnecting,
                                      MinerState::Mining,      MinerState::HeartbeatOk, MinerState::OtaUpdating,
                                      MinerState::Error};
static const uint16_t kDims[3][3] = {{128, 64, 1}, {128, 32, 1}, {240, 240, 0}};

static MinerStatus mk(MinerState st, uint32_t up = 3661) {
  MinerStatus s;
  memset(&s, 0, sizeof(s));
  s.state = st;
  strcpy(s.ssid, "HomeNet");
  strcpy(s.ip, "192.168.1.50");
  strcpy(s.apSsid, "FRY-Setup-A1B2");
  strcpy(s.apIp, "192.168.4.1");
  strcpy(s.fwVersion, "0.4.33");
  strcpy(s.otaStage, "download");
  s.otaPct = 40;
  s.rssi = -60;
  s.uptimeS = up;
  s.lastHeartbeatOk = true;
  s.errCode = 7;
  return s;
}

// FNV over the right half of the header rows: where only the title (left) used to be drawn.
static uint32_t headerRightHash(const disp::MemCanvas& c, int sz) {
  uint32_t h = 2166136261u;
  const int rows = 8 * sz + 2;
  for (int y = 0; y < rows; y++)
    for (int x = c.width() / 2; x < c.width(); x++) h = (h ^ c.at(x, y)) * 16777619u;
  return h;
}

void setUp(void) {}
void tearDown(void) {}

void test_header_moves_every_frame_in_every_state_and_size() {
  for (int d = 0; d < 3; d++)
    for (int i = 0; i < 7; i++) {
      const int sz = (kDims[d][0] >= 200 && kDims[d][1] >= 100) ? 2 : 1;
      uint32_t prev = 0;
      int moved = 0;
      for (uint32_t f = 0; f < 12; f++) {
        disp::MemCanvas c(kDims[d][0], kDims[d][1], kDims[d][2] != 0);
        ScreenAnimator::drawInto(c, mk(kStates[i]), f, 0, 0, (int16_t)kDims[d][0], (int16_t)kDims[d][1], true);
        const uint32_t h = headerRightHash(c, sz);
        if (f > 0 && h != prev) moved++;
        prev = h;
      }
      char msg[64];
      snprintf(msg, sizeof msg, "dim %d state %d header static", d, i);
      TEST_ASSERT_TRUE_MESSAGE(moved >= 10, msg);
    }
}

void test_uptime_with_seconds_in_every_state_and_it_ticks() {
  for (int i = 0; i < 7; i++) {
    disp::MemCanvas a(240, 240, false), b(240, 240, false);
    ScreenAnimator::drawInto(a, mk(kStates[i], 3661), 3, 0, 0, 240, 240, true);
    ScreenAnimator::drawInto(b, mk(kStates[i], 3662), 3, 0, 0, 240, 240, true);
    char msg[48];
    snprintf(msg, sizeof msg, "state %d uptime text", i);
    TEST_ASSERT_TRUE_MESSAGE(a.hasText("1h01m01s"), msg);
    TEST_ASSERT_TRUE_MESSAGE(b.hasText("1h01m02s"), msg);
    TEST_ASSERT_TRUE_MESSAGE(a.hash() != b.hash(), msg);
  }
}

void test_whole_frames_stay_distinct_at_a_150ms_tick() {
  for (int d = 0; d < 3; d++)
    for (int i = 0; i < 7; i++) {
      disp::MemCanvas c(kDims[d][0], kDims[d][1], kDims[d][2] != 0);
      ScreenAnimator a;
      a.begin(c, 20);
      const MinerStatus s = mk(kStates[i]);
      uint32_t prev = 0;
      int moved = 0;
      for (int f = 0; f < 12; f++) {
        TEST_ASSERT_TRUE(a.tick(1000 + f * 150, s));
        const uint32_t h = c.hash();
        if (f > 0 && h != prev) moved++;
        prev = h;
      }
      TEST_ASSERT_TRUE(moved >= 11);
    }
}

void test_20fps_cap_draws_every_50ms_and_no_faster() {
  disp::MemCanvas c(240, 240, false);
  ScreenAnimator a;
  a.begin(c, 20);
  const MinerStatus s = mk(MinerState::Mining);
  TEST_ASSERT_TRUE(a.tick(1000, s));
  TEST_ASSERT_FALSE(a.tick(1049, s));
  TEST_ASSERT_TRUE(a.tick(1050, s));
}

void test_new_drawing_uses_only_palette_colours() {
  static const uint16_t ok[] = {0x0841, 0x10A3, 0x2105, 0xE123, 0xF984, 0x0633, 0xEF7D, 0xF520, 0x9CB2};  // official roles + the pinned dim
  for (int i = 0; i < 7; i++) {
    uitest::RecCanvas c(240, 240, false);
    for (uint32_t f = 0; f < 12; f++) ScreenAnimator::drawInto(c, mk(kStates[i]), f, 0, 0, 240, 240, true);
    for (int k = 0; k < c.nFills; k++) {
      bool found = false;
      for (uint16_t v : ok) found = found || v == c.fills[k];
      char msg[48];
      snprintf(msg, sizeof msg, "state %d fill 0x%04X", i, c.fills[k]);
      TEST_ASSERT_TRUE_MESSAGE(found, msg);
    }
  }
}

void test_mono_uses_only_0_and_1() {
  for (int i = 0; i < 7; i++) {
    uitest::RecCanvas c(128, 64, true);
    for (uint32_t f = 0; f < 12; f++) ScreenAnimator::drawInto(c, mk(kStates[i]), f, 0, 0, 128, 64, true);
    for (int k = 0; k < c.nFills; k++) TEST_ASSERT_TRUE(c.fills[k] <= 1);
  }
}

void test_zero_heap_and_bounded_ops() {
  disp::MemCanvas c(128, 64, true);
  ScreenAnimator a;
  a.begin(c, 15);
  MinerStatus s = mk(MinerState::Mining);
  a.tick(1000, s);
  const unsigned long before = g_allocs;
  for (int i = 0; i < 500; i++) {
    s.state = kStates[(i / 50) % 7];
    c.resetOps();
    if (a.tick(2000 + i * 70, s)) TEST_ASSERT_TRUE(c.ops() <= 120);
  }
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)(g_allocs - before));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_header_moves_every_frame_in_every_state_and_size);
  RUN_TEST(test_uptime_with_seconds_in_every_state_and_it_ticks);
  RUN_TEST(test_whole_frames_stay_distinct_at_a_150ms_tick);
  RUN_TEST(test_20fps_cap_draws_every_50ms_and_no_faster);
  RUN_TEST(test_new_drawing_uses_only_palette_colours);
  RUN_TEST(test_mono_uses_only_0_and_1);
  RUN_TEST(test_zero_heap_and_bounded_ops);
  return UNITY_END();
}
