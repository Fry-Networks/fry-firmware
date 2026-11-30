// Line assembler for the FRY_TEST bench protocol (host-testable; used by src/ui/ui_test_cmd.cpp, compiled only into the hwtest env).
//
// Why it exists: loop() runs the FRY_TEST tap first and the Improv serial poll right after, and the Improv parser throws away every
// byte it does not recognise. A request line takes ~2 ms to arrive at 115200 baud, so a tap that had consumed the first bytes and
// then handed the stream to Improv let Improv eat the rest of the line: the command was lost and no reply was ever sent. step()
// therefore reports whether it OWNS the stream (a line is half-read, or an 'F' sits at the head of the buffer) and the caller must
// not give the stream to anyone else in that iteration. Availability is checked LAST, so a byte that arrived while the line was being
// handled is seen too. (Residual window: a byte that lands in the few instructions between this return and the other consumer's first
// read; that byte can only be the first byte of a line, never a mid-line byte.)
#ifndef FRY_UI_TEST_LINE_H
#define FRY_UI_TEST_LINE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace fry_ui_test {

template <class S, size_t N = 96>
struct LineAssembler {
  char buf[N];
  size_t n = 0;
  bool inLine = false, drop = false;
  uint32_t lineStart = 0;

  // onLine(char* nulTerminatedLine) is called for every complete line that starts with "FRY_TEST ". Returns true if the caller must
  // not let another consumer read the stream this iteration.
  template <class F>
  bool step(S& s, uint32_t now, F onLine) {
    int guard = 0;
    while (s.available() > 0 && guard++ < 128) {
      if (!inLine) {
        if (s.peek() != 'F') break;  // not ours: leave it where the other consumer (Improv) will read it
        inLine = true;
        drop = false;
        n = 0;
        lineStart = now;
      }
      const int c = s.read();
      if (c < 0) break;
      if (c == '\n' || c == '\r') {
        inLine = false;
        if (!drop && n > 0) {
          buf[n] = 0;
          if (strncmp(buf, "FRY_TEST ", 9) == 0) onLine(buf);
        }
        n = 0;
        drop = false;
        continue;
      }
      if (n < N - 1) buf[n++] = (char)c;
      else drop = true;
      if (n == 9 && strncmp(buf, "FRY_TEST ", 9) != 0) drop = true;
    }
    if (inLine && (uint32_t)(now - lineStart) > 1000) {  // stalled half line: give the stream back
      inLine = false;
      n = 0;
    }
    return inLine || (s.available() > 0 && s.peek() == 'F');
  }
};

// While an injected touch / press / soak is pending, every command except these two gets an explicit {"ok":false,"err":"busy"} reply
// (never silence, never a state change under a running injection). SCREEN_STATE is read-only; RELEASE ends a held PRESS.
inline bool rejectWhileBusy(bool busy, const char* cmd) { return busy && strcmp(cmd, "SCREEN_STATE") != 0 && strcmp(cmd, "RELEASE") != 0; }

}  // namespace fry_ui_test

#endif
