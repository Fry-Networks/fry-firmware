#pragma once
// Boards-port only (Pico / BK7231N): the one-shot "[wg] impl=.. state=.." boot status line (lib/fry_core/wg_status.h). Printed by the real VPN module from persisted
// config only; it does not start the tunnel and does not touch the radio. setup() calls it after the banner, before "[boot] ready".
namespace fry_vpn {
void printStatus();
}
