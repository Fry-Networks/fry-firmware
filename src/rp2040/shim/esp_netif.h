#pragma once
// wireguardif.c (droscy/esp_wireguard) finds its underlying interface through esp_netif: it tries the keys "WIFI_STA_DEF", "ETH_DEF" and
// "PPP_DEF", asks esp-netif for the lwIP name behind the handle and netif_find()s it. There is no esp-netif on arduino-pico; the Pico
// boards have exactly one uplink, the station interface lwIP already made the default (the same netif the library's own ESP8266 and
// LibreTiny branches use). So "WIFI_STA_DEF" resolves to netif_default and its lwIP name ("st0"-style: two letters + number); the other
// keys resolve to nothing.
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "lwip/netif.h"

typedef void* esp_netif_t;

static inline esp_netif_t esp_netif_get_handle_from_ifkey(const char* key) {
  return (key && strcmp(key, "WIFI_STA_DEF") == 0 && netif_default) ? (esp_netif_t)netif_default : (esp_netif_t)0;
}

static inline esp_err_t esp_netif_get_netif_impl_name(esp_netif_t h, char* name) {
  const struct netif* n = (const struct netif*)h;
  if (!n || !name) return ESP_ERR_INVALID_ARG;
  snprintf(name, 8, "%c%c%u", n->name[0], n->name[1], (unsigned)n->num);
  return ESP_OK;
}
