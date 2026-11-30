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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FRY_UI_TEST_LINE_FORWARDS 1
#define FRY_UI_TEST_SEQ 1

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
  bool drainOthers = false;  // true: this assembler is the ONLY reader of the stream; bytes that are not a line go to forward() at once
  uint32_t lineStart = 0;

  static char prefixAt(size_t i) { return "FRY_TEST "[i]; }

  // onLine(char* nulTerminatedLine): every complete line that starts with "FRY_TEST ". forward(uint8_t): bytes that are not ours, in
  // order. Returns true if the caller must not let another consumer read the stream this iteration.
  template <class F, class G = NoForward>
  bool step(S& s, uint32_t now, F onLine, G forward = G()) {
    int guard = 0;
    while (s.available() > 0 && guard++ < 128) {
      if (!inLine) {
        if (s.peek() != 'F') {
          if (!drainOthers) break;  // not ours: leave it where the other consumer (Improv) will read it
          const int o = s.read();   // sole reader: nobody else may ever see the stream, so hand the byte on now
          if (o >= 0) forward((uint8_t)o);
          continue;
        }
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

// Per-command sequence id. A request may end with " #<n>"; the reply carries "seq":n so the host can tell its own reply from a late, stale
// or unrelated frame. parseSeq strips the suffix from the line (in place) and returns n, or -1 when there is none.
inline long parseSeq(char* line) {
  char* h = strrchr(line, '#');
  if (!h || h == line || h[-1] != ' ' || h[1] < '0' || h[1] > '9') return -1;
  const long v = atol(h + 1);
  h[-1] = 0;
  return v;
}

// Prefixes a reply object `{...}` with {"seq":n,"ms":<reply time>,"rx_ms":<request time>,...}; seq < 0 omits "seq". Returns the length
// written (0 if it did not fit); out is always NUL-terminated.
inline size_t withSeq(char* out, size_t cap, const char* json, long seq, uint32_t ms, uint32_t rxMs) {
  if (cap == 0) return 0;
  out[0] = 0;
  if (json[0] != '{') return 0;
  int k;
  if (seq >= 0) k = snprintf(out, cap, "{\"seq\":%ld,\"ms\":%lu,\"rx_ms\":%lu,", seq, (unsigned long)ms, (unsigned long)rxMs);
  else k = snprintf(out, cap, "{\"ms\":%lu,\"rx_ms\":%lu,", (unsigned long)ms, (unsigned long)rxMs);
  if (k < 0 || (size_t)k >= cap) {
    out[0] = 0;
    return 0;
  }
  const size_t rest = strlen(json + 1);
  if ((size_t)k + rest >= cap) {
    out[0] = 0;
    return 0;
  }
  memcpy(out + k, json + 1, rest + 1);
  return (size_t)k + rest;
}

// While an injected touch / press / soak is pending, every command except these two gets an explicit {"ok":false,"err":"busy"} reply
// (never silence, never a state change under a running injection). SCREEN_STATE is read-only; RELEASE ends a held PRESS.
inline bool rejectWhileBusy(bool busy, const char* cmd) { return busy && strcmp(cmd, "SCREEN_STATE") != 0 && strcmp(cmd, "RELEASE") != 0; }

}  // namespace fry_ui_test

#endif
