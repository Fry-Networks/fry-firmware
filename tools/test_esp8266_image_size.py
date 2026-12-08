#!/usr/bin/env python3
# The ESP8266 production image must fit its OTA path. ESP8266 has ONE flash slot and no rollback (a bad or
# oversized image is repaired only by a wired flash), and since 0.4.35 the prod OTA manifest carries it, so a
# size regression must fail CI before a release exists, not on a board.
#
#   python3 tools/test_esp8266_image_size.py                          # .pio/build/esp8266/firmware.bin
#   python3 tools/test_esp8266_image_size.py <path-to-firmware.bin>   # a specific image
#   FRY_REQUIRE_BUILT=1 python3 tools/test_esp8266_image_size.py ...  # a missing image is a FAILURE (CI build jobs)
#
# Without FRY_REQUIRE_BUILT a missing image is an explicit SKIP (exit 0), so the plain tool-test loops that never
# build firmware stay green; the CI build jobs set it right after `pio run -e esp8266`.
#
# Limits (env:esp8266 uses board_build.ldscript = eagle.flash.4m1m.ld):
#   * irom0_0_seg length 0xfeff0 = 1,044,464 B: the most flash-mapped code the linker accepts. firmware.bin holds
#     irom0 plus the small iram/dram initialisers, so firmware.bin >= the irom0 use and the bound below is the
#     conservative one.
#   * OTA staging: the Update class stages the new image after the running sketch (rounded up to a 4 KiB sector) and
#     before _FS_start. The sketch region is 0x000000.._FS_start-0x40200000 = 0x300000 (3 MiB) in this layout, so the
#     image fits only if roundup4k(size) + size <= 0x300000.
#   * margin: the image must stay at least MARGIN below the irom limit, so a normal feature does not turn the next
#     release into a linker failure or an unflashable image.
# The constants are pinned here AND compared with the linker script when the PlatformIO package is present, so they
# cannot drift from the SDK silently.
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_IMAGE = os.path.join(HERE, "..", ".pio", "build", "esp8266", "firmware.bin")

IROM_LIMIT = 0xFEFF0  # 1,044,464
SKETCH_REGION = 0x300000  # _FS_start (0x40500000) - 0x40200000
SECTOR = 0x1000
MARGIN = 64 * 1024

passed = 0
failed = 0


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print("  PASS  %s" % name)
    else:
        failed += 1
        print("  FAIL  %s  %s" % (name, detail))


def roundup(n, k):
    return (n + k - 1) // k * k


def problems_for(size):
    """Problems of an esp8266 firmware.bin of `size` bytes (empty list = fine)."""
    out = []
    if size <= 0:
        return ["the image is empty"]
    if size >= IROM_LIMIT:
        out.append("size %d is not below the irom0 limit %d" % (size, IROM_LIMIT))
    elif size > IROM_LIMIT - MARGIN:
        out.append("size %d leaves less than the %d B margin below the irom0 limit %d" % (size, MARGIN, IROM_LIMIT))
    if roundup(size, SECTOR) + size > SKETCH_REGION:
        out.append("size %d does not fit the OTA staging area (sketch + staged copy > %d)" % (size, SKETCH_REGION))
    return out


def find_ld():
    roots = [os.environ.get("PLATFORMIO_CORE_DIR"), os.path.join(os.path.expanduser("~"), ".platformio")]
    for root in roots:
        if not root:
            continue
        p = os.path.join(root, "packages", "framework-arduinoespressif8266", "tools", "sdk", "ld", "eagle.flash.4m1m.ld")
        if os.path.isfile(p):
            return p
    return None


def selftest():
    print("(a) the checker catches each defect (controls):")
    check("an empty image is rejected", problems_for(0) != [])
    check("an image at the irom0 limit is rejected", problems_for(IROM_LIMIT) != [])
    check("an image one byte over the irom0 limit is rejected", problems_for(IROM_LIMIT + 1) != [])
    check("an image inside the margin is rejected", problems_for(IROM_LIMIT - MARGIN + 1) != [])
    check("an image exactly MARGIN below the limit passes", problems_for(IROM_LIMIT - MARGIN) == [])
    check("a typical 520 KB image passes", problems_for(534432) == [])
    check("an image too big to stage next to itself is rejected", problems_for(SKETCH_REGION // 2 + SECTOR) != [])
    check("the staging bound is looser than the irom bound (irom is the binding limit)",
          roundup(IROM_LIMIT, SECTOR) + IROM_LIMIT <= SKETCH_REGION, (IROM_LIMIT, SKETCH_REGION))


def main():
    selftest()
    print("(b) the pinned limits match the SDK linker script:")
    ld = find_ld()
    if ld is None:
        print("  SKIP  eagle.flash.4m1m.ld not found in the PlatformIO packages (constants stay pinned)")
    else:
        text = open(ld, encoding="utf-8", errors="replace").read()
        m = re.search(r"irom0_0_seg\s*:\s*org\s*=\s*(0x[0-9a-fA-F]+)\s*,\s*len\s*=\s*(0x[0-9a-fA-F]+)", text)
        fs = re.search(r"_FS_start\s*=\s*(0x[0-9a-fA-F]+)", text)
        check("irom0_0_seg length is %d" % IROM_LIMIT, bool(m) and int(m.group(2), 16) == IROM_LIMIT,
              m.group(0) if m else "no irom0_0_seg line")
        check("_FS_start - 0x40200000 is %#x" % SKETCH_REGION, bool(fs) and int(fs.group(1), 16) - 0x40200000 == SKETCH_REGION,
              fs.group(0) if fs else "no _FS_start line")

    print("(c) the built esp8266 production image:")
    image = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.abspath(DEFAULT_IMAGE)
    if not os.path.isfile(image):
        if os.environ.get("FRY_REQUIRE_BUILT") == "1":
            check("the image exists (FRY_REQUIRE_BUILT=1)", False, image)
        else:
            print("  SKIP  %s is not built (run `pio run -e esp8266`; CI sets FRY_REQUIRE_BUILT=1)" % image)
    else:
        size = os.path.getsize(image)
        print("  esp8266 image: %d bytes; irom0 limit %d; headroom %d bytes (%.1f%% of the limit); margin required %d"
              % (size, IROM_LIMIT, IROM_LIMIT - size, 100.0 * (IROM_LIMIT - size) / IROM_LIMIT, MARGIN))
        probs = problems_for(size)
        check("size %d is below %d with at least %d B margin" % (size, IROM_LIMIT, MARGIN), size <= IROM_LIMIT - MARGIN,
              "; ".join(probs))
        check("the image fits the OTA staging area next to the running sketch",
              roundup(size, SECTOR) + size <= SKETCH_REGION, "; ".join(probs))

    print("%d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
