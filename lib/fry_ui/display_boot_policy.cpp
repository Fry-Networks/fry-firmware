#include "display_boot_policy.h"

#include <stdio.h>
#include <string.h>

namespace fry {
namespace disp {

namespace {

// Forwards every call to the real bus and counts what the policy needs to report: recovery pulses, and whether the read-only idle
// check ran and what it saw. It adds no bus traffic of its own.
struct CountingBus : BusOps {
  BusOps& in;
  int recovers = 0, idleChecks = 0, idleHigh = 0, addrProbes = 0;
  explicit CountingBus(BusOps& b) : in(b) {}
  bool i2cBegin(int sda, int scl, uint32_t hz) override { return in.i2cBegin(sda, scl, hz); }
  bool i2cProbe(uint8_t addr, uint32_t t) override {
    if (addr != 0x7E) addrProbes++;  // the reserved address is a stuck-bus check, not a device probe
    return in.i2cProbe(addr, t);
  }
  bool i2cReadReg(uint8_t addr, uint16_t reg, bool reg16, uint8_t* buf, size_t n, uint32_t t) override {
    return in.i2cReadReg(addr, reg, reg16, buf, n, t);
  }
  void i2cRecover() override {
    recovers++;
    in.i2cRecover();
  }
  bool i2cBusIdle(int sda, int scl) override {
    const bool r = in.i2cBusIdle(sda, scl);
    idleChecks++;
    if (r) idleHigh++;
    return r;
  }
  bool spiReadId(int cs, int dc, uint8_t cmd, uint8_t* buf, size_t n, bool dummyBit) override {
    return in.spiReadId(cs, dc, cmd, buf, n, dummyBit);
  }
  void setMisoPull(int miso, int pull) override { in.setMisoPull(miso, pull); }
  bool xpt2046Sample(int cs, uint16_t* x, uint16_t* y, uint16_t* z) override { return in.xpt2046Sample(cs, x, y, z); }
  int xpt2046Channels(int cs, uint16_t out[6]) override { return in.xpt2046Channels(cs, out); }
  void pulseReset(int pin) override { in.pulseReset(pin); }
};

void addPin(int* out, size_t& n, int pin) {
  if (pin < 0 || n >= 24) return;
  for (size_t i = 0; i < n; i++)
    if (out[i] == pin) return;
  out[n++] = pin;
}

void addBoard(int* out, size_t& n, const BoardPins& p) {
  addPin(out, n, p.sda);
  addPin(out, n, p.scl);
  addPin(out, n, p.spiSck);
  addPin(out, n, p.spiMosi);
  addPin(out, n, p.spiMiso);
  addPin(out, n, p.tftCs);
  addPin(out, n, p.tftDc);
  addPin(out, n, p.tftRst);
  addPin(out, n, p.tftBl);
  addPin(out, n, p.touchCs);
  addPin(out, n, p.touchIrq);
  addPin(out, n, p.touchSda);
  addPin(out, n, p.touchScl);
  addPin(out, n, p.touchRst);
  addPin(out, n, p.touchSck);
  addPin(out, n, p.touchMosi);
  addPin(out, n, p.touchMiso);
}

bool anySpiCandidate(const uint8_t* cands, size_t n) {
  for (size_t i = 0; i < n; i++) {
    BoardPins p;
    if (presetPins(cands[i], p) && p.spiSck >= 0) return true;
  }
  return false;
}

}  // namespace

const char* scopeName(ProbeScope s) {
  switch (s) {
    case ProbeScope::Off: return "Off";
    case ProbeScope::I2cDefault: return "I2cDefault";
    case ProbeScope::Preset: return "Preset";
    case ProbeScope::Candidates: return "Candidates";
  }
  return "?";
}

size_t scopePins(ProbeScope s, uint8_t preset, uint8_t defaultI2c, const uint8_t* cands, size_t nCands, int out[24]) {
  size_t n = 0;
  BoardPins p;
  switch (s) {
    case ProbeScope::Off: break;
    case ProbeScope::I2cDefault:
      if (presetPins(defaultI2c, p)) addBoard(out, n, i2cOnlyPins(p));
      break;
    case ProbeScope::Preset:
      if (presetPins(preset, p)) addBoard(out, n, gateTouchBus(preset, p));
      break;
    case ProbeScope::Candidates:
      for (size_t i = 0; i < nCands; i++)
        if (presetPins(cands[i], p)) addBoard(out, n, gateTouchBus(cands[i], p));
      break;
  }
  return n;
}

uint8_t runBootProbe(const BootPrefs& prefs, const BootPlan& plan, BusOps& bus, BusHook* hook, ProbeStore& store, BootOutcome& o) {
  o = BootOutcome();
  memset(&o.best, 0, sizeof(o.best));
  o.best.mode = FRY_DISP_NONE;
  o.best.panel = Panel::None;
  o.best.touch = Touch::None;
  BoardPins none;  // every pin -1, nothing forbidden
  none.sda = none.scl = none.spiSck = none.spiMosi = none.spiMiso = none.tftCs = none.tftDc = none.tftRst = none.tftBl = -1;
  none.touchCs = none.touchIrq = none.touchSda = none.touchScl = none.touchRst = -1;
  none.touchSck = none.touchMosi = none.touchMiso = -1;
  none.forbidden = nullptr;
  none.nForbidden = 0;
  o.pins = none;

  ProbeScope scope = probeScope(plan.effPreset, prefs.mode);
  uint8_t mode = prefs.mode;

  // The SPI candidate sweep is bounded (kSpiSweepLimit sweeps ever): once they are spent the board is probed like an Auto board.
  if (scope == ProbeScope::Candidates && prefs.spiTries >= kSpiSweepLimit) {
    scope = ProbeScope::I2cDefault;
    mode = 0;  // Auto: bootProbe's I2cDefault scope (the owner's real mode is still passed to resolve() by the caller)
    o.sweepDone = true;
  }
  // The attempt is persisted BEFORE the first SPI candidate is driven, so even a sweep that hangs or resets the board is counted. FAIL
  // CLOSED: if the counter cannot be persisted this boot, no SPI pin is driven at all (the unbounded alternative is a sweep that could
  // repeat forever on a board whose NVS is broken).
  if (scope == ProbeScope::Candidates && anySpiCandidate(plan.cands, plan.nCands)) {
    o.wroteSpiTries = store.setSpiTries((uint8_t)(prefs.spiTries + 1));
    if (!o.wroteSpiTries) {
      scope = ProbeScope::I2cDefault;
      mode = 0;
      o.spiStoreFailed = true;
    }
  }

  // Negative cache: earlier boots found nothing on an idle I2C bus kI2cMissLimit times in a row. No preset, no SPI sweep to run: no
  // GPIO is touched at all. (A Candidates boot with sweeps left never reads it: the owner asked for the sweep.)
  if (scope == ProbeScope::I2cDefault && prefs.i2cNone) {
    o.scope = ProbeScope::I2cDefault;
    o.cached = true;
    return 0;
  }
  o.scope = scope;
  o.nPins = (int)scopePins(scope, plan.effPreset, plan.defaultI2c, plan.cands, plan.nCands, o.pinList);

  CountingBus cb(bus);
  const uint8_t preset = plan.effPreset;  // 0 whenever the scope is (or was degraded from) Candidates
  const uint8_t chosen = bootProbe(preset, mode, plan.defaultI2c, plan.cands, plan.nCands, cb, hook, plan.budgetMs, o.best, o.pins,
                                   o.havePins);
  o.chosen = chosen;
  o.recovers = cb.recovers;
  o.idle = cb.idleChecks ? (cb.idleHigh == cb.idleChecks ? 1 : 0) : -1;

  if (scope == ProbeScope::Candidates) {
    // A match pins the board: write-once, and only while nothing is stored (a non-zero stored value, valid for this chip or not,
    // is never replaced; the store re-reads it before writing).
    if (chosen != 0 && prefs.preset == 0) o.wrotePreset = store.writePresetOnce(chosen);
  } else if (scope == ProbeScope::I2cDefault) {
    // The I2C-only probe (Auto boards, and Candidates boards whose sweeps are spent or could not be counted).
    // A miss = nothing answered at 0x3C / 0x3D on a bus that read idle. The first kI2cMissLimit-1 misses only bump the streak counter;
    // the kI2cMissLimit-th sets the negative cache. A hit ends the streak (a write only if a streak was running). A busy bus, a
    // probe that ran out of budget or a refused pin proves nothing either way: it neither counts nor resets.
    const bool miss = o.best.mode == FRY_DISP_NONE && o.idle == 1 && cb.addrProbes >= 2;
    if (miss) {
      // Computed wide: a corrupted stored streak (say 255) must read as "limit reached", not wrap to 0 and start counting again.
      const unsigned next = (unsigned)prefs.i2cMisses + 1u;
      if (next >= kI2cMissLimit) o.wroteI2cNone = store.markI2cNone();
      else o.wroteI2cMiss = store.setI2cMisses((uint8_t)next);
    } else if (o.best.mode != FRY_DISP_NONE && prefs.i2cMisses != 0) {
      o.wroteI2cMiss = store.setI2cMisses(0);
    }
  }
  return chosen;
}

size_t formatScopeSuffix(char* out, size_t cap, const BootOutcome& o) {
  if (!out || cap == 0) return 0;
  char pins[96];
  size_t w = 0;
  pins[0] = 0;
  for (int i = 0; i < o.nPins && w + 5 < sizeof(pins); i++) w += (size_t)snprintf(pins + w, sizeof(pins) - w, i ? ",%d" : "%d", o.pinList[i]);
  if (!w) snprintf(pins, sizeof(pins), "-");
  const char* name = o.cached ? "Off(cached)"
                             : (o.sweepDone ? "I2cDefault(spi-tried)" : (o.spiStoreFailed ? "I2cDefault(spi-store-failed)" : scopeName(o.scope)));
  char idle[3] = {'-', 0, 0};
  if (!o.cached && o.idle >= 0) idle[0] = o.idle ? '1' : '0';
  const int n = snprintf(out, cap, " scope=%s pins=%s idle=%s recover=%d", name, pins, idle, o.recovers);
  if (n < 0) {
    out[0] = 0;
    return 0;
  }
  if ((size_t)n >= cap) {
    out[cap - 1] = 0;
    return cap - 1;
  }
  return (size_t)n;
}

}  // namespace disp
}  // namespace fry
