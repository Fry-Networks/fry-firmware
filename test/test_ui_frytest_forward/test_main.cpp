// The FRY_TEST line tap must not eat Improv bytes. It may hold a byte only while everything held still matches the "FRY_TEST " prefix;
// the moment a byte breaks the match every held byte goes to Improv, in order. Builds against the tree with or without the forwarding
// assembler (FRY_UI_TEST_LINE_FORWARDS); without it the shim below is the old behaviour, which swallows the held bytes.
#include <stdint.h>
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

#if defined(FRY_UI_TEST_LINE_FORWARDS)
template <class F, class G>
bool stepIt(fry_ui_test::LineAssembler<Stream>& a, Stream& s, uint32_t now, F l, G g) { return a.step(s, now, l, g); }
#else
template <class F, class G>
bool stepIt(fry_ui_test::LineAssembler<Stream>& a, Stream& s, uint32_t now, F l, G) { return a.step(s, now, l); }  // old: no forwarding
#endif

// Drive loop() the way main.cpp does: tap (with forwarding to "Improv"), then Improv drains the rest unless the tap owns the stream.
std::string run(const std::vector<std::string>& chunks, std::vector<std::string>& lines, uint32_t extraMs = 0) {
  Stream s;
  fry_ui_test::LineAssembler<Stream> a;
  std::string improv;
  size_t next = 0;
  uint32_t now = 1000;
  s.rx = chunks[next++];
  for (int it = 0; it < 64; it++, now += 1 + (it == 40 ? extraMs : 0)) {
    const bool owns = stepIt(a, s, now, [&](char* l) { lines.push_back(l); }, [&](uint8_t b) { improv.push_back((char)b); });
    if (next < chunks.size()) s.rx += chunks[next++];
    if (!owns) {
      improv += s.rx.substr(s.pos);
      s.pos = s.rx.size();
    }
  }
  return improv;
}
}  // namespace

void test_frame_starting_with_F_reaches_improv_intact_and_in_order() {
  std::vector<std::string> lines;
  const std::string frame = std::string("FRY_TEX") + "\x01\x02\x03\x04 end";  // matches 7 bytes of the prefix, then diverges
  const std::string got = run({frame.substr(0, 4), frame.substr(4)}, lines);
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)lines.size());
  TEST_ASSERT_EQUAL_STRING_MESSAGE(frame.c_str(), got.c_str(), "held bytes must reach Improv unchanged, in order");
}

void test_single_F_then_other_byte_is_forwarded() {
  std::vector<std::string> lines;
  const std::string got = run({"Fx", "yz"}, lines);
  TEST_ASSERT_EQUAL_STRING("Fxyz", got.c_str());
}

void test_F_F_prefix_restart_keeps_every_byte() {
  std::vector<std::string> lines;
  const std::string got = run({"FRFRY_TEST GOTO settings\n"}, lines);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)lines.size());
  TEST_ASSERT_EQUAL_STRING("FRY_TEST GOTO settings", lines[0].c_str());
  TEST_ASSERT_EQUAL_STRING("FR", got.c_str());
}

void test_stalled_prefix_is_given_back_to_improv() {
  std::vector<std::string> lines;
  const std::string got = run({"FRY_T"}, lines, 1500);
  TEST_ASSERT_EQUAL_STRING("FRY_T", got.c_str());
}

void test_real_line_still_dispatches_and_nothing_is_forwarded() {
  std::vector<std::string> lines;
  const std::string got = run({"FRY_T", "EST TAP 30 20\n"}, lines);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)lines.size());
  TEST_ASSERT_EQUAL_STRING("FRY_TEST TAP 30 20", lines[0].c_str());
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)got.size());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_frame_starting_with_F_reaches_improv_intact_and_in_order);
  RUN_TEST(test_single_F_then_other_byte_is_forwarded);
  RUN_TEST(test_F_F_prefix_restart_keeps_every_byte);
  RUN_TEST(test_stalled_prefix_is_given_back_to_improv);
  RUN_TEST(test_real_line_still_dispatches_and_nothing_is_forwarded);
  return UNITY_END();
}
