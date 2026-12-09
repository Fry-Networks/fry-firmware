# docs/flash/fw/

Firmware files that the browser flasher (`../index.html`) installs, served from the page's own origin: GitHub's release-asset
host does not send `Access-Control-Allow-Origin`, so a browser can never fetch `github.com/.../releases/...` directly (verified:
`TypeError: Failed to fetch` from a real cross-origin `fetch()`, confirmed independently from two different test origins).
Serving the files from the flasher page's own origin sidesteps CORS instead of trying to work around it.

This directory is not empty in source control. The release process commits its contents (`docs/RELEASE-RUNBOOK.md`
section 5: `tools/make_manifest.py --release-base fw`, then the `tools/check_flasher_assets.py` gate):

- `manifest.json`: the release manifest, same shape as `ota/manifest.json` (see `tools/make_manifest.py`): `firmware_version`,
  `channel` and, for each chip the release built (esp32, esp32c3, esp32s3, and esp8266 once the release includes it), a `url` + `sha256`
  (and a `factory.url` + `factory.sha256` where the chip has a factory image), all relative to `docs/flash/` (they start with `fw/`, so
  they name files in this directory). The page itself does not read it: it loads `../manifest.json` (and `../manifest-hold.json`,
  `../manifest-fry.json`), whose parts point at the files below.
- `firmware-<env>.bin`, `bootloader-<env>.bin`, `partitions-<env>.bin`, `boot_app0-<env>.bin`: the parts those ESP Web Tools
  manifests write for esp32, esp32c3 and esp32s3, `firmware-esp8266.bin` (the whole ESP8266 image, offset 0), and `firmware-<env>-factory.bin`, the merged factory image per env that
  `manifest.json` here lists (`make_manifest.py` checks the parts against it).
- `hold/`: the previous release kept as the way back. `../manifest-hold.json` (the dedicated ESP8266 0.3.3 button) points at
  `hold/firmware-esp8266.bin`; `../manifest.json` and `../manifest-fry.json` do not.

Not referenced by any manifest today: the `hold/*-esp32s3.bin` files (older ESP32-S3 files).

Do not edit these files by hand: the ones a manifest lists are generated and hashed (`sha256` in the manifests), and the gate fails
when a byte of one of those differs. No manifest hashes the files listed above as not referenced; the only gate that reads anything there is
`tools/check_flasher_assets.py`, which hashes `fw/hold/firmware-*` to refuse a copy of them under a release name. For local testing serve `docs/` over a local HTTP server (not `file://`: `crypto.subtle` needs a secure context and Web
Serial needs a real origin).
