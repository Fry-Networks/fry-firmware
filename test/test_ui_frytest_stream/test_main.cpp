// FRY_TEST lost replies: a request line takes ~2 ms to arrive, loop() ran the FRY_TEST tap and then the Improv poll (which discards bytes
// it does not recognise), so a line that was only half there when the tap ran was finished off by Improv and the command was lost with no
// reply. The assembler must report that it owns the stream until the line is complete, and a command that arrives while an injection is
// pending must be answered with an explicit busy, never dropped. RED on the unfixed tree: lib/fry_ui/test_line.h does not exist, the shim
// below reproduces the old behaviour (tap read what was there, then always handed the stream to Improv).
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include <unity.h>

#if __has_include("../../lib/fry_ui/test_line.h")
#include "../../lib/fry_ui/test_line.h"
#else
namespace fry_ui_test {
template <class S, size_t N = 96>
struct LineAssembler {  // the old behaviour
  char buf[N];
  size_t n = 0;
  bool inLine = false;
  template <class F>
  bool step(S& s, uint32_t, F onLine) {
    while (s.available() > 0) {
      if (!inLine) {
        if (s.peek() != 'F') break;
        inLine = true;
        n = 0;
      }
      const int c = s.read();
      if (c == '\n') {
        inLine = false;
        buf[n] = 0;
        onLine(buf);
        n = 0;
        continue;
      }
      if (n < N - 1) buf[n++] = (char)c;
    }
    return false;
  }
};
inline bool rejectWhileBusy(bool, const char*) { return false; }
}  // namespace fry_ui_test
#endif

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

// One loop() iteration as main.cpp runs it: tap, then (unless the tap owns the stream) the Improv poll that discards what it reads.
// The next chunk of the wire arrives between the two, the worst case for the race.
static void run(const std::vector<std::string>& chunks, std::vector<std::string>& lines, size_t& improvBytes) {
  Stream s;
  fry_ui_test::LineAssembler<Stream> a;
  size_t next = 0;
  uint32_t now = 1000;
  s.rx = chunks[next++];
  for (int it = 0; it < 64; it++, now += 1) {
    const bool owns = a.step(s, now, [&](char* l) { lines.push_back(l); });
    if (next < chunks.size()) s.rx += chunks[next++];
    if (!owns) {
      improvBytes += (size_t)s.available();
      s.pos = s.rx.size();  // Improv discards everything it does not recognise
    }
  }
}

void test_line_split_across_loop_iterations_is_not_eaten_by_improv() {
  std::vector<std::string> lines;
  size_t improv = 0;
  run({"FRY_T", "EST GO", "TO sett", "ings\n"}, lines, improv);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, (uint32_t)lines.size(), "command was lost: Improv consumed the tail of a half-received line");
  TEST_ASSERT_EQUAL_STRING("FRY_TEST GOTO settings", lines[0].c_str());
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)improv);
}

void test_back_to_back_lines_each_get_exactly_one_dispatch() {
  std::vector<std::string> lines;
  size_t improv = 0;
  run({"FRY_TEST TAP 30 20\nFRY_T", "EST GOTO set", "tings\n"}, lines, improv);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)lines.size());
  TEST_ASSERT_EQUAL_STRING("FRY_TEST TAP 30 20", lines[0].c_str());
  TEST_ASSERT_EQUAL_STRING("FRY_TEST GOTO settings", lines[1].c_str());
}

void test_non_frytest_bytes_still_reach_improv() {
  std::vector<std::string> lines;
  size_t improv = 0;
  run({std::string("IMPROV\x01\x03"), "xyz"}, lines, improv);
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)lines.size());
  TEST_ASSERT_TRUE_MESSAGE(improv >= 6, "bytes that do not start a FRY_TEST line must be left for Improv");
}

void test_commands_during_a_pending_injection_get_an_explicit_busy() {
  using fry_ui_test::rejectWhileBusy;
  TEST_ASSERT_TRUE_MESSAGE(rejectWhileBusy(true, "GOTO"), "GOTO during an injected tap must be answered busy, not run or dropped");
  TEST_ASSERT_TRUE(rejectWhileBusy(true, "TAP"));
  TEST_ASSERT_TRUE(rejectWhileBusy(true, "RESET_UI"));
  TEST_ASSERT_FALSE(rejectWhileBusy(true, "SCREEN_STATE"));
  TEST_ASSERT_FALSE(rejectWhileBusy(true, "RELEASE"));
  TEST_ASSERT_FALSE(rejectWhileBusy(false, "GOTO"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_line_split_across_loop_iterations_is_not_eaten_by_improv);
  RUN_TEST(test_back_to_back_lines_each_get_exactly_one_dispatch);
  RUN_TEST(test_non_frytest_bytes_still_reach_improv);
  RUN_TEST(test_commands_during_a_pending_injection_get_an_explicit_busy);
  return UNITY_END();
}
