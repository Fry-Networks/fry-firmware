#include "relay_url.h"

#include <cstring>
#if defined(ARDUINO_ARCH_ESP8266)
#include <pgmspace.h>
#endif

namespace fry {

namespace {

inline char asciiLower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool isHostChar(char c) {
  const char lc = asciiLower(c);
  return (lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9') || lc == '-' || lc == '.';
}

bool isValidHost(const char* host, size_t len) {
  if (len == 0 || host[0] == '.' || host[len - 1] == '.') return false;
  for (size_t i = 0; i < len; i++) {
    if (!isHostChar(host[i])) return false;
    if (host[i] == '.' && i > 0 && host[i - 1] == '.') return false;
  }
  return true;
}

bool isSafePathChar(char c) {
  const unsigned char uc = static_cast<unsigned char>(c);
  return uc > 0x20 && uc < 0x7F && c != '?' && c != '#' && c != '\\';
}

bool isSafeKeyChar(char c) { return isSafePathChar(c) && c != '/'; }

bool isDotSegment(const char* s, size_t len) {
  return (len == 1 && s[0] == '.') || (len == 2 && s[0] == '.' && s[1] == '.');
}

// Validates a basePath after trailing '/' characters have been stripped.
// Rejects leading/internal "//" (empty segments) and "." / ".." traversal segments.
bool validateNormalizedBasePath(const char* path, size_t len) {
  if (len == 0) return true;
  if (path[0] != '/') return false;
  size_t i = 0;
  while (i < len) {
    if (path[i] != '/') return false;
    i++;
    const size_t segStart = i;
    while (i < len && path[i] != '/') {
      if (!isSafePathChar(path[i])) return false;
      i++;
    }
    const size_t segLen = i - segStart;
    if (segLen == 0 || isDotSegment(path + segStart, segLen)) return false;
  }
  return true;
}

// Matches "https://" or "wss://" case-insensitively with zero .rodata string literals.
size_t matchSecureScheme(const char* s) {
  if (asciiLower(s[0]) == 'h' && asciiLower(s[1]) == 't' && asciiLower(s[2]) == 't' &&
      asciiLower(s[3]) == 'p' && asciiLower(s[4]) == 's' && s[5] == ':' && s[6] == '/' &&
      s[7] == '/') {
    return 8;
  }
  if (asciiLower(s[0]) == 'w' && asciiLower(s[1]) == 's' && asciiLower(s[2]) == 's' &&
      s[3] == ':' && s[4] == '/' && s[5] == '/') {
    return 6;
  }
  return 0;
}

bool parsePort(const char* p, size_t len, uint16_t& out) {
  if (len == 0 || len > 5) return false;
  uint32_t acc = 0;
  for (size_t i = 0; i < len; i++) {
    if (p[i] < '0' || p[i] > '9') return false;
    acc = acc * 10u + static_cast<uint32_t>(p[i] - '0');
    if (acc > 65535u) return false;
  }
  if (acc == 0u) return false;
  out = static_cast<uint16_t>(acc);
  return true;
}

// Formats "<basePath[0..baseLen)><FRY_RELAY_PATH><minerKey>" into pathOut.
// Safe when basePath == pathOut (in-place suffix append).
bool formatWsPathImpl(const char* basePath, size_t baseLen, const char* minerKey,
                      char* pathOut, size_t pathOutCap) {
  if (!pathOut || pathOutCap == 0) return false;
  if (!minerKey || !*minerKey) {
    pathOut[0] = '\0';
    return false;
  }

  size_t keyLen = 0;
  while (minerKey[keyLen]) {
    if (!isSafeKeyChar(minerKey[keyLen])) {
      pathOut[0] = '\0';
      return false;
    }
    keyLen++;
  }
  if (keyLen == 0 || isDotSegment(minerKey, keyLen)) {
    pathOut[0] = '\0';
    return false;
  }

#if defined(ARDUINO_ARCH_ESP8266)
  static const char kSuffixPgm[] PROGMEM = FRY_RELAY_PATH;
  const size_t suffixLen = strlen_P(kSuffixPgm);
#else
  static const char kSuffix[] = FRY_RELAY_PATH;
  const size_t suffixLen = std::strlen(kSuffix);
#endif

  // Overflow-safe exact capacity guard (+1 for NUL terminator).
  if (baseLen >= pathOutCap || suffixLen >= pathOutCap - baseLen ||
      keyLen >= pathOutCap - baseLen - suffixLen) {
    pathOut[0] = '\0';
    return false;
  }

  if (baseLen > 0 && pathOut != basePath) {
    std::memcpy(pathOut, basePath, baseLen);
  }
#if defined(ARDUINO_ARCH_ESP8266)
  memcpy_P(pathOut + baseLen, kSuffixPgm, suffixLen);
#else
  std::memcpy(pathOut + baseLen, kSuffix, suffixLen);
#endif
  std::memcpy(pathOut + baseLen + suffixLen, minerKey, keyLen);
  pathOut[baseLen + suffixLen + keyLen] = '\0';
  return true;
}

}  // namespace

bool parseRelayApiBase(const char* apiBase,
                       char* hostOut, size_t hostOutCap,
                       uint16_t& portOut,
                       char* basePathOut, size_t basePathOutCap) {
  portOut = 0;
  if (hostOut && hostOutCap > 0) hostOut[0] = '\0';
  if (basePathOut && basePathOutCap > 0) basePathOut[0] = '\0';

  if (!apiBase || !hostOut || hostOutCap == 0 || !basePathOut || basePathOutCap == 0) {
    return false;
  }

  const size_t schemeLen = matchSecureScheme(apiBase);
  if (schemeLen == 0) return false;

  const char* authStart = apiBase + schemeLen;
  const char* authEnd = authStart;
  while (*authEnd && *authEnd != '/' && *authEnd != '?' && *authEnd != '#') {
    if (*authEnd == '@') return false;
    authEnd++;
  }

  const size_t authLen = static_cast<size_t>(authEnd - authStart);
  if (authLen == 0) return false;

  const char* colon = nullptr;
  for (const char* q = authStart; q < authEnd; q++) {
    if (*q == ':') {
      if (colon) return false;
      colon = q;
    }
  }

  const size_t hostLen = colon ? static_cast<size_t>(colon - authStart) : authLen;
  if (!isValidHost(authStart, hostLen)) return false;

  uint16_t port = 443;
  if (colon) {
    const char* portStart = colon + 1;
    const size_t portLen = static_cast<size_t>(authEnd - portStart);
    if (!parsePort(portStart, portLen, port)) return false;
  }

  const char* pathStart = authEnd;
  const char* tail = authEnd;
  size_t pathLen = 0;
  if (*authEnd == '/') {
    const char* pathEnd = authEnd;
    while (*pathEnd && *pathEnd != '?' && *pathEnd != '#') {
      if (!isSafePathChar(*pathEnd)) return false;
      pathEnd++;
    }
    tail = pathEnd;
    pathLen = static_cast<size_t>(pathEnd - pathStart);
    while (pathLen > 0 && pathStart[pathLen - 1] == '/') {
      pathLen--;
    }
    if (!validateNormalizedBasePath(pathStart, pathLen)) return false;
  }

  // Reject control chars, spaces, and non-ASCII bytes in discarded ?query/#fragment tail.
  for (const char* t = tail; *t; t++) {
    const unsigned char uc = static_cast<unsigned char>(*t);
    if (uc <= 0x20 || uc >= 0x7F) return false;
  }

  // Strict buffer overflow guard before mutating any output.
  if (hostLen >= hostOutCap || pathLen >= basePathOutCap) {
    return false;
  }

  std::memcpy(hostOut, authStart, hostLen);
  hostOut[hostLen] = '\0';
  if (pathLen > 0) {
    std::memcpy(basePathOut, pathStart, pathLen);
  }
  basePathOut[pathLen] = '\0';
  portOut = port;
  return true;
}

bool formatRelayWsPath(const char* basePath, const char* minerKey,
                       char* pathOut, size_t pathOutCap) {
  if (!pathOut || pathOutCap == 0) return false;

  // Do not clear pathOut[0] before reading basePath: basePath == pathOut aliasing is supported.
  size_t baseLen = 0;
  if (basePath && *basePath) {
    if (basePath[0] != '/') {
      pathOut[0] = '\0';
      return false;
    }
    while (basePath[baseLen]) {
      if (!isSafePathChar(basePath[baseLen])) {
        pathOut[0] = '\0';
        return false;
      }
      baseLen++;
    }
    while (baseLen > 0 && basePath[baseLen - 1] == '/') {
      baseLen--;
    }
    if (!validateNormalizedBasePath(basePath, baseLen)) {
      pathOut[0] = '\0';
      return false;
    }
  }

  return formatWsPathImpl(basePath, baseLen, minerKey, pathOut, pathOutCap);
}

bool buildRelayEndpoint(const char* apiBase, const char* minerKey,
                        char* hostOut, size_t hostOutCap,
                        uint16_t& portOut,
                        char* wsPathOut, size_t wsPathOutCap) {
  if (!wsPathOut || wsPathOutCap == 0) {
    portOut = 0;
    if (hostOut && hostOutCap > 0) hostOut[0] = '\0';
    return false;
  }
  if (!parseRelayApiBase(apiBase, hostOut, hostOutCap, portOut, wsPathOut, wsPathOutCap)) {
    return false;
  }
  const size_t baseLen = std::strlen(wsPathOut);
  if (!formatWsPathImpl(wsPathOut, baseLen, minerKey, wsPathOut, wsPathOutCap)) {
    portOut = 0;
    if (hostOut && hostOutCap > 0) hostOut[0] = '\0';
    return false;
  }
  return true;
}

}  // namespace fry
