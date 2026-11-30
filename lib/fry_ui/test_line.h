// Line assembler for the FRY_TEST bench protocol (host-testable; used by src/ui/ui_test_cmd.cpp, compiled only into the hwtest env).
//
// Two properties the bench needs:
//  1. No lost command. loop() runs the FRY_TEST tap first and the Improv serial poll right after, and the Improv parser throws away
//     every byte it does not recognise. A request line takes ~2 ms to arrive at 115200 baud, so a tap that had consumed the first bytes
//     and then handed the stream to Improv let Improv eat the rest of the line. step() therefore reports whether it OWNS the stream (a
//     line, or a possible line prefix, is held) and the caller must not give the stream to anyone else in that iteration. Availability
//     is checked LAST. (Residual window: a byte landing in the few instructions between this return and the other consumer's first read;
//     that byte can only be the first byte of a line.)
//  2. No lost Improv byte. A byte is only held while everything held so far still matches the "FRY_TEST " prefix. The moment a byte
//     does not match (or the prefix stalls for 1 s) every held byte is handed to forward(), in order, followed by the byte that broke the
//     match, so a payload that merely starts with 'F' (or "FRY_TES...") reaches Improv unchanged.
#ifndef FRY_UI_TEST_LINE_H
#define FRY_UI_TEST_LINE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define FRY_UI_TEST_LINE_FORWARDS 1

namespace fry_ui_test {

struct NoForward {
  void operator()(uint8_t) const {}
};

template <class S, size_t N = 96>
struct LineAssembler {
  static constexpr size_t kPrefixLen = 9;  // strlen("FRY_TEST ")
  char buf[N];
  size_t n = 0;
  bool inLine = false, drop = false;
  uint32_t lineStart = 0;

  static char prefixAt(size_t i) { return "FRY_TEST "[i]; }

  // onLine(char* nulTerminatedLine): every complete line that starts with "FRY_TEST ". forward(uint8_t): bytes that are not ours, in
  // order. Returns true if the caller must not let another consumer read the stream this iteration.
  template <class F, class G = NoForward>
  bool step(S& s, uint32_t now, F onLine, G forward = G()) {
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
      if (n < kPrefixLen) {  // still a possible "FRY_TEST " prefix: hold only while it matches
        if ((char)c == prefixAt(n)) {
          buf[n++] = (char)c;
        } else {
          for (size_t i = 0; i < n; i++) forward((uint8_t)buf[i]);
          n = 0;
          if (c == 'F') {  // the breaking byte may itself start a prefix
            buf[n++] = 'F';
            lineStart = now;
          } else {
            forward((uint8_t)c);
            inLine = false;
          }
        }
        continue;
      }
      if (c == '\n' || c == '\r') {
        inLine = false;
        if (!drop) {
          buf[n] = 0;
          onLine(buf);
        }
        n = 0;
        drop = false;
        continue;
      }
      if (n < N - 1) buf[n++] = (char)c;
      else drop = true;
    }
    if (inLine && (uint32_t)(now - lineStart) > 1000) {  // stalled: give the stream back
      if (n < kPrefixLen)
        for (size_t i = 0; i < n; i++) forward((uint8_t)buf[i]);
      inLine = false;
      n = 0;
      drop = false;
    }
    return inLine || (s.available() > 0 && s.peek() == 'F');
  }
};

// While an injected touch / press / soak is pending, every command except these two gets an explicit {"ok":false,"err":"busy"} reply
// (never silence, never a state change under a running injection). SCREEN_STATE is read-only; RELEASE ends a held PRESS.
inline bool rejectWhileBusy(bool busy, const char* cmd) { return busy && strcmp(cmd, "SCREEN_STATE") != 0 && strcmp(cmd, "RELEASE") != 0; }

}  // namespace fry_ui_test

#endif
