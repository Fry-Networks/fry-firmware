#!/usr/bin/env python3
"""Writes docs/flash/manifest-fry.json (the "all boards" button) from docs/flash/manifest.json and docs/flash/boards/.

Nothing else writes that file: tools/make_manifest.py writes manifest.json (--ewt-out) and the fw/ manifest, never the catalog
manifest. At a flasher move (docs/RELEASE-RUNBOOK.md section 5) run this right after make_manifest.py:

  * everything manifest.json says at the top (name, version, new_install_*) and every one of its builds (ESP32, ESP32-C3,
    ESP32-S3, and ESP8266, held or not) is copied over unchanged, so both buttons flash the very same ESP builds;
  * the catalog builds (RP2040, RP2350, BK7231N) and screen_presets are kept from the file as it is, and each catalog part's
    sha256 is recomputed from the file in docs/flash/boards/ (replace the .uf2 / .rbl files first, from the published release).

The file is written as json.dumps(indent=2) + newline, so running it on a tree that is already right changes nothing.
tools/check_flasher_assets.py then proves the result (RELEASE-RUNBOOK.md section 5, step 3).

Usage:
    python3 tools/update_fry_manifest.py            # write
    python3 tools/update_fry_manifest.py --check    # change nothing, exit 1 when the file would change
"""
import argparse
import hashlib
import json
import os
import sys

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FLASH_DIR = os.path.join(HERE, "docs", "flash")
CATALOG_FAMILIES = ("RP2040", "RP2350", "BK7231N")


def sha256_of(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def load(name):
    with open(os.path.join(FLASH_DIR, name), encoding="utf-8") as f:
        return json.load(f)


def build_fry(main, fry):
    out = {k: v for k, v in main.items() if k != "builds"}
    builds = [json.loads(json.dumps(b)) for b in main["builds"]]
    for family in CATALOG_FAMILIES:
        kept = [b for b in fry["builds"] if b["chipFamily"] == family]
        if len(kept) != 1:
            sys.exit("update_fry_manifest: manifest-fry.json must have exactly one %s build to keep" % family)
        build = json.loads(json.dumps(kept[0]))
        for part in build["parts"]:
            path = os.path.join(FLASH_DIR, part["path"].replace("/", os.sep))
            if not os.path.isfile(path):
                sys.exit("update_fry_manifest: %s is named by manifest-fry.json but not present" % part["path"])
            part["sha256"] = sha256_of(path)
        builds.append(build)
    out["builds"] = builds
    out["screen_presets"] = fry["screen_presets"]
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="change nothing; exit 1 when manifest-fry.json would change")
    a = ap.parse_args()
    fry = build_fry(load("manifest.json"), load("manifest-fry.json"))
    text = json.dumps(fry, indent=2) + "\n"
    target = os.path.join(FLASH_DIR, "manifest-fry.json")
    with open(target, encoding="utf-8") as f:
        current = f.read()
    if a.check:
        if text != current:
            sys.exit("update_fry_manifest: manifest-fry.json is not what manifest.json and boards/ produce; run tools/update_fry_manifest.py")
        print("update_fry_manifest: manifest-fry.json is up to date")
        return
    with open(target, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("update_fry_manifest: wrote %s (%s, %d builds)" % (target, fry["version"], len(fry["builds"])))


if __name__ == "__main__":
    main()
