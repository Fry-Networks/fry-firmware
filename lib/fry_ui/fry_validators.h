// Pure C++ validators & disclosure copy shared by TouchUI v2 and native tests. Zero heap.
#ifndef FRY_UI_VALIDATORS_H
#define FRY_UI_VALIDATORS_H

#include <stddef.h>
#include <stdint.h>

namespace fry {
namespace ui {

// Exact Olostep owner disclosure copy (identical to Fry Miner Touchscreen.html and src/core/olostep_consent.h).
extern const char kOlostepDisclosure[];

struct MinerKeyParseResult {
  char body[33];
  char full[37];
  uint8_t bodyLen;
  bool valid;
  bool legacy;
  bool empty;
};

// Strips UTF-8 zero-width characters (U+200B, U+200C, U+200D, U+2060, U+FEFF) and trims ASCII whitespace.
// Never changes letter case.
size_t stripZeroWidthAndTrim(const char* raw, char* out, size_t cap);

// Exact 32 ASCII alphanumeric characters [A-Za-z0-9], case preserved.
bool isValidMinerKeyBody(const char* body);

// Parses raw pasted/typed miner key input:
// - Accepts exact FEM-[A-Za-z0-9]{32} (valid=true, legacy=false)
// - Detects legacy IOT- prefix (valid=false, legacy=true, body extracted up to 32 chars)
// - Preserves exact letter case (never uppercases body).
MinerKeyParseResult parseMinerKey(const char* raw);

// Masks miner key as first 6 chars + "..." (e.g. "FEM-01...").
void maskMinerKey(const char* key, char* out, size_t cap);

// Wi-Fi SSID: 1..32 UTF-8 bytes.
bool validateWifiSsid(const char* ssid);

// Wi-Fi password: open network allows empty (""); secured WPA2 requires 8..63 UTF-8 bytes
// (or a 64-character hex raw PMK matching Fry Miner Touchscreen.html).
bool validateWifiPassword(const char* pass, bool openNetwork);

}  // namespace ui
}  // namespace fry

#endif  // FRY_UI_VALIDATORS_H
