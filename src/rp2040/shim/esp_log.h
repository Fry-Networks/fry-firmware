#pragma once
// ESP_LOGx for droscy/esp_wireguard on the Pico boards. Errors and warnings reach the serial log through fry_wg_log() (defined in
// src/boards/vpn_wireguard_boards.cpp, one line each, no secrets: the library only logs counts, error codes and peer indices);
// info, debug and verbose are compiled out, which also keeps their format strings out of flash.
#ifdef __cplusplus
extern "C" {
#endif
void fry_wg_log(char level, const char* tag, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
#ifdef __cplusplus
}
#endif

#define ESP_LOGE(tag, ...) fry_wg_log('E', tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) fry_wg_log('W', tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) ((void)0)
#define ESP_LOGD(tag, ...) ((void)0)
#define ESP_LOGV(tag, ...) ((void)0)
