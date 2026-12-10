#pragma once

#include <stddef.h>

namespace fry {

// Pure template helper mirroring fry_config::getWifi() so native tests can verify
// Preferences::getString() buffer-guard behavior against a strict mock store.
template <typename StoreT>
inline bool readWifiCreds(StoreT& p, char* ssid, size_t ssidLen, char* pass, size_t passLen) {
  const bool has = p.isKey("ssid");
  if (ssid && ssidLen > 0) p.getString("ssid", ssid, ssidLen);
  if (pass && passLen > 0) p.getString("pass", pass, passLen);
  return has;
}

}  // namespace fry
