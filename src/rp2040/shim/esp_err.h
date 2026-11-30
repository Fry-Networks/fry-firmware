#pragma once
// esp_err_t for droscy/esp_wireguard on the Pico boards. The library's esp_wireguard_err.h takes its own typedef for ESP8266 and
// LibreTiny and includes <esp_err.h> for everything else; arduino-pico has no ESP-IDF, so this header provides the same typedef
// and the same ESP_OK / ESP_FAIL / ESP_ERR_* values the library's own ESP8266 branch defines (esp_wireguard_err.h).
#ifdef __cplusplus
extern "C" {
#endif

typedef int esp_err_t;

#define ESP_OK 0
#define ESP_FAIL -1

#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_ERR_TIMEOUT 0x107
#define ESP_ERR_INVALID_RESPONSE 0x108
#define ESP_ERR_INVALID_CRC 0x109
#define ESP_ERR_INVALID_VERSION 0x10A
#define ESP_ERR_INVALID_MAC 0x10B
#define ESP_ERR_NOT_FINISHED 0x10C

#define ESP_ERR_HW_CRYPTO_BASE 0xc000

// Only used inside ESP_LOGx arguments, which compile away here; a real name would cost flash for nothing.
static inline const char* esp_err_to_name(esp_err_t e) {
  (void)e;
  return "esp_err";
}

#ifdef __cplusplus
}
#endif
