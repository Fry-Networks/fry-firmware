// Unit tests for bench-only FB_DUMP + V2 render helpers (src/ui/ui_fb_dump.h).
// Host-compiled under pio test -e native_ui.
#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include "../../lib/fry_ui/mem_canvas.h"
#include "../../src/ui/ui_fb_dump.h"

namespace {

struct FakeStream {
  uint8_t buf[256];
  size_t len = 0;
  size_t pos = 0;

  void feed(const char* s) {
    while (*s && len < sizeof(buf)) buf[len++] = (uint8_t)*s++;
  }
  void feedBytes(const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n && len < sizeof(buf); i++) buf[len++] = p[i];
  }
  int available() const { return (int)(len - pos); }
  int peek() const { return pos < len ? (int)buf[pos] : -1; }
  int read() { return pos < len ? (int)buf[pos++] : -1; }
};

}  // namespace

void setUp(void) {}
void tearDown(void) {}

void test_rgb888_to_rgb565_exact() {
  TEST_ASSERT_EQUAL_HEX16(0x0000, fry_ui_fb::rgb888To565(0, 0, 0));
  TEST_ASSERT_EQUAL_HEX16(0xFFFF, fry_ui_fb::rgb888To565(255, 255, 255));
  TEST_ASSERT_EQUAL_HEX16(0xF800, fry_ui_fb::rgb888To565(255, 0, 0));
  TEST_ASSERT_EQUAL_HEX16(0x07E0, fry_ui_fb::rgb888To565(0, 255, 0));
  TEST_ASSERT_EQUAL_HEX16(0x001F, fry_ui_fb::rgb888To565(0, 0, 255));
  // Fry dark background #09090B -> R=9(1), G=9(2), B=11(1) => (1<<11)|(2<<5)|1 = 0x0841
  TEST_ASSERT_EQUAL_HEX16(0x0841, fry_ui_fb::rgb888To565(0x09, 0x09, 0x0B));
  // Fry teal accent #2EE6B8 -> R=0x2E(5), G=0xE6(57), B=0xB8(23) => 0x2F37
  TEST_ASSERT_EQUAL_HEX16(0x2F37, fry_ui_fb::rgb888To565(0x2E, 0xE6, 0xB8));
}

void test_crc32_known_vector_and_streaming() {
  const uint8_t vec[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  uint32_t c = fry_ui_fb::crc32Init();
  c = fry_ui_fb::crc32Update(c, vec, 4);
  c = fry_ui_fb::crc32Update(c, vec + 4, 5);
  TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, fry_ui_fb::crc32Final(c));
}

void test_encode_row_565_be_hex_and_crc() {
  const uint16_t row[4] = {0x0000, 0x0841, 0x2F37, 0xABCD};
  char hex[32];
  uint32_t crc = fry_ui_fb::crc32Init();
  const size_t n = fry_ui_fb::encodeRow565HexBE(row, 4, hex, sizeof(hex), &crc);
  TEST_ASSERT_EQUAL_UINT32(16, (uint32_t)n);
  TEST_ASSERT_EQUAL_STRING("000008412f37abcd", hex);

  // Verify CRC matches raw big-endian byte sequence
  const uint8_t raw[8] = {0x00, 0x00, 0x08, 0x41, 0x2F, 0x37, 0xAB, 0xCD};
  const uint32_t expected = fry_ui_fb::crc32Final(fry_ui_fb::crc32Update(fry_ui_fb::crc32Init(), raw, sizeof(raw)));
  TEST_ASSERT_EQUAL_HEX32(expected, fry_ui_fb::crc32Final(crc));

  // Undersized buffer must fail safely (return 0)
  char tiny[16];
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)fry_ui_fb::encodeRow565HexBE(row, 4, tiny, sizeof(tiny), nullptr));
}

void test_line_assembler_non_colliding_with_fry_test_and_improv() {
  fry_ui_fb::BenchFbLineAssembler<FakeStream> a;
  FakeStream s;

  // FRY_TEST line starts with 'F': must NOT be consumed or owned by BENCH_FB
  s.feed("FRY_TEST INFO\n");
  int calls = 0;
  bool owns = a.step(s, 100, [&](char*) { calls++; });
  TEST_ASSERT_FALSE(owns);
  TEST_ASSERT_EQUAL_INT(0, calls);
  TEST_ASSERT_EQUAL_INT('F', s.peek());

  // Improv header starts with 'I': untouched
  FakeStream sImp;
  const uint8_t improv[6] = {'I', 'M', 'P', 'R', 'O', 'V'};
  sImp.feedBytes(improv, sizeof(improv));
  owns = a.step(sImp, 200, [&](char*) { calls++; });
  TEST_ASSERT_FALSE(owns);
  TEST_ASSERT_EQUAL_INT(0, calls);
  TEST_ASSERT_EQUAL_INT(6, sImp.available());

  // Partial BENCH_FB line: owns stream until newline arrives, then dispatches cleanly
  FakeStream sFb;
  sFb.feed("BENCH_FB V2_DISP ");
  char got[64] = {0};
  owns = a.step(sFb, 300, [&](char* line) {
    calls++;
    strncpy(got, line, sizeof(got) - 1);
  });
  TEST_ASSERT_TRUE(owns);
  TEST_ASSERT_EQUAL_INT(0, calls);

  sFb.feed("live\n");
  owns = a.step(sFb, 310, [&](char* line) {
    calls++;
    strncpy(got, line, sizeof(got) - 1);
  });
  TEST_ASSERT_FALSE(owns);
  TEST_ASSERT_EQUAL_INT(1, calls);
  TEST_ASSERT_EQUAL_STRING("BENCH_FB V2_DISP live", got);
}

void test_v2_display_all_states_320x240_non_empty_and_distinct() {
  const char* states[5] = {"live", "setup", "connecting", "error", "ota"};
  uint32_t hashes[5] = {0};
  uint32_t crcs[5] = {0};

  for (int i = 0; i < 5; i++) {
    fry::disp::MemCanvas canvas(320, 240, false);
    TEST_ASSERT_TRUE_MESSAGE(fry_ui_fb::renderV2Display(canvas, states[i]), states[i]);
    TEST_ASSERT_TRUE_MESSAGE(canvas.countNonZero() > 5000, states[i]);
    hashes[i] = canvas.hash();

    // Serialize all 240 rows to prove 320x240 RGB565BE framing + CRC determinism
    uint16_t rowBuf[320];
    char hexBuf[320 * 4 + 1];
    uint32_t crc = fry_ui_fb::crc32Init();
    size_t totalHex = 0;
    for (int y = 0; y < 240; y++) {
      for (int x = 0; x < 320; x++) rowBuf[x] = canvas.at(x, y);
      const size_t n = fry_ui_fb::encodeRow565HexBE(rowBuf, 320, hexBuf, sizeof(hexBuf), &crc);
      TEST_ASSERT_EQUAL_UINT32(1280, (uint32_t)n);
      totalHex += n;
    }
    TEST_ASSERT_EQUAL_UINT32(320u * 240u * 4u, (uint32_t)totalHex);
    crcs[i] = fry_ui_fb::crc32Final(crc);
  }

  for (int i = 0; i < 5; i++) {
    for (int j = i + 1; j < 5; j++) {
      TEST_ASSERT_NOT_EQUAL_UINT32(hashes[i], hashes[j]);
      TEST_ASSERT_NOT_EQUAL_UINT32(crcs[i], crcs[j]);
    }
  }

  fry::disp::MemCanvas bad(320, 240, false);
  TEST_ASSERT_FALSE(fry_ui_fb::renderV2Display(bad, "unknown_state"));
}

void test_v2_touch_all_screens_320x240_non_empty_and_distinct() {
  struct Case {
    const char* name;
    const char* expectedText;
  };
  const Case cases[9] = {
      {"welcome", "Set up miner"},
      {"home_status", "MINING"},
      {"home_network", "Network"},
      {"home_miner", "Miner"},
      {"home_settings", "Settings"},
      {"key", "FEM-"},
      {"wallet", "Algorand address"},
      {"olostep", "Olostep web relay"},
      {"reset_hold", "Factory reset"},
  };
  uint32_t hashes[9] = {0};

  for (int i = 0; i < 9; i++) {
    fry::disp::MemCanvas canvas(320, 240, false);
    TEST_ASSERT_TRUE_MESSAGE(fry_ui_fb::renderV2Touch(canvas, cases[i].name), cases[i].name);
    TEST_ASSERT_TRUE_MESSAGE(canvas.countNonZero() > 5000, cases[i].name);
    TEST_ASSERT_TRUE_MESSAGE(canvas.hasText(cases[i].expectedText), cases[i].name);
    hashes[i] = canvas.hash();
  }

  for (int i = 0; i < 9; i++) {
    for (int j = i + 1; j < 9; j++) {
      TEST_ASSERT_NOT_EQUAL_UINT32(hashes[i], hashes[j]);
    }
  }

  fry::disp::MemCanvas bad(320, 240, false);
  TEST_ASSERT_FALSE(fry_ui_fb::renderV2Touch(bad, "nonexistent_screen"));
}

void test_ui_test_guard_rejects_release_envs() {
  const int rc = system(
      "python3 -c \"import sys; sys.path.insert(0, 'tools'); import ui_test_guard; "
      "assert ui_test_guard.check('esp32-cyd-touch', '-DFRY_UI_TEST_CMD=1') is not None; "
      "assert ui_test_guard.check('esp32', '-DFRY_UI_TEST_CMD=1') is not None; "
      "assert ui_test_guard.check('esp32s3', '-DFRY_UI_TEST_CMD=1') is not None; "
      "assert ui_test_guard.check('esp32-cyd-touch_hwtest', '-DFRY_UI_TEST_CMD=1') is None\"");
  TEST_ASSERT_EQUAL_INT(0, rc);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_rgb888_to_rgb565_exact);
  RUN_TEST(test_crc32_known_vector_and_streaming);
  RUN_TEST(test_encode_row_565_be_hex_and_crc);
  RUN_TEST(test_line_assembler_non_colliding_with_fry_test_and_improv);
  RUN_TEST(test_v2_display_all_states_320x240_non_empty_and_distinct);
  RUN_TEST(test_v2_touch_all_screens_320x240_non_empty_and_distinct);
  RUN_TEST(test_ui_test_guard_rejects_release_envs);
  return UNITY_END();
}
