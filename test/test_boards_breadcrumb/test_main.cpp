// Boot breadcrumbs of the Pico boards (oneshot esp-next-finish, round 2). The round-1 image reset every ~11 s with no serial byte at
// all, so the next image prints "[bc] <id> <name> t=<ms>" (and flushes) before every init step in setup(), keeps the same id in a
// watchdog scratch register that survives a watchdog reset, and the next boot prints it as "[boot] prev_breadcrumb=...". A HardFault
// handler stores the faulting pc/lr instead of looping with every interrupt (and so USB) masked. The pure encode/decode/name logic
// is host-tested here; the register access and the source order are pinned in test/test_boards_wdt_alive.
#include <unity.h>

#include <cstring>

#include "breadcrumb.h"
#include "crash_marker.h"

void setUp() {}
void tearDown() {}

void test_crumb_word_roundtrip() {
  for (unsigned id = 1; id < 255; id++) {
    uint8_t out = 0;
    TEST_ASSERT_TRUE(fry::crumbDecode(fry::crumbWord(static_cast<uint8_t>(id)), &out));
    TEST_ASSERT_EQUAL_UINT8(id, out);
  }
}

void test_crumb_rejects_cleared_and_foreign_words() {
  uint8_t out = 99;
  TEST_ASSERT_FALSE(fry::crumbDecode(0u, &out));
  TEST_ASSERT_FALSE(fry::crumbDecode(0xFFFFFFFFu, &out));
  TEST_ASSERT_FALSE(fry::crumbDecode(0xFA110004u, &out));  // the crash-marker word is a different magic
  TEST_ASSERT_FALSE(fry::crumbDecode(fry::kCrumbMagic, &out));  // id 0 is "none"
  TEST_ASSERT_EQUAL_UINT8(99, out);                              // untouched on failure
}

void test_crumb_names_cover_every_setup_step() {
  const uint8_t ids[] = {
      static_cast<uint8_t>(fry::Crumb::SetupEntry),   static_cast<uint8_t>(fry::Crumb::SerialWait),
      static_cast<uint8_t>(fry::Crumb::BootCapture),  static_cast<uint8_t>(fry::Crumb::WdtArm),
      static_cast<uint8_t>(fry::Crumb::MacAddress),   static_cast<uint8_t>(fry::Crumb::KvIdentity),
      static_cast<uint8_t>(fry::Crumb::Banner),       static_cast<uint8_t>(fry::Crumb::OtaInit),
      static_cast<uint8_t>(fry::Crumb::ImprovInit),   static_cast<uint8_t>(fry::Crumb::PhaseInit),
      static_cast<uint8_t>(fry::Crumb::UiSetup),      static_cast<uint8_t>(fry::Crumb::SetupDone),
      static_cast<uint8_t>(fry::Crumb::LoopFirst),
  };
  for (size_t i = 0; i < sizeof(ids); i++) {
    TEST_ASSERT_TRUE_MESSAGE(strcmp(fry::crumbName(ids[i]), "unknown") != 0, "every step has a name");
    for (size_t j = i + 1; j < sizeof(ids); j++) TEST_ASSERT_NOT_EQUAL(ids[i], ids[j]);
  }
  TEST_ASSERT_EQUAL_STRING("unknown", fry::crumbName(200));
  TEST_ASSERT_EQUAL_STRING("mac_address", fry::crumbName(static_cast<uint8_t>(fry::Crumb::MacAddress)));
  TEST_ASSERT_EQUAL_STRING("setup_entry", fry::crumbName(static_cast<uint8_t>(fry::Crumb::SetupEntry)));
}

// Steps run in this order, so the id is also the progress: a larger id is "further".
void test_crumb_ids_are_in_boot_order() {
  using fry::Crumb;
  TEST_ASSERT_TRUE(Crumb::SetupEntry < Crumb::BootCapture);
  TEST_ASSERT_TRUE(Crumb::BootCapture < Crumb::WdtArm);
  TEST_ASSERT_TRUE(Crumb::WdtArm < Crumb::SerialWait);  // D3: the dog arms right after the capture, before the host wait
  TEST_ASSERT_TRUE(Crumb::SerialWait < Crumb::MacAddress);
  TEST_ASSERT_EQUAL_UINT8(5, static_cast<uint8_t>(Crumb::MacAddress));  // mac_policy.h kCrumbMacAddressId pins this id
  TEST_ASSERT_TRUE(Crumb::MacAddress < Crumb::KvIdentity);
  TEST_ASSERT_TRUE(Crumb::KvIdentity < Crumb::Banner);
  TEST_ASSERT_TRUE(Crumb::Banner < Crumb::OtaInit);
  TEST_ASSERT_TRUE(Crumb::PhaseInit < Crumb::SetupDone);
}

void test_hardfault_word_is_its_own_marker() {
  uint8_t step = 0;
  // Stored in the crash-marker register, it must decode as the marker step "hardfault" so the existing banner line names it.
  TEST_ASSERT_TRUE(fry::faultWordIsHardfault(fry::kHardfaultWord));
  TEST_ASSERT_FALSE(fry::faultWordIsHardfault(0xFA110004u));
  TEST_ASSERT_FALSE(fry::faultWordIsHardfault(0u));
  TEST_ASSERT_EQUAL_UINT32(fry::crashMarkWord(fry::CrashStep::Hardfault), fry::kHardfaultWord);
  TEST_ASSERT_TRUE(fry::crashMarkDecode(fry::kHardfaultWord, &step));
  TEST_ASSERT_EQUAL_STRING("hardfault", fry::crashStepName(step));
}

void test_format_crumb_line() {
  char buf[64];
  fry::formatCrumbLine(buf, sizeof(buf), static_cast<uint8_t>(fry::Crumb::MacAddress), 1234);
  TEST_ASSERT_EQUAL_STRING("[bc] 5 mac_address t=1234", buf);
  fry::formatCrumbLine(buf, sizeof(buf), 200, 7);
  TEST_ASSERT_EQUAL_STRING("[bc] 200 unknown t=7", buf);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_crumb_word_roundtrip);
  RUN_TEST(test_crumb_rejects_cleared_and_foreign_words);
  RUN_TEST(test_crumb_names_cover_every_setup_step);
  RUN_TEST(test_crumb_ids_are_in_boot_order);
  RUN_TEST(test_hardfault_word_is_its_own_marker);
  RUN_TEST(test_format_crumb_line);
  return UNITY_END();
}
