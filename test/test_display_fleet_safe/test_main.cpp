// Fleet-safe screen / touch auto-detect (v0.4.35): what the boot probe may do to a board whose wiring nobody declared.
//
//   (1-3, the idle-gated I2C recovery, live in test/test_display_scope.)
//   4. nothing found on an idle bus is remembered (fry_ui/dispI2cNone) only after THREE consecutive empty boots (dispI2cMiss counts
//      them; a hit or the owner's choice ends the streak), and then the next boot makes ZERO bus calls; storing any display choice
//      (FRY+DISPLAY over USB serial: storeDisplaySetting) forgets it again;
//   5. the explicit-mode SPI candidate sweep runs at most THREE times (dispSpiTried counts them and is written before the first SPI
//      pin is driven; if that write fails the sweep does not run), and a match pins the preset write-once;
//   6. a non-zero stored dispPreset is never cleared or overwritten by any boot / probe path;
//   7. a settled board (cache set, preset stored, sweeps spent) writes nothing to NVS on a boot;
//   plus: a generic ESP32 WROOM with no preset and mode Auto never touches GPIO 2/12/13/14/15 (the CYD HSPI wiring) on any boot, and
//   the one-line serial addition `scope=<S> pins=<list> idle=<0|1> recover=<n>` says so.
// Native only, no hardware: MockBus (test/support/display_mock.h) records every pin and call.
#include <unity.h>

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "../../include/fry_config_store.h"
#include "../../lib/fry_ui/display_boot_policy.h"
#include "../../lib/fry_ui/display_cmd.h"
#include "../../lib/fry_ui/display_presets.h"
#include "../support/display_mock.h"

using namespace fry;
using namespace fry::disp;
using fry::cfg::DisplayMode;

namespace {

const uint8_t kEsp32Cands[2] = {PRESET_ESP32_OLED, PRESET_ESP32_CYD};
const uint8_t kS3Cands[3] = {PRESET_ESP32S3_CAPTOUCH, PRESET_ESP32S3_TFT, PRESET_ESP32S3_OLED};

struct CountHook : BusHook {
  int selects = 0, releases = 0;
  uint8_t lastSelected = 0;
  void select(uint8_t p, const BoardPins&) override {
    selects++;
    lastSelected = p;
  }
  void release(const BoardPins&) override { releases++; }
};

void cydPanel(disptest::MockBus& b) {
  b.tftMode = 1;
  b.idD3[0] = 0x00; b.idD3[1] = 0x93; b.idD3[2] = 0x41;
  b.id04[0] = 0x00; b.id04[1] = 0x93; b.id04[2] = 0x41;
  b.xptPresent = true;
}

// The "fry_ui" namespace as the device sees it: every put is logged with its old value, so "never overwritten" is checkable.
struct FakeKv {
  struct Write {
    std::string key;
    uint8_t oldv, newv;
  };
  std::map<std::string, uint8_t> v;
  std::vector<Write> log;
  uint8_t getUChar(const char* k, uint8_t d) const {
    std::map<std::string, uint8_t>::const_iterator it = v.find(k);
    return it == v.end() ? d : it->second;
  }
  size_t putUChar(const char* k, uint8_t val) {
    Write w;
    w.key = k;
    w.oldv = getUChar(k, 0);
    w.newv = val;
    log.push_back(w);
    v[k] = val;
    return 1;
  }
  int writesTo(const char* k) const {
    int n = 0;
    for (size_t i = 0; i < log.size(); i++) n += log[i].key == k ? 1 : 0;
    return n;
  }
  // A write of a NON-ZERO preset over a non-zero stored one, or any write that clears a non-zero stored preset.
  int presetDamage() const {
    int n = 0;
    for (size_t i = 0; i < log.size(); i++)
      if (log[i].key == FRY_UI_KEY_PRESET && log[i].oldv != 0) n++;
    return n;
  }
};

// Injected NVS write failures (reset in setUp()).
struct Inject {
  bool failSpi = false, failMiss = false, failNone = false;
} g_inject;

// The device ProbeStore over a FakeKv: same helper templates the firmware's KvProbeStore calls.
struct KvBackedStore : ProbeStore {
  FakeKv& kv;
  int presetCalls = 0;
  explicit KvBackedStore(FakeKv& k) : kv(k) {}
  bool markI2cNone() override { return !g_inject.failNone && putProbeByte(kv, FRY_UI_KEY_I2C_NONE, 1); }
  bool setI2cMisses(uint8_t n) override { return !g_inject.failMiss && putProbeByte(kv, FRY_UI_KEY_I2C_MISS, n); }
  bool setSpiTries(uint8_t n) override { return !g_inject.failSpi && putProbeByte(kv, FRY_UI_KEY_SPI_TRIED, n); }
  bool writePresetOnce(uint8_t p) override {
    presetCalls++;
    return writePresetOnceKv(kv, p);
  }
};

// A store that would write whatever it is told: proves the POLICY itself never asks to replace a stored preset (the device store has a
// second, independent guard, writePresetOnceKv, tested separately).
struct NaiveStore : ProbeStore {
  int presetCalls = 0, i2cNoneCalls = 0, i2cMissCalls = 0, spiTriesCalls = 0;
  uint8_t lastPreset = 0;
  bool markI2cNone() override {
    i2cNoneCalls++;
    return true;
  }
  bool setI2cMisses(uint8_t) override {
    i2cMissCalls++;
    return true;
  }
  bool setSpiTries(uint8_t) override {
    spiTriesCalls++;
    return true;
  }
  bool writePresetOnce(uint8_t p) override {
    presetCalls++;
    lastPreset = p;
    return true;
  }
};

// A store whose puts of the listed keys fail (return 0) like a full or failing NVS.
struct FailKv : FakeKv {
  std::vector<std::string> failKeys;
  size_t putUChar(const char* k, uint8_t val) {
    for (size_t i = 0; i < failKeys.size(); i++)
      if (failKeys[i] == k) return 0;
    return FakeKv::putUChar(k, val);
  }
};

// cfg::Store whose display setting goes through the shared storeDisplaySetting() exactly like the device stores do.
struct KvBackedCfgStore : cfg::Store {
  FakeKv& kv;
  explicit KvBackedCfgStore(FakeKv& k) : kv(k) {}
  bool load(cfg::Snapshot&) override { return false; }
  bool saveWifi(const char*, const char*) override { return false; }
  bool saveMinerKey(const char*) override { return false; }
  bool saveWallet(const char*) override { return false; }
  bool saveDisplayMode(cfg::DisplayMode m, uint8_t preset) override { return storeDisplaySetting(kv, (uint8_t)m, preset); }
  bool saveTouchCal(const int16_t*) override { return false; }
  bool loadTouchCal(int16_t*) override { return false; }
  bool factoryReset() override { return false; }
};

struct Boot {
  BootOutcome out;
  uint8_t chosen = 0;
  CountHook hook;
};

// One boot of the generic ESP32 unified image (Chip::Esp32, no compiled preset) against `bus`, state read from / written to `kv`.
uint8_t bootEsp32(FakeKv& kv, disptest::MockBus& bus, Boot& b, Chip chip = Chip::Esp32, const uint8_t* cands = kEsp32Cands,
                  size_t nCands = 2, uint8_t defaultI2c = PRESET_ESP32_OLED) {
  const BootPrefs prefs = readBootPrefs(kv);
  BootPlan plan;
  plan.effPreset = effectivePreset(prefs.preset, 0, chip);
  plan.defaultI2c = defaultI2c;
  plan.cands = cands;
  plan.nCands = nCands;
  KvBackedStore store(kv);
  b.chosen = runBootProbe(prefs, plan, bus, &b.hook, store, b.out);
  return b.chosen;
}

bool pinIn(const int* list, int n, int pin) {
  for (int i = 0; i < n; i++)
    if (list[i] == pin) return true;
  return false;
}

// The CYD's HSPI / XPT wiring and the other pins an unknown WROOM board may have wired to something else.
bool touchesHspiOrXptPin(const disptest::MockBus& b) {
  const int hs[] = {2, 12, 13, 14, 15, 25, 32, 33, 36, 39};
  for (size_t i = 0; i < sizeof(hs) / sizeof(hs[0]); i++)
    if (b.pinWasUsed(hs[i])) return true;
  return false;
}

// One boot of the generic WROOM against a quiet bus (idle, nothing attached). Returns the bus calls it made.
int quietBoot(FakeKv& kv, Boot& bt) {
  disptest::MockBus b;
  b.busIdle = true;
  bootEsp32(kv, b, bt);
  return b.calls;
}

}  // namespace

void setUp(void) { g_inject = Inject(); }
void tearDown(void) {}

// ---- 4: negative cache (three consecutive idle empty boots) ----------------------------------------------------------------------

void test_negative_cache_is_set_by_the_third_consecutive_idle_empty_boot_and_then_means_zero_bus_calls() {
  FakeKv kv;
  for (int boot = 1; boot <= 3; boot++) {  // headless WROOM, idle bus, nothing found
    disptest::MockBus b;
    b.busIdle = true;
    Boot bt;
    bootEsp32(kv, b, bt);
    TEST_ASSERT_TRUE_MESSAGE(b.calls > 0, "it really did probe");
    TEST_ASSERT_FALSE(bt.out.cached);
    TEST_ASSERT_EQUAL_INT(0, b.recovers);
    TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_PRESET, 0));  // the new keys only: no preset, no mode written
    TEST_ASSERT_EQUAL_INT(0, kv.writesTo(FRY_UI_KEY_PRESET));
    TEST_ASSERT_EQUAL_INT(0, kv.writesTo(FRY_UI_KEY_MODE));
    if (boot < 3) {
      TEST_ASSERT_TRUE(bt.out.wroteI2cMiss);
      TEST_ASSERT_FALSE(bt.out.wroteI2cNone);
      TEST_ASSERT_EQUAL_UINT8((uint8_t)boot, kv.getUChar(FRY_UI_KEY_I2C_MISS, 0));
      TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0), "one or two empty boots must not set the cache");
    } else {
      TEST_ASSERT_TRUE(bt.out.wroteI2cNone);
      TEST_ASSERT_EQUAL_UINT8(1, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0));
    }
  }
  for (int boot = 4; boot <= 6; boot++) {  // every later boot: zero bus calls
    disptest::MockBus b;
    b.busIdle = true;
    b.oled3C = true;  // even an OLED that was attached later is not looked for (documented trade-off)
    Boot bt;
    const size_t writes = kv.log.size();
    const uint8_t r = bootEsp32(kv, b, bt);
    TEST_ASSERT_EQUAL_UINT8(0, r);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, b.calls, "cached boot must make no bus call");
    TEST_ASSERT_EQUAL_INT(0, b.idleChecks);
    TEST_ASSERT_EQUAL_INT(0, b.nPins);
    TEST_ASSERT_TRUE(bt.out.cached);
    TEST_ASSERT_EQUAL_UINT8(FRY_DISP_NONE, bt.out.best.mode);
    TEST_ASSERT_FALSE(bt.out.havePins);
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)writes, (int)kv.log.size(), "a cached boot writes nothing");
  }
}

void test_one_empty_boot_does_not_cache_and_an_oled_attached_later_is_found() {
  FakeKv kv;
  Boot first;
  quietBoot(kv, first);
  TEST_ASSERT_EQUAL_UINT8(1, kv.getUChar(FRY_UI_KEY_I2C_MISS, 0));
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0), "a single empty boot is not a permanent verdict");
  disptest::MockBus b;  // a slow-to-power OLED / a display attached afterwards
  b.busIdle = true;
  b.oled3C = true;
  Boot bt;
  const uint8_t r = bootEsp32(kv, b, bt);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_OLED, r);
  TEST_ASSERT_FALSE(bt.out.cached);
  TEST_ASSERT_TRUE(b.calls > 0);
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, kv.getUChar(FRY_UI_KEY_I2C_MISS, 9), "a hit ends the streak");
  TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0));
  // a hit with no streak running writes nothing
  const size_t writes = kv.log.size();
  disptest::MockBus again;
  again.busIdle = true;
  again.oled3C = true;
  Boot bt2;
  bootEsp32(kv, again, bt2);
  TEST_ASSERT_EQUAL_INT((int)writes, (int)kv.log.size());
}

void test_the_miss_streak_must_be_consecutive() {
  FakeKv kv;
  Boot bt;
  quietBoot(kv, bt);
  quietBoot(kv, bt);
  TEST_ASSERT_EQUAL_UINT8(2, kv.getUChar(FRY_UI_KEY_I2C_MISS, 0));
  {  // a hit in between
    disptest::MockBus b;
    b.busIdle = true;
    b.oled3C = true;
    Boot hit;
    bootEsp32(kv, b, hit);
    TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_I2C_MISS, 9));
  }
  quietBoot(kv, bt);
  quietBoot(kv, bt);
  TEST_ASSERT_EQUAL_UINT8(2, kv.getUChar(FRY_UI_KEY_I2C_MISS, 0));
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0), "two + two misses are not three in a row");
  Boot third;
  quietBoot(kv, third);
  TEST_ASSERT_TRUE(third.out.wroteI2cNone);
  TEST_ASSERT_EQUAL_UINT8(1, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0));
}

void test_a_busy_bus_neither_counts_nor_resets_the_streak() {
  FakeKv kv;
  kv.v[FRY_UI_KEY_I2C_MISS] = 2;
  for (int boot = 0; boot < 3; boot++) {
    disptest::MockBus b;
    b.busIdle = false;  // a line reads low: unknown, not "nothing there"
    Boot bt;
    const size_t writes = kv.log.size();
    bootEsp32(kv, b, bt);
    TEST_ASSERT_FALSE(bt.out.cached);
    TEST_ASSERT_FALSE(bt.out.wroteI2cNone);
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)writes, (int)kv.log.size(), "a busy-bus boot writes nothing");
    TEST_ASSERT_EQUAL_UINT8(2, kv.getUChar(FRY_UI_KEY_I2C_MISS, 0));
    TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0));
  }
  Boot bt;
  quietBoot(kv, bt);  // the next idle empty boot is the third miss
  TEST_ASSERT_TRUE(bt.out.wroteI2cNone);
}

void test_a_failed_cache_write_is_retried_next_boot_and_a_failed_streak_write_never_caches() {
  FakeKv kv;
  g_inject.failNone = true;
  Boot bt;
  for (int boot = 1; boot <= 4; boot++) {
    const int calls = quietBoot(kv, bt);
    TEST_ASSERT_TRUE_MESSAGE(calls > 0, "an unpersisted verdict never silences the probe");
    TEST_ASSERT_FALSE(bt.out.cached);
    TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0));
  }
  TEST_ASSERT_EQUAL_UINT8(2, kv.getUChar(FRY_UI_KEY_I2C_MISS, 0));
  g_inject.failNone = false;
  quietBoot(kv, bt);
  TEST_ASSERT_EQUAL_UINT8(1, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0));

  FakeKv kv2;
  g_inject = Inject();
  g_inject.failMiss = true;
  for (int boot = 1; boot <= 5; boot++) {
    const int calls = quietBoot(kv2, bt);
    TEST_ASSERT_TRUE(calls > 0);
    TEST_ASSERT_FALSE(bt.out.cached);
    TEST_ASSERT_FALSE(bt.out.wroteI2cMiss);
  }
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, (int)kv2.log.size(), "nothing was persisted, so nothing can have been cached");
}

void test_saving_any_display_choice_clears_the_negative_cache() {
  FakeKv kv;
  kv.v[FRY_UI_KEY_I2C_NONE] = 1;
  KvBackedCfgStore store(kv);
  // the web flasher's "none" choice (FRY+DISPLAY=none -> Auto, preset 0) and the explicit ones all go through saveDisplayMode
  const char* lines[] = {"FRY+DISPLAY=none", "FRY+DISPLAY=oled", "FRY+DISPLAY=touch", "FRY+DISPLAY=screen", "FRY+DISPLAY=off"};
  for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
    kv.v[FRY_UI_KEY_I2C_NONE] = 1;
    kv.v[FRY_UI_KEY_I2C_MISS] = 2;
    kv.v[FRY_UI_KEY_SPI_TRIED] = 3;
    const DisplayCmd c = parseDisplayCommand(lines[i], Chip::Esp32);
    TEST_ASSERT_TRUE(c.ok);
    TEST_ASSERT_TRUE(applyDisplayCommand(c, store));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, kv.getUChar(FRY_UI_KEY_I2C_NONE, 9), lines[i]);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, kv.getUChar(FRY_UI_KEY_I2C_MISS, 9), lines[i]);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, kv.getUChar(FRY_UI_KEY_SPI_TRIED, 9), lines[i]);
  }
  // and the board probes again after the owner's choice
  kv.v[FRY_UI_KEY_I2C_NONE] = 1;
  const DisplayCmd c = parseDisplayCommand("FRY+DISPLAY=none", Chip::Esp32);
  TEST_ASSERT_TRUE(applyDisplayCommand(c, store));
  disptest::MockBus b;
  b.busIdle = true;
  b.oled3C = true;
  Boot bt;
  const uint8_t r = bootEsp32(kv, b, bt);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_OLED, r);
  TEST_ASSERT_FALSE(bt.out.cached);
}

void test_clearing_writes_only_keys_that_are_set() {
  FakeKv kv;
  storeDisplaySetting(kv, (uint8_t)DisplayMode::Auto, 0);
  TEST_ASSERT_EQUAL_INT(0, kv.writesTo(FRY_UI_KEY_I2C_NONE));
  TEST_ASSERT_EQUAL_INT(0, kv.writesTo(FRY_UI_KEY_I2C_MISS));
  TEST_ASSERT_EQUAL_INT(0, kv.writesTo(FRY_UI_KEY_SPI_TRIED));
  TEST_ASSERT_EQUAL_INT(1, kv.writesTo(FRY_UI_KEY_MODE));
  TEST_ASSERT_EQUAL_INT(1, kv.writesTo(FRY_UI_KEY_PRESET));
}

void test_streak_counts_only_idle_empty_boots() {
  {  // busy bus, nothing found: unknown, not counted
    FakeKv kv;
    disptest::MockBus b;
    b.busIdle = false;
    Boot bt;
    bootEsp32(kv, b, bt);
    TEST_ASSERT_FALSE(bt.out.wroteI2cNone);
    TEST_ASSERT_FALSE(bt.out.wroteI2cMiss);
    TEST_ASSERT_EQUAL_INT(0, (int)kv.log.size());
  }
  {  // an OLED answered: never counted
    FakeKv kv;
    disptest::MockBus b;
    b.busIdle = true;
    b.oled3C = true;
    Boot bt;
    bootEsp32(kv, b, bt);
    TEST_ASSERT_FALSE(bt.out.wroteI2cNone);
    TEST_ASSERT_FALSE(bt.out.wroteI2cMiss);
    TEST_ASSERT_EQUAL_INT(0, (int)kv.log.size());
  }
  {  // idle but the whole probe ran out of time before 0x3C / 0x3D were asked: not "found nothing", not counted
    FakeKv kv;
    kv.v[FRY_UI_KEY_I2C_MISS] = 2;
    disptest::MockBus b;
    b.busIdle = true;
    Boot bt;
    BootPrefs prefs = readBootPrefs(kv);
    BootPlan plan;
    plan.effPreset = 0;
    plan.defaultI2c = PRESET_ESP32_OLED;
    plan.cands = kEsp32Cands;
    plan.nCands = 2;
    plan.budgetMs = 0;
    KvBackedStore store(kv);
    runBootProbe(prefs, plan, b, nullptr, store, bt.out);
    TEST_ASSERT_FALSE(bt.out.wroteI2cNone);
    TEST_ASSERT_FALSE(bt.out.wroteI2cMiss);
    TEST_ASSERT_EQUAL_INT(0, (int)kv.log.size());
  }
}

void test_cache_never_applies_once_a_preset_or_mode_is_stored() {
  // dispI2cNone only gates the no-preset / Auto scope. A stored preset or an explicit mode (with sweeps left) still probes.
  FakeKv kv;
  kv.v[FRY_UI_KEY_I2C_NONE] = 1;
  kv.v[FRY_UI_KEY_PRESET] = PRESET_ESP32_OLED;
  disptest::MockBus b;
  b.busIdle = true;
  b.oled3C = true;
  Boot bt;
  const uint8_t r = bootEsp32(kv, b, bt);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_OLED, r);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::Preset, (uint8_t)bt.out.scope);
  TEST_ASSERT_FALSE(bt.out.cached);
  TEST_ASSERT_TRUE(b.calls > 0);

  FakeKv kv2;
  kv2.v[FRY_UI_KEY_I2C_NONE] = 1;
  kv2.v[FRY_UI_KEY_MODE] = (uint8_t)DisplayMode::Screen;
  disptest::MockBus b2;
  b2.busIdle = true;
  Boot bt2;
  bootEsp32(kv2, b2, bt2);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::Candidates, (uint8_t)bt2.out.scope);
  TEST_ASSERT_TRUE(b2.calls > 0);
}

// ---- 7: a settled board writes nothing -------------------------------------------------------------------------------------------

void test_a_settled_board_writes_nothing_on_a_boot() {
  struct Case {
    const char* name;
    uint8_t mode, preset, none, miss, spi;
    bool oled;
  };
  const Case cases[] = {
      {"cache set (auto)", 0, 0, 1, 2, 0, false},
      {"cache set, sweeps spent (touch)", 3, 0, 1, 2, 3, false},
      {"oled preset stored, oled attached", 0, PRESET_ESP32_OLED, 0, 0, 0, true},
      {"oled preset stored, nothing attached", 0, PRESET_ESP32_OLED, 0, 0, 0, false},
      {"cyd preset stored, touch mode", 3, PRESET_ESP32_CYD, 0, 0, 1, false},
      {"auto, oled attached, no streak running", 0, 0, 0, 0, 0, true},
      {"owner mode None", 1, 0, 0, 0, 0, false},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    const Case& c = cases[i];
    FakeKv kv;
    kv.v[FRY_UI_KEY_MODE] = c.mode;
    kv.v[FRY_UI_KEY_PRESET] = c.preset;
    kv.v[FRY_UI_KEY_I2C_NONE] = c.none;
    kv.v[FRY_UI_KEY_I2C_MISS] = c.miss;
    kv.v[FRY_UI_KEY_SPI_TRIED] = c.spi;
    for (int boot = 0; boot < 3; boot++) {
      disptest::MockBus b;
      b.busIdle = true;
      b.oled3C = c.oled;
      Boot bt;
      bootEsp32(kv, b, bt);
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, (int)kv.log.size(), c.name);
    }
  }
}

// ---- generic WROOM: HSPI / XPT pins are never touched in the shipped default ----------------------------------------------------

void test_generic_wroom_no_preset_auto_never_touches_gpio_2_12_13_14_15_on_any_boot() {
  FakeKv kv;
  for (int boot = 1; boot <= 4; boot++) {
    disptest::MockBus b;
    cydPanel(b);  // a CYD-shaped panel is even present on the bus, but nothing says so
    b.busIdle = (boot != 2);  // boot 2 also exercises the busy-bus recovery path
    Boot bt;
    bootEsp32(kv, b, bt);
    TEST_ASSERT_FALSE_MESSAGE(touchesHspiOrXptPin(b), "GPIO 2/12/13/14/15 (and the XPT pins) must never be touched in mode Auto");
    TEST_ASSERT_EQUAL_INT(0, b.spiReads);
    TEST_ASSERT_EQUAL_INT(0, b.pullSets);
    TEST_ASSERT_EQUAL_INT(0, b.xptSamples);
    for (int i = 0; i < b.nPins; i++) TEST_ASSERT_TRUE(b.pinsUsed[i] == 21 || b.pinsUsed[i] == 22);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, kv.getUChar(FRY_UI_KEY_PRESET, 0), "a probe must not invent a preset in mode Auto");
    TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_MODE, 0));
  }
}

// ---- 5: bounded SPI candidate sweep (explicit owner mode only) ----------------------------------------------------------------

void test_candidates_match_pins_the_preset_and_the_pinned_boot_never_sweeps() {
  FakeKv kv;
  kv.v[FRY_UI_KEY_MODE] = (uint8_t)DisplayMode::Touch;  // what the bench CYD has: mode 3, no preset
  {
    disptest::MockBus b;
    cydPanel(b);
    b.busIdle = true;
    Boot bt;
    const uint8_t r = bootEsp32(kv, b, bt);
    TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, r);
    TEST_ASSERT_EQUAL_UINT8(FRY_DISP_TOUCHSCREEN, bt.out.best.mode);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(PRESET_ESP32_CYD, kv.getUChar(FRY_UI_KEY_PRESET, 0), "a match pins the preset");
    TEST_ASSERT_EQUAL_UINT8(1, kv.getUChar(FRY_UI_KEY_SPI_TRIED, 0));
    TEST_ASSERT_TRUE(bt.out.wrotePreset);
    TEST_ASSERT_TRUE(b.spiReads > 0);
    TEST_ASSERT_EQUAL_UINT8(DisplayMode::Touch, (DisplayMode)kv.getUChar(FRY_UI_KEY_MODE, 9));  // mode untouched
  }
  for (int boot = 2; boot <= 4; boot++) {  // preset 4 stored -> Preset scope, one hook select, the OLED candidate is not probed at all
    disptest::MockBus b;
    cydPanel(b);
    b.busIdle = true;
    Boot bt;
    const size_t writes = kv.log.size();
    const uint8_t r = bootEsp32(kv, b, bt);
    TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, r);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::Preset, (uint8_t)bt.out.scope);
    TEST_ASSERT_EQUAL_INT(1, bt.hook.selects);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, b.i2cBegins, "no OLED candidate once the preset is pinned");
    TEST_ASSERT_FALSE(b.pinWasUsed(22));
    TEST_ASSERT_EQUAL_INT((int)writes, (int)kv.log.size());
    TEST_ASSERT_EQUAL_UINT8(1, kv.getUChar(FRY_UI_KEY_SPI_TRIED, 0));  // the pinned board never counts another sweep
  }
}

void test_headless_in_explicit_mode_sweeps_at_most_three_times() {
  FakeKv kv;
  kv.v[FRY_UI_KEY_MODE] = (uint8_t)DisplayMode::Touch;
  for (int boot = 1; boot <= 3; boot++) {  // boots 1-3: the sweep runs (OLED candidate, then the CYD SPI candidate) and finds nothing
    disptest::MockBus b;
    b.busIdle = true;
    Boot bt;
    const uint8_t r = bootEsp32(kv, b, bt);
    TEST_ASSERT_EQUAL_UINT8(0, r);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::Candidates, (uint8_t)bt.out.scope);
    TEST_ASSERT_FALSE(bt.out.sweepDone);
    TEST_ASSERT_TRUE(b.spiReads > 0);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)boot, kv.getUChar(FRY_UI_KEY_SPI_TRIED, 0));
    TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_PRESET, 0));
    TEST_ASSERT_FALSE(bt.out.wrotePreset);
    TEST_ASSERT_EQUAL_INT(0, b.recovers);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, kv.getUChar(FRY_UI_KEY_I2C_MISS, 0), "a sweep boot does not feed the I2C streak");
  }
  for (int boot = 4; boot <= 6; boot++) {  // boots 4-6: sweeps spent: I2C-only, HSPI / XPT silent, the I2C cache now fills
    disptest::MockBus b;
    b.busIdle = true;
    Boot bt;
    bootEsp32(kv, b, bt);
    TEST_ASSERT_TRUE(bt.out.sweepDone);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::I2cDefault, (uint8_t)bt.out.scope);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, b.spiReads, "the SPI sweep must not repeat after three attempts");
    TEST_ASSERT_EQUAL_INT(0, b.pullSets);
    TEST_ASSERT_EQUAL_INT(0, b.xptSamples);
    TEST_ASSERT_FALSE(touchesHspiOrXptPin(b));
    TEST_ASSERT_EQUAL_INT(0, bt.hook.selects);
    TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_PRESET, 0));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(3, kv.getUChar(FRY_UI_KEY_SPI_TRIED, 0), "the attempt counter stops at the limit");
    if (boot < 6) {
      TEST_ASSERT_EQUAL_UINT8((uint8_t)(boot - 3), kv.getUChar(FRY_UI_KEY_I2C_MISS, 0));
      TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0));
    } else {
      TEST_ASSERT_EQUAL_UINT8_MESSAGE(1, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0), "degraded boots feed the negative cache too");
    }
  }
  {  // boot 7: sweeps spent AND the cache set: no bus call, no write
    disptest::MockBus b;
    b.busIdle = true;
    Boot bt;
    const size_t writes = kv.log.size();
    bootEsp32(kv, b, bt);
    TEST_ASSERT_TRUE(bt.out.cached);
    TEST_ASSERT_EQUAL_INT(0, b.calls);
    TEST_ASSERT_EQUAL_INT((int)writes, (int)kv.log.size());
  }
  // an owner who now stores a choice re-arms the sweep
  KvBackedCfgStore store(kv);
  TEST_ASSERT_TRUE(applyDisplayCommand(parseDisplayCommand("FRY+DISPLAY=touch", Chip::Esp32), store));
  TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_SPI_TRIED, 9));
  TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_I2C_NONE, 9));
  TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_I2C_MISS, 9));
  disptest::MockBus again;
  again.busIdle = true;
  Boot bt;
  bootEsp32(kv, again, bt);
  TEST_ASSERT_TRUE(again.spiReads > 0);
}

void test_sweep_counter_boundaries() {
  const uint8_t open[] = {0, 1, 2};
  for (size_t i = 0; i < sizeof(open); i++) {
    FakeKv kv;
    kv.v[FRY_UI_KEY_MODE] = (uint8_t)DisplayMode::Touch;
    kv.v[FRY_UI_KEY_SPI_TRIED] = open[i];
    disptest::MockBus b;
    cydPanel(b);
    b.busIdle = true;
    Boot bt;
    const uint8_t r = bootEsp32(kv, b, bt);
    TEST_ASSERT_FALSE_MESSAGE(bt.out.sweepDone, "sweep still allowed");
    TEST_ASSERT_TRUE(b.spiReads > 0);
    TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, r);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)(open[i] + 1), kv.getUChar(FRY_UI_KEY_SPI_TRIED, 0));
  }
  const uint8_t spent[] = {3, 4, 255};
  for (size_t i = 0; i < sizeof(spent); i++) {
    FakeKv kv;
    kv.v[FRY_UI_KEY_MODE] = (uint8_t)DisplayMode::Touch;
    kv.v[FRY_UI_KEY_SPI_TRIED] = spent[i];
    disptest::MockBus b;
    cydPanel(b);  // a CYD is attached, but the owner's three sweeps are used up
    b.busIdle = true;
    Boot bt;
    const uint8_t r = bootEsp32(kv, b, bt);
    TEST_ASSERT_TRUE(bt.out.sweepDone);
    TEST_ASSERT_EQUAL_INT(0, b.spiReads);
    TEST_ASSERT_FALSE(touchesHspiOrXptPin(b));
    TEST_ASSERT_EQUAL_UINT8(0, r);
    TEST_ASSERT_EQUAL_UINT8(spent[i], kv.getUChar(FRY_UI_KEY_SPI_TRIED, 0));
    TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_PRESET, 0));
  }
}

void test_spi_attempt_counter_is_written_before_the_first_spi_candidate_is_driven() {
  // Crash safety: if the sweep itself hangs or resets the board, the next boot must already see the counted attempt.
  struct OrderStore : ProbeStore {
    disptest::MockBus* bus = nullptr;
    int spiReadsAtMark = -1;
    uint8_t markedN = 0;
    bool markI2cNone() override { return true; }
    bool setI2cMisses(uint8_t) override { return true; }
    bool setSpiTries(uint8_t n) override {
      spiReadsAtMark = bus->spiReads;
      markedN = n;
      return true;
    }
    bool writePresetOnce(uint8_t) override { return true; }
  };
  disptest::MockBus b;
  b.busIdle = true;
  OrderStore st;
  st.bus = &b;
  BootPrefs prefs;
  prefs.mode = (uint8_t)DisplayMode::Screen;
  prefs.spiTries = 1;
  BootPlan plan;
  plan.effPreset = 0;
  plan.defaultI2c = PRESET_ESP32_OLED;
  plan.cands = kEsp32Cands;
  plan.nCands = 2;
  BootOutcome out;
  runBootProbe(prefs, plan, b, nullptr, st, out);
  TEST_ASSERT_EQUAL_INT(0, st.spiReadsAtMark);
  TEST_ASSERT_EQUAL_UINT8(2, st.markedN);
  TEST_ASSERT_TRUE(b.spiReads > 0);
}

void test_a_failed_attempt_counter_write_means_no_spi_pin_is_driven() {
  FakeKv kv;
  kv.v[FRY_UI_KEY_MODE] = (uint8_t)DisplayMode::Touch;
  g_inject.failSpi = true;
  for (int boot = 1; boot <= 4; boot++) {
    disptest::MockBus b;
    cydPanel(b);  // a CYD is attached and would match
    b.busIdle = true;
    Boot bt;
    const uint8_t r = bootEsp32(kv, b, bt);
    TEST_ASSERT_TRUE(bt.out.spiStoreFailed);
    TEST_ASSERT_FALSE(bt.out.sweepDone);
    TEST_ASSERT_FALSE(bt.out.wroteSpiTries);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)ProbeScope::I2cDefault, (uint8_t)bt.out.scope);
    TEST_ASSERT_EQUAL_UINT8(0, r);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, b.spiReads, "no SPI candidate may run when the attempt cannot be counted");
    TEST_ASSERT_EQUAL_INT(0, b.pullSets);
    TEST_ASSERT_EQUAL_INT(0, b.xptSamples);
    TEST_ASSERT_FALSE(touchesHspiOrXptPin(b));
    TEST_ASSERT_EQUAL_INT(0, bt.hook.selects);
    TEST_ASSERT_FALSE(bt.out.wrotePreset);
    TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_PRESET, 0));
    TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_SPI_TRIED, 0));
  }
  // once the store works again the sweep resumes, is counted, and pins the CYD
  g_inject.failSpi = false;
  disptest::MockBus b;
  cydPanel(b);
  b.busIdle = true;
  Boot bt;
  const uint8_t r = bootEsp32(kv, b, bt);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, r);
  TEST_ASSERT_TRUE(b.spiReads > 0);
  TEST_ASSERT_EQUAL_UINT8(1, kv.getUChar(FRY_UI_KEY_SPI_TRIED, 0));

  // the degraded boot is still a working I2C-only probe: an OLED on the default pins is found, no preset is pinned
  FakeKv kv2;
  kv2.v[FRY_UI_KEY_MODE] = (uint8_t)DisplayMode::Screen;
  g_inject.failSpi = true;
  disptest::MockBus o;
  o.busIdle = true;
  o.oled3C = true;
  Boot bo;
  const uint8_t ro = bootEsp32(kv2, o, bo);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_OLED, ro);
  TEST_ASSERT_EQUAL_INT(0, o.spiReads);
  TEST_ASSERT_FALSE(bo.out.wrotePreset);
  TEST_ASSERT_EQUAL_UINT8(0, kv2.getUChar(FRY_UI_KEY_PRESET, 0));
}

void test_oled_found_by_the_sweep_is_pinned_too() {
  FakeKv kv;
  kv.v[FRY_UI_KEY_MODE] = (uint8_t)DisplayMode::Screen;
  disptest::MockBus b;
  b.busIdle = true;
  b.oled3C = true;
  Boot bt;
  const uint8_t r = bootEsp32(kv, b, bt);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_OLED, r);
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_OLED, kv.getUChar(FRY_UI_KEY_PRESET, 0));
  TEST_ASSERT_EQUAL_INT(0, b.spiReads);  // the OLED candidate answered first: the CYD SPI pins were never driven
}

// ---- 6: a stored preset is never cleared or overwritten -------------------------------------------------------------------------------

void test_stored_preset_never_cleared_by_probe_paths() {
  // Every boot path with a stored non-zero preset, against hardware that would tempt a "learn" step. The fake store records every put.
  struct Case {
    const char* name;
    uint8_t stored;
    uint8_t mode;
    Chip chip;
    bool oled, cyd, idle;
    const uint8_t* cands;
    size_t nCands;
    uint8_t defI2c;
  };
  const Case cases[] = {
      {"cyd preset, nothing attached", PRESET_ESP32_CYD, 0, Chip::Esp32, false, false, true, kEsp32Cands, 2, PRESET_ESP32_OLED},
      {"cyd preset, mode touch, cyd attached", PRESET_ESP32_CYD, 3, Chip::Esp32, false, true, true, kEsp32Cands, 2, PRESET_ESP32_OLED},
      {"oled preset, bus idle, no oled", PRESET_ESP32_OLED, 0, Chip::Esp32, false, false, true, kEsp32Cands, 2, PRESET_ESP32_OLED},
      {"oled preset, but a cyd is attached", PRESET_ESP32_OLED, 0, Chip::Esp32, false, true, true, kEsp32Cands, 2, PRESET_ESP32_OLED},
      {"wrong chip: cyd preset on an S3, mode auto", PRESET_ESP32_CYD, 0, Chip::Esp32S3, false, true, true, kS3Cands, 3, PRESET_ESP32S3_OLED},
      {"wrong chip: cyd preset on an S3, mode touch", PRESET_ESP32_CYD, 3, Chip::Esp32S3, false, true, true, kS3Cands, 3, PRESET_ESP32S3_OLED},
      {"wrong chip: s3 preset on an ESP32, mode screen", PRESET_ESP32S3_TFT, 2, Chip::Esp32, true, true, true, kEsp32Cands, 2, PRESET_ESP32_OLED},
      {"s3 tft preset, idle bus", PRESET_ESP32S3_TFT, 0, Chip::Esp32S3, false, false, true, kS3Cands, 3, PRESET_ESP32S3_OLED},
      {"cyd preset, busy bus", PRESET_ESP32_CYD, 0, Chip::Esp32, false, false, false, kEsp32Cands, 2, PRESET_ESP32_OLED},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    const Case& c = cases[i];
    FakeKv kv;  // persists across the three boots of one case
    kv.v[FRY_UI_KEY_PRESET] = c.stored;
    kv.v[FRY_UI_KEY_MODE] = c.mode;
    for (int boots = 0; boots < 3; boots++) {
      disptest::MockBus b;
      b.busIdle = c.idle;
      b.oled3C = c.oled;
      if (c.cyd) cydPanel(b);
      Boot bt;
      // naive store: the policy itself must not even ASK to replace the preset
      NaiveStore naive;
      const BootPrefs prefs = readBootPrefs(kv);
      BootPlan plan;
      plan.effPreset = effectivePreset(prefs.preset, 0, c.chip);
      plan.defaultI2c = c.defI2c;
      plan.cands = c.cands;
      plan.nCands = c.nCands;
      runBootProbe(prefs, plan, b, &bt.hook, naive, bt.out);
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, naive.presetCalls, c.name);
      // and through the device-shaped store: the stored value is exactly what it was
      Boot bt2;
      disptest::MockBus b2;
      b2.busIdle = c.idle;
      b2.oled3C = c.oled;
      if (c.cyd) cydPanel(b2);
      bootEsp32(kv, b2, bt2, c.chip, c.cands, c.nCands, c.defI2c);
      TEST_ASSERT_EQUAL_UINT8_MESSAGE(c.stored, kv.getUChar(FRY_UI_KEY_PRESET, 0), c.name);
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, kv.presetDamage(), c.name);
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, kv.writesTo(FRY_UI_KEY_PRESET), c.name);
      TEST_ASSERT_EQUAL_UINT8_MESSAGE(c.mode, kv.getUChar(FRY_UI_KEY_MODE, 0), c.name);
    }
  }
}

void test_preset_writes_only_ever_go_from_zero_to_n() {
  // Whole-lifetime run over mixed boots and owner actions: every put to dispPreset made by the BOOT FLOW had old value 0.
  FakeKv kv;
  kv.v[FRY_UI_KEY_MODE] = (uint8_t)DisplayMode::Touch;
  for (int boot = 0; boot < 4; boot++) {
    disptest::MockBus b;
    cydPanel(b);
    b.busIdle = true;
    Boot bt;
    bootEsp32(kv, b, bt);
  }
  TEST_ASSERT_EQUAL_INT(1, kv.writesTo(FRY_UI_KEY_PRESET));
  TEST_ASSERT_EQUAL_INT(0, kv.presetDamage());
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, kv.getUChar(FRY_UI_KEY_PRESET, 0));
}

void test_write_once_helper_refuses_a_stored_preset() {
  FakeKv kv;
  TEST_ASSERT_FALSE_MESSAGE(writePresetOnceKv(kv, 0), "0 is never written (that would be a clear)");
  TEST_ASSERT_EQUAL_INT(0, (int)kv.log.size());
  TEST_ASSERT_TRUE(writePresetOnceKv(kv, PRESET_ESP32_CYD));
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, kv.getUChar(FRY_UI_KEY_PRESET, 0));
  TEST_ASSERT_FALSE_MESSAGE(writePresetOnceKv(kv, PRESET_ESP32_OLED), "a stored preset is never replaced");
  TEST_ASSERT_FALSE(writePresetOnceKv(kv, PRESET_ESP32_CYD));
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, kv.getUChar(FRY_UI_KEY_PRESET, 0));
  TEST_ASSERT_EQUAL_INT(1, kv.writesTo(FRY_UI_KEY_PRESET));
}

void test_compiled_preset_is_remembered_once_and_never_replaces() {
  // FRY_UI_PRESET images (esp32-cyd-touch ...): written only while nothing is stored.
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, compiledPresetToStore(0, PRESET_ESP32_CYD));
  TEST_ASSERT_EQUAL_UINT8(0, compiledPresetToStore(PRESET_ESP32_OLED, PRESET_ESP32_CYD));
  TEST_ASSERT_EQUAL_UINT8(0, compiledPresetToStore(PRESET_ESP32_CYD, PRESET_ESP32_CYD));
  TEST_ASSERT_EQUAL_UINT8(0, compiledPresetToStore(0, 0));
  TEST_ASSERT_EQUAL_UINT8(0, compiledPresetToStore(PRESET_ESP32S3_TFT, 0));
}

void test_owner_choice_is_the_only_thing_that_changes_a_stored_preset() {
  FakeKv kv;
  kv.v[FRY_UI_KEY_PRESET] = PRESET_ESP32_CYD;
  KvBackedCfgStore store(kv);
  TEST_ASSERT_TRUE(applyDisplayCommand(parseDisplayCommand("FRY+DISPLAY=oled", Chip::Esp32), store));
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_OLED, kv.getUChar(FRY_UI_KEY_PRESET, 0));
  TEST_ASSERT_TRUE(applyDisplayCommand(parseDisplayCommand("FRY+DISPLAY=none", Chip::Esp32), store));
  TEST_ASSERT_EQUAL_UINT8(0, kv.getUChar(FRY_UI_KEY_PRESET, 9));  // an explicit owner "none" is theirs to make
}

// ---- the existing ruling stays: FRY+DISPLAY=auto is the explicit Touch opt-in ---------------------------------------------------

void test_fry_display_auto_still_maps_to_touch_mode() {
  const DisplayCmd c = parseDisplayCommand("FRY+DISPLAY=auto", Chip::Esp32);
  TEST_ASSERT_TRUE(c.ok);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)DisplayMode::Touch, (uint8_t)c.mode);
  TEST_ASSERT_EQUAL_UINT8(0, c.preset);
}

// ---- serial line -------------------------------------------------------------------------------------------------------------------

void test_scope_line_on_an_idle_headless_wroom() {
  FakeKv kv;
  disptest::MockBus b;
  b.busIdle = true;
  Boot bt;
  bootEsp32(kv, b, bt);
  char line[160];
  formatScopeSuffix(line, sizeof(line), bt.out);
  TEST_ASSERT_EQUAL_STRING(" scope=I2cDefault pins=21,22 idle=1 recover=0", line);
}

void test_scope_line_cached_boot_and_stuck_bus() {
  FakeKv kv;
  kv.v[FRY_UI_KEY_I2C_NONE] = 1;
  disptest::MockBus b;
  Boot bt;
  bootEsp32(kv, b, bt);
  char line[160];
  formatScopeSuffix(line, sizeof(line), bt.out);
  TEST_ASSERT_EQUAL_STRING(" scope=Off(cached) pins=- idle=- recover=0", line);

  FakeKv kv2;
  disptest::MockBus s;
  s.busIdle = false;
  s.i2cAckAll = true;
  Boot bt2;
  bootEsp32(kv2, s, bt2);
  formatScopeSuffix(line, sizeof(line), bt2.out);
  TEST_ASSERT_TRUE(strstr(line, " scope=I2cDefault pins=21,22 idle=0 recover=") == line);
  TEST_ASSERT_TRUE(bt2.out.recovers >= 1);
}

void test_scope_line_names_the_degraded_sweep_boots() {
  char line[160];
  FakeKv kv;  // the three sweeps are spent
  kv.v[FRY_UI_KEY_MODE] = (uint8_t)DisplayMode::Touch;
  kv.v[FRY_UI_KEY_SPI_TRIED] = 3;
  disptest::MockBus b;
  b.busIdle = true;
  Boot bt;
  bootEsp32(kv, b, bt);
  formatScopeSuffix(line, sizeof(line), bt.out);
  TEST_ASSERT_EQUAL_STRING(" scope=I2cDefault(spi-tried) pins=21,22 idle=1 recover=0", line);

  FakeKv kv2;  // the attempt counter could not be persisted
  kv2.v[FRY_UI_KEY_MODE] = (uint8_t)DisplayMode::Touch;
  g_inject.failSpi = true;
  disptest::MockBus b2;
  b2.busIdle = true;
  Boot bt2;
  bootEsp32(kv2, b2, bt2);
  formatScopeSuffix(line, sizeof(line), bt2.out);
  TEST_ASSERT_EQUAL_STRING(" scope=I2cDefault(spi-store-failed) pins=21,22 idle=1 recover=0", line);
}

void test_scope_pins_cover_every_pin_actually_used() {
  struct Case {
    uint8_t mode, preset;
    bool cyd;
  };
  const Case cases[] = {{0, 0, true}, {2, 0, true}, {3, 0, true}, {0, PRESET_ESP32_CYD, true}, {0, PRESET_ESP32_OLED, false}};
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    FakeKv kv;
    kv.v[FRY_UI_KEY_MODE] = cases[i].mode;
    kv.v[FRY_UI_KEY_PRESET] = cases[i].preset;
    disptest::MockBus b;
    b.busIdle = true;
    if (cases[i].cyd) cydPanel(b);
    Boot bt;
    bootEsp32(kv, b, bt);
    TEST_ASSERT_TRUE(bt.out.nPins > 0);
    for (int p = 0; p < b.nPins; p++)
      TEST_ASSERT_TRUE_MESSAGE(pinIn(bt.out.pinList, bt.out.nPins, b.pinsUsed[p]), "a pin was driven that the scope line does not list");
  }
  int pins[24];
  TEST_ASSERT_EQUAL_UINT32(2, scopePins(ProbeScope::I2cDefault, 0, PRESET_ESP32_OLED, kEsp32Cands, 2, pins));
  TEST_ASSERT_EQUAL_UINT32(0, scopePins(ProbeScope::Off, 0, PRESET_ESP32_OLED, kEsp32Cands, 2, pins));
}

// ---- B2.6 invariants, read from the sources ---------------------------------------------------------------------------------------------

namespace {

bool readFile(const std::string& path, std::string& out) {
  std::ifstream f(path.c_str(), std::ios::in | std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return !out.empty();
}

std::string repoRoot() {
  // __FILE__ may be absolute or relative to the project dir; the first prefix under which platformio.ini exists is the root.
  const std::string self = __FILE__;
  const std::string tail = "test/test_display_fleet_safe/test_main.cpp";
  std::vector<std::string> prefixes;
  if (self.size() >= tail.size() && self.compare(self.size() - tail.size(), tail.size(), tail) == 0) prefixes.push_back(self.substr(0, self.size() - tail.size()));
  const char* ups[] = {"", "../", "../../", "../../../"};
  for (size_t i = 0; i < sizeof(ups) / sizeof(ups[0]); i++) prefixes.push_back(ups[i]);
  std::string probe;
  for (size_t i = 0; i < prefixes.size(); i++)
    if (readFile(prefixes[i] + "platformio.ini", probe)) return prefixes[i];
  return "\x01";  // not found
}

bool loadSource(const std::string& rel, std::string& out) {
  const std::string root = repoRoot();
  return root != "\x01" && readFile(root + rel, out);
}

bool endsWith(const std::string& s, const char* suf) {
  const size_t n = strlen(suf);
  return s.size() >= n && s.compare(s.size() - n, n, suf) == 0;
}

void collect(const std::string& dir, std::vector<std::string>& files) {
  DIR* d = opendir(dir.c_str());
  if (!d) return;
  while (struct dirent* e = readdir(d)) {
    const std::string n = e->d_name;
    if (n == "." || n == "..") continue;
    const std::string p = dir + "/" + n;
    struct stat st;
    if (stat(p.c_str(), &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) collect(p, files);
    else if (endsWith(n, ".h") || endsWith(n, ".cpp") || endsWith(n, ".c"))
      files.push_back(p);
  }
  closedir(d);
}

}  // namespace

void test_only_the_policy_and_the_owner_action_write_dispPreset_and_ota_never_opens_fry_ui() {
  const std::string root = repoRoot();
  TEST_ASSERT_TRUE_MESSAGE(root != "\x01", "cannot locate the repository root (platformio.ini)");
  std::vector<std::string> files;
  collect(root + "src", files);
  collect(root + "lib", files);
  TEST_ASSERT_TRUE(files.size() > 50);
  int policyMentions = 0;
  for (size_t i = 0; i < files.size(); i++) {
    std::string src;
    if (!readFile(files[i], src)) continue;
    const bool isPolicy = files[i].find("lib/fry_ui/display_boot_policy.h") != std::string::npos;
    // (i) no code outside the policy header writes the key: a literal "dispPreset" elsewhere may only be a read (config_store_boards load())
    for (size_t at = src.find("\"dispPreset\""); at != std::string::npos; at = src.find("\"dispPreset\"", at + 1)) {
      if (isPolicy) break;
      const size_t ls = src.rfind('\n', at);
      const size_t le = src.find('\n', at);
      const std::string line = src.substr(ls == std::string::npos ? 0 : ls, le == std::string::npos ? std::string::npos : le - (ls == std::string::npos ? 0 : ls));
      TEST_ASSERT_TRUE_MESSAGE(line.find("put") == std::string::npos && line.find("remove") == std::string::npos, files[i].c_str());
    }
    // nor through the key macro: it exists to be used inside the policy header only
    if (src.find("FRY_UI_KEY_PRESET") != std::string::npos) TEST_ASSERT_TRUE_MESSAGE(isPolicy, files[i].c_str());
    if (isPolicy) policyMentions++;
    // (ii) OTA / boot-health code never opens namespace fry_ui
    const bool ota = files[i].find("ota_client") != std::string::npos || files[i].find("ota_boards") != std::string::npos ||
                     files[i].find("/ota_") != std::string::npos;
    if (ota) TEST_ASSERT_TRUE_MESSAGE(src.find("\"fry_ui\"") == std::string::npos, files[i].c_str());
  }
  TEST_ASSERT_EQUAL_INT(1, policyMentions);
}

void test_factory_reset_leaves_fry_ui_alone() {
  std::string src;
  TEST_ASSERT_TRUE(loadSource("src/core/fry_config.cpp", src));
  const size_t at = src.find("void factoryReset()");
  TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, "cannot find fry_config::factoryReset");
  // the body ends at the first line that is just "}" after the opening
  const size_t end = src.find("\n}\n", at);
  TEST_ASSERT_TRUE(end != std::string::npos);
  const std::string body = src.substr(at, end - at);
  TEST_ASSERT_TRUE(body.find("fry_ui") == std::string::npos);
  TEST_ASSERT_TRUE(body.find("dispPreset") == std::string::npos);
  TEST_ASSERT_TRUE(body.find("dispI2cNone") == std::string::npos);
  TEST_ASSERT_TRUE(body.find("dispI2cMiss") == std::string::npos);
  TEST_ASSERT_TRUE(body.find("dispSpiTried") == std::string::npos);
}

namespace {
// The text of one function: from its signature to the first line that is just "}".
bool functionBody(const std::string& src, const char* signature, std::string& body) {
  const size_t at = src.find(signature);
  if (at == std::string::npos) return false;
  const size_t end = src.find("\n}\n", at);
  if (end == std::string::npos) return false;
  body = src.substr(at, end - at);
  return true;
}
}  // namespace

void test_bus_idle_check_is_read_only_and_recovery_is_open_drain_in_the_device_bus() {
  // The device Bus cannot run on the host, so the two hardware claims are pinned from its source.
  std::string src, idle, recover, low;
  TEST_ASSERT_TRUE(loadSource("src/display/display_bus.cpp", src));
  TEST_ASSERT_TRUE_MESSAGE(functionBody(src, "bool Bus::i2cBusIdle(", idle), "cannot find Bus::i2cBusIdle");
  TEST_ASSERT_TRUE_MESSAGE(functionBody(src, "void Bus::i2cRecover() {", recover), "cannot find Bus::i2cRecover");
  TEST_ASSERT_TRUE_MESSAGE(functionBody(src, "inline void odLow(int pin) {", low), "cannot find odLow");
  // read-only: no output mode, no write, no pulse; only input pull-ups and reads
  TEST_ASSERT_TRUE(idle.find("digitalWrite") == std::string::npos);
  TEST_ASSERT_TRUE(idle.find("OUTPUT") == std::string::npos);
  TEST_ASSERT_TRUE(idle.find("odLow") == std::string::npos);
  TEST_ASSERT_TRUE(idle.find("pinMode(sda, INPUT_PULLUP)") != std::string::npos);
  TEST_ASSERT_TRUE(idle.find("digitalRead(sda) && digitalRead(scl)") != std::string::npos);
  // recovery: every low pulse goes through the open-drain helper, never a push-pull OUTPUT of SDA / SCL
  TEST_ASSERT_TRUE(recover.find("pinMode(scl_, OUTPUT)") == std::string::npos);
  TEST_ASSERT_TRUE(recover.find("pinMode(sda_, OUTPUT)") == std::string::npos);
  TEST_ASSERT_TRUE(recover.find("digitalWrite") == std::string::npos);
  TEST_ASSERT_TRUE(recover.find("odLow(scl_)") != std::string::npos);
  TEST_ASSERT_TRUE(recover.find("odLow(sda_)") != std::string::npos);
  // and on the ESP32 family the helper selects the hardware open-drain mode
  TEST_ASSERT_TRUE(low.find("OUTPUT_OPEN_DRAIN") != std::string::npos);
  TEST_ASSERT_TRUE(low.find("ARDUINO_ARCH_ESP32") != std::string::npos);
  // and on every other core (no open-drain mode) the output latch is set LOW while the pin is still an input, and only THEN is the pin
  // switched to OUTPUT: it is never driven high, not even for the instant between pinMode() and digitalWrite().
  const size_t elseAt = low.find("#else");
  TEST_ASSERT_TRUE_MESSAGE(elseAt != std::string::npos, "odLow has no non-ESP32 branch");
  const std::string other = low.substr(elseAt);
  const size_t latchAt = other.find("digitalWrite(pin, LOW)");
  const size_t outAt = other.find("pinMode(pin, OUTPUT)");
  TEST_ASSERT_TRUE(latchAt != std::string::npos && outAt != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(latchAt < outAt, "odLow must latch LOW before pinMode(OUTPUT) on cores without OUTPUT_OPEN_DRAIN");
}

void test_probe_calls_the_idle_check_before_it_opens_the_bus_in_the_source() {
  std::string src, open;
  TEST_ASSERT_TRUE(loadSource("lib/fry_ui/display_probe.cpp", src));
  TEST_ASSERT_TRUE(functionBody(src, "bool i2cOpen(Ctx& c, int sda, int scl) {", open));
  const size_t idleAt = open.find("c.bus.i2cBusIdle(sda, scl)");
  const size_t beginAt = open.find("c.bus.i2cBegin(");
  const size_t skipAt = open.find("if (idle) return true;");
  const size_t recoverAt = open.find("c.recover();");
  TEST_ASSERT_TRUE(idleAt != std::string::npos && beginAt != std::string::npos && skipAt != std::string::npos && recoverAt != std::string::npos);
  TEST_ASSERT_TRUE(idleAt < beginAt && beginAt < skipAt && skipAt < recoverAt);
}

void test_the_retry_limits_are_three() {
  TEST_ASSERT_EQUAL_UINT8(3, kI2cMissLimit);
  TEST_ASSERT_EQUAL_UINT8(3, kSpiSweepLimit);
}

void test_the_device_probe_store_reports_a_failed_write_so_the_sweep_fails_closed() {
  std::string src;
  TEST_ASSERT_TRUE(loadSource("src/ui/ui_glue.cpp", src));
  const size_t at = src.find("static bool put(const char* key, uint8_t value) {");
  TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, "cannot find KvProbeStore::put");
  const size_t end = src.find("\n  }\n", at);
  TEST_ASSERT_TRUE(end != std::string::npos);
  const std::string body = src.substr(at, end - at);
  TEST_ASSERT_TRUE(body.find("if (!kv.begin(\"fry_ui\", false)) return false;") != std::string::npos);
  TEST_ASSERT_TRUE(body.find("const bool ok = disp::putProbeByte(kv, key, value);") != std::string::npos);
  TEST_ASSERT_TRUE(body.find("return ok;") != std::string::npos);
  // the three probe-memory writers all go through it
  TEST_ASSERT_TRUE(src.find("bool setSpiTries(uint8_t n) override { return put(FRY_UI_KEY_SPI_TRIED, n); }") != std::string::npos);
  TEST_ASSERT_TRUE(src.find("bool setI2cMisses(uint8_t n) override { return put(FRY_UI_KEY_I2C_MISS, n); }") != std::string::npos);
  TEST_ASSERT_TRUE(src.find("bool markI2cNone() override { return put(FRY_UI_KEY_I2C_NONE, 1); }") != std::string::npos);
  // the bring-up image has no store at all: its attempt counter can never be persisted, so it never sweeps SPI candidates
  TEST_ASSERT_TRUE(src.find("bool setSpiTries(uint8_t) override { return false; }") != std::string::npos);
}

// ---- fix round 2: the owner's choice is only acknowledged when it was stored; clear-first; no wrap of a corrupt streak --------------------

void test_a_failed_nvs_write_of_the_owner_choice_is_never_acknowledged_with_fry_ok() {
  struct Case {
    const char* what;
    const char* keys[2];
  };
  const Case cases[] = {{"dispMode put fails", {FRY_UI_KEY_MODE, ""}},
                        {"dispPreset put fails", {FRY_UI_KEY_PRESET, ""}},
                        {"both puts fail", {FRY_UI_KEY_MODE, FRY_UI_KEY_PRESET}}};
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    FailKv kv;
    kv.failKeys.push_back(cases[i].keys[0]);
    kv.failKeys.push_back(cases[i].keys[1]);
    struct FailCfg : cfg::Store {
      FailKv& kv;
      explicit FailCfg(FailKv& k) : kv(k) {}
      bool load(cfg::Snapshot&) override { return false; }
      bool saveWifi(const char*, const char*) override { return false; }
      bool saveMinerKey(const char*) override { return false; }
      bool saveWallet(const char*) override { return false; }
      bool saveDisplayMode(cfg::DisplayMode m, uint8_t preset) override { return storeDisplaySetting(kv, (uint8_t)m, preset); }
      bool saveTouchCal(const int16_t*) override { return false; }
      bool loadTouchCal(int16_t*) override { return false; }
      bool factoryReset() override { return false; }
    } store(kv);
    const DisplayCmd c = parseDisplayCommand("FRY+DISPLAY=oled", Chip::Esp32);
    TEST_ASSERT_TRUE(c.ok);
    const bool stored = applyDisplayCommand(c, store);
    TEST_ASSERT_FALSE_MESSAGE(stored, cases[i].what);
    char reply[64];
    formatDisplayReply(reply, sizeof(reply), c, stored);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("FRY+ERR nvs", reply, cases[i].what);
  }
  // control: with every put working the same command is acknowledged
  FakeKv ok;
  KvBackedCfgStore good(ok);
  const DisplayCmd c = parseDisplayCommand("FRY+DISPLAY=oled", Chip::Esp32);
  const bool stored = applyDisplayCommand(c, good);
  TEST_ASSERT_TRUE(stored);
  char reply[64];
  formatDisplayReply(reply, sizeof(reply), c, stored);
  TEST_ASSERT_EQUAL_STRING("FRY+OK DISPLAY=oled", reply);
}

void test_the_device_store_returns_the_result_of_storeDisplaySetting() {
  std::string src;
  TEST_ASSERT_TRUE(loadSource("src/ui/ui_glue.cpp", src));
  const size_t at = src.find("bool saveDisplayMode(cfg::DisplayMode m, uint8_t preset) override {");
  TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, "cannot find DevStore::saveDisplayMode");
  const size_t end = src.find("\n  }\n", at);
  TEST_ASSERT_TRUE(end != std::string::npos);
  const std::string body = src.substr(at, end - at);
  TEST_ASSERT_TRUE(body.find("const bool ok = disp::storeDisplaySetting(kv, (uint8_t)m, preset);") != std::string::npos);
  TEST_ASSERT_TRUE(body.find("return ok;") != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(body.find("return true;") == std::string::npos, "saveDisplayMode answers true whatever the writes did");
  // the other device store (boards track) already returns it
  std::string boards;
  TEST_ASSERT_TRUE(loadSource("src/hal/config_store_boards.cpp", boards));
  const size_t bat = boards.find("bool saveDisplayMode(DisplayMode m, uint8_t preset) override {");
  TEST_ASSERT_TRUE(bat != std::string::npos);
  const size_t bend = boards.find("\n  }\n", bat);
  const std::string bbody = boards.substr(bat, bend - bat);
  TEST_ASSERT_TRUE(bbody.find("const bool ok = fry::disp::storeDisplaySetting(") != std::string::npos && bbody.find("return ok;") != std::string::npos);
}

void test_the_owner_choice_clears_the_probe_memory_before_it_writes_the_choice() {
  FakeKv kv;
  kv.v[FRY_UI_KEY_I2C_NONE] = 1;
  kv.v[FRY_UI_KEY_I2C_MISS] = 2;
  kv.v[FRY_UI_KEY_SPI_TRIED] = 3;
  kv.log.clear();
  TEST_ASSERT_TRUE(storeDisplaySetting(kv, (uint8_t)DisplayMode::Touch, PRESET_ESP32_CYD));
  int firstChoice = -1, lastClear = -1;
  for (size_t i = 0; i < kv.log.size(); i++) {
    if (firstChoice < 0 && (kv.log[i].key == FRY_UI_KEY_MODE || kv.log[i].key == FRY_UI_KEY_PRESET)) firstChoice = (int)i;
    if (kv.log[i].key == FRY_UI_KEY_I2C_NONE || kv.log[i].key == FRY_UI_KEY_I2C_MISS || kv.log[i].key == FRY_UI_KEY_SPI_TRIED) lastClear = (int)i;
  }
  TEST_ASSERT_TRUE(firstChoice >= 0 && lastClear >= 0);
  TEST_ASSERT_TRUE_MESSAGE(lastClear < firstChoice, "a power loss after the first put would leave a stale negative cache next to the new choice");
  TEST_ASSERT_EQUAL_UINT8(PRESET_ESP32_CYD, kv.getUChar(FRY_UI_KEY_PRESET, 0));
}

// B5-F5: a failed clear of the probe memory used to be ignored, so the owner got FRY+OK next to a surviving negative cache. It is a failure now
// (best effort: every key is still tried and the choice is still written, the owner repeats the command), and a key that was never set is never written.
void test_a_failed_clear_of_the_probe_memory_is_reported_and_never_acknowledged() {
  const char* keys[] = {FRY_UI_KEY_I2C_NONE, FRY_UI_KEY_I2C_MISS, FRY_UI_KEY_SPI_TRIED};
  for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
    FailKv kv;
    for (size_t j = 0; j < sizeof(keys) / sizeof(keys[0]); j++) kv.v[keys[j]] = (uint8_t)(j + 1);  // all three keys hold a stale value ...
    kv.failKeys.push_back(keys[i]);                                                                  // ... but the NVS refuses the put of one of them
    TEST_ASSERT_FALSE_MESSAGE(storeDisplaySetting(kv, (uint8_t)DisplayMode::Touch, PRESET_ESP32_CYD), keys[i]);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE((uint8_t)(i + 1), kv.getUChar(keys[i], 0), "the stale value is still there, and the owner has been told");
    for (size_t j = 0; j < sizeof(keys) / sizeof(keys[0]); j++)
      if (j != i) TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, kv.getUChar(keys[j], 9), "every other key is still cleared: one failed put does not stop the rest");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(PRESET_ESP32_CYD, kv.getUChar(FRY_UI_KEY_PRESET, 0), "the choice itself was written (best effort); repeating the command is safe");
    struct FailCfg : cfg::Store {
      FailKv& kv;
      explicit FailCfg(FailKv& k) : kv(k) {}
      bool load(cfg::Snapshot&) override { return false; }
      bool saveWifi(const char*, const char*) override { return false; }
      bool saveMinerKey(const char*) override { return false; }
      bool saveWallet(const char*) override { return false; }
      bool saveDisplayMode(cfg::DisplayMode m, uint8_t preset) override { return storeDisplaySetting(kv, (uint8_t)m, preset); }
      bool saveTouchCal(const int16_t*) override { return false; }
      bool loadTouchCal(int16_t*) override { return false; }
      bool factoryReset() override { return false; }
    } store(kv);
    const DisplayCmd c = parseDisplayCommand("FRY+DISPLAY=oled", Chip::Esp32);
    TEST_ASSERT_TRUE(c.ok);
    char reply[64];
    formatDisplayReply(reply, sizeof(reply), c, applyDisplayCommand(c, store));
    TEST_ASSERT_EQUAL_STRING_MESSAGE("FRY+ERR nvs", reply, keys[i]);
  }
  // controls: a key that is not set is never written, so a refusing NVS does not matter for it; and with a working NVS the stale values are dropped
  FailKv unset;
  unset.failKeys.push_back(FRY_UI_KEY_I2C_NONE);
  unset.failKeys.push_back(FRY_UI_KEY_I2C_MISS);
  unset.failKeys.push_back(FRY_UI_KEY_SPI_TRIED);
  TEST_ASSERT_TRUE(storeDisplaySetting(unset, (uint8_t)DisplayMode::Touch, PRESET_ESP32_CYD));
  FakeKv good;
  good.v[FRY_UI_KEY_I2C_NONE] = 1;
  good.v[FRY_UI_KEY_I2C_MISS] = 2;
  good.v[FRY_UI_KEY_SPI_TRIED] = 3;
  TEST_ASSERT_TRUE(storeDisplaySetting(good, (uint8_t)DisplayMode::Touch, PRESET_ESP32_CYD));
  TEST_ASSERT_EQUAL_UINT8(0, good.getUChar(FRY_UI_KEY_I2C_NONE, 9));
  TEST_ASSERT_EQUAL_UINT8(0, good.getUChar(FRY_UI_KEY_I2C_MISS, 9));
  TEST_ASSERT_EQUAL_UINT8(0, good.getUChar(FRY_UI_KEY_SPI_TRIED, 9));
}

void test_a_corrupt_miss_streak_never_wraps_back_to_zero() {
  const uint8_t values[] = {3, 4, 127, 254, 255};  // 0..2 are the real streak; anything else is corruption and reads as "limit reached"
  for (size_t i = 0; i < sizeof(values); i++) {
    FakeKv kv;
    kv.v[FRY_UI_KEY_I2C_MISS] = values[i];
    disptest::MockBus b;
    b.busIdle = true;
    Boot bt;
    bootEsp32(kv, b, bt);
    TEST_ASSERT_TRUE_MESSAGE(bt.out.wroteI2cNone, "the next idle empty boot sets the cache");
    TEST_ASSERT_EQUAL_UINT8(1, kv.getUChar(FRY_UI_KEY_I2C_NONE, 0));
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, kv.writesTo(FRY_UI_KEY_I2C_MISS), "no write of a wrapped streak value");
    TEST_ASSERT_EQUAL_UINT8(values[i], kv.getUChar(FRY_UI_KEY_I2C_MISS, 0));
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_negative_cache_is_set_by_the_third_consecutive_idle_empty_boot_and_then_means_zero_bus_calls);
  RUN_TEST(test_one_empty_boot_does_not_cache_and_an_oled_attached_later_is_found);
  RUN_TEST(test_the_miss_streak_must_be_consecutive);
  RUN_TEST(test_a_busy_bus_neither_counts_nor_resets_the_streak);
  RUN_TEST(test_a_failed_cache_write_is_retried_next_boot_and_a_failed_streak_write_never_caches);
  RUN_TEST(test_saving_any_display_choice_clears_the_negative_cache);
  RUN_TEST(test_clearing_writes_only_keys_that_are_set);
  RUN_TEST(test_streak_counts_only_idle_empty_boots);
  RUN_TEST(test_cache_never_applies_once_a_preset_or_mode_is_stored);
  RUN_TEST(test_a_settled_board_writes_nothing_on_a_boot);
  RUN_TEST(test_generic_wroom_no_preset_auto_never_touches_gpio_2_12_13_14_15_on_any_boot);
  RUN_TEST(test_candidates_match_pins_the_preset_and_the_pinned_boot_never_sweeps);
  RUN_TEST(test_headless_in_explicit_mode_sweeps_at_most_three_times);
  RUN_TEST(test_sweep_counter_boundaries);
  RUN_TEST(test_spi_attempt_counter_is_written_before_the_first_spi_candidate_is_driven);
  RUN_TEST(test_a_failed_attempt_counter_write_means_no_spi_pin_is_driven);
  RUN_TEST(test_oled_found_by_the_sweep_is_pinned_too);
  RUN_TEST(test_stored_preset_never_cleared_by_probe_paths);
  RUN_TEST(test_preset_writes_only_ever_go_from_zero_to_n);
  RUN_TEST(test_write_once_helper_refuses_a_stored_preset);
  RUN_TEST(test_compiled_preset_is_remembered_once_and_never_replaces);
  RUN_TEST(test_owner_choice_is_the_only_thing_that_changes_a_stored_preset);
  RUN_TEST(test_fry_display_auto_still_maps_to_touch_mode);
  RUN_TEST(test_scope_line_on_an_idle_headless_wroom);
  RUN_TEST(test_scope_line_cached_boot_and_stuck_bus);
  RUN_TEST(test_scope_line_names_the_degraded_sweep_boots);
  RUN_TEST(test_scope_pins_cover_every_pin_actually_used);
  RUN_TEST(test_only_the_policy_and_the_owner_action_write_dispPreset_and_ota_never_opens_fry_ui);
  RUN_TEST(test_factory_reset_leaves_fry_ui_alone);
  RUN_TEST(test_bus_idle_check_is_read_only_and_recovery_is_open_drain_in_the_device_bus);
  RUN_TEST(test_probe_calls_the_idle_check_before_it_opens_the_bus_in_the_source);
  RUN_TEST(test_the_retry_limits_are_three);
  RUN_TEST(test_the_device_probe_store_reports_a_failed_write_so_the_sweep_fails_closed);
  RUN_TEST(test_a_failed_nvs_write_of_the_owner_choice_is_never_acknowledged_with_fry_ok);
  RUN_TEST(test_the_device_store_returns_the_result_of_storeDisplaySetting);
  RUN_TEST(test_the_owner_choice_clears_the_probe_memory_before_it_writes_the_choice);
  RUN_TEST(test_a_failed_clear_of_the_probe_memory_is_reported_and_never_acknowledged);
  RUN_TEST(test_a_corrupt_miss_streak_never_wraps_back_to_zero);
  return UNITY_END();
}
