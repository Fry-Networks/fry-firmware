// Bench lost/misattributed replies, attempt 3: (1) every reply carries the request's sequence id so the host can discard a late or stale
// frame instead of taking it as the answer to its NEXT command; (2) the FRY_TEST tap is the only reader of the serial stream on the bench
// image, so there is no window in which Improv can swallow the first byte of a request line. Builds with or without the library support
// (FRY_UI_TEST_SEQ); without it the shims below are the old behaviour (no seq, bytes left in the stream for another reader).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include <unity.h>

#include "../../lib/fry_ui/test_line.h"

void setUp(void) {}
void tearDown(void) {}

namespace {
struct Stream {
  std::string rx;
  size_t pos = 0;
  int available() { return (int)(rx.size() - pos); }
  int peek() { return pos < rx.size() ? (unsigned char)rx[pos] : -1; }
  int read() { return pos < rx.size() ? (unsigned char)rx[pos++] : -1; }
};
}  // namespace

#if !defined(FRY_UI_TEST_SEQ)
namespace fry_ui_test {
inline long parseSeq(char*) { return -1; }
inline size_t withSeq(char* out, size_t cap, const char* json, long, uint32_t, uint32_t) {
  snprintf(out, cap, "%s", json);
  return strlen(out);
}
}  // namespace fry_ui_test
struct Asm : fry_ui_test::LineAssembler<Stream> {
  bool drainOthers = false;  // the old assembler has no such mode: setting it changes nothing
};
#else
using Asm = fry_ui_test::LineAssembler<Stream>;
#endif

void test_seq_suffix_is_parsed_and_stripped() {
  char a[] = "FRY_TEST TAP_RAW 10 20 900 #17";
  TEST_ASSERT_EQUAL_INT(17, (int)fry_ui_test::parseSeq(a));
  TEST_ASSERT_EQUAL_STRING("FRY_TEST TAP_RAW 10 20 900", a);
  char b[] = "FRY_TEST INFO";
  TEST_ASSERT_EQUAL_INT(-1, (int)fry_ui_test::parseSeq(b));
  TEST_ASSERT_EQUAL_STRING("FRY_TEST INFO", b);
  char c[] = "FRY_TEST PIXEL 1 2#9";  // '#' not preceded by a space: not a sequence suffix
  TEST_ASSERT_EQUAL_INT(-1, (int)fry_ui_test::parseSeq(c));
}

void test_reply_carries_seq_cmd_and_timing() {
  char out[160];
  const size_t n = fry_ui_test::withSeq(out, sizeof(out), "{\"cmd\":\"TAP\",\"ok\":false,\"err\":\"busy\"}", 42, 1500, 1490);
  TEST_ASSERT_TRUE(n > 0);
  TEST_ASSERT_EQUAL_STRING_MESSAGE("{\"seq\":42,\"ms\":1500,\"rx_ms\":1490,\"cmd\":\"TAP\",\"ok\":false,\"err\":\"busy\"}", out,
                                   "every reply (busy NACKs included) must carry seq and cmd");
  char two[160];
  fry_ui_test::withSeq(two, sizeof(two), "{\"cmd\":\"INFO\",\"ok\":true}", -1, 5, 4);
  TEST_ASSERT_NULL(strstr(two, "\"seq\""));  // a request without an id gets no seq
  char tiny[20];
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)fry_ui_test::withSeq(tiny, sizeof(tiny), "{\"cmd\":\"X\",\"ok\":true,\"pad\":\"0123456789\"}", 1, 1, 1));
}

void test_sole_reader_hands_every_other_byte_on_and_leaves_the_stream_empty() {
  Stream s;
  s.rx = std::string("IMPROV\x01\x03xx") + "FRY_TEST SCREEN_STATE #3\n" + "yy";
  Asm a;
  a.drainOthers = true;
  std::vector<std::string> lines;
  std::string fwd;
  a.step(s, 1000, [&](char* l) { lines.push_back(l); }, [&](uint8_t b) { fwd.push_back((char)b); });
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, (uint32_t)s.available(), "no byte may be left for a second reader to swallow");
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)lines.size());
  TEST_ASSERT_EQUAL_STRING("FRY_TEST SCREEN_STATE #3", lines[0].c_str());
  TEST_ASSERT_EQUAL_STRING("IMPROV\x01\x03xxyy", fwd.c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_seq_suffix_is_parsed_and_stripped);
  RUN_TEST(test_reply_carries_seq_cmd_and_timing);
  RUN_TEST(test_sole_reader_hands_every_other_byte_on_and_leaves_the_stream_empty);
  return UNITY_END();
}
