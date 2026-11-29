#pragma once
// Serial "reboot into the USB bootloader" command of the Pico boards: the exact line FRY-BOOTSEL terminated by LF or CR. A byte
// matcher with no buffer, fed every received byte (src/rp2040/wrap_improv_serial_glue.cpp taps the Improv byte stream), so it works
// in every phase, next to the 1200-baud touch which stays enabled. A mismatch restarts the match and re-uses the offending byte
// when it is the first letter, so noise in front of the command does not hide it. Pure; pinned by test/test_boards_alive_logic.
#include <stdint.h>

namespace fry {

class BootselMatcher {
 public:
  // True once, on the terminator that completes "FRY-BOOTSEL".
  bool feed(uint8_t b) {
    static const char kCmd[] = "FRY-BOOTSEL";
    constexpr uint8_t kLen = sizeof(kCmd) - 1;
    if (pos_ == kLen) {
      const bool fire = (b == '\n' || b == '\r');
      pos_ = (b == 'F') ? 1 : 0;
      return fire;
    }
    if (b == static_cast<uint8_t>(kCmd[pos_])) {
      pos_++;
    } else {
      pos_ = (b == 'F') ? 1 : 0;
    }
    return false;
  }

 private:
  uint8_t pos_ = 0;
};

}  // namespace fry
