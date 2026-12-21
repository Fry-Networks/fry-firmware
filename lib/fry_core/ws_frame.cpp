#include "ws_frame.h"

#include <cstdlib>
#include <cstring>
#include <strings.h>
#if defined(ARDUINO_ARCH_ESP8266)
#include <pgmspace.h>
#endif

#include "sha1.h"

namespace fry {

namespace {

bool isControl(uint8_t opcode) { return (opcode & 0x8) != 0; }

bool isKnownOpcode(uint8_t opcode) {
  return opcode == kWsContinuation || opcode == kWsText || opcode == kWsBinary ||
         opcode == kWsClose || opcode == kWsPing || opcode == kWsPong;
}

inline bool isOws(char c) { return c == ' ' || c == '\t'; }

inline char asciiLower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

#if defined(ARDUINO_ARCH_ESP8266)
const char kGuid[] PROGMEM = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";  // RFC 6455 section 1.3
const char kAlphabet[] PROGMEM =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
inline char b64Char(size_t idx) { return static_cast<char>(pgm_read_byte(kAlphabet + idx)); }
#define FRY_STRNCMP(s, lit, n) strncmp_P((s), PSTR(lit), (n))
#define FRY_STRNCASECMP(s, lit, n) strncasecmp_P((s), PSTR(lit), (n))
bool tokenEqualsNoCaseP(const char* tok, size_t len, PGM_P wantP, size_t wantLen) {
  if (len != wantLen) return false;
  for (size_t i = 0; i < len; i++) {
    if (asciiLower(tok[i]) != static_cast<char>(pgm_read_byte(wantP + i))) return false;
  }
  return true;
}
bool headerHasTokenP(const char* val, PGM_P wantP, size_t wantLen) {
  const char* p = val;
  while (*p) {
    while (*p && (isOws(*p) || *p == ',')) p++;
    if (!*p) break;
    const char* start = p;
    while (*p && *p != ',') p++;
    const char* end = p;
    while (end > start && isOws(end[-1])) end--;
    if (tokenEqualsNoCaseP(start, static_cast<size_t>(end - start), wantP, wantLen)) return true;
  }
  return false;
}
#define FRY_HAS_TOKEN(val, lit) headerHasTokenP((val), PSTR(lit), sizeof(lit) - 1)
#define FRY_EQ_TRIMMED(val, lit)                                                 \
  ([&]() {                                                                       \
    const char* s = (val);                                                       \
    while (isOws(*s)) s++;                                                       \
    const char* e = s + strlen(s);                                               \
    while (e > s && isOws(e[-1])) e--;                                           \
    return tokenEqualsNoCaseP(s, static_cast<size_t>(e - s), PSTR(lit),          \
                              sizeof(lit) - 1);                                  \
  }())
#else
const char kGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";  // RFC 6455 section 1.3
const char kAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
inline char b64Char(size_t idx) { return kAlphabet[idx]; }
#define FRY_STRNCMP(s, lit, n) strncmp((s), (lit), (n))
#define FRY_STRNCASECMP(s, lit, n) strncasecmp((s), (lit), (n))
bool tokenEqualsNoCase(const char* tok, size_t len, const char* want, size_t wantLen) {
  if (len != wantLen) return false;
  for (size_t i = 0; i < len; i++) {
    if (asciiLower(tok[i]) != want[i]) return false;
  }
  return true;
}
bool headerHasToken(const char* val, const char* want, size_t wantLen) {
  const char* p = val;
  while (*p) {
    while (*p && (isOws(*p) || *p == ',')) p++;
    if (!*p) break;
    const char* start = p;
    while (*p && *p != ',') p++;
    const char* end = p;
    while (end > start && isOws(end[-1])) end--;
    if (tokenEqualsNoCase(start, static_cast<size_t>(end - start), want, wantLen)) return true;
  }
  return false;
}
#define FRY_HAS_TOKEN(val, lit) headerHasToken((val), (lit), sizeof(lit) - 1)
#define FRY_EQ_TRIMMED(val, lit)                                                 \
  ([&]() {                                                                       \
    const char* s = (val);                                                       \
    while (isOws(*s)) s++;                                                       \
    const char* e = s + strlen(s);                                               \
    while (e > s && isOws(e[-1])) e--;                                           \
    return tokenEqualsNoCase(s, static_cast<size_t>(e - s), (lit),               \
                             sizeof(lit) - 1);                                   \
  }())
#endif

}  // namespace

size_t wsEncodeClientFrame(uint8_t opcode, const uint8_t* payload, size_t len,
                           const uint8_t mask[4], uint8_t* out, size_t outCap) {
  if (len > kWsMaxPayload) return 0;
  if (isControl(opcode) && len > 125) return 0;
  const size_t header = (len < 126) ? 6 : 8;
  if (outCap < header + len) return 0;

  out[0] = static_cast<uint8_t>(0x80 | (opcode & 0x0F));
  if (len < 126) {
    out[1] = static_cast<uint8_t>(0x80 | len);
  } else {
    out[1] = 0x80 | 126;
    out[2] = static_cast<uint8_t>(len >> 8);
    out[3] = static_cast<uint8_t>(len & 0xFF);
  }
  memcpy(out + header - 4, mask, 4);
  for (size_t i = 0; i < len; i++) out[header + i] = payload[i] ^ mask[i % 4];
  return header + len;
}

WsParse wsParseServerHeader(const uint8_t* data, size_t len, size_t maxPayload, WsFrameHeader& out) {
  if (len < 2) return WsParse::NeedMoreData;
  const bool fin = (data[0] & 0x80) != 0;
  const uint8_t rsv = data[0] & 0x70;
  const uint8_t opcode = data[0] & 0x0F;
  const bool masked = (data[1] & 0x80) != 0;
  const uint8_t len7 = data[1] & 0x7F;

  // The link never fragments, never negotiates extensions, and a server never masks.
  if (rsv || masked || !fin || opcode == kWsContinuation || !isKnownOpcode(opcode)) {
    return WsParse::Malformed;
  }
  if (isControl(opcode) && len7 > 125) return WsParse::Malformed;
  if (len7 == 127) return WsParse::Malformed;  // 64-bit lengths are far beyond kWsMaxPayload

  size_t payloadLen = len7;
  size_t headerLen = 2;
  if (len7 == 126) {
    if (len < 4) return WsParse::NeedMoreData;
    payloadLen = (static_cast<size_t>(data[2]) << 8) | data[3];
    headerLen = 4;
  }
  if (payloadLen > maxPayload) return WsParse::TooBig;

  out.opcode = opcode;
  out.payloadLen = payloadLen;
  out.headerLen = headerLen;
  return WsParse::Ok;
}

size_t base64Encode(const uint8_t* in, size_t len, char* out, size_t outCap) {
  const size_t need = 4 * ((len + 2) / 3);
  if (outCap < need + 1) return 0;
  size_t o = 0;
  for (size_t i = 0; i < len; i += 3) {
    const uint32_t b0 = in[i];
    const uint32_t b1 = (i + 1 < len) ? in[i + 1] : 0;
    const uint32_t b2 = (i + 2 < len) ? in[i + 2] : 0;
    const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
    out[o++] = b64Char((v >> 18) & 63);
    out[o++] = b64Char((v >> 12) & 63);
    out[o++] = (i + 1 < len) ? b64Char((v >> 6) & 63) : '=';
    out[o++] = (i + 2 < len) ? b64Char(v & 63) : '=';
  }
  out[o] = 0;
  return o;
}

bool wsAcceptFor(const char* clientKeyB64, char* out, size_t outCap) {
  if (outCap < 29) return false;
  Sha1 sha;
  sha.update(reinterpret_cast<const uint8_t*>(clientKeyB64), strlen(clientKeyB64));
#if defined(ARDUINO_ARCH_ESP8266)
  uint8_t guid[sizeof(kGuid) - 1];
  memcpy_P(guid, kGuid, sizeof(guid));
  sha.update(guid, sizeof(guid));
#else
  sha.update(reinterpret_cast<const uint8_t*>(kGuid), sizeof(kGuid) - 1);
#endif
  uint8_t digest[20];
  sha.finish(digest);
  return base64Encode(digest, sizeof(digest), out, outCap) == 28;
}

WsUpgradeResponse::WsUpgradeResponse(const char* expectedAccept)
    : _expectedAccept(expectedAccept) {}

WsUpgradeResponse::Result WsUpgradeResponse::feedLine(const char* line, size_t rawLen) {
  if (_doneResult != Result::NeedMore) return _doneResult;
  if (!line) return latch(Result::Malformed);
  if (rawLen > kMaxBytes - _bytes || _lines >= kMaxLines) {
    _bytes = kMaxBytes;
    return latch(Result::TooLong);
  }
  _bytes += rawLen;
  _lines++;

  if (!_gotStatusLine) {
    if (FRY_STRNCMP(line, "HTTP/1.1 ", 9) != 0) return latch(Result::Malformed);
    const char* p = line + 9;
    if (p[0] < '0' || p[0] > '5' || p[1] < '0' || p[1] > '9' || p[2] < '0' || p[2] > '9' ||
        (p[3] != '\0' && p[3] != ' ')) {
      return latch(Result::Malformed);
    }
    _status = (p[0] - '0') * 100 + (p[1] - '0') * 10 + (p[2] - '0');
    _gotStatusLine = true;
    return Result::NeedMore;
  }
  if (line[0] == 0) {  // end of headers
    if (_status != 101) return latch(Result::Refused);
    return latch((_acceptOk && _upgradeOk && _connectionOk && _protoOk) ? Result::Ok
                                                                        : Result::Malformed);
  }
  if (FRY_STRNCASECMP(line, "Sec-WebSocket-Accept:", 21) == 0) {
    if (_seenAccept) return latch(Result::Malformed);
    _seenAccept = true;
    const char* v = line + 21;
    while (isOws(*v)) v++;
    const char* end = v + strlen(v);
    while (end > v && isOws(end[-1])) end--;
    const size_t vLen = static_cast<size_t>(end - v);
    _acceptOk = _expectedAccept && strlen(_expectedAccept) == vLen &&
                memcmp(v, _expectedAccept, vLen) == 0;
  } else if (FRY_STRNCASECMP(line, "Upgrade:", 8) == 0) {
    if (FRY_HAS_TOKEN(line + 8, "websocket")) _upgradeOk = true;
  } else if (FRY_STRNCASECMP(line, "Connection:", 11) == 0) {
    if (FRY_HAS_TOKEN(line + 11, "upgrade")) _connectionOk = true;
  } else if (FRY_STRNCASECMP(line, "Sec-WebSocket-Protocol:", 23) == 0) {
    if (_seenProto) return latch(Result::Malformed);
    _seenProto = true;
    _protoOk = FRY_EQ_TRIMMED(line + 23, "fry-relay.1");
  }
  return Result::NeedMore;
}

WsUpgradeResponse::Result WsUpgradeResponse::feedBytes(const uint8_t* data, size_t len) {
  if (_doneResult != Result::NeedMore) return _doneResult;
  if (!data || len == 0) return Result::NeedMore;
  auto pushChar = [&](char ch) {
    if (_lineLen < kLineBufCap - 1) {
      _lineBuf[_lineLen++] = ch;
    } else {
      _lineOverflow = true;
    }
  };
  for (size_t i = 0; i < len; i++) {
    if (data[i] == 0x00) return latch(Result::Malformed);
    if (_lineRaw >= kMaxBytes - _bytes) {
      _bytes = kMaxBytes;
      _lineRaw = 0;
      return latch(Result::TooLong);
    }
    const char c = static_cast<char>(data[i]);
    _lineRaw++;
    if (c == '\r') {
      if (_pendingCr) pushChar('\r');
      _pendingCr = true;
      continue;
    }
    if (c == '\n') {
      _pendingCr = false;
      _lineBuf[_lineLen] = 0;
      const size_t raw = _lineRaw;
      const bool overflowed = _lineOverflow;
      _lineLen = 0;
      _lineRaw = 0;
      _lineOverflow = false;
      if (overflowed) {
        if (!_gotStatusLine) return latch(Result::Malformed);
        // Oversized security-critical headers must fail closed immediately so a second header
        // cannot bypass duplicate-header rejection.
        if (FRY_STRNCASECMP(_lineBuf, "Sec-WebSocket-Accept:", 21) == 0 ||
            FRY_STRNCASECMP(_lineBuf, "Sec-WebSocket-Protocol:", 23) == 0) {
          return latch(Result::Malformed);
        }
        // Account bytes and line count for benign long CDN headers (e.g. CSP) without feeding
        // truncated text into header matching.
        const char skipped[2] = {'x', '\0'};
        Result r = feedLine(skipped, raw);
        if (r != Result::NeedMore) return r;
      } else {
        Result r = feedLine(_lineBuf, raw);
        if (r != Result::NeedMore) return r;
      }
      continue;
    }
    if (_pendingCr) {
      _pendingCr = false;
      pushChar('\r');
    }
    pushChar(c);
  }
  return Result::NeedMore;
}

}  // namespace fry
