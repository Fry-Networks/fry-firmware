# Board photo sources

Self-hosted board photos in this folder that are not Wikimedia Commons images (those are credited in the page footer).
The two AliExpress listing photos were approved by the operator for use on the web flasher on 2026-11-30; the CYD photo is a first-party Fry Networks Store product photo added on 2026-12-10.

The ESP32-S3 card uses the visually verified, watermark-free Wikimedia Commons photograph `esp32-s3.webp` (`800x800`, sha256 `c7b5be7bda98b573b3caab7e1b5071f2bf3633028f38e4b19cd85dfae8be3dc6`, `https://commons.wikimedia.org/wiki/File:ESP32-S3_on_paper.jpg` by VectorVoyager, CC BY-SA 4.0, credited in the page footer); the retired watermarked seller photo stays removed. Only the BK7231N card uses an original Fry Networks illustration (`bk7231n.svg`).

| board | file | sha256 | size | listing URL | source raw sha256 | provenance | approved | modifications |
|---|---|---|---|---|---|---|---|---|
| ESP32 WROOM | esp32-wroom.webp | e9d587c69af844df70a683b1c74e2d0964d029d646209a083ae9cdab494f3dfa | 640x480 | https://www.aliexpress.us/item/3256812711803514.html | 564c67628eaf44de178e1430f47bd4e06a2b86085abf80f00cd680daf87d9d40 | Operator-approved product listing photo (self-hosted) | 2026-11-30 | resized/re-encoded, rotated 90 degrees, centred on white |
| ESP32-C3 Super Mini | esp32c3-super-mini.webp | fc83cada4c9b397b5c0c99391f460a5931862853a8c925a703a40d1d4c24bd3c | 640x480 | https://www.aliexpress.us/item/3256812467694977.html | eecb9722fda6534d0c41103df914fe07a0c3c3c985bc312a2a3f0b493aded4fc | Operator-approved product listing photo (self-hosted) | 2026-11-30 | resized/re-encoded, centred on white |
| CYD (Fry Edge Miner) | cyd.webp | 2ad462f07c318aec30d971fd4ba1d2c311ed61100f7eb850c406a5a3758ac487 | 800x749 | https://frynetworks.com/ | n/a (first-party Fry Networks Store asset) | Fry Networks Store product photo (self-hosted) | 2026-12-10 | resized/re-encoded to WebP |

Re-encoding: AliExpress listing photos contain-fit into a 640x480 white canvas, Lanczos resampling, WebP quality 90, method 6; CYD store photo and Wikimedia ESP32-S3 photo resized/re-encoded as self-hosted WebP (`<= 150 KB`).
