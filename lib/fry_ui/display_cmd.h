// FRY+DISPLAY serial command (host-testable, header only): the web flasher picks the screen of a unified esp32 / esp32s3 image.
//
//   request  FRY+DISPLAY=<none|oled|cyd|s3tft|s3cap>\r\n   (USB serial, 115200 8N1)
//   reply    FRY+OK DISPLAY=<name>   (the board restarts ~400 ms later)   |   FRY+ERR <unsupported|nvs>
//
// The chosen board preset is stored in the config store ("fry_ui"/dispPreset, via Store::saveDisplayMode), where the boot probe
// already reads it. Which names a chip accepts is fixed here, and the same table validates a STORED preset at boot, so a stale
// value (a CYD preset left in NVS of an S3) never drives another chip's pins.
//
// The line reader never touches a byte that does not begin a "FRY+DISPLAY=" line: bytes that start anything else (Improv frames
// start with "IMPROV") stay in the stream for their owner; a held prefix that stops matching is replayed, in order, via forward().
#ifndef FRY_UI_DISPLAY_CMD_H
#define FRY_UI_DISPLAY_CMD_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../include/fry_config_store.h"
#include "display_presets.h"

namespace fry {
namespace disp {

enum class Chip : uint8_t { Esp32, Esp32S3, Other };

// Other = a chip with no per-chip table (any preset accepted: board ports, compiled-in presets of other envs).
inline bool presetValidForChip(uint8_t preset, Chip chip) {
  if (preset == PRESET_NONE) return true;
  switch (chip) {
    case Chip::Esp32: return preset == PRESET_ESP32_OLED || preset == PRESET_ESP32_CYD;
    case Chip::Esp32S3: return preset == PRESET_ESP32S3_TFT || preset == PRESET_ESP32S3_CAPTOUCH || preset == PRESET_ESP32S3_OLED;
    default: return true;
  }
}

// The preset the boot probe uses: the stored one if this chip may use it, else the compiled-in default if valid, else none.
inline uint8_t effectivePreset(uint8_t stored, uint8_t compiled, Chip chip) {
  if (stored && presetValidForChip(stored, chip)) return stored;
  if (compiled && presetValidForChip(compiled, chip)) return compiled;
  return PRESET_NONE;
}

struct DisplayCmd {
  bool ok = false;
  uint8_t preset = 0;
  cfg::DisplayMode mode = cfg::DisplayMode::Auto;
  const char* name = "";
  const char* err = "unsupported";
};

// `line` is the request without its line terminator.
inline DisplayCmd parseDisplayCommand(const char* line, Chip chip) {
  static const char kPrefix[] = "FRY+DISPLAY=";
  DisplayCmd r;
  if (!line || strncmp(line, kPrefix, sizeof(kPrefix) - 1) != 0) return r;
  const char* n = line + sizeof(kPrefix) - 1;
  struct Row {
    const char* name;
    uint8_t preset;
    Chip chip;
    bool any;
  };
  static const Row kRows[] = {
      {"none", PRESET_NONE, Chip::Other, true},         {"oled", PRESET_ESP32_OLED, Chip::Esp32, false},
      {"cyd", PRESET_ESP32_CYD, Chip::Esp32, false},    {"oled", PRESET_ESP32S3_OLED, Chip::Esp32S3, false},
      {"s3tft", PRESET_ESP32S3_TFT, Chip::Esp32S3, false}, {"s3cap", PRESET_ESP32S3_CAPTOUCH, Chip::Esp32S3, false},
  };
  if (chip == Chip::Other) return r;
  for (size_t i = 0; i < sizeof(kRows) / sizeof(kRows[0]); i++) {
    if (strcmp(n, kRows[i].name) != 0) continue;
    if (!kRows[i].any && kRows[i].chip != chip) continue;
    r.ok = true;
    r.preset = kRows[i].preset;
    r.mode = cfg::DisplayMode::Auto;
    r.name = kRows[i].name;
    r.err = "";
    return r;
  }
  struct ModeRow {
    const char* name;
    cfg::DisplayMode mode;
  };
  static const ModeRow kModeRows[] = {
      {"auto", cfg::DisplayMode::Touch},
      {"screen", cfg::DisplayMode::Screen},
      {"touch", cfg::DisplayMode::Touch},
      {"off", cfg::DisplayMode::None},
  };
  for (size_t i = 0; i < sizeof(kModeRows) / sizeof(kModeRows[0]); i++) {
    if (strcmp(n, kModeRows[i].name) != 0) continue;
    r.ok = true;
    r.preset = PRESET_NONE;
    r.mode = kModeRows[i].mode;
    r.name = kModeRows[i].name;
    r.err = "";
    return r;
  }
  return r;
}

// Persists the preset and display mode. false = the store refused.
inline bool applyDisplayCommand(const DisplayCmd& c, cfg::Store& store) {
  return c.ok && store.saveDisplayMode(c.mode, c.preset);
}

inline size_t formatDisplayReply(char* out, size_t cap, const DisplayCmd& c, bool stored) {
  if (!out || cap == 0) return 0;
  const int k = c.ok && stored ? snprintf(out, cap, "FRY+OK DISPLAY=%s", c.name)
                               : snprintf(out, cap, "FRY+ERR %s", c.ok ? "nvs" : c.err);
  return k < 0 ? 0 : (size_t)k;
}

// Reads from S (available / peek / read). step() returns true when the caller must not let another consumer read the stream
// this iteration (a line, or a possible prefix, is held).
template <class S, size_t N = 48>
struct DisplayLineAssembler {
  static constexpr size_t kPrefixLen = 12;  // strlen("FRY+DISPLAY=")
  char buf[N];
  size_t n = 0;
  bool inLine = false, drop = false;
  uint32_t lineStart = 0;
  static char prefixAt(size_t i) { return "FRY+DISPLAY="[i]; }

  template <class F, class G>
  bool step(S& s, uint32_t now, F onLine, G forward) {
    int guard = 0;
    while (s.available() > 0 && guard++ < 128) {
      if (!inLine) {
        if (s.peek() != 'F') break;  // not ours: stays where Improv reads it
        inLine = true;
        drop = false;
        n = 0;
        lineStart = now;
      }
      const int c = s.read();
      if (c < 0) break;
      if (n < kPrefixLen) {
        if ((char)c == prefixAt(n)) {
          buf[n++] = (char)c;
        } else {
          for (size_t i = 0; i < n; i++) forward((uint8_t)buf[i]);
          n = 0;
          if (c == 'F') {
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

}  // namespace disp
}  // namespace fry

#endif  // FRY_UI_DISPLAY_CMD_H
