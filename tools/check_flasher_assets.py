#!/usr/bin/env python3
"""Fails if the published web flasher would serve a different firmware than the release.

The GitHub Pages flasher (docs/flash) serves firmware SAME-ORIGIN from docs/flash/fw, because
GitHub release assets are not fetchable cross-origin. That directory is committed, and nothing in
the release pipeline regenerates it -- so it is entirely possible to tag a release while the
flasher keeps handing users the previous firmware. That happened: v0.2.0 shipped and the flasher
stayed on it while the fix users needed sat unreleased on main.

This check makes that state impossible to ship silently. It verifies that:
  1. the manifest's firmware_version matches the version being released,
  2. every url the manifest names actually exists in docs/flash/fw, and
  3. each file's sha256 matches what the manifest claims.

It then checks the ESP Web Tools manifest the page actually flashes from
(docs/flash/manifest.json), which is a different shape and has more ways to go wrong:
  4. its version matches too,
  5. its "name" is still the exact string the firmware reports over Improv Serial - they are
     compared with === by the flasher, and a drift silently turns every update into a new
     install with an erase prompt,
  6. every parts[].path exists and its sha256 matches,
  7. every offset agrees with the partition table in the partitions part that ships beside it,
     and no part overlaps a data partition other than otadata. That last one is the whole reason
     the web manifest lists parts instead of a merged factory image: NVS sits in a gap that a
     merged image pads with 0xFF, and flashing over it would wipe the miner key.

Held files (docs/flash/fw/hold/) are the release a chip is held back at. Both manifests are
checked for the one mistake that turns a hold into a loop:
  8. a firmware image (a file named firmware*) that is NOT under fw/hold/ must not carry the bytes
     of a firmware image under fw/hold/. (The bootloader, partition table and boot_app0 are
     legitimately identical from one release to the next, so they are not compared.) (Lifting the ESP8266 hold means pointing its parts at the released image; if the manifest is
     updated but the held file is still sitting under the release name, the flasher would write
     the old firmware and the dialog would offer the update again, forever.)

All THREE web manifests are checked, not only manifest.json: manifest-fry.json (the "all boards" button) and
manifest-hold.json (the "Downgrade to 0.3.3" button) are flashed from just as well, and a mistake in either is as bad:
  9. each part is exactly the file the chip needs (fw/<kind>-<chip>.bin), is a relative path inside docs/flash (never a URL,
     "..", or an escape), has the sha256 the manifest claims, and its bytes are for THAT chip (the ESP image header carries the
     chip id; an ESP32-S3 entry that serves ESP32-C3 files fails),
 10. every ESP32-family part sits where the chip's layout says (bootloader 0x1000 on the ESP32 and 0x0 on the C3 / S3, partition
     table at 0x8000, boot_app0 on otadata, the app at the first app partition), fits there, and NOTHING lies inside the NVS window
     0x9000..0xE000 or any other data partition (the miner key and the Wi-Fi credentials live there),
 11. the ESP8266 build is the same in manifest.json and manifest-fry.json, a build served from fw/hold/ is the pinned held 0.3.3
     image and carries its own "version", a build served from fw/firmware-esp8266.bin is THE RELEASE IMAGE (below), manifest-hold.json
     says 0.3.3 and allow_downgrade: true, and no other manifest says allow_downgrade at all,
 12. the catalog (Pico W / Pico 2 W .uf2 files, the BK7231N .rbl) in manifest-fry.json is the file it names, at its offset, with
     the right UF2 family id for the chip (the two Pico images are not interchangeable) or the RBL app header for the BK7231N,
 13. manifest-fry.json's screen_presets are the ones the firmware command accepts, and no other manifest has any.
tools/update_fry_manifest.py writes manifest-fry.json from manifest.json and the files in boards/ at a flasher move.

The released ESP8266 image (review C16-03). Everything a 0xE9 file with the version string could be is refused: the file must be the one the
release published (RELEASE_ESP8266: sha256 from the release's own manifest.json, size from its asset list, set in the move commit by
tools/refresh_esp8266_manifest_sha.py and EMPTY until then, which fails closed), no larger than the sketch area (0xFF000 bytes: a file
that reaches 0x300000 would overwrite the LittleFS with the miner key), an eboot image at 0 and an app image at 0x1000 whose XOR
checksums hold, whose app ends exactly at the end of the file, and whose size word and CRC (tools/elf2bin.py writes them into the first
8 bytes of the irom0 text) are right, and it must carry "fw":"<version>","chip":"ESP8266" once, "Fry Firmware" and IMPROV, never set_wg.

Round 8 (review C16) made the checks look INSIDE the files and at every key the dialog reads. Each failure line carries a tag:
 [json]    a manifest is not JSON the browser's JSON.parse accepts (NaN, Infinity, a BOM, a syntax error),
 [version] the version the flasher may serve is not a plain X.Y.Z (a prerelease is not served as a release),
 [keys]    a manifest, build or part has a key the dialog does not read, or lacks one it does (the key sets are exact),
 [erase]   new_install_prompt_erase is not the JSON boolean true (without it a board that does not answer Improv is ERASED),
 [wait]    new_install_improv_wait_time is not an integer in 1..120 (0 switches Improv, and with it the downgrade guard, off),
 [value]   funding_url is not an http(s) URL, or home_assistant_domain is not a plain domain name,
 [pin]     bootloader / partition table / boot_app0 / the BK7231N RBL / the released ESP8266 image is not the pinned file (sha256 of the
            published asset; the ESP8266 pin also has the size, and an unset pin fails),
 [image]   an ESP image fails its own structure: segment walk, XOR checksum byte, appended SHA-256, no trailing bytes (ESP8266: both
            images, the size word and the CRC, the size ceiling),
 [marker]  an image lacks what the real firmware carries (its version, "Fry Firmware", IMPROV, FRY+DISPLAY) or carries a lab build's
           serial provisioning command,
 [factory] the factory image of the OTA manifest is not the four parts merged at their offsets,
 [ota]     fw/manifest.json has another shape, channel or olostep_kill than the prod release,
 [uf2]     a Pico UF2 is not one contiguous image from 0x10000000 inside the app window (flash end minus the 1 MiB filesystem),
           has no valid boot2 CRC (RP2040) / IMAGE_DEF (RP2350), or does not carry the version being served.

Usage:
    py -3 tools/check_flasher_assets.py --expect-version 0.3.0
    py -3 tools/check_flasher_assets.py --expect-version "$GITHUB_REF_NAME"   # accepts a v-prefix
"""
import argparse
import hashlib
import json
import os
import re
import struct
import sys
from functools import reduce
from operator import xor

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(HERE, "tools"))
from make_manifest import (  # noqa: E402  (path set up immediately above)
    PART_SUBTYPE_DATA_OTA, PART_TYPE_APP, PART_TYPE_DATA, parse_partition_table)

FLASH_DIR = os.path.join(HERE, "docs", "flash")
MANIFEST = os.path.join(FLASH_DIR, "fw", "manifest.json")
EWT_MANIFEST = os.path.join(FLASH_DIR, "manifest.json")
FRY_MANIFEST = os.path.join(FLASH_DIR, "manifest-fry.json")
HOLD_MANIFEST = os.path.join(FLASH_DIR, "manifest-hold.json")
IMPROV_GLUE = os.path.join(HERE, "src", "core", "improv_serial_glue.cpp")
HOLD_DIR = os.path.join(FLASH_DIR, "fw", "hold")
HOLD_PREFIX = "fw/hold/"
_held = None


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def held_digests():
    """sha256 -> path (relative to docs/flash) of every firmware image (firmware*) under docs/flash/fw/hold."""
    global _held
    if _held is None:
        _held = {}
        for root, _dirs, files in os.walk(HOLD_DIR):
            for name in sorted(n for n in files if n.startswith("firmware")):
                full = os.path.join(root, name)
                rel = os.path.relpath(full, FLASH_DIR).replace(os.sep, "/")
                _held.setdefault(sha256_of(full), rel)
    return _held


def held_bytes_failure(label, rel_path, digest):
    """A message when the firmware image `rel_path` (relative to docs/flash) is outside fw/hold/ yet carries the bytes of a held one."""
    held = held_digests().get(digest)
    if (held and os.path.basename(rel_path).startswith("firmware")
            and not rel_path.replace("\\", "/").startswith(HOLD_PREFIX)):
        return ("%s: %s carries the bytes of the held file %s. A path outside fw/hold/ must hold the released image: "
                "replace it with the published asset (RELEASE-RUNBOOK.md section 5, step 1), or point the manifest back at fw/hold/"
                % (label, rel_path, held))
    return None


def improv_firmware_name():
    """The firmware NAME the device reports over Improv, read out of the firmware source."""
    with open(IMPROV_GLUE, encoding="utf-8") as f:
        src = f.read()
    m = re.search(r'kImprovFirmwareName\[\]\s*=\s*"([^"]*)"', src)
    if not m:
        sys.exit("check_flasher_assets: could not find kImprovFirmwareName in %s" % IMPROV_GLUE)
    return m.group(1)


# What a web manifest may serve, and where. These are facts about the chips and about this firmware's flash layout, written out
# here on purpose (a second witness next to tools/make_manifest.py): a manifest that disagrees with them is wrong, whatever the
# manifest's own numbers say.
ESP32_CHIPS = {  # chipFamily -> (file-name suffix, bootloader offset, chip id in the ESP image header)
    "ESP32": ("esp32", 0x1000, 0x0000),
    "ESP32-C3": ("esp32c3", 0x0000, 0x0005),
    "ESP32-S3": ("esp32s3", 0x0000, 0x0009),
}
ESP_PART_ORDER = ("bootloader", "partitions", "boot_app0", "firmware")
PARTITION_TABLE_OFFSET = 0x8000
PARTITION_TABLE_MAX = 0x1000
NVS_WINDOW = (0x9000, 0xE000)
FLASH_END = 0x400000  # every environment is built for 4 MB (make_manifest.FACTORY, min_spiffs.csv)
# The release the ESP8266 is held at: the image under fw/hold/ and the version it is served as. Changing the hold means changing
# this table together with the files and the three manifests (RELEASE-RUNBOOK.md section 5).
HELD_ESP8266 = {
    "version": "0.3.3",
    "parts": [{"path": "fw/hold/firmware-esp8266.bin", "offset": 0,
               "sha256": "3f0c56c910bc16bd00ee6c08f6da3ed595b4d3ebe2e6cd7359bfb34aafe8f123"}],
}
ESP8266_PATHS = ("fw/hold/firmware-esp8266.bin", "fw/firmware-esp8266.bin")
# The released ESP8266 image (fw/firmware-esp8266.bin) as the release published it: the sha256 is builds.esp8266.sha256 of the release's own
# manifest.json, the size is that asset's size (never read from this tree). EMPTY until the move commit: tools/refresh_esp8266_manifest_sha.py
# writes this line and the same line of release-fw.yml's flasher-assets job; an empty pin fails closed (review C16-03).
RELEASE_ESP8266 = {"sha256": "709b3dd0142889fc8437a4c951c0bcaf750bb0e3614623c95fe3e9717330e9b6", "size": 538272}  # the pin of the move (RELEASE-RUNBOOK.md section 5)
ESP8266_MAX = 0xFF000  # the sketch area of eagle.flash.4m1m.ld (irom0 ends at 0x402FF000); the LittleFS starts at 0x300000
ESP8266_APP = 0x1000   # the app image follows the eboot image at 0x1000 in the whole-flash image
ESP8266_SLOTS = 0x1010  # tools/elf2bin.py writes (file size, CRC) into the first 8 bytes of the app's irom0 text, which starts here
UF2_CATALOG = {  # chipFamily -> (path, UF2 family id, end of the chip's flash window)
    "RP2040": ("boards/fry-rp2040.uf2", 0xE48BFF56, 0x10200000),
    "RP2350": ("boards/fry-rp2350.uf2", 0xE48BFF59, 0x10400000),
}
BK7231N_RBL = ("boards/fry-bk7231n-app.0x011000.rbl", 0x11000)
SCREEN_PRESETS = {"ESP32": ["none", "oled", "cyd"], "ESP32-S3": ["none", "oled", "s3tft", "s3cap"]}
# manifest file -> the chipFamily set it serves (each exactly once)
MAIN_FAMILIES = ("ESP32", "ESP32-C3", "ESP32-S3", "ESP8266")
SERVED = {
    "manifest.json": MAIN_FAMILIES,
    "manifest-fry.json": MAIN_FAMILIES + ("RP2040", "RP2350", "BK7231N"),
    "manifest-hold.json": ("ESP8266",),
}


def path_problem(path):
    """Why `path` may not be a manifest part path (None when fine). The dialog fetches new URL(path, manifestURL): a scheme, a
    leading slash, a dot segment or a percent-escape would leave docs/flash/fw."""
    if not isinstance(path, str) or not path:
        return "is not a non-empty string"
    if re.match(r"^[A-Za-z][A-Za-z0-9+.-]*:", path) or path.startswith(("/", "\\")):
        return "is not a relative path inside docs/flash (a URL or an absolute path would be fetched from somewhere else)"
    if "\\" in path or "%" in path or any(seg in ("", ".", "..") for seg in path.split("/")):
        return "has an empty, '.' or '..' segment, a backslash or a percent-escape"
    return None


def esp_header_problem(name, data, chip_id):
    """None when `data` is an ESP image built for chip id `chip_id`."""
    if len(data) < 24 or data[0] != 0xE9:
        return "%s is not an ESP image (it does not start with 0xe9)" % name
    got = int.from_bytes(data[12:14], "little")
    if got != chip_id:
        return "%s is built for ESP chip id 0x%04x, not 0x%04x" % (name, got, chip_id)
    return None


def uf2_problem(data, family_id, flash_end):
    """None when `data` is a UF2 whose every block carries family id `family_id` and lands inside the chip's flash window."""
    if not data or len(data) % 512:
        return "is not a whole number of 512-byte UF2 blocks"
    count = len(data) // 512
    for i in range(count):
        magic0, magic1, flags, addr, size, seq, total, fam = struct.unpack_from("<8I", data, i * 512)
        if (magic0, magic1) != (0x0A324655, 0x9E5D5157) or struct.unpack_from("<I", data, i * 512 + 508)[0] != 0x0AB16F30:
            return "block %d has bad UF2 magic" % i
        if flags & 0x0001:
            return "block %d has UF2_FLAG_NOT_MAIN_FLASH (0x0001) set" % i
        if not flags & 0x2000 or fam != family_id:
            return "block %d carries UF2 family 0x%08x, not 0x%08x" % (i, fam, family_id)
        if size != 256:
            return "block %d has payload size %d, expected 256" % (i, size)
        if seq != i or total != count:
            return "block %d is numbered %d of %d, not %d of %d" % (i, seq, total, i, count)
        if addr < 0x10000000 or addr + size > flash_end:
            return "block %d targets 0x%08x..0x%08x outside the chip's flash window" % (i, addr, addr + size)
    return None


def rbl_problem(data):
    """None when `data` ends in an RBL header that names the app of a BK7231N build."""
    tail = data[-160:]
    at = tail.find(b"RBL\0")
    if at < 0:
        return "has no RBL header in its last 160 bytes"
    header = tail[at:].decode("latin1")
    if "app\0" not in header or not re.search("bk7231n", header, re.I):
        return "RBL header does not name the app of a bk7231n build"
    if re.search(r"bk7231[tqu]|bk7238|bk7252|bl602|rtl8710", header, re.I):
        return "RBL header names a different Beken or other chip"
    return None


# ---- round 8 (review C16): pins, key sets and the inside of every served file -------------------------------------------------
# PINS. The bootloader, the partition table and boot_app0 of a chip, and the BK7231N RBL, are the files of the PUBLISHED release: edit
# these in the flasher move commit (RELEASE-RUNBOOK.md section 5), from the release's own assets, and only then. (The partition tables
# and the boot_app0 files are the same bytes for the three chips today; they are pinned per file all the same.)
PINNED = {
    "fw/bootloader-esp32.bin": "3d234a7471f67b013686dabd4dee7c1fa915c9928463616a94bc9297acf1abf8",
    "fw/bootloader-esp32c3.bin": "30d47ab1f344cfa69f6b2f718ffa72fc7baea6db047eaabefea162db29e6821c",
    "fw/bootloader-esp32s3.bin": "e01a2300de23c8d601e9f2a37684b5dbc83ae37132d5a8833e23520afd895f92",
    "fw/partitions-esp32.bin": "0a8b5720e7b77ff11f1462458c3a509dee79224e5279898f26d6a2e3ae0517b7",
    "fw/partitions-esp32c3.bin": "0a8b5720e7b77ff11f1462458c3a509dee79224e5279898f26d6a2e3ae0517b7",
    "fw/partitions-esp32s3.bin": "0a8b5720e7b77ff11f1462458c3a509dee79224e5279898f26d6a2e3ae0517b7",
    "fw/boot_app0-esp32.bin": "f94c5d786a7a8fab06ac5d10e33bf37711a6697636dc037559ea19cc410a17f0",
    "fw/boot_app0-esp32c3.bin": "f94c5d786a7a8fab06ac5d10e33bf37711a6697636dc037559ea19cc410a17f0",
    "fw/boot_app0-esp32s3.bin": "f94c5d786a7a8fab06ac5d10e33bf37711a6697636dc037559ea19cc410a17f0",
    "boards/fry-bk7231n-app.0x011000.rbl": "9bb8c560eca1fd8a250e1f0af374e9b07803f0b4c9f476c53b3449eaa2f51b12",
}
TOP_KEYS = {  # the keys each manifest must have (and may not exceed, beyond MANIFEST_OPTIONAL): the dialog reads exactly these
    "manifest.json": {"name", "version", "builds", "new_install_prompt_erase", "new_install_improv_wait_time"},
    "manifest-fry.json": {"name", "version", "builds", "new_install_prompt_erase", "new_install_improv_wait_time", "screen_presets"},
    "manifest-hold.json": {"name", "version", "builds", "new_install_prompt_erase", "new_install_improv_wait_time", "allow_downgrade"},
}
MANIFEST_OPTIONAL = {"funding_url", "home_assistant_domain"}
BUILD_KEYS = {"chipFamily", "parts"}  # an ESP8266 build may also carry "version" (the held build must); nothing else, serialType included
PART_KEYS = {"path", "offset", "sha256"}
OTA_ENV_FAMILY = {"esp32": "ESP32", "esp32c3": "ESP32-C3", "esp32s3": "ESP32-S3"}
ESP32_LAYOUT = (0x8000, 0xE000, 0x10000)  # partition table, boot_app0 (otadata), first app; the bootloader's offset is per chip
# the Pico firmware's flash window: the app may use everything but the 1 MiB filesystem at the end of the flash (platformio board_build.filesystem_size)
UF2_APP_END = {"RP2040": 0x10100000, "RP2350": 0x10300000}
LAB_MARKER = b"set_wg"  # the serial provisioning command of a lab / bench build: never in a released image
OTA_TEST_MARKER = b"releases/download/ota-test/"  # ota-test canary channel URL (same needle as tools/check_prod_channel.py): never in a prod image
VERSION_RE = re.compile(r"(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)")


def _no_constant(name):
    raise ValueError("%s is not valid JSON (the browser's JSON.parse rejects it)" % name)


def load_json(path):
    """json.load that refuses what JSON.parse refuses and Python tolerates (NaN, Infinity, -Infinity)."""
    with open(path, encoding="utf-8") as f:
        return json.load(f, parse_constant=_no_constant)


def xor_fold(data):
    """XOR of all bytes of `data`, fast: eight bytes at a time, then the 64-bit result folded."""
    n8 = len(data) // 8 * 8
    acc = reduce(xor, memoryview(data)[:n8].cast("Q"), 0) if n8 else 0
    out = 0
    for shift in range(0, 64, 8):
        out ^= (acc >> shift) & 0xFF
    for byte in data[n8:]:
        out ^= byte
    return out


def esp_image_problem(data):
    """None when `data` is a whole ESP32-family application image: header, segments that stay inside the file, the XOR checksum byte
    (seed 0xEF), the appended SHA-256 of everything before it, and nothing after (esp-idf image format)."""
    if len(data) < 32 or data[0] != 0xE9:
        return "is not an ESP image (it does not start with 0xe9)"
    nseg, hashed = data[1], data[23]
    if not 1 <= nseg <= 16:
        return "says it has %d segments" % nseg
    pos, check = 24, 0xEF
    for i in range(nseg):
        if pos + 8 > len(data):
            return "segment %d header runs past the end of the file" % i
        size = struct.unpack_from("<I", data, pos + 4)[0]
        pos += 8
        if pos + size > len(data):
            return "segment %d (%d bytes) runs past the end of the %d-byte file" % (i, size, len(data))
        check ^= xor_fold(data[pos:pos + size])
        pos += size
    at = pos + (-(pos + 1)) % 16  # the checksum is the last byte of the 16-byte row after the segments
    if at >= len(data):
        return "ends before its checksum byte"
    if data[at] != check:
        return "checksum byte is 0x%02x, its segments XOR to 0x%02x" % (data[at], check)
    end = at + 1
    if hashed != 1:
        return "has no appended SHA-256 (header byte 23 is %d)" % hashed
    if len(data) != end + 32:
        return "is %d bytes, its image (checksum and SHA-256 included) ends at %d" % (len(data), end + 32)
    if hashlib.sha256(data[:end]).digest() != data[end:]:
        return "appended SHA-256 does not match its content"
    return None


def esp8266_segments(data, base):
    """(offset of the checksum byte, the XOR the segments make with the 0xEF seed, problem) of the ESP8266 image whose header is at `base`
    (8-byte header, then 8-byte segment headers, the checksum is the last byte of the 16-byte row after the last segment)."""
    if len(data) < base + 8 or data[base] != 0xE9 or not 1 <= data[base + 1] <= 16:
        return None, None, "has no ESP image header (0xe9, 1..16 segments) at 0x%x" % base
    pos, check = base + 8, 0xEF
    for i in range(data[base + 1]):
        if pos + 8 > len(data):
            return None, None, "segment %d header runs past the end of the file" % i
        size = struct.unpack_from("<I", data, pos + 4)[0]
        pos += 8
        if pos + size > len(data):
            return None, None, "segment %d (%d bytes) runs past the end of the %d-byte file" % (i, size, len(data))
        check ^= xor_fold(data[pos:pos + size])
        pos += size
    at = pos + 15 - pos % 16
    if at >= len(data):
        return None, None, "ends before its checksum byte"
    return at, check, None


def esp8266_image_problem(data):
    """None when `data` is a whole ESP8266 flash image as tools/elf2bin.py builds it: an eboot image at 0 and the app image at 0x1000,
    each with its XOR checksum, the app ending exactly at the end of the file, below the sketch area ceiling, with the size word and the
    CRC elf2bin writes over the whole file (the two words counted as zero, as the XOR and the CRC themselves were computed)."""
    if len(data) > ESP8266_MAX:
        return "is %d bytes, the sketch area ends at %d: it would run into the area behind it" % (len(data), ESP8266_MAX)
    if len(data) < ESP8266_SLOTS + 8:
        return "is %d bytes, too short for an eboot image and an app image at 0x%x" % (len(data), ESP8266_APP)
    at, check, why = esp8266_segments(data, 0)
    if why:
        return "eboot image " + why
    if data[at] != check or at >= ESP8266_APP:
        return "eboot image: the checksum byte at 0x%x is 0x%02x, its segments XOR to 0x%02x (it must end before 0x%x)" % (at, data[at], check, ESP8266_APP)
    zeroed = data[:ESP8266_SLOTS] + b"\0" * 8 + data[ESP8266_SLOTS + 8:]
    at, check, why = esp8266_segments(zeroed, ESP8266_APP)
    if why:
        return "app image " + why
    addr, size = struct.unpack_from("<II", data, ESP8266_APP + 8)
    if addr != 0x40201010 or size < 8:
        return "app image: its first segment is not the irom0 text at 0x40201010 (it is %d bytes at 0x%08x)" % (size, addr)
    if zeroed[at] != check:
        return "app image: the checksum byte at 0x%x is 0x%02x, its segments XOR to 0x%02x" % (at, zeroed[at], check)
    if at + 1 != len(data):
        return "app image ends at %d, the file is %d bytes (a file that is not exactly an eboot and an app)" % (at + 1, len(data))
    word, crc = struct.unpack_from("<II", data, ESP8266_SLOTS)
    if word != len(data):
        return "app image: the size word is %d, the file is %d bytes" % (word, len(data))
    if crc != crc32_mpeg2(zeroed):
        return "app image: the CRC word is 0x%08x, the file's CRC is 0x%08x" % (crc, crc32_mpeg2(zeroed))
    return None


def marker_problems(data, token, needs, label):
    """Why `data` is not the released image `token` names: the token must occur exactly once, every marker of `needs` at least once,
    and the lab build's provisioning command never."""
    out = []
    if data.count(token) != 1:
        out.append("%s carries %r %d times, a build of the served version has it once" % (label, token, data.count(token)))
    for marker in needs:
        if marker not in data:
            out.append("%s does not contain %r" % (label, marker))
    if LAB_MARKER in data:
        out.append("%s contains %r, the serial provisioning command of a lab build" % (label, LAB_MARKER))
    if OTA_TEST_MARKER in data:
        out.append("%s contains %r, the ota-test channel URL (never in a prod image)" % (label, OTA_TEST_MARKER))
    return out


_CRC_TABLE = []


def crc32_mpeg2(data):
    """CRC-32/MPEG-2 (poly 0x04C11DB7, init 0xFFFFFFFF, no reflection, no final xor): the RP2040 boot2 checksum, and the CRC that
    elf2bin.py (eboot's crc8266) writes into an ESP8266 image."""
    if not _CRC_TABLE:
        for i in range(256):
            c = i << 24
            for _ in range(8):
                c = ((c << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if c & 0x80000000 else (c << 1) & 0xFFFFFFFF
            _CRC_TABLE.append(c)
    crc = 0xFFFFFFFF
    for byte in data:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ _CRC_TABLE[(crc >> 24) ^ byte]
    return crc


def uf2_payload(data):
    """(payload bytes, problem) of a UF2 that passed uf2_problem: its blocks must be ONE image from 0x10000000, contiguous."""
    pieces, at = [], 0x10000000
    for i in range(len(data) // 512):
        addr, size = struct.unpack_from("<II", data, i * 512 + 12)
        if addr != at or size != 256:
            return None, "block %d is at 0x%08x (%d bytes) where a contiguous image from 0x10000000 continues at 0x%08x" % (i, addr, size, at)
        pieces.append(data[i * 512 + 32:i * 512 + 32 + size])
        at += size
    return b"".join(pieces), None


def uf2_content_problems(family, data, version):
    """Problems inside a Pico UF2 whose blocks passed uf2_problem: one contiguous image inside the app window, a boot2 / IMAGE_DEF that
    the chip's boot ROM accepts, and the markers of the served version."""
    payload, problem = uf2_payload(data)
    if problem:
        return [problem]
    out = []
    if 0x10000000 + len(payload) > UF2_APP_END[family]:
        out.append("ends at 0x%08x, past the app window end 0x%08x (the last 1 MiB is the filesystem)" % (0x10000000 + len(payload), UF2_APP_END[family]))
    if family == "RP2040":
        if len(payload) < 256 or crc32_mpeg2(payload[:252]) != struct.unpack_from("<I", payload, 252)[0]:
            out.append("has no valid boot2 (the CRC-32 of its first 252 bytes is not the word at 252)")
    elif b"\xd3\xde\xff\xff" not in payload[:4096]:
        out.append("has no IMAGE_DEF block in its first 4 KiB (the RP2350 boot ROM would not start it)")
    token = ('"fw":"%s","chip":"%s"' % (version, family)).encode()
    out.extend(marker_problems(payload, token, (b"Fry Firmware", b"IMPROV"), "its image"))
    return out


def pin_failure(label, rel_path, data):
    """A message when the file `rel_path` is not the pinned published file."""
    want = PINNED.get(rel_path)
    got = hashlib.sha256(data).hexdigest()
    if want and got != want:
        return ("[pin] %s: %s is not the pinned published file (sha256 %s, pinned %s). If the release really changed it, edit PINNED in "
                "tools/check_flasher_assets.py and the same table in release-fw.yml from the release's own asset (RELEASE-RUNBOOK.md section 5)"
                % (label, rel_path, got, want))
    return None


def factory_image(bootloader_offset, parts):
    """The merged flash image of the four parts at their offsets, 0xFF between them: what make_manifest.py writes as the factory file."""
    image = bytearray()
    for offset, data in zip((bootloader_offset,) + ESP32_LAYOUT, parts):
        image += b"\xff" * (offset - len(image))
        image[offset:offset + len(data)] = data
    return bytes(image)


def read_parts(label, build, failures):
    """Validates the shape of build["parts"], that every file exists and has the sha256 claimed, and that none is held bytes
    under a release name. Returns [(path, offset, abspath, size)] for the parts that are present."""
    parts = build.get("parts")
    if not isinstance(parts, list) or not parts:
        failures.append("%s: build has no parts" % label)
        return []
    out = []
    for part in parts:
        if isinstance(part, dict) and set(part) != PART_KEYS:
            failures.append("[keys] %s: part %r has keys %r, a part is exactly %r" % (label, part.get("path"), sorted(part), sorted(PART_KEYS)))
        path, offset, want = (part.get("path"), part.get("offset"), part.get("sha256")) if isinstance(part, dict) else (None,) * 3
        if not isinstance(offset, int) or isinstance(offset, bool) or offset < 0:
            failures.append("%s: a part (%r) is missing path or offset, or the offset is not a non-negative integer" % (label, path))
            continue
        problem = path_problem(path)
        if problem:
            failures.append("%s: part path %r %s" % (label, path, problem))
            continue
        # Parts are resolved against the MANIFEST's own url by ESP Web Tools (new URL(part.path, manifestUrl)), and the
        # manifests sit in docs/flash.
        abspath = os.path.join(FLASH_DIR, path.replace("/", os.sep))
        if not os.path.isfile(abspath):
            failures.append("%s: %s is named by the web manifest but not present" % (label, path))
            continue
        got = sha256_of(abspath)
        if not isinstance(want, str) or not want:
            failures.append("%s: %s has no sha256 in the web manifest" % (label, path))
        elif got != want:
            failures.append("%s: %s sha256 is %s, the web manifest claims %s" % (label, path, got, want))
        else:
            held_msg = held_bytes_failure(label, path, want)
            if held_msg:
                failures.append(held_msg)
        out.append((path, offset, abspath, os.path.getsize(abspath)))
    return out


def check_esp32_build(label, family, build, failures, version):
    """One ESP32-family build: the four parts, the chip they are for and where they sit, and what is inside them."""
    suffix, boot_offset, chip_id = ESP32_CHIPS[family]
    want_paths = ["fw/%s-%s.bin" % (kind, suffix) for kind in ESP_PART_ORDER]
    resolved = read_parts(label, build, failures)
    have_paths = [p.get("path") if isinstance(p, dict) else None for p in build.get("parts") or []]
    if have_paths != want_paths:
        failures.append("%s: parts are %r, a %s build serves exactly %r (a part of another chip, a third-party path or a reordered "
                        "list is not allowed)" % (label, have_paths, family, want_paths))
        return len(resolved)
    if len(resolved) != len(want_paths):
        return len(resolved)  # a part is missing or unreadable: already reported above
    (b_path, b_off, b_abs, b_size), (t_path, t_off, t_abs, t_size), (o_path, o_off, o_abs, o_size), (a_path, a_off, a_abs, a_size) = resolved
    for path, abspath in ((b_path, b_abs), (a_path, a_abs)):
        with open(abspath, "rb") as f:
            problem = esp_header_problem(path, f.read(64), chip_id)
        if problem:
            failures.append("%s: %s" % (label, problem))
    try:
        table = parse_partition_table(t_abs)
    except SystemExit as e:
        failures.append("%s: %s: %s" % (label, t_path, e))
        return len(resolved)
    apps = sorted((e for e in table if e["type"] == PART_TYPE_APP), key=lambda e: e["offset"])
    otadata = [e for e in table if e["type"] == PART_TYPE_DATA and e["subtype"] == PART_SUBTYPE_DATA_OTA]
    nvs = [e for e in table if e["type"] == PART_TYPE_DATA and e["label"] == "nvs"]
    if len(nvs) != 1 or (nvs[0]["offset"], nvs[0]["offset"] + nvs[0]["size"]) != NVS_WINDOW:
        failures.append("%s: %s has no nvs partition at 0x%x..0x%x, the window this gate keeps clear of every part"
                        % (label, t_path, NVS_WINDOW[0], NVS_WINDOW[1]))
    if not apps or len(otadata) != 1:
        failures.append("%s: %s has no app partition, or not exactly one otadata partition" % (label, t_path))
        return len(resolved)
    for what, got, want in (("bootloader", b_off, boot_offset), ("partition table", t_off, PARTITION_TABLE_OFFSET),
                            ("boot_app0", o_off, otadata[0]["offset"]), ("app", a_off, apps[0]["offset"])):
        if got != want:
            failures.append("%s: the %s part is at 0x%x, the %s layout puts it at 0x%x" % (label, what, got, family, want))
    if b_off + b_size > PARTITION_TABLE_OFFSET:
        failures.append("%s: the bootloader (0x%x..0x%x) runs into the partition table at 0x%x"
                        % (label, b_off, b_off + b_size, PARTITION_TABLE_OFFSET))
    if t_size > PARTITION_TABLE_MAX:
        failures.append("%s: the partition table part is %d bytes, more than the 0x%x it may take" % (label, t_size, PARTITION_TABLE_MAX))
    if o_size > otadata[0]["size"]:
        failures.append("%s: boot_app0 is %d bytes, otadata holds %d" % (label, o_size, otadata[0]["size"]))
    if a_size > apps[0]["size"]:
        failures.append("%s: the app is %d bytes, partition '%s' holds %d" % (label, a_size, apps[0]["label"], apps[0]["size"]))
    spans = [(off, off + size, os.path.basename(abspath)) for _p, off, abspath, size in resolved]
    for start, end, name in spans:
        if end > FLASH_END:
            failures.append("%s: part %s (0x%x..0x%x) ends beyond the 4 MB flash" % (label, name, start, end))
        if start < NVS_WINDOW[1] and NVS_WINDOW[0] < end:
            failures.append("%s: part %s (0x%x..0x%x) lies inside the NVS window 0x%x..0x%x - flashing it would erase the miner key "
                            "and the Wi-Fi settings" % (label, name, start, end, NVS_WINDOW[0], NVS_WINDOW[1]))
        for entry in table:
            if entry["type"] != PART_TYPE_DATA or entry["subtype"] == PART_SUBTYPE_DATA_OTA:
                continue
            if start < entry["offset"] + entry["size"] and entry["offset"] < end:
                failures.append(
                    "%s: part %s (0x%x..0x%x) overlaps data partition '%s' (0x%x..0x%x) - "
                    "flashing it would erase stored settings, including the miner key"
                    % (label, name, start, end, entry["label"], entry["offset"], entry["offset"] + entry["size"]))
    spans.sort()
    for (s1, e1, n1), (s2, e2, n2) in zip(spans, spans[1:]):
        if s2 < e1:
            failures.append("%s: parts %s (0x%x..0x%x) and %s (0x%x..0x%x) overlap" % (label, n1, s1, e1, n2, s2, e2))
    # round 8: the three small parts are the published files, and the app is a whole image of THIS release
    for path, _off, abspath, _size in resolved[:3]:
        with open(abspath, "rb") as f:
            msg = pin_failure(label, path, f.read())
        if msg:
            failures.append(msg)
    with open(a_abs, "rb") as f:
        app = f.read()
    problem = esp_image_problem(app)
    if problem:
        failures.append("[image] %s: %s %s" % (label, a_path, problem))
    needs = (b"Fry Firmware", b"IMPROV") + ((b"FRY+DISPLAY",) if family in ("ESP32", "ESP32-S3") else ())
    for msg in marker_problems(app, b"\0" + version.encode() + b"\0", needs, a_path):
        failures.append("[marker] %s: %s" % (label, msg))
    return len(resolved)


def check_esp8266_build(label, build, manifest_version, failures, version, is_hold=False):
    """After the ESP8266 unhold, manifest-hold.json serves the pinned held 0.3.3 image under fw/hold/ (with its own "version")
    and the main manifests serve the pinned released image under fw/firmware-esp8266.bin."""
    resolved = read_parts(label, build, failures)
    parts = build.get("parts")
    if not isinstance(parts, list) or len(parts) != 1 or not isinstance(parts[0], dict) or parts[0].get("path") not in ESP8266_PATHS:
        failures.append("%s: an ESP8266 build serves one part, one of %r" % (label, list(ESP8266_PATHS)))
        return len(resolved)
    if parts[0].get("offset") != 0:
        failures.append("%s: the ESP8266 image is flashed at offset 0, the manifest says %r" % (label, parts[0].get("offset")))
    for path, _off, abspath, _size in resolved:
        with open(abspath, "rb") as f:
            if f.read(1) != b"\xe9":
                failures.append("%s: %s is not an ESP image (it does not start with 0xe9)" % (label, path))
    if parts[0]["path"].startswith(HOLD_PREFIX):
        if not is_hold:
            failures.append("%s: after the ESP8266 unhold, main manifests must serve fw/firmware-esp8266.bin, not the held build %r"
                            % (label, parts))
        if parts != HELD_ESP8266["parts"]:
            failures.append("%s: a build served from fw/hold/ must be the pinned held image %r, the manifest has %r"
                            % (label, HELD_ESP8266["parts"], parts))
        if build.get("version") != HELD_ESP8266["version"]:
            failures.append("%s: the held build must say \"version\": %r (the dialog compares the board against it), it says %r"
                            % (label, HELD_ESP8266["version"], build.get("version")))
    else:
        if is_hold:
            failures.append("%s: manifest-hold.json must serve the pinned held 0.3.3 image %r" % (label, HELD_ESP8266["parts"]))
        if build.get("version") not in (None, manifest_version):
            failures.append("%s: a released build says version %r, the manifest says %r" % (label, build.get("version"), manifest_version))
        pin = RELEASE_ESP8266
        pinned = re.fullmatch(r"[0-9a-f]{64}", pin["sha256"]) is not None and pin["size"] > 0
        if not pinned:
            failures.append("[pin] %s: RELEASE_ESP8266 is not set. The flasher move pins the release image's sha256 (builds.esp8266.sha256 of the "
                            "release's manifest.json) and size here and in release-fw.yml: python3 tools/refresh_esp8266_manifest_sha.py "
                            "(RELEASE-RUNBOOK.md section 5)" % label)
        for path, _off, abspath, size in resolved:
            with open(abspath, "rb") as f:
                data = f.read()
            got = hashlib.sha256(data).hexdigest()
            if pinned and (got != pin["sha256"] or len(data) != pin["size"]):
                failures.append("[pin] %s: %s is not the pinned release image (sha256 %s, %d bytes; pinned %s, %d bytes). If the release really "
                                "is this file, run tools/refresh_esp8266_manifest_sha.py with the release's manifest.json and asset size"
                                % (label, path, got, len(data), pin["sha256"], pin["size"]))
            problem = esp8266_image_problem(data)
            if problem:
                failures.append("[image] %s: %s %s" % (label, path, problem))
            # a released image reports the version it was built as: src/esp8266/wifi_provisioning.cpp:121 prints "fw":"<FRY_FIRMWARE_VERSION>","chip":"ESP8266"
            token = ('"fw":"%s","chip":"ESP8266"' % version).encode()
            for msg in marker_problems(data, token, (b"Fry Firmware", b"IMPROV"), path):
                failures.append("[marker] %s: %s" % (label, msg))
            if data.count(token) != 1:
                failures.append("[marker] %s: the version string comes from src/esp8266/wifi_provisioning.cpp:121 and is %s" % (label, token.decode()))
    return len(resolved)


def check_catalog_build(label, family, build, failures, version):
    """The Pico W / Pico 2 W UF2 and the BK7231N RBL named by manifest-fry.json."""
    if family in UF2_CATALOG:
        want_path, family_id, flash_end = UF2_CATALOG[family]
        want_offset = 0
    else:
        want_path, want_offset = BK7231N_RBL
    resolved = read_parts(label, build, failures)
    parts = build.get("parts")
    if (not isinstance(parts, list) or len(parts) != 1 or not isinstance(parts[0], dict)
            or (parts[0].get("path"), parts[0].get("offset")) != (want_path, want_offset)):
        failures.append("%s: a %s build serves exactly %s at offset 0x%x" % (label, family, want_path, want_offset))
        return len(resolved)
    if resolved:
        with open(resolved[0][2], "rb") as f:
            data = f.read()
        problem = uf2_problem(data, family_id, flash_end) if family in UF2_CATALOG else rbl_problem(data)
        if problem:
            failures.append("%s: %s %s" % (label, want_path, problem))
        elif family in UF2_CATALOG:
            for msg in uf2_content_problems(family, data, version):
                failures.append("[uf2] %s: %s %s" % (label, want_path, msg))
        if family not in UF2_CATALOG:
            msg = pin_failure(label, want_path, data)
            if msg:
                failures.append(msg)
    return len(resolved)


def check_web_manifests(expected, failures):
    """Validates the three manifests the browser flasher actually reads: manifest.json, manifest-fry.json, manifest-hold.json."""
    want_name = improv_firmware_name()
    loaded = {}
    for name in SERVED:
        path = os.path.join(FLASH_DIR, name)
        if not os.path.isfile(path):
            failures.append("%s does not exist" % path)
            continue
        try:
            loaded[name] = load_json(path)
        except ValueError as e:  # JSONDecodeError is one; so is a refused NaN / Infinity, and a BOM or bad UTF-8
            failures.append("[json] %s: %s" % (name, e))

    checked = 0
    for name, manifest in loaded.items():
        keys = set(manifest)
        if not TOP_KEYS[name] <= keys <= TOP_KEYS[name] | MANIFEST_OPTIONAL:
            failures.append("[keys] %s: top-level keys are %r, the dialog reads exactly %r (and may read %r)"
                            % (name, sorted(keys), sorted(TOP_KEYS[name]), sorted(MANIFEST_OPTIONAL)))
        if manifest.get("new_install_prompt_erase") is not True:
            failures.append("[erase] %s: new_install_prompt_erase is %r, it must be the JSON boolean true (without it a board that does not "
                            "answer Improv is erased, the miner key with it)" % (name, manifest.get("new_install_prompt_erase")))
        wait = manifest.get("new_install_improv_wait_time")
        if not isinstance(wait, int) or isinstance(wait, bool) or not 1 <= wait <= 120:
            failures.append("[wait] %s: new_install_improv_wait_time is %r, it must be an integer in 1..120 (0 turns Improv, and with it the "
                            "downgrade guard, off)" % (name, wait))
        if "funding_url" in manifest and not (isinstance(manifest["funding_url"], str)
                                              and re.fullmatch(r"https?://[^\s\"'<>`\\]+", manifest["funding_url"])):
            failures.append("[value] %s: funding_url %r is not an http(s) URL" % (name, manifest["funding_url"]))
        if "home_assistant_domain" in manifest and not (isinstance(manifest["home_assistant_domain"], str)
                                                        and re.fullmatch(r"[A-Za-z0-9_]+", manifest["home_assistant_domain"])):
            failures.append("[value] %s: home_assistant_domain %r is not a plain domain name" % (name, manifest["home_assistant_domain"]))
        want_version = HELD_ESP8266["version"] if name == "manifest-hold.json" else expected
        if manifest.get("version") != want_version:
            failures.append("web manifest %s says version=%r but %s is %r"
                            % (name, manifest.get("version"), "the held release" if name == "manifest-hold.json" else "the release",
                               want_version))
        if manifest.get("name") != want_name:
            failures.append(
                "web manifest %s name=%r but the firmware reports %r over Improv "
                "(src/core/improv_serial_glue.cpp kImprovFirmwareName). ESP Web Tools compares these "
                "with ===, so a mismatch makes every update look like a new install." % (name, manifest.get("name"), want_name))
        if name == "manifest-hold.json":
            if manifest.get("allow_downgrade") is not True:
                failures.append("manifest-hold.json must say allow_downgrade: true (it is the way back, the dialog offers "
                                "\"Downgrade to\" only then)")
        elif "allow_downgrade" in manifest:
            failures.append("%s must not carry allow_downgrade (%r): only manifest-hold.json downgrades on purpose"
                            % (name, manifest["allow_downgrade"]))
        if name == "manifest-fry.json":
            if manifest.get("screen_presets") != SCREEN_PRESETS:
                failures.append("manifest-fry.json screen_presets are %r, the firmware command accepts %r"
                                % (manifest.get("screen_presets"), SCREEN_PRESETS))
        elif "screen_presets" in manifest:
            failures.append("%s must not carry screen_presets (only manifest-fry.json has the screen chooser)" % name)

        builds = manifest.get("builds")
        if not isinstance(builds, list):
            failures.append("web manifest %s has no builds list" % name)
            continue
        families = [b.get("chipFamily") if isinstance(b, dict) else None for b in builds]
        if sorted(families, key=str) != sorted(SERVED[name]):
            failures.append("web manifest %s serves chip families %r, it must serve exactly %r (once each)"
                            % (name, families, list(SERVED[name])))
        for build in builds:
            family = build.get("chipFamily") if isinstance(build, dict) else None
            label = family if name == "manifest.json" else "%s %s" % (name, family)
            if isinstance(build, dict):
                allowed = BUILD_KEYS | ({"version"} if family == "ESP8266" else set())
                if not BUILD_KEYS <= set(build) <= allowed:
                    failures.append("[keys] %s: build keys are %r, a %s build has exactly %r" % (label, sorted(build), family, sorted(allowed)))
            if family in ESP32_CHIPS:
                checked += check_esp32_build(label, family, build, failures, expected)
                if build.get("version") not in (None, manifest.get("version")):
                    failures.append("%s: build says version %r, the manifest says %r" % (label, build.get("version"), manifest.get("version")))
            elif family == "ESP8266":
                checked += check_esp8266_build(label, build, manifest.get("version"), failures, expected, is_hold=(name == "manifest-hold.json"))
            elif family in UF2_CATALOG or family == "BK7231N":
                checked += check_catalog_build(label, family, build, failures, expected)

    # The two buttons that install this release flash the same ESP builds, and the dedicated downgrade button is the held build.
    main, fry, hold = (loaded.get(n) for n in ("manifest.json", "manifest-fry.json", "manifest-hold.json"))
    if main and fry:
        by_family = lambda m: {b.get("chipFamily"): b for b in m.get("builds", []) if isinstance(b, dict)}
        for family in MAIN_FAMILIES:
            if by_family(main).get(family) != by_family(fry).get(family):
                failures.append("%s: manifest.json and manifest-fry.json serve different builds (%r vs %r)"
                                % (family, by_family(main).get(family), by_family(fry).get(family)))
    if hold:
        for build in hold.get("builds", []):
            if isinstance(build, dict) and (build.get("version") != HELD_ESP8266["version"] or build.get("parts") != HELD_ESP8266["parts"]):
                failures.append("manifest-hold.json: the ESP8266 build must be the pinned held 0.3.3 image %r"
                                % (HELD_ESP8266["parts"],))
    return checked


def check_ota_manifest(manifest, failures):
    """fw/manifest.json (the OTA manifest the release publishes): the prod channel, the three environments, and a factory image that is
    the four web-manifest parts merged at their offsets (so the bytes the boards' OTA and the web flasher write are the same bytes)."""
    if set(manifest) != {"builds", "channel", "firmware_version", "olostep_kill"}:
        failures.append("[ota] fw/manifest.json has keys %r, the release manifest has exactly builds, channel, firmware_version, olostep_kill"
                        % sorted(manifest))
    if manifest.get("channel") != "prod" or manifest.get("olostep_kill") is not False:
        failures.append("[ota] fw/manifest.json says channel=%r olostep_kill=%r, a release is channel 'prod' with olostep_kill false"
                        % (manifest.get("channel"), manifest.get("olostep_kill")))
    builds = manifest.get("builds")
    if not isinstance(builds, dict) or set(builds) != set(OTA_ENV_FAMILY):
        failures.append("[ota] fw/manifest.json builds are %r, expected exactly %r" % (sorted(builds) if isinstance(builds, dict) else builds, sorted(OTA_ENV_FAMILY)))
        return
    for env, family in sorted(OTA_ENV_FAMILY.items()):
        suffix, boot_offset, _chip = ESP32_CHIPS[family]
        entry = builds[env]
        factory = entry.get("factory") if isinstance(entry, dict) else None
        want_url, want_factory = "fw/firmware-%s.bin" % suffix, "fw/firmware-%s-factory.bin" % suffix
        if (not isinstance(entry, dict) or set(entry) != {"factory", "sha256", "url"} or not isinstance(factory, dict)
                or set(factory) != {"sha256", "url"} or entry["url"] != want_url or factory["url"] != want_factory):
            failures.append("[ota] fw/manifest.json %s: expected url %s and factory %s, nothing else" % (env, want_url, want_factory))
            continue
        paths = ["fw/%s-%s.bin" % (kind, suffix) for kind in ESP_PART_ORDER]
        if not all(os.path.isfile(os.path.join(FLASH_DIR, p)) for p in paths + [want_factory]):
            continue  # a missing file is reported by the per-file checks
        parts = []
        for p in paths:
            with open(os.path.join(FLASH_DIR, p), "rb") as f:
                parts.append(f.read())
        with open(os.path.join(FLASH_DIR, want_factory), "rb") as f:
            factory_bytes = f.read()
        merged = factory_image(boot_offset, parts)
        if merged != factory_bytes:
            failures.append("[factory] %s: %s is not the four parts %s merged at their offsets (0xff between): it is %d bytes, the merge is %d"
                            % (env, want_factory, paths, len(factory_bytes), len(merged)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--expect-version", required=True,
                    help="version the flasher must be serving, with or without a leading 'v'")
    a = ap.parse_args()
    expected = a.expect_version.lstrip("v")

    if not os.path.isfile(MANIFEST):
        sys.exit("check_flasher_assets: %s does not exist" % MANIFEST)

    failures = []
    if not VERSION_RE.fullmatch(expected):
        failures.append("[version] the version the flasher may serve is %r, it must be a plain X.Y.Z (a prerelease or build suffix is "
                        "not served as a release)" % expected)
    try:
        manifest = load_json(MANIFEST)
    except ValueError as e:
        sys.exit("check_flasher_assets: [json] %s: %s" % (MANIFEST, e))

    got_version = manifest.get("firmware_version")
    if got_version != expected:
        failures.append(
            "flasher manifest says firmware_version=%r but the release is %r. Rebuild the assets "
            "(docs/RELEASE-RUNBOOK.md, section 5; the published firmware-<env>.bin laid out as manifest_input/<env>/firmware.bin):\n"
            "    python3 tools/make_manifest.py --version %s --channel prod --envs esp32,esp32c3,esp32s3 \\\n"
            "        --include-env esp32s3 --release-base fw --build-dir manifest_input \\\n"
            "        --out docs/flash/fw/manifest.json --dist docs/flash/fw \\\n"
            "        --boot-app0 <copy of boot_app0.bin outside docs/flash/fw>"
            % (got_version, expected, expected))

    for env, build in sorted(manifest.get("builds", {}).items()):
        entries = [("plain", build.get("url"), build.get("sha256"))]
        if "factory" in build:
            entries.append(("factory", build["factory"].get("url"), build["factory"].get("sha256")))
        for kind, url, want in entries:
            if not url or not want:
                failures.append("%s %s: manifest entry is missing url or sha256" % (env, kind))
                continue
            # The page resolves asset urls against document.baseURI, which is .../flash/ -- so a
            # manifest url is relative to docs/flash, NOT to the manifest's own directory.
            path = os.path.join(FLASH_DIR, url.replace("/", os.sep))
            if not os.path.isfile(path):
                failures.append("%s %s: %s is named by the manifest but not present in docs/flash"
                                % (env, kind, url))
                continue
            got = sha256_of(path)
            if got != want:
                failures.append("%s %s: %s sha256 is %s, manifest claims %s"
                                % (env, kind, url, got, want))
            else:
                held_msg = held_bytes_failure("%s %s" % (env, kind), url, got)
                if held_msg:
                    failures.append(held_msg)

    check_ota_manifest(manifest, failures)
    ewt_checked = check_web_manifests(expected, failures)

    if failures:
        sys.stderr.write("check_flasher_assets: FAILED\n")
        for line in failures:
            sys.stderr.write("  - %s\n" % line)
        sys.exit(1)

    count = sum(1 + (1 if "factory" in b else 0) for b in manifest["builds"].values())
    print("check_flasher_assets: OK - flasher serves %s, %d assets + %d web-manifest parts verified (3 web manifests)"
          % (got_version, count, ewt_checked))


if __name__ == "__main__":
    main()
