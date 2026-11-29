#pragma once
// src/core/hardwareapi_client.cpp sends esp_reset_reason() as the heartbeat reset_reason (PROTOCOL.md 11.10). The numbering is the
// ESP32 one (1 power-on, 3 software, 5/6/7 watchdog, 9 brown-out); `os` says which chip's table applies.
//
// droscy/esp_wireguard's wireguard-platform.c (plain C) includes <esp_system.h> for esp_fill_random() on every non-ESP8266,
// non-LibreTiny target, so the header must also be valid C: the C++ half is guarded, and esp_fill_random() is a C declaration
// answered by the board HAL's hardware RNG (src/boards/vpn_wireguard_boards.cpp).
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
void esp_fill_random(void* buf, size_t len);
#ifdef __cplusplus
}

#include "board_presets.h"
#include "fry_board_hal.h"

typedef int esp_reset_reason_t;

inline esp_reset_reason_t esp_reset_reason() { return fry::boards::resetReasonCode(fry::board::resetReason()); }
#endif
