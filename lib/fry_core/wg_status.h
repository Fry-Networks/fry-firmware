#pragma once
// Boot status line of the WireGuard endpoint on the Pico / BK7231N boards (D5c): "[wg] impl=<lib> state=<state> (...)". fry_vpn::init() only runs once station
// WiFi is up, so a board that never gets there (unprovisioned bench board) showed no [wg] evidence. The state is derived from persisted config only: the line
// never starts the tunnel and never touches the radio. Pinned by test/test_boards_wg_status.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace fry {

// What the WG module is waiting for, in provisioning order: station WiFi -> device registration (token) -> WG peer provisioning -> bring-up.
inline const char* wgBootState(bool hasWifi, bool hasDeviceToken, bool hasVpnConfig, bool initialized, bool up) {
  if (initialized) return up ? "up" : "handshake_pending";
  if (!hasWifi) return "awaiting_wifi";
  if (!hasDeviceToken) return "awaiting_registration";
  if (!hasVpnConfig) return "awaiting_peer_provision";
  return "config_present_awaiting_tick";
}

inline void wgStatusLine(char* out, size_t cap, const char* impl, const char* state) {
  if (!out || cap == 0) return;
  const bool awaiting = strncmp(state, "awaiting_", 9) == 0;
  snprintf(out, cap, "[wg] impl=%s state=%s (%s)", impl, state, awaiting ? "awaiting registration" : "registered");
}

}  // namespace fry
