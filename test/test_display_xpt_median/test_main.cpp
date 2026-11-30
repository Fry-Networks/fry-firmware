// TOUCH_HW TEMP0: a single XPT2046 temperature conversion is noisy (reads of 813, 809, 878 on one board across calls). The bench reports the
// MEDIAN of 8 conversions taken after 2 discarded ones. fry_xpt::median() is that reduction; the shim below is "no median": the old code
// reported one raw conversion.
#include <stdint.h>
#include <unity.h>

#if __has_include("../../lib/fry_ui/xpt2046_seq.h")
#include "../../lib/fry_ui/xpt2046_seq.h"
#endif

#if !defined(FRY_XPT_HAS_MEDIAN)
namespace fry_xpt {
inline uint16_t median(const uint16_t* v, int) { return v[0]; }  // old behaviour: one raw sample
}  // namespace fry_xpt
#endif

void setUp(void) {}
void tearDown(void) {}

void test_median_of_8_ignores_one_noisy_conversion() {
  const uint16_t v[8] = {878, 809, 813, 811, 812, 810, 814, 808};
  const uint16_t m = fry_xpt::median(v, 8);
  TEST_ASSERT_UINT16_WITHIN_MESSAGE(3, 811, m, "one 878 outlier must not move the reported TEMP0");
}

void test_median_does_not_modify_its_input_and_handles_even_and_odd() {
  const uint16_t v[4] = {4, 1, 3, 2};
  TEST_ASSERT_EQUAL_UINT16(2, fry_xpt::median(v, 4));  // (2+3)/2 rounded down
  TEST_ASSERT_EQUAL_UINT16(4, v[0]);
  const uint16_t w[3] = {9, 1, 5};
  TEST_ASSERT_EQUAL_UINT16(5, fry_xpt::median(w, 3));
  TEST_ASSERT_EQUAL_UINT16(0, fry_xpt::median(w, 0));  // n=0 is defined (returns 0), never reads
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_median_of_8_ignores_one_noisy_conversion);
  RUN_TEST(test_median_does_not_modify_its_input_and_handles_even_and_odd);
  return UNITY_END();
}
