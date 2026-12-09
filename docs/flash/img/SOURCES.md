# Board photo sources

Self-hosted board photos in this folder that are not Wikimedia Commons images (those are credited in the page footer).
Both were approved by the operator for use on the web flasher on 2026-11-30.

The ESP32-S3 card does not use a listing photo: it uses the original Fry Networks illustration `esp32-s3.svg` (like the BK7231N and CYD cards).
The seller photo that used to be there carried the seller's watermark and was removed.

| board | file | sha256 | size | listing URL | source raw sha256 | provenance | approved | modifications |
|---|---|---|---|---|---|---|---|---|
| ESP32 WROOM | esp32-wroom.webp | e9d587c69af844df70a683b1c74e2d0964d029d646209a083ae9cdab494f3dfa | 640x480 | https://www.aliexpress.us/item/3256812711803514.html | 564c67628eaf44de178e1430f47bd4e06a2b86085abf80f00cd680daf87d9d40 | Operator-approved product listing photo (self-hosted) | 2026-11-30 | resized/re-encoded, rotated 90 degrees, centred on white |
| ESP32-C3 Super Mini | esp32c3-super-mini.webp | fc83cada4c9b397b5c0c99391f460a5931862853a8c925a703a40d1d4c24bd3c | 640x480 | https://www.aliexpress.us/item/3256812467694977.html | eecb9722fda6534d0c41103df914fe07a0c3c3c985bc312a2a3f0b493aded4fc | Operator-approved product listing photo (self-hosted) | 2026-11-30 | resized/re-encoded, centred on white |

Re-encoding: contain-fit into a 640x480 white canvas, Lanczos resampling, WebP quality 90, method 6.
