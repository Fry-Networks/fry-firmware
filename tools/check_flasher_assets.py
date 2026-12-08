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
     image and carries its own "version", manifest-hold.json says 0.3.3 and allow_downgrade: true, and no other manifest says
     allow_downgrade at all,
 12. the catalog (Pico W / Pico 2 W .uf2 files, the BK7231N .rbl) in manifest-fry.json is the file it names, at its offset, with
     the right UF2 family id for the chip (the two Pico images are not interchangeable) or the RBL app header for the BK7231N,
 13. manifest-fry.json's screen_presets are the ones the firmware command accepts, and no other manifest has any.
tools/update_fry_manifest.py writes manifest-fry.json from manifest.json and the files in boards/ at a flasher move.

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
        if not flags & 0x2000 or fam != family_id:
            return "block %d carries UF2 family 0x%08x, not 0x%08x" % (i, fam, family_id)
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


def read_parts(label, build, failures):
    """Validates the shape of build["parts"], that every file exists and has the sha256 claimed, and that none is held bytes
    under a release name. Returns [(path, offset, abspath, size)] for the parts that are present."""
    parts = build.get("parts")
    if not isinstance(parts, list) or not parts:
        failures.append("%s: build has no parts" % label)
        return []
    out = []
    for part in parts:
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


def check_esp32_build(label, family, build, failures):
    """One ESP32-family build: the four parts, the chip they are for and where they sit."""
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
    return len(resolved)


def check_esp8266_build(label, build, manifest_version, failures):
    """The ESP8266 build is one whole-flash image at offset 0, either the pinned held 0.3.3 image under fw/hold/ (with its own
    "version") or the released image under fw/."""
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
        if parts != HELD_ESP8266["parts"]:
            failures.append("%s: a build served from fw/hold/ must be the pinned held image %r, the manifest has %r"
                            % (label, HELD_ESP8266["parts"], parts))
        if build.get("version") != HELD_ESP8266["version"]:
            failures.append("%s: the held build must say \"version\": %r (the dialog compares the board against it), it says %r"
                            % (label, HELD_ESP8266["version"], build.get("version")))
    elif build.get("version") not in (None, manifest_version):
        failures.append("%s: a released build says version %r, the manifest says %r" % (label, build.get("version"), manifest_version))
    return len(resolved)


def check_catalog_build(label, family, build, failures):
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
        with open(path, encoding="utf-8") as f:
            loaded[name] = json.load(f)

    checked = 0
    for name, manifest in loaded.items():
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
            if family in ESP32_CHIPS:
                checked += check_esp32_build(label, family, build, failures)
                if build.get("version") not in (None, manifest.get("version")):
                    failures.append("%s: build says version %r, the manifest says %r" % (label, build.get("version"), manifest.get("version")))
            elif family == "ESP8266":
                checked += check_esp8266_build(label, build, manifest.get("version"), failures)
            elif family in UF2_CATALOG or family == "BK7231N":
                checked += check_catalog_build(label, family, build, failures)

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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--expect-version", required=True,
                    help="version the flasher must be serving, with or without a leading 'v'")
    a = ap.parse_args()
    expected = a.expect_version.lstrip("v")

    if not os.path.isfile(MANIFEST):
        sys.exit("check_flasher_assets: %s does not exist" % MANIFEST)

    with open(MANIFEST, encoding="utf-8") as f:
        manifest = json.load(f)

    failures = []

    got_version = manifest.get("firmware_version")
    if got_version != expected:
        failures.append(
            "flasher manifest says firmware_version=%r but the release is %r. Rebuild the assets:\n"
            "    py -3 tools/make_manifest.py --version %s --release-base fw \\\n"
            "        --build-dir .pio/build --dist docs/flash/fw --out docs/flash/fw/manifest.json"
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
