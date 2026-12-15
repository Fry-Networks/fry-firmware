#pragma once
// Pure C++ OTA image download stream drain & bounded HTTP Range (206) resume validator.
// Zero heap allocations, zero Arduino includes, zero .rodata string tables (ESP8266 RAM-safe).
//
// Solves ESP8266 BearSSL incomplete downloads (e.g. 451136/538272 on GITHUB_COM/GITHUB_ASSETS):
//  1. Samples connected() BEFORE available() (matching ota_manifest_read.h) and reads via block
//     read(buf, want) instead of byte-by-byte readBytes(), so queued BearSSL RX bytes are drained
//     even after TCP FIN flips connected() to false.
//  2. Validates RFC 7233 HTTP 206 Partial Content + Content-Range + Content-Length + ETag
//     continuity fail-closed before resuming into the running SHA-256 and HeldTailWriter.
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace fry {

constexpr uint8_t kOtaMaxRangeResumes = 3;

#define FRY_OTA_RESUME_FLOOR_API 1

// UpdaterClass allocates its 4096 B sector buffer (+ 8 B allocator header = 4104 B) once during
// Update.begin() and keeps it resident across Range 206 resume legs (never re-allocated on resume).
constexpr uint32_t kOtaUpdaterBufferBytes = 4096u + 8u;

// Resume-leg download gate in pre-constructor units: subtracts the already-resident Updater
// buffer (4104 B) from the initial download gate (saturating at 0), preserving the full BearSSL
// session need, 1024 B download buffer, 4096 B safety margin, and BearSSL thunk/clients allowance.
inline uint32_t otaResumeGateBytes(uint32_t initialDownloadGateBytes) {
  return initialDownloadGateBytes > kOtaUpdaterBufferBytes
             ? initialDownloadGateBytes - kOtaUpdaterBufferBytes
             : 0u;
}

enum class DownloadStreamResult : uint8_t {
  Ok = 0,
  Closed,
  Stalled,
  WriteError,
  ReadError,
};

// Formats "bytes=<offset>-" into `out` without static string literals (0 B .rodata on ESP8266).
inline bool formatRangeHeader(size_t offset, char* out, size_t cap) {
  if (!out || cap < 9) return false;
  char digits[24];
  size_t nd = 0;
  size_t v = offset;
  do {
    digits[nd++] = static_cast<char>('0' + (v % 10u));
    v /= 10u;
  } while (v > 0 && nd < sizeof(digits));
  // "bytes=" (6) + digits (nd) + "-" (1) + NUL (1)
  if (6u + nd + 2u > cap) return false;
  out[0] = 'b';
  out[1] = 'y';
  out[2] = 't';
  out[3] = 'e';
  out[4] = 's';
  out[5] = '=';
  size_t pos = 6u;
  while (nd > 0) out[pos++] = digits[--nd];
  out[pos++] = '-';
  out[pos] = '\0';
  return true;
}

inline bool parseUnsignedDec(const char*& p, size_t& out) {
  if (!p || *p < '0' || *p > '9') return false;
  size_t val = 0;
  while (*p >= '0' && *p <= '9') {
    const size_t d = static_cast<size_t>(*p - '0');
    if (val > (static_cast<size_t>(-1) - d) / 10u) return false;
    val = val * 10u + d;
    ++p;
  }
  out = val;
  return true;
}

// Parses RFC 7233 "bytes <start>-<end>/<total>" (case-insensitive "bytes "). Fail-closed on
// wildcards ("bytes */total"), overflow, reversed ranges, or trailing garbage.
inline bool parseContentRange(const char* header, size_t& startOut, size_t& endOut, size_t& totalOut) {
  if (!header) return false;
  const char* p = header;
  while (*p == ' ' || *p == '\t') ++p;
  const char want[5] = {'b', 'y', 't', 'e', 's'};
  for (size_t i = 0; i < 5; ++i) {
    char c = p[i];
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    if (c != want[i]) return false;
  }
  p += 5;
  if (*p != ' ') return false;
  while (*p == ' ') ++p;

  size_t s = 0, e = 0, t = 0;
  if (!parseUnsignedDec(p, s)) return false;
  if (*p != '-') return false;
  ++p;
  if (!parseUnsignedDec(p, e)) return false;
  if (*p != '/') return false;
  ++p;
  if (!parseUnsignedDec(p, t)) return false;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
  if (*p != '\0') return false;
  if (t == 0 || s > e || e >= t) return false;

  startOut = s;
  endOut = e;
  totalOut = t;
  return true;
}

// Fail-closed continuity validator for a resumed HTTP Range download leg.
inline bool validateResumeResponse(int httpCode, const char* contentRange, int contentLength,
                                   const char* expectEtag, const char* gotEtag,
                                   size_t expectOffset, size_t expectTotal) {
  if (httpCode != 206) return false;
  if (expectTotal == 0 || expectOffset == 0 || expectOffset >= expectTotal) return false;

  size_t start = 0, end = 0, total = 0;
  if (!parseContentRange(contentRange, start, end, total)) return false;
  if (start != expectOffset || total != expectTotal || end != expectTotal - 1u) return false;

  const size_t expectRemaining = expectTotal - expectOffset;
  if (contentLength <= 0 || static_cast<size_t>(contentLength) != expectRemaining) return false;

  if (expectEtag && expectEtag[0] != '\0') {
    if (!gotEtag || gotEtag[0] == '\0') return false;
    if (strcmp(expectEtag, gotEtag) != 0) return false;
  }
  return true;
}

// Streams bytes from `done` up to `totalLen`, sampling connected() BEFORE available() so BearSSL's
// buffered RX bytes are fully drained even after a peer TCP FIN.
//   Conn: bool connected(); int available(); int read(uint8_t*, size_t); uint32_t nowMs(); void idle();
//   Sink: bool write(uint8_t*, size_t)
template <class Conn, class Sink>
inline DownloadStreamResult readDownloadChunkLoop(Conn& conn, Sink& sink, uint8_t* buf, size_t bufCap,
                                                  size_t totalLen, size_t& done, uint32_t stallMs) {
  if (!buf || bufCap == 0) return DownloadStreamResult::ReadError;
  uint32_t lastData = conn.nowMs();
  while (done < totalLen) {
    const bool open = conn.connected();  // first: TCP FIN follows data, never drop queued BearSSL RX
    const int avail = conn.available();
    if (avail > 0) {
      size_t want = static_cast<size_t>(avail);
      if (want > bufCap) want = bufCap;
      const size_t rem = totalLen - done;
      if (want > rem) want = rem;
      const int r = conn.read(buf, want);
      if (r < 0) return DownloadStreamResult::ReadError;
      if (r > 0) {
        if (!sink.write(buf, static_cast<size_t>(r))) return DownloadStreamResult::WriteError;
        done += static_cast<size_t>(r);
        lastData = conn.nowMs();
        continue;
      }
    } else if (!open) {
      // One final drain check in case a record completed decrypting right as FIN landed.
      if (conn.available() > 0) continue;
      return DownloadStreamResult::Closed;
    }
    if (static_cast<uint32_t>(conn.nowMs() - lastData) >= stallMs) {
      return DownloadStreamResult::Stalled;
    }
    conn.idle();
  }
  return DownloadStreamResult::Ok;
}

}  // namespace fry
