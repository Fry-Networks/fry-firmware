#!/usr/bin/env python3
"""Offline test of tools/check_clean_build.py (review B5 F1): the fresh-worktree rule, the environment it drops, the content check, `verify` and the docs.

A fake `pio` writes a firmware.bin per env, so no toolchain is needed: the test exercises the real `build` / `verify` / `stamps` commands on a throwaway git
repository. Usage: python3 tools/test_check_clean_build.py [repo-root]. Prints `N passed, M failed`; exit 1 on any failure.
"""
import os
import re
import stat
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.dirname(HERE)
TOOL = os.path.join(ROOT, "tools", "check_clean_build.py")
passed = 0
failed = 0

# the stand-in for `pio`: `run -e ENV` writes .pio/build/ENV/firmware.bin (version string, the display literals unless FAKE_PIO_STALE, and the value of
# PLATFORMIO_BUILD_CACHE_DIR / FRY_API_TOKEN as the child saw them); it refuses to build into a directory that exists already
FAKE_PIO = """#!%s
import os, re, sys
if sys.argv[1:] == ["--version"]:
    print("PlatformIO Core, version 0.0.fake")
    sys.exit(0)
assert sys.argv[1] == "run" and sys.argv[2] == "-e"
env = sys.argv[3]
d = os.path.join(os.getcwd(), ".pio", "build", env)
if os.path.exists(d):
    print("fake pio: %%s exists before the build" %% d)
    sys.exit(3)
os.makedirs(d)
ver = re.search(r"FRY_FIRMWARE_VERSION='\\"([^\\"]+)\\"'", open("platformio.ini").read()).group(1)
src = "lib/fry_ui/display_boot_policy.cpp"
lits = re.findall(r'"([^"\\n]{6,})"', open(src).read()) if os.path.isfile(src) else []
lits = [x for x in lits if not x.endswith((".h", ".cpp"))]
if os.environ.get("FAKE_PIO_STALE"):
    lits = lits[:-1]
body = b"\\x00" + ver.encode() + b"\\x00" + b"|".join(x.encode() for x in lits)
body += b"|CACHE=" + os.environ.get("PLATFORMIO_BUILD_CACHE_DIR", "none").encode() + b"|TOKEN=" + os.environ.get("FRY_API_TOKEN", "none").encode()
body += b"|CORE=" + os.environ.get("PLATFORMIO_CORE_DIR", "none").encode() + b"|ENV=" + env.encode()
open(os.path.join(d, "firmware.bin"), "wb").write(body)
if env.startswith("esp32"):
    open(os.path.join(d, "bootloader.bin"), "wb").write(b"boot" + env.encode())
"""

DISPLAY_SRC = '''#include "display_boot_policy.h"
const char* scope(int i) { return i ? "Off(cached)" : "I2cDefault(spi-tried)"; }
const char* scope2() { return "I2cDefault(spi-store-failed)"; }  // the newest literal
// "not a literal at all, a comment"
const char* fmt() { return " scope=%s pins=%s idle=%s recover=%d"; }
const char* dash() { return "?!"; }  // too short to be a stamp
'''


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print("  PASS  %s" % name)
    else:
        failed += 1
        print("  FAIL  %s  %s" % (name, detail))


def sh(cmd, **kw):
    p = subprocess.run(cmd, capture_output=True, text=True, **kw)
    return p.returncode, p.stdout + p.stderr


def tool(args, env=None):
    return sh([sys.executable, "-I", TOOL] + args, env=env)


def make_repo(base, ini_extra="", display=True):
    repo = os.path.join(base, "repo")
    os.makedirs(os.path.join(repo, "lib", "fry_ui"))
    with open(os.path.join(repo, "platformio.ini"), "w", encoding="utf-8") as f:
        f.write("[env]\nbuild_flags = -DFRY_FIRMWARE_VERSION='\"9.9.9\"'\n" + ini_extra)
    if display:
        with open(os.path.join(repo, "lib", "fry_ui", "display_boot_policy.cpp"), "w", encoding="utf-8") as f:
            f.write(DISPLAY_SRC)
    else:
        with open(os.path.join(repo, "lib", "fry_ui", "other.h"), "w", encoding="utf-8") as f:
            f.write("// an older revision: no display boot policy yet\n")
    g = ["git", "-C", repo, "-c", "user.email=t@example.invalid", "-c", "user.name=t", "-c", "commit.gpgsign=false"]
    sh(["git", "init", "-q", repo])
    sh(g + ["add", "."])
    sh(g + ["commit", "-q", "-m", "x"])
    return repo


def main():
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import check_clean_build as C  # noqa: E402

    print("units:")
    env, dropped = C.build_environment({"PATH": "/bin", "HOME": "/h", "PLATFORMIO_BUILD_CACHE_DIR": "/c", "PLATFORMIO_BUILD_FLAGS": "-DX", "PLATFORMIO_SRC_BUILD_FLAGS": "-DY",
                                        "PLATFORMIO_CORE_DIR": "/core", "FRY_API_TOKEN": "t", "FRY_TEST_FAULT": "1", "FRY_OLOSTEP_DIR": "/o"})
    check("the build environment drops the build cache, build flags, FRY_API_TOKEN and every FRY_* variable and keeps PATH / HOME / the core dir",
          set(env) == {"PATH", "HOME", "PLATFORMIO_CORE_DIR"} and dropped == sorted(["PLATFORMIO_BUILD_CACHE_DIR", "PLATFORMIO_BUILD_FLAGS", "PLATFORMIO_SRC_BUILD_FLAGS",
                                                                                  "FRY_API_TOKEN", "FRY_TEST_FAULT", "FRY_OLOSTEP_DIR"]), (env, dropped))
    with tempfile.TemporaryDirectory(prefix="ccb-") as td:
        for name, body in (("platformio.ini", "[platformio]\n; build_cache_dir = /commented\nbuild_cache_dir = /shared/cache\n"), ("platformio.boards.ini", "[env:x]\n")):
            with open(os.path.join(td, name), "w", encoding="utf-8") as f:
                f.write(body)
        check("a build_cache_dir line is found in platformio*.ini, a commented one is not", C.ini_cache_lines(td) == [("platformio.ini", "build_cache_dir = /shared/cache")], C.ini_cache_lines(td))
    lits = C.c_literals('#include "a.h"\nf("x%s" "y\\n"); // "no"\n/* "no" */ g(\'"\', "z\\"q");\n')
    check("c_literals concatenates adjacent literals, unescapes, skips comments and the char literal '\"'", lits == ["a.h", "x%sy", "z\"q"], lits)
    real = C.stamp_literals(ROOT)
    check("the stamp literals of the real display policy include the newest scope names and no #include name",
          "I2cDefault(spi-store-failed)" in real and "Off(cached)" in real and "I2cDefault(spi-tried)" in real and not any(x.endswith(".h") for x in real) and len(real) >= 5, real)
    img = b"\x00" + "|".join(real).encode()
    check("an image with every literal has no problem", C.stamp_problems("esp32", img, real) == [])
    stale = img.replace(b"I2cDefault(spi-store-failed)", b"")
    check("an image from before the fix (no spi-store-failed) is reported on every display env",
          all(C.stamp_problems(e, stale, real) == ["I2cDefault(spi-store-failed)"] for e in C.DISPLAY_ENVS), [C.stamp_problems(e, stale, real) for e in C.DISPLAY_ENVS])
    check("a non-display env (esp32c3, esp8266, esp8266_lab) is not judged", all(C.stamp_problems(e, b"x", real) == [] for e in ("esp32c3", "esp8266", "esp8266_lab")))
    check("all seven release / bench envs are known and the four display ones are a subset", len(C.ALL_ENVS) == 7 and set(C.DISPLAY_ENVS) <= set(C.ALL_ENVS))

    print("the real commands on a throwaway repository (fake pio):")
    scratch = tempfile.TemporaryDirectory(prefix="ccb-it-")
    base = scratch.name
    try:
        repo = make_repo(base)
        pio = os.path.join(base, "fakepio.py")
        with open(pio, "w", encoding="utf-8") as f:
            f.write(FAKE_PIO % sys.executable)
        os.chmod(pio, os.stat(pio).st_mode | stat.S_IXUSR)
        dirty_env = dict(os.environ, PLATFORMIO_BUILD_CACHE_DIR="/shared/cache", FRY_API_TOKEN="SECRET-TOKEN", PLATFORMIO_CORE_DIR="/core")
        out1, work1 = os.path.join(base, "out1"), os.path.join(base, "work1")
        rc, text = tool(["build", "--repo", repo, "--pio", pio, "--work", work1, "--out", out1, "--envs", "esp32,esp8266,esp32c3"], env=dirty_env)
        check("build of three envs exits 0 and writes PROVENANCE.txt", rc == 0 and os.path.isfile(os.path.join(out1, "PROVENANCE.txt")), (rc, text[-300:]))
        check("build prints the NAMES of the variables it dropped, never a value", "FRY_API_TOKEN" in text and "PLATFORMIO_BUILD_CACHE_DIR" in text and "SECRET-TOKEN" not in text, text[-300:])
        fw = open(os.path.join(out1, "esp32", "firmware.bin"), "rb").read()
        check("the child process saw neither the build cache nor FRY_API_TOKEN, and kept the core dir", b"CACHE=none" in fw and b"TOKEN=none" in fw and b"CORE=/core" in fw, fw[-80:])
        check("firmware.bin and, where the env has one, bootloader.bin are copied",
              os.path.isfile(os.path.join(out1, "esp32", "bootloader.bin")) and not os.path.exists(os.path.join(out1, "esp8266", "bootloader.bin")))
        prov = open(os.path.join(out1, "PROVENANCE.txt"), encoding="utf-8").read()
        head = sh(["git", "-C", repo, "rev-parse", "HEAD"])[1].strip()
        check("PROVENANCE.txt names the commit, says no build cache and a fresh work tree, and has one sha256 + size line per file",
              ("commit " + head) in prov and "build_cache off" in prov and "work_tree fresh" in prov and len(re.findall(r"^file \S+ sha256 [0-9a-f]{64} size \d+$", prov, re.M)) == 5, prov)
        check("PROVENANCE.txt is a v2 record: `envs` lists what was asked for, `status checks PASS`, and it says the images carry no API token (B6-6)",
              prov.startswith("fry clean-build provenance v2\n") and re.search(r"^envs esp32,esp8266,esp32c3$", prov, re.M) is not None and re.search(r"^status checks PASS$", prov, re.M) is not None
              and re.search(r"^api_token none .*never release assets", prov, re.M) is not None, prov[:400])
        rc, text = tool(["build", "--repo", repo, "--pio", pio, "--work", work1, "--out", os.path.join(base, "out-again"), "--envs", "esp32"])
        check("a work directory that exists (built in before) is REFUSED", rc == 2 and "REFUSED" in text and "exists" in text, (rc, text[-200:]))
        rc, text = tool(["build", "--repo", repo, "--pio", pio, "--work", os.path.join(base, "work-new"), "--out", out1, "--envs", "esp32"])
        check("an output directory that is not empty is REFUSED", rc == 2 and "REFUSED" in text, (rc, text[-200:]))
        rc, text = tool(["build", "--repo", repo, "--pio", pio, "--work", os.path.join(base, "work-rev"), "--out", os.path.join(base, "out-rev"), "--rev", "nope", "--envs", "esp32"])
        check("an unknown revision is REFUSED", rc == 2 and "not a commit" in text, (rc, text[-200:]))
        rc, text = tool(["build", "--repo", repo, "--pio", pio, "--work", os.path.join(base, "work-env"), "--out", os.path.join(base, "out-env"), "--envs", "esp33"])
        check("an unknown env is REFUSED before anything is created", rc == 2 and not os.path.exists(os.path.join(base, "work-env")), (rc, text[-200:]))
        out2, work2 = os.path.join(base, "out2"), os.path.join(base, "work2")
        rc, text = tool(["build", "--repo", repo, "--pio", pio, "--work", work2, "--out", out2, "--envs", "esp32,esp8266,esp32c3"], env=dirty_env)
        check("a second build in another fresh work tree succeeds", rc == 0, (rc, text[-200:]))
        prov1 = os.path.join(out1, "PROVENANCE.txt")
        rc, text = tool(["verify", "--provenance", prov1, "--bin", out2])
        check("verify: the second build equals the first provenance (reproducible) and says ALL MATCH", rc == 0 and "ALL MATCH" in text, (rc, text[-300:]))
        # review B11 F7: a line the parser cannot read must never be a file that is silently not checked (every case below ships a file that DIFFERS from the record it names)
        boot_line = next(ln for ln in prov.splitlines() if ln.startswith("file esp32/bootloader.bin "))
        part_line = next(ln for ln in prov.splitlines() if ln.startswith("file esp8266/firmware.bin "))
        sha_b = boot_line.split()[3]
        tampered = os.path.join(base, "bundle-tampered")
        for e in ("esp32", "esp8266", "esp32c3"):
            os.makedirs(os.path.join(tampered, e))
            for name in os.listdir(os.path.join(out2, e)):
                with open(os.path.join(out2, e, name), "rb") as f_in, open(os.path.join(tampered, e, name), "wb") as f_out:
                    f_out.write(f_in.read() if not ((e, name) in (("esp32", "bootloader.bin"), ("esp8266", "firmware.bin"))) else b"TAMPERED" * 20)
        rc, text = tool(["verify", "--provenance", prov1, "--bin", tampered])
        check("verify (control for the B11 F7 cases): the intact record against a tampered esp32 bootloader / esp8266 firmware is MISMATCH, exit 1",
              rc == 1 and "MISMATCH esp32/bootloader.bin" in text and "MISMATCH esp8266/firmware.bin" in text and "ALL MATCH" not in text, (rc, text[-300:]))
        crlf = os.path.join(base, "PROVENANCE-crlf.txt")
        with open(crlf, "w", encoding="utf-8", newline="") as f:
            f.write(prov.replace("\n", "\r\n"))
        rc, text = tool(["verify", "--provenance", crlf, "--bin", out2])
        check("verify reads a CRLF record (B11 C12): ALL MATCH, exit 0", rc == 0 and "ALL MATCH" in text, (rc, text[-200:]))
        for name, newprov, want in (
                ("C03: an UPPER-CASE sha on the bootloader line", prov.replace(boot_line, boot_line.replace(sha_b, sha_b.upper())), "does not match its format"),
                ("C04: a double space after sha256 on the esp8266 firmware line", prov.replace(part_line, part_line.replace("sha256 ", "sha256  ")), "does not match its format"),
                ("a hash cut short by a truncated copy (40 hex digits)", prov.replace(boot_line, boot_line.replace(sha_b, sha_b[:40])), "does not match its format"),
                ("a size that is not a number", prov.replace(boot_line, re.sub(r"size \d+$", "size 12x", boot_line)), "does not match its format"),
                ("a file line with a leading space", prov.replace(boot_line, " " + boot_line), "is not a line this tool writes"),
                ("a file line with a trailing space", prov.replace(boot_line, boot_line + " "), "does not match its format"),
                ("`FILE` in capitals", prov.replace(boot_line, "FILE" + boot_line[4:]), "is not a line this tool writes"),
                ("an unknown line (`files` for `file`)", prov.replace(boot_line, "files" + boot_line[4:]), "is not a line this tool writes"),
                ("a comment line", prov + "# checked by hand\n", "is not a line this tool writes"),
                ("a repeated `status` line (C05: a later PASS must not override an earlier FAILED)", prov + "status checks PASS\n", "repeats the single-valued `status` line"),
                ("a repeated `commit` line", prov + "commit " + "a" * 40 + "\n", "repeats the single-valued `commit` line"),
                ("a commit that is not a full hash", re.sub(r"^commit [0-9a-f]+$", "commit abc123", prov, flags=re.M), "does not match its format"),
                ("a `status` line that says neither PASS nor FAILED", prov.replace("status checks PASS", "status ok"), "does not match its format"),
                ("an `envs` line with an empty entry", re.sub(r"^envs .*$", "envs esp32,,esp8266", prov, flags=re.M), "does not match its format"),
                ("a file line whose env is `..`", prov + "file ../x sha256 " + "0" * 64 + " size 1\n", "names a path component")):
            bad_prov = os.path.join(base, "PROVENANCE-bad.txt")
            with open(bad_prov, "w", encoding="utf-8", newline="") as f:
                f.write(newprov)
            rc, text = tool(["verify", "--provenance", bad_prov, "--bin", tampered])
            check("verify REFUSES (exit 2) a record with %s: the tampered files are not waved through" % name,
                  rc == 2 and want in text and "unreadable line(s)" in text and "ALL MATCH" not in text and "MISMATCH" not in text, (rc, text[-300:]))
        rc, text = tool(["verify", "--provenance", prov1, "--bin", out2, "--envs", "esp32"])
        check("verify --envs still works on the intact record (the strict parser does not change the judgement)", rc == 0 and "ALL MATCH" in text, (rc, text[-200:]))
        bundle4 = os.path.join(base, "bundle-partitions-only")  # (B11 C11) an env directory with only partitions.bin is a shipped env the record does not cover
        for e in ("esp32", "esp8266", "esp32c3"):
            os.makedirs(os.path.join(bundle4, e))
            for name in os.listdir(os.path.join(out2, e)):
                with open(os.path.join(out2, e, name), "rb") as f_in, open(os.path.join(bundle4, e, name), "wb") as f_out:
                    f_out.write(f_in.read())
        os.makedirs(os.path.join(bundle4, "esp32s3"))
        with open(os.path.join(bundle4, "esp32s3", "partitions.bin"), "wb") as f:
            f.write(b"a table nobody recorded")
        rc, text = tool(["verify", "--provenance", prov1, "--bin", bundle4])
        check("verify flags an env directory that holds only partitions.bin (B11 C11): UNCOVERED esp32s3, exit 1, never ALL MATCH",
              rc == 1 and "UNCOVERED esp32s3: esp32s3/partitions.bin is shipped" in text and "ALL MATCH" not in text, (rc, text[-300:]))
        shipped = os.path.join(base, "shipped")
        for e in ("esp32", "esp8266", "esp32c3"):
            os.makedirs(os.path.join(shipped, "9.9.9-" + e))
            for name in os.listdir(os.path.join(out1, e)):
                with open(os.path.join(out1, e, name), "rb") as f:
                    data = f.read()
                with open(os.path.join(shipped, "9.9.9-" + e, name), "wb") as f:
                    f.write(data)
        rc, text = tool(["verify", "--provenance", prov1, "--bin", shipped, "--prefix", "9.9.9-"])
        check("verify finds the shipped layout <prefix><env>/<file>", rc == 0 and "ALL MATCH" in text, (rc, text[-300:]))
        rc, text = tool(["verify", "--provenance", prov1, "--bin", shipped, "--prefix", "9.9.9-", "--envs", "esp8266"])
        check("verify --envs judges only the named envs", rc == 0 and "esp32/" not in text and "1 file(s)" in text, (rc, text[-200:]))
        with open(os.path.join(shipped, "9.9.9-esp32", "firmware.bin"), "ab") as f:
            f.write(b"!")
        rc, text = tool(["verify", "--provenance", prov1, "--bin", shipped, "--prefix", "9.9.9-"])
        check("verify: a shipped image that differs from the clean build is a MISMATCH (exit 1) and names both shas", rc == 1 and "MISMATCH esp32/firmware.bin" in text and "1 problem(s)" in text and "DIFFER" not in text, (rc, text[-300:]))
        with open(os.path.join(shipped, "9.9.9-esp32", "firmware.bin"), "wb") as f:
            f.write(open(os.path.join(out1, "esp32", "firmware.bin"), "rb").read().replace(b"I2cDefault(spi-store-failed)", b"I2cDefault(spi-STALE-------)"))
        rc, text = tool(["verify", "--provenance", prov1, "--bin", shipped, "--prefix", "9.9.9-"])
        check("verify: an image of the SAME SIZE built from older code (one literal changed, same length) is a MISMATCH", len(b"I2cDefault(spi-store-failed)") == len(b"I2cDefault(spi-STALE-------)") and rc == 1 and "MISMATCH esp32/firmware.bin" in text, (rc, text[-300:]))
        os.rename(os.path.join(shipped, "9.9.9-esp8266", "firmware.bin"), os.path.join(shipped, "9.9.9-esp8266", "firmware.moved"))
        rc, text = tool(["verify", "--provenance", prov1, "--bin", shipped, "--prefix", "9.9.9-", "--envs", "esp8266"])
        check("verify: a missing shipped file is reported (exit 1)", rc == 1 and "MISSING  esp8266/firmware.bin" in text, (rc, text[-300:]))
        rc, text = tool(["verify", "--provenance", os.path.join(base, "none.txt"), "--bin", shipped])
        check("verify: an unreadable provenance is REFUSED (exit 2)", rc == 2, (rc, text[-200:]))
        stale_env = dict(os.environ, FAKE_PIO_STALE="1")
        rc, text = tool(["build", "--repo", repo, "--pio", pio, "--work", os.path.join(base, "work-stale"), "--out", os.path.join(base, "out-stale"), "--envs", "esp32,esp8266"], env=stale_env)
        check("build: an esp32 image lacking a display literal fails the content check (exit 1), the esp8266 image is not judged",
              rc == 1 and "FAIL esp32: stale objects?" in text and "FAIL esp8266" not in text, (rc, text[-300:]))
        prov_stale = os.path.join(base, "out-stale", "PROVENANCE.txt")
        stale_txt = open(prov_stale, encoding="utf-8").read()
        check("...and its PROVENANCE.txt says `status checks FAILED`", re.search(r"^status checks FAILED \(1 problem\(s\)\)$", stale_txt, re.M) is not None, stale_txt[-200:])
        rc, text = tool(["verify", "--provenance", prov_stale, "--bin", os.path.join(base, "out-stale")])
        check("verify honours the failed-build marker: the files of a build that failed its own checks are REFUSED (exit 2), not `ALL MATCH` against themselves",
              rc == 2 and "did not pass its own checks" in text and "ALL MATCH" not in text, (rc, text[-300:]))
        v1 = os.path.join(base, "PROVENANCE-v1.txt")
        with open(v1, "w", encoding="utf-8") as f:
            f.write(re.sub(r"^(envs|status|api_token) .*\n", "", prov.replace("provenance v2", "provenance v1"), flags=re.M))
        rc, text = tool(["verify", "--provenance", v1, "--bin", out1])
        check("verify REFUSES a v1 record (no envs / status lines: a partial or failed build could not be told apart)", rc == 2 and "not a v2 provenance" in text, (rc, text[-300:]))
        trunc = os.path.join(base, "PROVENANCE-trunc.txt")
        with open(trunc, "w", encoding="utf-8") as f:
            f.write("".join(ln for ln in prov.splitlines(True) if not ln.startswith("file esp8266/")))
        rc, text = tool(["verify", "--provenance", trunc, "--bin", out1])
        check("verify flags an env the build asked for that the record does not hold (a truncated record): NOT IN PROVENANCE, exit 1", rc == 1 and "NOT IN PROVENANCE esp8266" in text, (rc, text[-300:]))
        bundle2 = os.path.join(base, "bundle-no8266")  # (review B8 F4) a bundle that does not ship the env either: NOT IN PROVENANCE alone must carry the exit code
        for e in ("esp32", "esp32c3"):
            os.makedirs(os.path.join(bundle2, e))
            for name in os.listdir(os.path.join(out1, e)):
                with open(os.path.join(out1, e, name), "rb") as f_in, open(os.path.join(bundle2, e, name), "wb") as f_out:
                    f_out.write(f_in.read())
        rc, text = tool(["verify", "--provenance", trunc, "--bin", bundle2])
        check("verify: a truncated record and a bundle without that env: NOT IN PROVENANCE alone makes it exit 1 (no UNCOVERED to carry it) and it never says ALL MATCH",
              rc == 1 and "NOT IN PROVENANCE esp8266" in text and "UNCOVERED" not in text and "ALL MATCH" not in text, (rc, text[-300:]))
        bundle3 = os.path.join(base, "bundle-prefixed-flat-copy")  # (review B9 F3) the prefixed asset is MISSING and a stale matching copy sits flat next to the bundle
        for d in ("0.9-esp32", "esp8266"):
            os.makedirs(os.path.join(bundle3, d))
            src_env = "esp32" if d == "0.9-esp32" else "esp8266"
            for name in os.listdir(os.path.join(out1, src_env)):
                with open(os.path.join(out1, src_env, name), "rb") as f_in, open(os.path.join(bundle3, d, name), "wb") as f_out:
                    f_out.write(f_in.read())
        rc, text = tool(["verify", "--provenance", prov1, "--bin", bundle3, "--prefix", "0.9-", "--envs", "esp32,esp8266"])
        check("verify: a missing PREFIXED shipped asset is MISSING (exit 1) even when a matching flat copy sits next to the bundle: no flat fallback, never ALL MATCH",
              rc == 1 and "MISSING  esp8266/firmware.bin" in text and "OK       esp8266/" not in text and "OK       esp32/firmware.bin" in text and "ALL MATCH" not in text and "problem(s)" in text and "DIFFER" not in text, (rc, text[-400:]))
        rc, text = tool(["verify", "--provenance", prov1, "--bin", out1, "--envs", "esp32,esp9999"])
        check("verify --envs naming an env the provenance does not cover is flagged (exit 1), the others are still judged", rc == 1 and "NOT IN PROVENANCE esp9999" in text and "OK       esp32/firmware.bin" in text, (rc, text[-300:]))
        os.makedirs(os.path.join(shipped, "9.9.9-esp32s3"))
        with open(os.path.join(shipped, "9.9.9-esp32s3", "firmware.bin"), "wb") as f:
            f.write(b"an image nobody recorded")
        rc, text = tool(["verify", "--provenance", prov1, "--bin", shipped, "--prefix", "9.9.9-", "--envs", "esp8266"])
        check("verify --envs esp8266 does not judge an unrelated shipped env", "UNCOVERED" not in text, (rc, text[-300:]))
        with open(os.path.join(shipped, "9.9.9-esp32", "firmware.bin"), "wb") as f:
            f.write(open(os.path.join(out1, "esp32", "firmware.bin"), "rb").read())
        os.rename(os.path.join(shipped, "9.9.9-esp8266", "firmware.moved"), os.path.join(shipped, "9.9.9-esp8266", "firmware.bin"))
        os.makedirs(os.path.join(shipped, "base-0.4.34-esp32"))  # another bundle in the same directory (another prefix): not this provenance's business
        with open(os.path.join(shipped, "base-0.4.34-esp32", "firmware.bin"), "wb") as f:
            f.write(b"a baseline image")
        rc, text = tool(["verify", "--provenance", prov1, "--bin", shipped, "--prefix", "9.9.9-"])
        check("verify flags a shipped env the provenance does not cover (UNCOVERED, exit 1) even when every recorded file matches; a directory of another prefix is not judged",
              rc == 1 and "UNCOVERED esp32s3" in text and "OK       esp32/firmware.bin" in text and "base-0.4.34" not in text and text.count("UNCOVERED") == 1, (rc, text[-300:]))
        rc, text = tool(["build", "--repo", repo, "--pio", pio, "--work", os.path.join(base, "work-ver"), "--out", os.path.join(base, "out-ver"), "--envs", "esp32", "--expect-version", "1.2.3"])
        check("build: an image without the expected version string fails (exit 1)", rc == 1 and "version string 1.2.3 is not in firmware.bin" in text, (rc, text[-200:]))
        rc, text = tool(["stamps", "--repo", repo, "--env", "esp32", os.path.join(out1, "esp32", "firmware.bin")])
        check("stamps: a clean image passes", rc == 0 and "all present" in text, (rc, text[-200:]))
        with open(os.path.join(base, "old.bin"), "wb") as f:
            f.write(open(os.path.join(out1, "esp32", "firmware.bin"), "rb").read().replace(b"I2cDefault(spi-store-failed)", b""))
        rc, text = tool(["stamps", "--repo", repo, "--env", "esp32", os.path.join(base, "old.bin")])
        check("stamps: an image from before the fix fails and names the literal", rc == 1 and "I2cDefault(spi-store-failed)" in text, (rc, text[-200:]))
        os.makedirs(os.path.join(base, "third", "repo", ".pio", "build", "esp32"))  # a repository that tracks a build directory
        with open(os.path.join(base, "third", "repo", ".pio", "build", "esp32", "old.o"), "wb") as f:
            f.write(b"old object")
        repo3 = make_repo(os.path.join(base, "third"))
        rc, text = tool(["build", "--repo", repo3, "--pio", pio, "--work", os.path.join(base, "work-tracked"), "--out", os.path.join(base, "out-tracked"), "--envs", "esp32"])
        check("a fresh work tree that already has a .pio directory (tracked build objects) is REFUSED", rc == 2 and ".pio" in text, (rc, text[-200:]))
        os.makedirs(os.path.join(base, "older"))
        repo_old = make_repo(os.path.join(base, "older"), display=False)
        rc, text = tool(["build", "--repo", repo_old, "--pio", pio, "--work", os.path.join(base, "work-old"), "--out", os.path.join(base, "out-old"), "--envs", "esp32"])
        prov_old = open(os.path.join(base, "out-old", "PROVENANCE.txt"), encoding="utf-8").read() if rc == 0 else ""
        check("a revision with no display policy source (the 0.4.34 baseline) builds, and PROVENANCE.txt says the stamp check had nothing to check",
              rc == 0 and "stamps none: lib/fry_ui/display_boot_policy.cpp does not exist at this commit" in prov_old, (rc, text[-200:]))
        check("a revision that HAS the display policy source records how many literals were checked", re.search(r"^stamps \d+ literal\(s\) of lib/fry_ui/display_boot_policy\.cpp checked", prov, re.M) is not None, prov[-300:])
        os.makedirs(os.path.join(base, "second"))
        repo2 = make_repo(os.path.join(base, "second"), "\n[platformio]\nbuild_cache_dir = /shared/cache\n")
        rc, text = tool(["build", "--repo", repo2, "--pio", pio, "--work", os.path.join(base, "work-cache"), "--out", os.path.join(base, "out-cache"), "--envs", "esp32"])
        check("a platformio.ini that sets build_cache_dir is REFUSED", rc == 2 and "build cache" in text, (rc, text[-200:]))
        patch = os.path.join(base, "m.patch")
        with open(patch, "w", encoding="utf-8") as f:
            f.write("--- a/lib/fry_ui/display_boot_policy.cpp\n+++ b/lib/fry_ui/display_boot_policy.cpp\n@@ -4,3 +4,4 @@\n // \"not a literal at all, a comment\"\n"
                    " const char* fmt() { return \" scope=%s pins=%s idle=%s recover=%d\"; }\n"
                    " const char* dash() { return \"?!\"; }  // too short to be a stamp\n+const char* extra() { return \"a patched literal\"; }\n")
        rc, text = tool(["build", "--repo", repo, "--pio", pio, "--work", os.path.join(base, "work-patch"), "--out", os.path.join(base, "out-patch"), "--envs", "esp32", "--patch", patch])
        prov_p = open(os.path.join(base, "out-patch", "PROVENANCE.txt"), encoding="utf-8").read() if rc == 0 else ""
        check("build --patch applies the patch to the fresh tree and records its sha256 and that it is not a release image", rc == 0 and re.search(r"^patch sha256 [0-9a-f]{64} ", prov_p, re.M) is not None
              and "NOT a release image" in prov_p and b"a patched literal" in open(os.path.join(base, "out-patch", "esp32", "firmware.bin"), "rb").read(), (rc, text[-300:]))
        prov_patch = os.path.join(base, "out-patch", "PROVENANCE.txt")
        rc, text = tool(["verify", "--provenance", prov_patch, "--bin", os.path.join(base, "out-patch")])
        check("verify honours the patch marker: a provenance built with --patch is REFUSED (exit 2) without --allow-patch", rc == 2 and "built with a patch" in text and "NOT a release image" in text and "ALL MATCH" not in text, (rc, text[-300:]))
        rc, text = tool(["verify", "--provenance", prov_patch, "--bin", os.path.join(base, "out-patch"), "--allow-patch"])
        check("...and with --allow-patch it verifies and prints that it is a PATCHED BUILD (a mutant)", rc == 0 and "ALL MATCH" in text and "PATCHED BUILD" in text, (rc, text[-300:]))
    finally:
        scratch.cleanup()

    print("wiring and docs:")
    with open(os.path.join(ROOT, ".github", "workflows", "build.yml"), encoding="utf-8") as f:
        loop = re.search(r"for t in (.*?); do", f.read(), re.S)
    check("build.yml's PR tool-test loop runs test_check_clean_build", bool(loop) and "test_check_clean_build" in loop.group(1).replace("\\", " ").split())
    with open(os.path.join(ROOT, "docs", "BENCH-OTA.md"), encoding="utf-8") as f:
        bench_doc = f.read()
    check("BENCH-OTA.md: a bench image is built with check_clean_build.py (fresh worktree, no cache) and shipped files are verified against its provenance",
          "tools/check_clean_build.py build" in bench_doc and "tools/check_clean_build.py verify" in bench_doc and "Never in a tree that has been built before" in bench_doc)
    with open(TOOL, encoding="utf-8") as f:
        body = f.read()
    words = ("rm" + "tree", "os." + "remove", "un" + "link", "git " + "clean", "worktree " + "remove")  # (written in pieces: this file must not contain the needles itself)
    check("the tool never deletes anything (no tree removal, file removal, unlink, git clean or worktree removal)", not [w for w in words if w in body], [w for w in words if w in body])
    print("%d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
