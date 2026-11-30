// OOS-2: the RP2040 HardFault recorder (isr_hardfault + fry_hardfault_reset in src/hal/board_hal_rp2040.cpp) also runs on rpipico2w
// (RP2350, Cortex-M33). The one handler body is shared; only the watchdog scratch[0] literal and the WATCHDOG_BASE static_assert are
// per chip. Source pins (same technique as test_boards_wdt_alive) plus the pure frame / marker logic.
#include <unity.h>

#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "breadcrumb.h"
#include "crash_marker.h"

namespace {

bool readFile(const std::string& path, std::string& out) {
  std::ifstream f(path.c_str(), std::ios::in | std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return !out.empty();
}

bool loadSource(const std::string& rel, std::string& out) {
  const std::string self = __FILE__;
  const std::string tail = "test/test_boards_rp2350_fault/test_main.cpp";
  std::vector<std::string> prefixes;
  if (self.size() >= tail.size() && self.compare(self.size() - tail.size(), tail.size(), tail) == 0) {
    prefixes.push_back(self.substr(0, self.size() - tail.size()));
  }
  const char* ups[] = {"", "../", "../../", "../../../", "../../../../"};
  for (size_t i = 0; i < sizeof(ups) / sizeof(ups[0]); i++) prefixes.push_back(ups[i]);
  for (size_t i = 0; i < prefixes.size(); i++) {
    if (readFile(prefixes[i] + rel, out)) return true;
  }
  return false;
}

std::string mustLoad(const std::string& rel) {
  std::string s;
  TEST_ASSERT_TRUE_MESSAGE(loadSource(rel, s), rel.c_str());
  return s;
}

bool has(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

size_t countOf(const std::string& hay, const std::string& needle) {
  size_t n = 0;
  for (size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + needle.size())) n++;
  return n;
}

// The nearest "#if" line that precedes the first occurrence of `sig`.
std::string guardBefore(const std::string& src, const std::string& sig) {
  const size_t a = src.find(sig);
  if (a == std::string::npos) return "";
  const size_t g = src.rfind("#if", a);
  if (g == std::string::npos) return "";
  const size_t e = src.find('\n', g);
  return src.substr(g, e - g);
}

bool coversRp2350(const std::string& guard) {
  return has(guard, "FRY_BOARD_RPIPICO2W") || guard == "#if defined(FRY_BOARD_PICO)";
}

std::string handlerBody() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  const size_t a = hal.find("void isr_hardfault(void)");
  TEST_ASSERT_TRUE(a != std::string::npos);
  size_t b = hal.find("\n}", a);
  if (b == std::string::npos) b = hal.size();
  return hal.substr(a, b - a);
}

// The handler's stack pick: `tst lr, #4` -> PSP when bit 2 (SPSEL) of EXC_RETURN is set, else MSP.
bool usesPsp(uint32_t excReturn) { return (excReturn & 4u) != 0; }

}  // namespace

void setUp() {}
void tearDown() {}

void test_hardfault_isr_guard_covers_rp2350() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  const std::string g = guardBefore(hal, "void isr_hardfault(void)");
  TEST_ASSERT_TRUE_MESSAGE(coversRp2350(g), g.c_str());
}

void test_fry_hardfault_reset_guard_covers_rp2350() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  const std::string g = guardBefore(hal, "void fry_hardfault_reset(void)");
  TEST_ASSERT_TRUE_MESSAGE(coversRp2350(g), g.c_str());
}

void test_static_assert_guard_covers_rp2350_and_keeps_rp2040() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE(has(hal, "WATCHDOG_BASE == 0x400d8000u"));
  TEST_ASSERT_TRUE(has(hal, "WATCHDOG_BASE == 0x40058000u"));
}

void test_scratch0_literal_is_per_chip() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_TRUE(has(hal, "0x400d800c"));  // RP2350 0x400d8000 + 0xc
  TEST_ASSERT_TRUE(has(hal, "0x4005800c"));  // RP2040 0x40058000 + 0xc
  const std::string body = handlerBody();
  TEST_ASSERT_FALSE(has(body, "0x400d8010"));
}

void test_exactly_one_isr_hardfault_definition() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(countOf(hal, "void isr_hardfault(void)")));
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(countOf(hal, "void fry_hardfault_reset(void)")));
}

void test_handler_stores_only_scratch_0_1_2() {
  const std::string body = handlerBody();
  TEST_ASSERT_TRUE(has(body, "str r0, [r3, #0]"));
  TEST_ASSERT_TRUE(has(body, "str r1, [r3, #4]"));
  TEST_ASSERT_TRUE(has(body, "str r2, [r3, #8]"));
  const char* banned[] = {"#12]", "#16]", "#20]", "#24]", "#28]"};
  for (size_t i = 0; i < sizeof(banned) / sizeof(banned[0]); i++) {
    // #20] / #24] legitimately appear as LOADS from the exception frame; no store may use them.
    const std::string needle = std::string("[r3, ") + banned[i];
    TEST_ASSERT_FALSE_MESSAGE(has(body, needle.c_str()), banned[i]);
  }
  TEST_ASSERT_FALSE(has(body, "str r0, [r3, #12]"));
}

void test_comment_no_longer_claims_rp2040_only() {
  const std::string hal = mustLoad("src/hal/board_hal_rp2040.cpp");
  const size_t a = hal.find("void isr_hardfault(void)");
  TEST_ASSERT_TRUE(a != std::string::npos);
  const size_t from = a > 1200 ? a - 1200 : 0;
  TEST_ASSERT_FALSE_MESSAGE(has(hal.substr(from, a - from), "RP2040 only"), "stale 'RP2040 only' comment");
}

void test_frame_offsets_and_exc_return_logic() {
  const std::string body = handlerBody();
  // Basic exception frame (M0+ and M33 alike): r0 r1 r2 r3 r12 lr pc xpsr at +0 +4 +8 +12 +16 +20 +24 +28.
  TEST_ASSERT_TRUE(has(body, "ldr r1, [r0, #24]"));  // pc
  TEST_ASSERT_TRUE(has(body, "ldr r2, [r0, #20]"));  // lr
  TEST_ASSERT_TRUE(has(body, "tst r0, r1"));         // r0 = EXC_RETURN, r1 = 4
  // EXC_RETURN bit 2 picks the stack; bit 4 (extended FP frame) and the M33 security bits do not.
  const uint32_t msp[] = {0xFFFFFFF1u, 0xFFFFFFF9u, 0xFFFFFFE9u, 0xFFFFFFB9u, 0xFFFFFFA8u};
  const uint32_t psp[] = {0xFFFFFFFDu, 0xFFFFFFEDu, 0xFFFFFFBDu, 0xFFFFFFADu};
  for (size_t i = 0; i < sizeof(msp) / sizeof(msp[0]); i++) TEST_ASSERT_FALSE(usesPsp(msp[i]));
  for (size_t i = 0; i < sizeof(psp) / sizeof(psp[0]); i++) TEST_ASSERT_TRUE(usesPsp(psp[i]));
}

void test_marker_roundtrip_is_unchanged() {
  TEST_ASSERT_EQUAL_HEX32(0xFA1100FEu, fry::kHardfaultWord);
  TEST_ASSERT_TRUE(fry::faultWordIsHardfault(0xFA1100FEu));
  TEST_ASSERT_EQUAL_HEX32(fry::kHardfaultWord, fry::crashMarkWord(fry::CrashStep::Hardfault));
  uint8_t step = 0;
  TEST_ASSERT_TRUE(fry::crashMarkDecode(0xFA1100FEu, &step));
  TEST_ASSERT_EQUAL_UINT8(0xFE, step);
  TEST_ASSERT_EQUAL_STRING("hardfault", fry::crashStepName(step));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_hardfault_isr_guard_covers_rp2350);
  RUN_TEST(test_fry_hardfault_reset_guard_covers_rp2350);
  RUN_TEST(test_static_assert_guard_covers_rp2350_and_keeps_rp2040);
  RUN_TEST(test_scratch0_literal_is_per_chip);
  RUN_TEST(test_exactly_one_isr_hardfault_definition);
  RUN_TEST(test_handler_stores_only_scratch_0_1_2);
  RUN_TEST(test_comment_no_longer_claims_rp2040_only);
  RUN_TEST(test_frame_offsets_and_exc_return_logic);
  RUN_TEST(test_marker_roundtrip_is_unchanged);
  return UNITY_END();
}
