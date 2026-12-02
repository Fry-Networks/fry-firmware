#include "fry_validators.h"

#include <string.h>

namespace fry {
namespace ui {

const char kOlostepDisclosure[] =
    "When enabled, this device relays third-party web requests through your IP, including authenticated partner sessions. "
    "It is opt-in and reversible. It never uses your own accounts, sessions, or stored credentials.";

namespace {

static bool isAsciiSpace(uint8_t c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

static bool isAsciiAlnum(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

static bool isHexDigit(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// Matches UTF-8 encodings of U+200B, U+200C, U+200D, U+2060, U+FEFF (all 3 bytes).
static bool isZeroWidthUtf8(const uint8_t* p, size_t rem) {
  if (rem < 3) return false;
  if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0x8B || p[2] == 0x8C || p[2] == 0x8D)) return true;
  if (p[0] == 0xE2 && p[1] == 0x81 && p[2] == 0xA0) return true;
  if (p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) return true;
  return false;
}

}  // namespace

size_t stripZeroWidthAndTrim(const char* raw, char* out, size_t cap) {
  if (!out || cap == 0) return 0;
  out[0] = 0;
  if (!raw) return 0;
  const uint8_t* src = (const uint8_t*)raw;
  const size_t n = strlen(raw);
  char tmp[128];
  size_t len = 0;
  for (size_t i = 0; i < n && len + 1 < sizeof(tmp);) {
    if (isZeroWidthUtf8(src + i, n - i)) {
      i += 3;
      continue;
    }
    tmp[len++] = (char)src[i++];
  }
  size_t start = 0;
  while (start < len && isAsciiSpace((uint8_t)tmp[start])) start++;
  size_t end = len;
  while (end > start && isAsciiSpace((uint8_t)tmp[end - 1])) end--;
  const size_t outLen = (end - start) < (cap - 1) ? (end - start) : (cap - 1);
  if (outLen > 0) memcpy(out, tmp + start, outLen);
  out[outLen] = 0;
  return outLen;
}

bool isValidMinerKeyBody(const char* body) {
  if (!body) return false;
  if (strlen(body) != 32) return false;
  for (size_t i = 0; i < 32; i++) {
    if (!isAsciiAlnum(body[i])) return false;
  }
  return true;
}

MinerKeyParseResult parseMinerKey(const char* raw) {
  MinerKeyParseResult r;
  memset(&r, 0, sizeof(r));
  char clean[80];
  const size_t len = stripZeroWidthAndTrim(raw, clean, sizeof(clean));
  if (len == 0) {
    r.empty = true;
    return r;
  }

  const bool hasFem = (len >= 4 && memcmp(clean, "FEM-", 4) == 0);
  const bool hasIot = (len >= 4 && memcmp(clean, "IOT-", 4) == 0);
  if (hasFem || hasIot) {
    r.legacy = hasIot;
    const char* p = clean + 4;
    const size_t rem = len - 4;
    bool allAlnum = true;
    for (size_t i = 0; i < rem; i++) {
      if (!isAsciiAlnum(p[i])) {
        allAlnum = false;
        break;
      }
    }
    const size_t copyN = rem > 32 ? 32 : rem;
    if (copyN > 0) memcpy(r.body, p, copyN);
    r.body[copyN] = 0;
    r.bodyLen = (uint8_t)copyN;
    if (hasFem && allAlnum && rem == 32) {
      r.valid = true;
      memcpy(r.full, "FEM-", 4);
      memcpy(r.full + 4, r.body, 32);
      r.full[36] = 0;
    }
    return r;
  }

  // Raw body without prefix: extract up to 32 alnum chars, never valid as a full FEM- key until prefixed
  size_t b = 0;
  for (size_t i = 0; i < len && b < 32; i++) {
    if (isAsciiAlnum(clean[i])) r.body[b++] = clean[i];
  }
  r.body[b] = 0;
  r.bodyLen = (uint8_t)b;
  r.valid = false;
  return r;
}

void maskMinerKey(const char* key, char* out, size_t cap) {
  if (!out || cap == 0) return;
  if (!key || !key[0]) {
    out[0] = 0;
    return;
  }
  const size_t n = strlen(key);
  const size_t head = n < 6 ? n : 6;
  if (head + 4 > cap) {
    const size_t c = cap - 1;
    memcpy(out, key, c);
    out[c] = 0;
    return;
  }
  memcpy(out, key, head);
  memcpy(out + head, "...", 4);
}

bool validateWifiSsid(const char* ssid) {
  if (!ssid) return false;
  const size_t bytes = strlen(ssid);
  return bytes >= 1 && bytes <= 32;
}

bool validateWifiPassword(const char* pass, bool openNetwork) {
  if (!pass) return openNetwork;
  const size_t bytes = strlen(pass);
  if (bytes == 0) return openNetwork;
  if (bytes >= 8 && bytes <= 63) return true;
  if (bytes == 64) {
    for (size_t i = 0; i < 64; i++) {
      if (!isHexDigit(pass[i])) return false;
    }
    return true;
  }
  return false;
}

}  // namespace ui
}  // namespace fry
