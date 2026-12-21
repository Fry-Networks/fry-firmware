#pragma once
// Pure C++ parser and WebSocket upgrade path formatter for the ESP8266 relay link's api_base URL.
// Zero <Arduino.h>, zero static DRAM buffers, zero silent truncation.
#include <cstddef>
#include <cstdint>

#ifndef FRY_RELAY_PATH
#define FRY_RELAY_PATH "/relay/v1/ws/"
#endif

namespace fry {

// Parses an https:// or wss:// api_base URL into host, port (default 443), and normalized
// basePath (query/fragment stripped, trailing slashes stripped; root path becomes "").
//
// Rejects empty/null inputs, unsupported or missing schemes, userinfo ('@'), invalid hosts or
// ports, whitespace/control chars, and any output buffer that cannot fit the full NUL-terminated
// result. On failure, clears non-null outputs (when cap > 0) and sets portOut = 0.
bool parseRelayApiBase(const char* apiBase,
                       char* hostOut, size_t hostOutCap,
                       uint16_t& portOut,
                       char* basePathOut, size_t basePathOutCap);

// Formats "<normalized_base_path><FRY_RELAY_PATH><miner_key>" into pathOut.
//
// `basePath` may be null or "" (root), or a path starting with '/' (any trailing '/' stripped so
// no double slash is emitted before FRY_RELAY_PATH). `minerKey` must be non-null, non-empty, and
// contain no path delimiters or control/whitespace characters. Never truncates silently: returns
// false and writes "" if pathOutCap is too small.
bool formatRelayWsPath(const char* basePath, const char* minerKey,
                       char* pathOut, size_t pathOutCap);

// Convenience helper: parses apiBase and formats the complete WebSocket upgrade path.
bool buildRelayEndpoint(const char* apiBase, const char* minerKey,
                        char* hostOut, size_t hostOutCap,
                        uint16_t& portOut,
                        char* wsPathOut, size_t wsPathOutCap);

}  // namespace fry
