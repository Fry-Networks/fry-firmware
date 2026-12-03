// Bench-only framebuffer dump + V2 UI render protocol (`BENCH_FB ...`).
// Compiled ONLY into env esp32-cyd-touch_hwtest (-DFRY_UI_TEST_CMD=1); empty unit on all other envs.
#include "ui_fb_dump.h"

#if defined(FRY_UI_TEST_CMD) && defined(FRY_HAS_DISPLAY)

#include <Arduino.h>
#include <stdio.h>
#include <string.h>

#include "../core/improv_serial_glue.h"
#include "../display/display_dev.h"

namespace fry_uitest_hooks {
fry::disp::Canvas* canvas();
fry::ui::TouchHal* touchHal();
}  // namespace fry_uitest_hooks

namespace fry_ui_fb {
namespace {

struct SerialIf {
  int available() { return Serial.available(); }
  int peek() { return Serial.peek(); }
  int read() { return Serial.read(); }
};

BenchFbLineAssembler<SerialIf, 96> s_lines;
bool s_frozen = false;

constexpr int16_t kMaxDumpW = 480;
uint16_t s_rowBuf[kMaxDumpW];
char s_hexBuf[kMaxDumpW * 4 + 1];

void cmdFbDump() {
  fry::disp::Canvas* canvas = fry_uitest_hooks::canvas();
  if (!canvas) {
    Serial.println("FRYT {\"cmd\":\"FB_DUMP\",\"ok\":false,\"err\":\"no_display\"}");
    return;
  }
  const int16_t w = (int16_t)canvas->width();
  const int16_t h = (int16_t)canvas->height();
  if (w <= 0 || h <= 0 || w > kMaxDumpW) {
    Serial.println("FRYT {\"cmd\":\"FB_DUMP\",\"ok\":false,\"err\":\"bad_dims\"}");
    return;
  }

  uint32_t crc = crc32Init();
  for (int16_t y = 0; y < h; y++) {
    if (!fry_dispdev::lgfxTestReadRow565(y, s_rowBuf, w)) {
      Serial.printf("FRYT {\"cmd\":\"FB_DUMP\",\"ok\":false,\"err\":\"read_row\",\"y\":%d}\n", (int)y);
      return;
    }
    const size_t nHex = encodeRow565HexBE(s_rowBuf, w, s_hexBuf, sizeof(s_hexBuf), &crc);
    if (nHex == 0) {
      Serial.println("FRYT {\"cmd\":\"FB_DUMP\",\"ok\":false,\"err\":\"encode\"}");
      return;
    }
    Serial.printf("FRYT_FB %d %s\n", (int)y, s_hexBuf);
    if ((y & 7) == 7) yield();
  }

  const uint32_t finalCrc = crc32Final(crc);
  const uint32_t totalBytes = (uint32_t)w * (uint32_t)h * 2u;
  Serial.printf("FRYT {\"cmd\":\"FB_DUMP\",\"ok\":true,\"w\":%d,\"h\":%d,\"fmt\":\"rgb565be\",\"bytes\":%lu,\"crc32\":\"%08lx\"}\n",
                (int)w, (int)h, (unsigned long)totalBytes, (unsigned long)finalCrc);
  Serial.flush();
}

void cmdV2Disp(const char* state) {
  fry::disp::Canvas* canvas = fry_uitest_hooks::canvas();
  if (!canvas) {
    Serial.println("FRYT {\"cmd\":\"V2_DISP\",\"ok\":false,\"err\":\"no_display\"}");
    return;
  }
  if (!state || !renderV2Display(*canvas, state)) {
    Serial.println("FRYT {\"cmd\":\"V2_DISP\",\"ok\":false,\"err\":\"args\"}");
    return;
  }
  s_frozen = true;
  Serial.printf("FRYT {\"cmd\":\"V2_DISP\",\"ok\":true,\"state\":\"%s\",\"w\":%u,\"h\":%u}\n", state,
                (unsigned)canvas->width(), (unsigned)canvas->height());
  Serial.flush();
}

void cmdV2Touch(const char* screen) {
  fry::disp::Canvas* canvas = fry_uitest_hooks::canvas();
  if (!canvas) {
    Serial.println("FRYT {\"cmd\":\"V2_TOUCH\",\"ok\":false,\"err\":\"no_display\"}");
    return;
  }
  if (!screen || !renderV2Touch(*canvas, screen)) {
    Serial.println("FRYT {\"cmd\":\"V2_TOUCH\",\"ok\":false,\"err\":\"args\"}");
    return;
  }
  s_frozen = true;
  Serial.printf("FRYT {\"cmd\":\"V2_TOUCH\",\"ok\":true,\"screen\":\"%s\",\"w\":%u,\"h\":%u}\n", screen,
                (unsigned)canvas->width(), (unsigned)canvas->height());
  Serial.flush();
}

void handle(char* line) {
  char* save = nullptr;
  strtok_r(line, " ", &save);  // "BENCH_FB"
  char* cmd = strtok_r(nullptr, " ", &save);
  if (!cmd) {
    Serial.println("FRYT {\"ok\":false,\"err\":\"no_cmd\"}");
    return;
  }
  for (char* c = cmd; *c; c++) {
    if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
  }
  if (strcmp(cmd, "FB_DUMP") == 0) {
    cmdFbDump();
  } else if (strcmp(cmd, "V2_DISP") == 0) {
    char* arg = strtok_r(nullptr, " ", &save);
    cmdV2Disp(arg);
  } else if (strcmp(cmd, "V2_TOUCH") == 0) {
    char* arg = strtok_r(nullptr, " ", &save);
    cmdV2Touch(arg);
  } else if (strcmp(cmd, "RESUME") == 0) {
    s_frozen = false;
    Serial.println("FRYT {\"cmd\":\"RESUME\",\"ok\":true}");
    Serial.flush();
  } else {
    Serial.println("FRYT {\"ok\":false,\"err\":\"unknown_cmd\"}");
  }
}

}  // namespace

bool tap(bool improvTransportRunning) {
  SerialIf io;
  return s_lines.step(io, millis(), [](char* line) { handle(line); },
                      [improvTransportRunning](uint8_t b) { fry_improv::feedByte(b, improvTransportRunning); });
}

bool isFrozen() { return s_frozen; }

void unfreeze() { s_frozen = false; }

}  // namespace fry_ui_fb

#endif  // FRY_UI_TEST_CMD && FRY_HAS_DISPLAY
