// Boot-probe memory and the write rules around it (fleet-safety policy; host-testable, no Arduino include).
//
// What the boot probe may do to a board it knows nothing about, and what it may remember (all of it bounded, none of it permanent
// on a single observation):
//
//   * NO stored preset, display_mode=Auto (the shipped default, flasher "none"): only the bounded I2C OLED probe on the chip's default
//     I2C pins (ESP32 21/22, S3 8/9), read-only idle check first, no recovery clocks and no reserved-address probe on an idle bus.
//     Auto NEVER drives an SPI / TFT / touch pin. When that probe finds nothing on an idle bus on kI2cMissLimit (3) CONSECUTIVE boots,
//     it remembers it (NVS "fry_ui"/dispI2cNone=1) and the board never touches those pins again until the owner stores a display
//     choice (FRY+DISPLAY=... over USB serial / the web flasher: saveDisplayMode / storeDisplaySetting). The streak counter
//     (dispI2cMiss) is written only on a miss, cleared on a hit, and cleared by the owner's choice; a busy bus neither counts nor resets.
//   * NO stored preset, display_mode=Screen/Touch (the owner's explicit opt-in, also what FRY+DISPLAY=auto stores; the ONLY path that
//     can drive HSPI pins without a preset): the SPI candidate sweep runs at most kSpiSweepLimit (3) times in the board's life. The
//     attempt counter (dispSpiTried) is written BEFORE the first SPI candidate is driven, and if that write fails no SPI pin is driven
//     on that boot (fail closed: the probe falls back to the I2C-only scope). A match is pinned as the stored preset (write-once, only
//     while dispPreset is still 0), after which later boots use that preset's pins only. When the sweeps are spent the board is probed
//     like an Auto board (I2C only, with the same negative cache).
//   * Once the state is settled (a preset is stored, or the negative cache is set, or the sweeps are spent and the cache is set) a boot
//     writes nothing to NVS.
//   * A stored preset (dispPreset != 0) is NEVER cleared or overwritten by any boot, OTA or probe path. The only writer of dispPreset
//     other than the owner's saveDisplayMode is writePresetOnce(), which refuses when a non-zero value is stored.
//
// Nothing here touches a stored dispMode / dispPreset except through those two paths, and factoryReset() leaves "fry_ui" alone.
#ifndef FRY_UI_DISPLAY_BOOT_POLICY_H
#define FRY_UI_DISPLAY_BOOT_POLICY_H

#include <stddef.h>
#include <stdint.h>

#include "display_presets.h"

namespace fry {
namespace disp {

// Key names in NVS namespace "fry_ui". dispMode / dispPreset predate this file; the other three are new (all uint8, 11-12 chars).
#define FRY_UI_KEY_MODE "dispMode"
#define FRY_UI_KEY_PRESET "dispPreset"
#define FRY_UI_KEY_I2C_NONE "dispI2cNone"  // 1 = the negative cache is set
#define FRY_UI_KEY_I2C_MISS "dispI2cMiss"  // 0..2 = consecutive idle-bus empty boots so far
#define FRY_UI_KEY_SPI_TRIED "dispSpiTried"  // 0..3 = explicit-mode SPI sweeps started so far

constexpr uint8_t kI2cMissLimit = 3;   // consecutive idle-bus empty boots before dispI2cNone is set
constexpr uint8_t kSpiSweepLimit = 3;  // explicit-mode SPI sweeps ever (until the owner stores a display choice)

// Persistence the boot flow needs; the device implements it over KvStore("fry_ui"), native tests over a fake.
// Every call returns false when the value could not be persisted.
struct ProbeStore {
  virtual bool markI2cNone() = 0;                    // dispI2cNone = 1
  virtual bool setI2cMisses(uint8_t n) = 0;          // dispI2cMiss = n (0 ends the streak)
  virtual bool setSpiTries(uint8_t n) = 0;           // dispSpiTried = n; its failure forbids the SPI sweep on this boot
  virtual bool writePresetOnce(uint8_t preset) = 0;  // dispPreset = preset ONLY if the stored value is still 0 (re-read inside); never clears
  virtual ~ProbeStore() {}
};

// What fry_ui_setup() reads from "fry_ui" before it probes.
struct BootPrefs {
  uint8_t mode = 0;     // cfg::DisplayMode: 0 Auto, 1 None, 2 Screen, 3 Touch
  uint8_t preset = 0;   // dispPreset exactly as stored (it may be invalid for this chip: effPreset below ignores it, nothing erases it)
  bool i2cNone = false;     // dispI2cNone
  uint8_t i2cMisses = 0;    // dispI2cMiss
  uint8_t spiTries = 0;     // dispSpiTried (how many sweeps were started)
};

struct BootPlan {
  uint8_t effPreset = 0;      // effectivePreset(stored, compiled, chip): 0 = no usable preset
  uint8_t defaultI2c = 0;     // the chip's default I2C pin preset
  const uint8_t* cands = nullptr;  // Candidates-scope presets
  size_t nCands = 0;
  uint32_t budgetMs = 400;
};

struct BootOutcome {
  ProbeScope scope = ProbeScope::Off;  // the scope that actually ran (I2cDefault also for a cached / degraded boot)
  bool cached = false;                 // I2cDefault skipped entirely by dispI2cNone: zero bus calls
  bool sweepDone = false;              // Candidates degraded to the I2C-only probe: the kSpiSweepLimit sweeps are spent
  bool spiStoreFailed = false;         // Candidates degraded to the I2C-only probe: the attempt counter could not be persisted (fail closed)
  uint8_t chosen = 0;
  Info best;
  BoardPins pins;
  bool havePins = false;
  int idle = -1;       // -1 the idle check never ran, 0 a line read low, 1 every check read idle
  int recovers = 0;    // i2cRecover() calls made through the bus
  bool wroteI2cNone = false, wroteI2cMiss = false, wroteSpiTries = false, wrotePreset = false;
  int pinList[24];     // pins the scope may drive (what `pins=` prints)
  int nPins = 0;
};

// Runs the probe the policy allows, with the memory rules above. Returns the preset that answered (0 = none), like bootProbe().
uint8_t runBootProbe(const BootPrefs& prefs, const BootPlan& plan, BusOps& bus, BusHook* hook, ProbeStore& store, BootOutcome& out);

const char* scopeName(ProbeScope s);
// Every pin the given scope may drive on this chip, in first-seen order, unique, -1 skipped; returns the count (out holds up to 24).
size_t scopePins(ProbeScope s, uint8_t preset, uint8_t defaultI2c, const uint8_t* cands, size_t nCands, int out[24]);
// " scope=I2cDefault pins=21,22 idle=1 recover=0" (leading space; appended to the "[ui] probe ..." line). cached: "scope=Off(cached) pins=- idle=- recover=0".
size_t formatScopeSuffix(char* out, size_t cap, const BootOutcome& o);

// A preset image (esp32-cyd-touch ...) remembers its board once: the compiled preset is written only while nothing is stored.
// Returns the preset to write-once, or 0 for "write nothing".
inline uint8_t compiledPresetToStore(uint8_t stored, uint8_t compiled) { return (stored == 0 && compiled != 0) ? compiled : 0; }

// Reads the persisted display state from an open "fry_ui" store (KvStore, or a fake in tests). An out-of-range dispMode reads as Auto.
template <class Kv>
inline BootPrefs readBootPrefs(Kv& kv) {
  BootPrefs p;
  const uint8_t m = kv.getUChar(FRY_UI_KEY_MODE, 0);
  p.mode = m <= 3 ? m : (uint8_t)0;
  p.preset = kv.getUChar(FRY_UI_KEY_PRESET, 0);
  p.i2cNone = kv.getUChar(FRY_UI_KEY_I2C_NONE, 0) != 0;
  p.i2cMisses = kv.getUChar(FRY_UI_KEY_I2C_MISS, 0);
  p.spiTries = kv.getUChar(FRY_UI_KEY_SPI_TRIED, 0);
  return p;
}

// Sets one of the three NEW probe-memory bytes. They are the only keys the boot flow ever writes besides the write-once preset.
template <class Kv>
inline bool putProbeByte(Kv& kv, const char* key, uint8_t value) {
  return kv.putUChar(key, value) > 0;
}

// dispPreset = preset ONLY while the stored value is still 0 (re-read here, not trusted from an earlier read). A non-zero stored preset,
// valid for this chip or not, is left exactly as it is. There is deliberately no clearing counterpart: only storeDisplaySetting() below,
// i.e. the owner's own FRY+DISPLAY command (USB serial / the web flasher), may change or clear a stored preset.
template <class Kv>
inline bool writePresetOnceKv(Kv& kv, uint8_t preset) {
  if (!preset) return false;
  if (kv.getUChar(FRY_UI_KEY_PRESET, 0) != 0) return false;
  return kv.putUChar(FRY_UI_KEY_PRESET, preset) > 0;
}

// Drops the probe memory (the owner has chosen something, so detection starts over). Writes only keys that are set. Every key is tried;
// false = at least one put of a set key failed (a stale value survived).
template <class Kv>
inline bool clearProbeMemory(Kv& kv) {
  bool ok = true;
  if (kv.getUChar(FRY_UI_KEY_I2C_NONE, 0)) ok = (kv.putUChar(FRY_UI_KEY_I2C_NONE, 0) > 0) && ok;
  if (kv.getUChar(FRY_UI_KEY_I2C_MISS, 0)) ok = (kv.putUChar(FRY_UI_KEY_I2C_MISS, 0) > 0) && ok;
  if (kv.getUChar(FRY_UI_KEY_SPI_TRIED, 0)) ok = (kv.putUChar(FRY_UI_KEY_SPI_TRIED, 0) > 0) && ok;
  return ok;
}

// The owner's display choice (FRY+DISPLAY=... over USB serial, i.e. the web flasher; no on-device screen calls it): the one writer of
// dispMode / dispPreset besides writePresetOnce(), and it re-arms the probe memory. `kv` is an open read-write "fry_ui" store (KvStore, or a fake in tests). true = both values written and the probe memory cleared.
// The probe memory is cleared FIRST: three puts are not one transaction, and a power loss after the first of them should leave "a few more
// bounded probes" (memory cleared, old choice kept), not "a stale negative cache next to the new choice". A failed clear is reported like a failed
// put (best effort: the choice is still written, the owner repeats the command). The caller must report a false result to the owner (no FRY+OK).
template <class Kv>
inline bool storeDisplaySetting(Kv& kv, uint8_t mode, uint8_t preset) {
  const bool cleared = clearProbeMemory(kv);
  const bool a = kv.putUChar(FRY_UI_KEY_MODE, mode) > 0;
  const bool b = kv.putUChar(FRY_UI_KEY_PRESET, preset) > 0;
  return cleared && a && b;
}

}  // namespace disp
}  // namespace fry

#endif  // FRY_UI_DISPLAY_BOOT_POLICY_H
