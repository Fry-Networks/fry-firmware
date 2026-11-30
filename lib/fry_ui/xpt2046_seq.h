// XPT2046 control-byte sequences for the probe's bit-banged reads, host-testable (the bus driver passes a conversion functor).
// Control byte: bit7 START, bits6:4 channel address, bit3 mode (0 = 12 bit), bit2 SER/DFR, bits1:0 PD1:PD0.
// A byte WITHOUT bit7 is ignored by the chip: the previous command's PD bits stay. The last valid command of a read cycle must be
// START + PD=00 (0x80): PD=00 re-enables PENIRQ. With PD=01 (0xC1, the Z2 read) PENIRQ stays disabled, the line sits HIGH and
// LovyanGFX Touch_XPT2046::getTouchRaw (which returns 0 while pin_int is HIGH) never reads a touch.
#ifndef FRY_UI_XPT2046_SEQ_H
#define FRY_UI_XPT2046_SEQ_H

#include <stdint.h>

namespace fry_xpt {

constexpr uint8_t kPowerDown = 0x80;  // START, address 000, PD=00: ADC + reference off, PENIRQ enabled

// `conv(cmd)` performs one conversion with that control byte and returns the 12-bit result.
template <class F>
void runSample(F& conv, uint16_t* x, uint16_t* y, uint16_t* z) {
  *x = conv((uint8_t)0xD1);
  *y = conv((uint8_t)0x91);
  const uint16_t z1 = conv((uint8_t)0xB1), z2 = conv((uint8_t)0xC1);
  const int32_t zz = (int32_t)z1 + 4095 - (int32_t)z2;
  *z = (uint16_t)(zz < 0 ? 0 : (zz > 4095 ? 4095 : zz));
  conv(kPowerDown);
}

// Single-ended, 12-bit, reference + ADC on (PD=11): TEMP0 0x87, VBAT 0xA7, AUX 0xE7. The first conversion after the reference is
// switched on is discarded (settling), then TEMP0 is read twice. out = temp0, temp0, vbat, aux, z1, z2.
template <class F>
void runChannels(F& conv, uint16_t out[6]) {
  conv((uint8_t)0x87);
  out[0] = conv((uint8_t)0x87);
  out[1] = conv((uint8_t)0x87);
  out[2] = conv((uint8_t)0xA7);
  out[3] = conv((uint8_t)0xE7);
  out[4] = conv((uint8_t)0xB1);  // Z1
  out[5] = conv((uint8_t)0xC1);  // Z2
  conv(kPowerDown);
}

// Median of n (<= 16) conversions (even n: mean of the two middle values, rounded down). A single TEMP0 conversion is noisy; TOUCH_HW reports
// the median of 8 so one outlier cannot make two reads of the same board differ. Does not modify v.
#define FRY_XPT_HAS_MEDIAN 1
inline uint16_t median(const uint16_t* v, int n) {
  if (n <= 0) return 0;
  if (n > 16) n = 16;
  uint16_t s[16];
  for (int i = 0; i < n; i++) s[i] = v[i];
  for (int i = 1; i < n; i++) {  // insertion sort
    const uint16_t k = s[i];
    int j = i - 1;
    while (j >= 0 && s[j] > k) {
      s[j + 1] = s[j];
      j--;
    }
    s[j + 1] = k;
  }
  return (n & 1) ? s[n / 2] : (uint16_t)(((uint32_t)s[n / 2 - 1] + s[n / 2]) / 2);
}

}  // namespace fry_xpt

#endif  // FRY_UI_XPT2046_SEQ_H
