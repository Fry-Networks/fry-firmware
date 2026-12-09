#!/usr/bin/env python3
"""ESP8266 unhold, last step of the flasher move: after the RELEASE's ESP8266 image has been copied to docs/flash/fw/firmware-esp8266.bin,
pin it and write its sha256 into the ESP8266 part of docs/flash/manifest.json and docs/flash/manifest-fry.json.

    python3 tools/refresh_esp8266_manifest_sha.py --release-manifest <the release's manifest.json> --release-size <bytes> [--flash-dir docs/flash]

    gh release download fw-vX.Y.Z -p manifest.json -p firmware-esp8266.bin     # the release's OWN files, not docs/flash/fw/manifest.json
    gh release view fw-vX.Y.Z --json assets -q '.assets[] | select(.name=="firmware-esp8266.bin").size'     # the size to pass

The pin comes from the release, never from this tree (review C16-03): the file must be the one whose sha256 is builds.esp8266.sha256 in the
release's manifest.json and whose size is the published asset's. The tool refuses the held 0.3.3 image, a file that is not a whole ESP8266
flash image (tools/check_flasher_assets.py's own check: eboot and app image, checksums, size word, CRC, below the sketch area ceiling), one
that does not carry "fw":"<version>","chip":"ESP8266" once with "Fry Firmware" and IMPROV, or has "set_wg" (a lab build), and web manifests
that do not say the release's version. Then it writes, and only then: the sha256 text of the ESP8266 part in both manifests (the files
keep their formatting; running it again is a no-op) and the RELEASE_ESP8266 line of tools/check_flasher_assets.py and of release-fw.yml's
flasher-assets job. Then run the flasher tests and tools/check_flasher_assets.py --expect-version X.Y.Z (RELEASE-RUNBOOK.md section 5).
"""
import argparse
import hashlib
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_flasher_assets as gates  # noqa: E402

HELD_SHA256 = "3f0c56c910bc16bd00ee6c08f6da3ed595b4d3ebe2e6cd7359bfb34aafe8f123"  # fw/hold/firmware-esp8266.bin, 0.3.3
MANIFESTS = ("manifest.json", "manifest-fry.json")
PART_PATH = "fw/firmware-esp8266.bin"
PIN_LINE = re.compile(r'^( *)RELEASE_ESP8266 = \{"sha256": "[0-9a-f]*", "size": \d+\}(.*)$', re.M)


def die(msg):
    sys.exit("refresh_esp8266_manifest_sha: " + msg)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--release-manifest", required=True,
                    help="the release's own manifest.json (gh release download fw-vX.Y.Z -p manifest.json), NOT docs/flash/fw/manifest.json")
    ap.add_argument("--release-size", required=True, type=int, help="the size in bytes of the published firmware-esp8266.bin asset")
    ap.add_argument("--flash-dir", default=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "docs", "flash"))
    a = ap.parse_args(argv)
    flash = os.path.abspath(a.flash_dir)
    root = os.path.dirname(os.path.dirname(flash))
    pin_files = [os.path.join(root, "tools", "check_flasher_assets.py"), os.path.join(root, ".github", "workflows", "release-fw.yml")]

    try:
        release = gates.load_json(a.release_manifest)
    except (OSError, ValueError) as e:
        die("--release-manifest %s: %s" % (a.release_manifest, e))
    if not isinstance(release, dict) or release.get("channel") != "prod" or release.get("olostep_kill") is not False:
        die("%s: says channel=%r olostep_kill=%r, a prod release manifest must have channel 'prod' and olostep_kill false"
            % (a.release_manifest, release.get("channel") if isinstance(release, dict) else None,
               release.get("olostep_kill") if isinstance(release, dict) else None))
    entry = (release.get("builds") or {}).get("esp8266")
    want = entry.get("sha256") if isinstance(entry, dict) else None
    version = release.get("firmware_version")
    if not isinstance(want, str) or not re.fullmatch(r"[0-9a-f]{64}", want):
        die("%s has no builds.esp8266.sha256 (64 lower-case hex digits): is it the release's own manifest.json?" % a.release_manifest)
    if not isinstance(version, str) or not gates.VERSION_RE.fullmatch(version):
        die("%s: firmware_version %r is not a plain X.Y.Z" % (a.release_manifest, version))
    if a.release_size <= 0:
        die("--release-size must be the positive size of the published firmware-esp8266.bin")

    image = os.path.join(flash, "fw", "firmware-esp8266.bin")
    try:
        with open(image, "rb") as f:
            data = f.read()
    except OSError as e:
        die(str(e))
    new = hashlib.sha256(data).hexdigest()
    if new == HELD_SHA256:
        die("%s is still the held 0.3.3 image; copy the release's firmware-esp8266.bin there first" % image)
    if new != want:
        die("%s has sha256 %s, the release manifest says builds.esp8266.sha256 is %s: it is not the release's image" % (image, new, want))
    if len(data) != a.release_size:
        die("%s is %d bytes, the published asset is %d bytes" % (image, len(data), a.release_size))
    problem = gates.esp8266_image_problem(data)
    if problem:
        die("%s is not a valid ESP8266 whole-flash image: %s" % (image, problem))
    token = ('"fw":"%s","chip":"ESP8266"' % version).encode()
    for msg in gates.marker_problems(data, token, (b"Fry Firmware", b"IMPROV"), PART_PATH):
        die(msg)

    texts = {}
    for name in MANIFESTS:
        path = os.path.join(flash, name)
        with open(path, encoding="utf-8", newline="") as f:
            text = f.read()
        manifest = gates.load_json(path)
        if manifest.get("version") != version:
            die("%s says version %r, the release is %r: move the other files first (RELEASE-RUNBOOK.md section 5, steps 1-2)"
                % (name, manifest.get("version"), version))
        build = next((b for b in manifest["builds"] if b["chipFamily"] == "ESP8266"), None)
        if build is None or [p["path"] for p in build["parts"]] != [PART_PATH]:
            die("%s: the ESP8266 build does not point at %s (apply the unhold commit first)" % (name, PART_PATH))
        old = build["parts"][0]["sha256"]
        if old != new and text.count(old) != 1:
            die("%s: expected the old sha256 once, found %d" % (name, text.count(old)))
        texts[name] = (path, text, old)
    pins = {}
    for path in pin_files:
        try:
            with open(path, encoding="utf-8", newline="") as f:
                pins[path] = f.read()
        except OSError as e:
            die("cannot read %s to pin the release image there: %s" % (path, e))
        if len(PIN_LINE.findall(pins[path])) != 1:
            die("%s must carry exactly one RELEASE_ESP8266 line" % path)

    for name, (path, text, old) in texts.items():
        if old == new:
            print("%s: sha256 already %s" % (name, new))
            continue
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(text.replace(old, new))
        print("%s: sha256 %s -> %s" % (name, old, new))
    line = lambda m: '%sRELEASE_ESP8266 = {"sha256": "%s", "size": %d}%s' % (m.group(1), new, len(data), m.group(2))
    for path, text in pins.items():
        out = PIN_LINE.sub(line, text)
        if out == text:
            print("%s: RELEASE_ESP8266 already pinned" % path)
            continue
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(out)
        print("%s: RELEASE_ESP8266 = sha256 %s, %d bytes" % (path, new, len(data)))


if __name__ == "__main__":
    main()
