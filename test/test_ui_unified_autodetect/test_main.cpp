// Unified esp32 / esp32s3 images: the web flasher sets the screen with `FRY+DISPLAY=<name>`; the stored preset then drives the
// existing boot probe. Covers the command parser + chip table, persistence, the stored-preset-vs-chip check, the
// stored-preset -> mode path on the base image, and the line reader (Improv bytes must pass through unchanged).
#include <string.h>
#include <unity.h>

#include "../../include/fry_config_store.h"
#include "../../lib/fry_ui/display_cmd.h"
#include "../support/display_mock.h"
#include "../support/ui_fakes.h"

using namespace fry;
using namespace fry::disp;
using fry::cfg::DisplayMode;

void setUp(void) {}
void tearDown(void) {}

namespace {
void cydPanel(disptest::MockBus& b) {
  b.tftMode = 1;
  b.idD3[0] = 0x00; b.idD3[1] = 0x93; b.idD3[2] = 0x41;
  b.id04[0] = 0x00; b.id04[1] = 0x93; b.id04[2] = 0x41;
  b.xptPresent = true;
}
const uint8_t kEsp32Cands[2] = {PRESET_ESP32_OLED, PRESET_ESP32_CYD};

struct Feed {  // scripted serial stream
  const char* data;
  size_t len, pos = 0;
  Feed(const char* d, size_t l) : data(d), len(l) {}
  int available() { return (int)(len - pos); }
  int peek() { return pos < len ? (uint8_t)data[pos] : -1; }
  int read() { return pos < len ? (uint8_t)data[pos++] : -1; }
};
struct Sink {  // what the other consumer (Improv) gets back
  uint8_t bytes[64];
  size_t n = 0;
  void operator()(uint8_t b) { if (n < sizeof(bytes)) bytes[n++] = b; }
};
}  // namespace

void test_parse_table_per_chip() {
  struct Case { const char* line; Chip chip; bool ok; uint8_t preset; };
  const Case cases[] = {
      {"FRY+DISPLAY=none", Chip::Esp32, true, 0},        {"FRY+DISPLAY=oled", Chip::Esp32, true, PRESET_ESP32_OLED},
      {"FRY+DISPLAY=cyd", Chip::Esp32, true, PRESET_ESP32_CYD}, {"FRY+DISPLAY=s3tft", Chip::Esp32, false, 0},
      {"FRY+DISPLAY=s3cap", Chip::Esp32, false, 0},      {"FRY+DISPLAY=none", Chip::Esp32S3, true, 0},
      {"FRY+DISPLAY=s3tft", Chip::Esp32S3, true, PRESET_ESP32S3_TFT}, {"FRY+DISPLAY=s3cap", Chip::Esp32S3, true, PRESET_ESP32S3_CAPTOUCH},
      {"FRY+DISPLAY=oled", Chip::Esp32S3, true, PRESET_ESP32S3_OLED}, {"FRY+DISPLAY=cyd", Chip::Esp32S3, false, 0},
      {"FRY+DISPLAY=CYD", Chip::Esp32, false, 0},        {"FRY+DISPLAY=", Chip::Esp32, false, 0},
      {"FRY+DISPLAY=cyd ", Chip::Esp32, false, 0},       {"FRY+DISPLAY=cydx", Chip::Esp32, false, 0},
      {"FRY+DISPLAY=cyd", Chip::Other, false, 0},        {"FRY+OTHER=cyd", Chip::Esp32, false, 0},
  };
  for (const Case& c : cases) {
    const DisplayCmd r = parseDisplayCommand(c.line, c.chip);
    char msg[80];
    snprintf(msg, sizeof msg, "case '%s' chip %d", c.line, (int)c.chip);
    TEST_ASSERT_EQUAL_MESSAGE(c.ok, r.ok, msg);
    if (c.ok) TEST_ASSERT_EQUAL_UINT8_MESSAGE(c.preset, r.preset, msg);
  }
}

void test_apply_persists_via_store_and_refusal_leaves_it_untouched() {
  uitest::FakeStore st;
  st.mode = DisplayMode::None;
  st.preset = 0;
  const DisplayCmd ok = parseDisplayCommand("FRY+DISPLAY=cyd", Chip::Esp32);
  TEST_ASSERT_TRUE(applyDisplayCommand(ok, st));
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, st.preset);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Auto, (uint8_t)st.mode);
  const DisplayCmd bad = parseDisplayCommand("FRY+DISPLAY=s3cap", Chip::Esp32);
  TEST_ASSERT_FALSE(applyDisplayCommand(bad, st));
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, st.preset);
  const DisplayCmd none = parseDisplayCommand("FRY+DISPLAY=none", Chip::Esp32);
  TEST_ASSERT_TRUE(applyDisplayCommand(none, st));
  TEST_ASSERT_EQUAL_UINT8(0, st.preset);
}

void test_reply_lines() {
  char out[48];
  formatDisplayReply(out, sizeof out, parseDisplayCommand("FRY+DISPLAY=cyd", Chip::Esp32), true);
  TEST_ASSERT_EQUAL_STRING("FRY+OK DISPLAY=cyd", out);
  formatDisplayReply(out, sizeof out, parseDisplayCommand("FRY+DISPLAY=cyd", Chip::Esp32), false);
  TEST_ASSERT_EQUAL_STRING("FRY+ERR nvs", out);
  formatDisplayReply(out, sizeof out, parseDisplayCommand("FRY+DISPLAY=s3cap", Chip::Esp32), true);
  TEST_ASSERT_EQUAL_STRING("FRY+ERR unsupported", out);
}

void test_stale_preset_is_not_valid_on_another_chip() {
  TEST_ASSERT_TRUE(presetValidForChip(PRESET_ESP32_CYD, Chip::Esp32));
  TEST_ASSERT_FALSE(presetValidForChip(PRESET_ESP32_CYD, Chip::Esp32S3));
  TEST_ASSERT_FALSE(presetValidForChip(PRESET_ESP32S3_CAPTOUCH, Chip::Esp32));
  TEST_ASSERT_FALSE(presetValidForChip(PRESET_ESP8266_OLED, Chip::Esp32));
  TEST_ASSERT_EQUAL_UINT8(0, effectivePreset(PRESET_ESP32_CYD, 0, Chip::Esp32S3));
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, effectivePreset(PRESET_ESP32_CYD, 0, Chip::Esp32));
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32S3_TFT, effectivePreset(0, PRESET_ESP32S3_TFT, Chip::Esp32S3));
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32S3_TFT, effectivePreset(PRESET_ESP32_CYD, PRESET_ESP32S3_TFT, Chip::Esp32S3));
  TEST_ASSERT_EQUAL_UINT8(PRESET_RPIPICOW_OLED, effectivePreset(0, PRESET_RPIPICOW_OLED, Chip::Other));
}

void test_stored_cyd_preset_on_base_esp32_reaches_touchscreen() {
  disptest::MockBus b;
  cydPanel(b);
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t preset = effectivePreset(PRESET_ESP32_CYD, 0, Chip::Esp32);
  const uint8_t r = bootProbe(preset, (uint8_t)DisplayMode::Auto, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, r);
  TEST_ASSERT_EQUAL_UINT8(FRY_DISP_TOUCHSCREEN, resolve(best, (uint8_t)DisplayMode::Auto, r).mode);
  TEST_ASSERT_TRUE(b.spiReads > 0);
}

void test_stored_s3_presets_resolve_on_base_s3() {
  for (int i = 0; i < 2; i++) {
    disptest::MockBus b;
    b.tftMode = 2;  // an ST7789 answers
    b.idD3[0] = 0x85; b.idD3[1] = 0x85; b.idD3[2] = 0x52;
    Info best;
    BoardPins pins;
    bool have = false;
    const uint8_t want = i ? PRESET_ESP32S3_CAPTOUCH : PRESET_ESP32S3_TFT;
    const uint8_t cands[3] = {PRESET_ESP32S3_CAPTOUCH, PRESET_ESP32S3_TFT, PRESET_ESP32S3_OLED};
    const uint8_t pr = effectivePreset(want, 0, Chip::Esp32S3);
    TEST_ASSERT_EQUAL_UINT8(want, pr);
    bootProbe(pr, 0, PRESET_ESP32S3_OLED, cands, 3, b, nullptr, 400, best, pins, have);
    for (int k = 0; k < b.nPins; k++) {  // never a forbidden S3 pin
      const int p = b.pinsUsed[k];
      TEST_ASSERT_FALSE(p == 19 || p == 20 || (p >= 26 && p <= 37));
    }
  }
}

void test_no_stored_preset_wroom_never_drives_spi_even_with_a_cyd_attached() {
  disptest::MockBus b;
  cydPanel(b);
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t preset = effectivePreset(0, 0, Chip::Esp32);
  bootProbe(preset, 0, PRESET_ESP32_OLED, kEsp32Cands, 2, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_INT(0, b.spiReads);
  TEST_ASSERT_EQUAL_INT(0, b.xptSamples);
  TEST_ASSERT_EQUAL_INT(0, b.pullSets);
}

void test_stale_cyd_preset_on_s3_is_dropped_so_no_cyd_pins_are_driven() {
  disptest::MockBus b;
  cydPanel(b);
  Info best;
  BoardPins pins;
  bool have = false;
  const uint8_t preset = effectivePreset(PRESET_ESP32_CYD, 0, Chip::Esp32S3);
  const uint8_t cands[3] = {PRESET_ESP32S3_CAPTOUCH, PRESET_ESP32S3_TFT, PRESET_ESP32S3_OLED};
  bootProbe(preset, 0, PRESET_ESP32S3_OLED, cands, 3, b, nullptr, 400, best, pins, have);
  TEST_ASSERT_EQUAL_INT(0, b.spiReads);
  TEST_ASSERT_EQUAL_INT(0, b.xptSamples);
}

void test_reader_consumes_only_a_fry_display_line() {
  const char in[] = "FRY+DISPLAY=cyd\r\n";
  Feed f(in, sizeof(in) - 1);
  DisplayLineAssembler<Feed> a;
  Sink fw;
  char got[48] = {0};
  int lines = 0;
  a.step(f, 100, [&](char* l) { strncpy(got, l, sizeof(got) - 1); lines++; }, [&](uint8_t b) { fw(b); });
  TEST_ASSERT_EQUAL_INT(1, lines);
  TEST_ASSERT_EQUAL_STRING("FRY+DISPLAY=cyd", got);
  TEST_ASSERT_EQUAL_size_t(0, fw.n);
}

void test_reader_leaves_improv_frames_alone() {
  const char in[] = "IMPROV\x01\x03\x01\x02\x03";  // starts with 'I': never read
  Feed f(in, sizeof(in) - 1);
  DisplayLineAssembler<Feed> a;
  Sink fw;
  int lines = 0;
  const bool owns = a.step(f, 5, [&](char*) { lines++; }, [&](uint8_t b) { fw(b); });
  TEST_ASSERT_FALSE(owns);
  TEST_ASSERT_EQUAL_size_t(0, f.pos);
  TEST_ASSERT_EQUAL_INT(0, lines);
}

void test_reader_replays_a_broken_prefix_in_order_to_improv() {
  const char in[] = "FRY+DISXYZ";  // looks like our prefix for 7 bytes, then is not
  Feed f(in, sizeof(in) - 1);
  DisplayLineAssembler<Feed> a;
  Sink fw;
  int lines = 0;
  a.step(f, 5, [&](char*) { lines++; }, [&](uint8_t b) { fw(b); });
  TEST_ASSERT_EQUAL_INT(0, lines);
  TEST_ASSERT_EQUAL_size_t(8, fw.n);  // the 7 held bytes + the byte that broke the match, in order
  TEST_ASSERT_EQUAL_MEMORY(in, fw.bytes, 8);
  TEST_ASSERT_EQUAL_size_t(2, (size_t)f.available());  // "YZ" does not start a line: left for Improv to read itself
}

void test_reader_handles_a_line_split_across_steps_and_reports_ownership() {
  const char p1[] = "FRY+DISP";
  const char p2[] = "LAY=oled\n";
  Feed f1(p1, 8);
  DisplayLineAssembler<Feed> a;
  Sink fw;
  char got[48] = {0};
  int lines = 0;
  auto onLine = [&](char* l) { strncpy(got, l, sizeof(got) - 1); lines++; };
  auto fwd = [&](uint8_t b) { fw(b); };
  TEST_ASSERT_TRUE(a.step(f1, 10, onLine, fwd));  // holds the stream
  Feed f2(p2, 9);
  TEST_ASSERT_FALSE(a.step(f2, 12, onLine, fwd));
  TEST_ASSERT_EQUAL_INT(1, lines);
  TEST_ASSERT_EQUAL_STRING("FRY+DISPLAY=oled", got);
}

void test_reader_stall_hands_the_held_prefix_back() {
  const char in[] = "FRY+DI";
  Feed f(in, 6);
  DisplayLineAssembler<Feed> a;
  Sink fw;
  a.step(f, 0, [&](char*) {}, [&](uint8_t b) { fw(b); });
  Feed none("", 0);
  a.step(none, 1500, [&](char*) {}, [&](uint8_t b) { fw(b); });
  TEST_ASSERT_EQUAL_size_t(6, fw.n);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_parse_table_per_chip);
  RUN_TEST(test_apply_persists_via_store_and_refusal_leaves_it_untouched);
  RUN_TEST(test_reply_lines);
  RUN_TEST(test_stale_preset_is_not_valid_on_another_chip);
  RUN_TEST(test_stored_cyd_preset_on_base_esp32_reaches_touchscreen);
  RUN_TEST(test_stored_s3_presets_resolve_on_base_s3);
  RUN_TEST(test_no_stored_preset_wroom_never_drives_spi_even_with_a_cyd_attached);
  RUN_TEST(test_stale_cyd_preset_on_s3_is_dropped_so_no_cyd_pins_are_driven);
  RUN_TEST(test_reader_consumes_only_a_fry_display_line);
  RUN_TEST(test_reader_leaves_improv_frames_alone);
  RUN_TEST(test_reader_replays_a_broken_prefix_in_order_to_improv);
  RUN_TEST(test_reader_handles_a_line_split_across_steps_and_reports_ownership);
  RUN_TEST(test_reader_stall_hands_the_held_prefix_back);
  return UNITY_END();
}
