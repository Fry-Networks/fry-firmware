#!/usr/bin/env python3
"""Writes docs/flash/manifest-fry.json (the "all boards" button) from docs/flash/manifest.json and docs/flash/boards/.

Nothing else writes that file: tools/make_manifest.py writes manifest.json (--ewt-out) and the fw/ manifest, never the catalog
manifest. At a flasher move (docs/RELEASE-RUNBOOK.md section 5) run this right after make_manifest.py:

  * everything manifest.json says at the top (name, version, new_install_*) and every one of its builds (ESP32, ESP32-C3,
    ESP32-S3, and ESP8266, held or not) is copied over unchanged, so both buttons flash the very same ESP builds;
  * the catalog builds (RP2040, RP2350, BK7231N) are written fresh, from the names the release gates pin (tools/check_flasher_assets.py:
    one part each, no "version", no "serialType"), with the sha256 of the file in docs/flash/boards/; screen_presets are the firmware's.

Review C16-04: the catalog files are NOT taken on trust. The tool is told the version the move is for and refuses (writes nothing) unless
  * manifest.json says that version,
  * each Pico UF2 carries that version inside (the "fw" token of its image), is one contiguous image from 0x10000000 inside the chip's
    app window, and has a boot2 / IMAGE_DEF the boot ROM accepts (the checker's own functions: one set of rules), and
  * the BK7231N RBL is the PUBLISHED asset: its sha256 equals --expect-rbl-sha256 (copied from the release page, not computed from the
    tree), and so does the PINNED table of tools/check_flasher_assets.py (edit it, and release-fw.yml's PIN table, in the same commit).
`--check` runs the same verification on the files and then compares the manifest with what the tool would write; it no longer says
"up to date" for a tree whose catalog files are stale.

The file is written as json.dumps(indent=2) + newline, so running it on a tree that is already right changes nothing.
tools/check_flasher_assets.py then proves the result (RELEASE-RUNBOOK.md section 5, step 3).

Usage:
    python3 tools/update_fry_manifest.py --expect-version X.Y.Z --expect-rbl-sha256 <64 hex>            # write
    python3 tools/update_fry_manifest.py --expect-version X.Y.Z --expect-rbl-sha256 <64 hex> --check    # change nothing, exit 1 when the
                                                                                    # files are stale or the file would change
"""
import argparse
import hashlib
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(HERE, "tools"))
import check_flasher_assets as gates  # noqa: E402  (the release gates' own rules, so the tool and the gates cannot disagree)

FLASH_DIR = gates.FLASH_DIR
CATALOG_FAMILIES = ("RP2040", "RP2350", "BK7231N")


def sha256_of(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def load(name):
    return gates.load_json(os.path.join(FLASH_DIR, name))


def catalog_target(family):
    """(path in docs/flash, offset) of a catalog family, as the release gates pin it."""
    if family in gates.UF2_CATALOG:
        return gates.UF2_CATALOG[family][0], 0
    return gates.BK7231N_RBL


def verify_catalog(version, rbl_sha256):
    """Why the catalog files in docs/flash/boards are not the files of release `version` (a list of messages; empty when they are)."""
    problems = []
    for family in CATALOG_FAMILIES:
        path, _offset = catalog_target(family)
        full = os.path.join(FLASH_DIR, path.replace("/", os.sep))
        if not os.path.isfile(full):
            problems.append("%s: %s is named by the catalog but not present" % (family, path))
            continue
        with open(full, "rb") as f:
            data = f.read()
        if family in gates.UF2_CATALOG:
            _p, family_id, flash_end = gates.UF2_CATALOG[family]
            problem = gates.uf2_problem(data, family_id, flash_end)
            if problem:
                problems.append("%s: %s %s" % (family, path, problem))
            else:
                problems.extend("[uf2] %s: %s %s" % (family, path, m) for m in gates.uf2_content_problems(family, data, version))
        else:
            problem = gates.rbl_problem(data)
            if problem:
                problems.append("%s: %s %s" % (family, path, problem))
            if hashlib.sha256(data).hexdigest() != rbl_sha256:
                problems.append("[pin] %s: %s has sha256 %s, the published asset has %s (a stale or wrong file left in boards/)"
                                % (family, path, hashlib.sha256(data).hexdigest(), rbl_sha256))
            if gates.PINNED.get(path) != rbl_sha256:
                problems.append("[pin] the PINNED table of tools/check_flasher_assets.py (and PIN in release-fw.yml) says %s for %s, the published "
                                "asset is %s: edit both in this commit" % (gates.PINNED.get(path), path, rbl_sha256))
    return problems


def build_fry(main):
    out = {k: v for k, v in main.items() if k != "builds"}
    builds = [json.loads(json.dumps(b)) for b in main["builds"]]
    for family in CATALOG_FAMILIES:
        path, offset = catalog_target(family)
        full = os.path.join(FLASH_DIR, path.replace("/", os.sep))
        builds.append({"chipFamily": family, "parts": [{"path": path, "offset": offset, "sha256": sha256_of(full)}]})
    out["builds"] = builds
    out["screen_presets"] = json.loads(json.dumps(gates.SCREEN_PRESETS))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--expect-version", required=True, help="the version this move is for (manifest.json and every catalog file must be it)")
    ap.add_argument("--expect-rbl-sha256", required=True,
                    help="sha256 of the PUBLISHED BK7231N RBL asset of that release (from the release page, not from this tree)")
    ap.add_argument("--check", action="store_true", help="change nothing; exit 1 when the files are stale or manifest-fry.json would change")
    a = ap.parse_args()
    expected = a.expect_version.lstrip("v")
    if not gates.VERSION_RE.fullmatch(expected):
        sys.exit("update_fry_manifest: --expect-version %r is not a plain X.Y.Z" % a.expect_version)
    if not re.fullmatch(r"[0-9a-f]{64}", a.expect_rbl_sha256):
        sys.exit("update_fry_manifest: --expect-rbl-sha256 must be 64 lower-case hex digits")

    main_manifest = load("manifest.json")
    problems = []
    if main_manifest.get("version") != expected:
        problems.append("manifest.json says version %r, this move is for %r" % (main_manifest.get("version"), expected))
    problems.extend(verify_catalog(expected, a.expect_rbl_sha256))
    if problems:
        sys.exit("update_fry_manifest: the catalog is not the release's, nothing was written:\n  - " + "\n  - ".join(problems))

    fry = build_fry(main_manifest)
    text = json.dumps(fry, indent=2) + "\n"
    target = os.path.join(FLASH_DIR, "manifest-fry.json")
    with open(target, encoding="utf-8") as f:
        current = f.read()
    if a.check:
        if text != current:
            sys.exit("update_fry_manifest: manifest-fry.json is not what manifest.json and boards/ produce; run tools/update_fry_manifest.py")
        print("update_fry_manifest: manifest-fry.json is up to date (catalog files verified for %s)" % expected)
        return
    with open(target, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("update_fry_manifest: wrote %s (%s, %d builds)" % (target, fry["version"], len(fry["builds"])))


if __name__ == "__main__":
    main()
