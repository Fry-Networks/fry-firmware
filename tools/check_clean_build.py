#!/usr/bin/env python3
"""Build firmware images from a FRESH git worktree, record their provenance, and check that what is shipped is exactly that.

Why this exists (review B5 F1, fix round 3): four of the seven images of a release bundle were linked against an object left over in a long-lived
`.pio/build/<env>` tree. The wrapper `src/ui/lib_display_boot_policy.cpp` pulls the real code in with a macro include (`#include FRY_INC_LIB(...)`), which the
SCons dependency scanner cannot see, so after the library file changed the incremental build kept the old object, and `pio run -t clean` did not remove it.
The images were reproducible only in the sense that every build of that tree gave the same stale bytes. CI is not affected (it starts from a fresh checkout);
a hand-built release bundle or a bench image is. The rule is therefore structural: an image that is shipped or benched is built by `build` below, never in a
tree that has been built before, and `verify` compares what is shipped with what that build recorded.

  build   --out DIR --work DIR [--rev REV] [--envs a,b,...] [--patch FILE] [--expect-version V] [--pio PIO] [--repo DIR]
          `git worktree add --detach WORK REV` (WORK must not exist), no `.pio` in it, no build cache, no caller PLATFORMIO_* / FRY_* variables (only
          PLATFORMIO_CORE_DIR is kept), one `pio run -e ENV` per env, firmware.bin / bootloader.bin / partitions.bin copied to OUT/<env>/, a content
          check of the display policy literals, and OUT/PROVENANCE.txt (commit, tree, pio version, one sha256 + size line per file).
  verify  --provenance FILE --bin DIR [--prefix P] [--envs a,b] [--allow-patch]
          every file of the provenance exists at DIR/<P><env>/<name> (with the default empty prefix: DIR/<env>/<name>; never a flat fallback next to a prefixed bundle) with the recorded sha256 and size. Exit 1 on any difference,
          on an env the build asked for that the record does not hold, on an env named by --envs that it does not hold, and on a shipped
          DIR/<P><env>/firmware.bin that the record does not cover. REFUSED (exit 2) when the record is not a v2 record (no `envs` / `status` lines), when its
          status is not `checks PASS` (the build failed its own checks: its files prove nothing), or when it was built with --patch (a mutant, NOT a release
          image) unless --allow-patch says so (then it prints that it is a patched build).
          Build twice (two --work / --out pairs) and `verify` the second OUT against the first PROVENANCE.txt to show the build is reproducible.
          The images carry NO API token (the caller's FRY_* variables are dropped by design) and are never release assets: the release gate benches the
          bytes of the CI draft; this tool proves the source-to-bytes link of a token-less build.
  stamps  --repo DIR --env ENV IMAGE
          the content check alone: a display image must contain every string literal of lib/fry_ui/display_boot_policy.cpp (a stale object of an older
          version lacks the newer ones). It is a second layer, not a substitute for the fresh worktree: an object that differs only in logic passes it.

Nothing here deletes anything: a used WORK is yours to dispose of when you are done with it. Exit 0 = ok, 1 = a check failed, 2 = refused / bad usage.
"""
import argparse
import hashlib
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_REPO = os.path.dirname(HERE)
ALL_ENVS = ("esp8266", "esp8266_lab", "esp32c3", "esp32", "esp32_wroom32_lab", "esp32s3", "esp32-cyd-touch_hwtest")
DISPLAY_ENVS = ("esp32", "esp32_wroom32_lab", "esp32s3", "esp32-cyd-touch_hwtest")  # the envs that compile lib/fry_ui
STAMP_SOURCE = "lib/fry_ui/display_boot_policy.cpp"
KEEP_PIO = ("PLATFORMIO_CORE_DIR",)  # everything else PLATFORMIO_* (build cache, build flags, src filters, build dir) can change or reuse objects
FILES = ("firmware.bin", "bootloader.bin", "partitions.bin")
PROV_HEADER = "fry clean-build provenance v2"  # v2 adds the `envs`, `api_token` and `status` lines; verify refuses a record without them


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def build_environment(environ):
    """(env for pio, sorted names of the variables that were dropped): no caller PLATFORMIO_* (except the core dir) and no FRY_* variable."""
    keep, dropped = {}, []
    for k, v in environ.items():
        if (k.startswith("PLATFORMIO_") and k not in KEEP_PIO) or k.startswith("FRY_"):
            dropped.append(k)
        else:
            keep[k] = v
    return keep, sorted(dropped)


def ini_cache_lines(root):
    """[(file, line)] of every non-comment platformio*.ini line that sets a build cache directory."""
    hits = []
    for name in sorted(os.listdir(root)):
        if name.startswith("platformio") and name.endswith(".ini"):
            with open(os.path.join(root, name), encoding="utf-8") as f:
                for ln in f:
                    if ln.strip().startswith((";", "#")):
                        continue
                    if re.match(r"\s*build_cache_dir\b", ln):
                        hits.append((name, ln.strip()))
    return hits


def c_literals(text):
    """Every C string literal of a source text (adjacent literals concatenated, comments and char literals skipped, `\\n` dropped, `\\"` unescaped)."""
    out = []
    i, n = 0, len(text)
    cur = None
    while i < n:
        ch = text[i]
        if ch == "/" and text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
        elif ch == "/" and text.startswith("/*", i):
            j = text.find("*/", i + 2)
            i = n if j < 0 else j + 2
        elif ch == "'":
            i += 4 if text.startswith("\\", i + 1) else 3
        elif ch == '"':
            j = i + 1
            while j < n and text[j] != '"' and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            cur = (cur or "") + text[i + 1:j]
            i = j + 1
            k = i
            while k < n and text[k] in " \t\r\n":
                k += 1
            if k < n and text[k] == '"':
                i = k
                continue
            out.append(cur.replace('\\"', '"').replace("\\n", ""))
            cur = None
        else:
            i += 1
    return out


def stamp_literals(root):
    """The literals a display image must carry: those of the display policy source that are text (not `#include "x.h"`) and long enough to be one."""
    with open(os.path.join(root, STAMP_SOURCE), encoding="utf-8") as f:
        lits = c_literals(f.read())
    return sorted({x for x in lits if len(x) >= 6 and not re.search(r"\.(?:h|cpp)$", x)})


def stamp_problems(env, data, lits):
    """The literals missing from an image of `env` (only display envs are judged)."""
    if env not in DISPLAY_ENVS:
        return []
    return [x for x in lits if x.encode("utf-8") not in data]


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def read_version(root):
    with open(os.path.join(root, "platformio.ini"), encoding="utf-8") as f:
        m = re.search(r"FRY_FIRMWARE_VERSION='\"([^\"]+)\"'", f.read())
    return m.group(1) if m else None


def cmd_build(a):
    repo = os.path.abspath(a.repo)
    work, out = os.path.abspath(a.work), os.path.abspath(a.out)
    envs = [e for e in a.envs.split(",") if e] if a.envs else list(ALL_ENVS)
    bad = [e for e in envs if e not in ALL_ENVS]
    if bad:
        print("REFUSED: unknown env %s (known: %s)" % (",".join(bad), ",".join(ALL_ENVS)))
        return 2
    if os.path.lexists(work):
        print("REFUSED: %s exists. A work tree that has been built in before is exactly how stale objects get shipped: give a path that does not exist yet." % work)
        return 2
    if os.path.lexists(out) and (not os.path.isdir(out) or os.listdir(out)):
        print("REFUSED: %s exists and is not an empty directory" % out)
        return 2
    r = run(["git", "-C", repo, "rev-parse", "--verify", a.rev + "^{commit}"])
    if r.returncode != 0:
        print("REFUSED: %s is not a commit of %s" % (a.rev, repo))
        return 2
    commit = r.stdout.strip()
    tree = run(["git", "-C", repo, "rev-parse", commit + "^{tree}"]).stdout.strip()
    dirty = run(["git", "-C", repo, "status", "--porcelain"]).stdout.strip()
    if dirty:
        print("NOTE: %s has uncommitted changes; they are NOT in this build (it builds commit %s)" % (repo, commit[:12]))
    r = run(["git", "-C", repo, "worktree", "add", "--detach", work, commit])
    if r.returncode != 0:
        print("git worktree add failed: %s" % r.stderr.strip()[:300])
        return 2
    if os.path.lexists(os.path.join(work, ".pio")):
        print("REFUSED: the fresh work tree already has a .pio directory (a tracked build directory?)")
        return 2
    cache = ini_cache_lines(work)
    if cache:
        print("REFUSED: platformio*.ini sets a build cache (%s): objects could be reused" % cache[0][1])
        return 2
    patch_sha = None
    if a.patch:
        r = run(["git", "-C", work, "apply", os.path.abspath(a.patch)])
        if r.returncode != 0:
            print("REFUSED: the patch does not apply to %s: %s" % (commit[:12], r.stderr.strip()[:200]))
            return 2
        patch_sha = sha256_file(a.patch)
    env, dropped = build_environment(os.environ)
    print("building %d env(s) from commit %s in a fresh work tree; dropped from the environment (names only): %s"
          % (len(envs), commit[:12], ",".join(dropped) or "none"))
    expect = a.expect_version or read_version(work)
    if os.path.isfile(os.path.join(work, STAMP_SOURCE)):
        lits = stamp_literals(work)
        stamp_note = "stamps %d literal(s) of %s checked in every display image" % (len(lits), STAMP_SOURCE)
    else:  # an older revision (e.g. the 0.4.34 baseline) has no display policy: there is nothing to stamp
        lits = []
        stamp_note = "stamps none: %s does not exist at this commit" % STAMP_SOURCE
    print(stamp_note)
    os.makedirs(out, exist_ok=True)
    lines = []
    failed = 0
    for e in envs:
        bdir = os.path.join(work, ".pio", "build", e)
        if os.path.lexists(bdir):
            print("FAIL %s: %s existed before the build" % (e, bdir))
            failed += 1
            continue
        proc = subprocess.run([a.pio, "run", "-e", e], cwd=work, env=env)
        fw = os.path.join(bdir, "firmware.bin")
        if proc.returncode != 0 or not os.path.isfile(fw) or os.path.getsize(fw) == 0:
            print("FAIL %s: pio rc=%d, firmware.bin %s" % (e, proc.returncode, "missing/empty" if not os.path.isfile(fw) or os.path.getsize(fw) == 0 else "present"))
            failed += 1
            continue
        edir = os.path.join(out, e)
        os.makedirs(edir)
        for name in FILES:
            src = os.path.join(bdir, name)
            if os.path.isfile(src):
                with open(src, "rb") as f:
                    data = f.read()
                with open(os.path.join(edir, name), "wb") as f:
                    f.write(data)
                lines.append("file %s/%s sha256 %s size %d" % (e, name, hashlib.sha256(data).hexdigest(), len(data)))
                if name == "firmware.bin":
                    if expect and (b"\x00" + expect.encode() + b"\x00") not in data:
                        print("FAIL %s: the version string %s is not in firmware.bin" % (e, expect))
                        failed += 1
                    miss = stamp_problems(e, data, lits)
                    if miss:
                        print("FAIL %s: stale objects? the image lacks %d literal(s) of %s, e.g. %r" % (e, len(miss), STAMP_SOURCE, miss[0]))
                        failed += 1
    pio_version = run([a.pio, "--version"], env=env).stdout.strip()
    head = [PROV_HEADER, "commit %s" % commit, "tree %s" % tree, "pio %s" % pio_version, "build_cache off (PLATFORMIO_* dropped, no build_cache_dir in platformio*.ini)",
            "work_tree fresh (git worktree add --detach, no .pio, no .pio/build/<env> before each build)", "dropped_env %s" % (",".join(dropped) or "none"), stamp_note,
            "api_token none (FRY_* dropped by design: these images carry no API token and are never release assets; the release gate benches the CI draft's bytes)",
            "envs %s" % ",".join(envs)]
    if patch_sha:
        head.append("patch sha256 %s (applied to the fresh tree before the build: NOT a release image)" % patch_sha)
    head.append("status %s" % ("checks PASS" if not failed else "checks FAILED (%d problem(s))" % failed))
    with open(os.path.join(out, "PROVENANCE.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(head + lines) + "\n")
    print("%d file(s) recorded in %s/PROVENANCE.txt; %d env(s) failed" % (len(lines), out, failed))
    return 1 if failed else 0


# Every line of a record the tool wrote, by its first word(s) -> (the pattern the WHOLE line must match, may it appear once only). A line that is none of these, a line of a
# known kind that does not match its pattern (an upper-case sha, a double space, a hash cut short by a truncated copy) and a repeated single-valued line are all refused
# (review B11 F7): a line the parser cannot read must never be a file that is silently not checked.
HEX = r"[0-9a-f]"
PROV_LINES = (
    ("fry clean-build provenance v", re.compile(r"fry clean-build provenance v(?P<v>\d+)$"), True),
    ("commit ", re.compile(r"commit (?P<commit>%s{40}|%s{64})$" % (HEX, HEX)), True),
    ("tree ", re.compile(r"tree (?:%s{40}|%s{64})$" % (HEX, HEX)), True),
    ("pio ", re.compile(r"pio \S.*$"), True),
    ("build_cache ", re.compile(r"build_cache \S.*$"), True),
    ("work_tree ", re.compile(r"work_tree \S.*$"), True),
    ("dropped_env ", re.compile(r"dropped_env \S.*$"), True),
    ("stamps ", re.compile(r"stamps \S.*$"), True),
    ("api_token ", re.compile(r"api_token \S.*$"), True),
    ("envs ", re.compile(r"envs (?P<envs>[A-Za-z0-9_.-]+(?:,[A-Za-z0-9_.-]+)*)$"), True),
    ("patch sha256 ", re.compile(r"patch sha256 (?P<patch>%s{64})(?: .*)?$" % HEX), True),
    ("status ", re.compile(r"status (?P<status>checks PASS|checks FAILED \(\d+ problem\(s\)\))$"), True),
    ("file ", re.compile(r"file (?P<env>[A-Za-z0-9_.-]+)/(?P<name>[A-Za-z0-9_.-]+) sha256 (?P<sha>%s{64}) size (?P<size>\d+)$" % HEX), False),
)


def parse_provenance(path):
    """{"commit", "version", "status", "patch", "envs", "files": [(env, name, sha, size)], "problems": [str]}. problems: every line that is unknown, malformed or repeated."""
    info = {"commit": None, "version": 1, "status": None, "patch": None, "envs": None, "files": [], "problems": []}
    seen = set()
    with open(path, encoding="utf-8") as f:
        for n, ln in enumerate(f, 1):
            ln = ln.rstrip("\r\n")  # CRLF is fine; leading or trailing blanks are not
            if not ln:
                continue
            for key, rx, once in PROV_LINES:
                if ln.startswith(key):
                    break
            else:
                info["problems"].append("line %d is not a line this tool writes: %r" % (n, ln[:60]))
                continue
            m = rx.match(ln)
            if m is None:
                info["problems"].append("line %d starts like a `%s` line but does not match its format (a truncated or hand-edited record?): %r" % (n, key.strip(), ln[:70]))
                continue
            if once and key in seen:
                info["problems"].append("line %d repeats the single-valued `%s` line" % (n, key.strip()))
                continue
            seen.add(key)
            if key == "file ":
                if m.group("env") in (".", "..") or m.group("name") in (".", ".."):
                    info["problems"].append("line %d names a path component %r" % (n, ln[:60]))
                    continue
                info["files"].append((m.group("env"), m.group("name"), m.group("sha"), int(m.group("size"))))
            elif key == "commit ":
                info["commit"] = m.group("commit")
            elif key == "fry clean-build provenance v":
                info["version"] = int(m.group("v"))
            elif key == "status ":
                info["status"] = m.group("status")
            elif key == "patch sha256 ":
                info["patch"] = m.group("patch")
            elif key == "envs ":
                info["envs"] = m.group("envs").split(",")
    return info


def cmd_verify(a):
    try:
        info = parse_provenance(a.provenance)
    except OSError as ex:
        print("REFUSED: cannot read the provenance: %s" % ex)
        return 2
    if info["problems"]:
        for p_ in info["problems"][:8]:
            print("REFUSED: %s: %s" % (a.provenance, p_))
        print("REFUSED: %d unreadable line(s) in %s: every line must be one this tool wrote, in its exact format (a line that is skipped is a file that is not checked)"
              % (len(info["problems"]), a.provenance))
        return 2
    if not info["files"]:
        print("REFUSED: %s lists no files" % a.provenance)
        return 2
    if info["version"] < 2 or info["envs"] is None or info["status"] is None:
        print("REFUSED: %s is not a v2 provenance (no `envs` / `status` line, so a failed or partial build could not be told from a good one): re-stamp it with this tool" % a.provenance)
        return 2
    if info["status"] != "checks PASS":
        print("REFUSED: the build behind %s did not pass its own checks (status: %s): its files prove nothing" % (a.provenance, info["status"]))
        return 2
    if info["patch"]:
        if not a.allow_patch:
            print("REFUSED: %s was built with a patch (sha256 %s...): a mutant, NOT a release image. Pass --allow-patch only to check a NOT-FOR-RELEASE bundle" % (a.provenance, info["patch"][:12]))
            return 2
        print("NOTE: PATCHED BUILD (patch sha256 %s...): a mutant, not a release image" % info["patch"][:12])
    only = set(e for e in a.envs.split(",") if e) if a.envs else None
    bad = 0
    n = 0
    recorded = {env for env, name, _sha, _size in info["files"] if name == "firmware.bin"}
    for e in info["envs"]:
        if (only is None or e in only) and e not in recorded:
            print("NOT IN PROVENANCE %s: the build asked for it but the record holds no firmware.bin line for it" % e)
            bad += 1
    for e in sorted((only or set()) - set(info["envs"]) - recorded):
        print("NOT IN PROVENANCE %s: named by --envs, but the build did not cover it" % e)
        bad += 1
    shipped = sorted(d[len(a.prefix):] for d in os.listdir(a.bin) if d.startswith(a.prefix) and any(os.path.isfile(os.path.join(a.bin, d, n_)) for n_ in FILES)) if os.path.isdir(a.bin) else []
    for e in shipped:
        if (only is None or e in only) and e not in recorded:
            held = next(n_ for n_ in FILES if os.path.isfile(os.path.join(a.bin, a.prefix + e, n_)))
            print("UNCOVERED %s: %s%s/%s is shipped, but the provenance does not cover that env" % (e, a.prefix, e, held))
            bad += 1
    for env, name, sha, size in info["files"]:
        if only is not None and env not in only:
            continue
        n += 1
        # ONE candidate: <bin>/<prefix><env>/<name> (with the default empty prefix that is the flat <bin>/<env>/<name> layout of a build's own OUT). A flat copy
        # next to a prefixed bundle is NOT a fallback: a shipped asset that is missing must be reported missing, not matched by a stale copy (review B9 F3).
        path = os.path.join(a.bin, a.prefix + env, name)
        if not os.path.isfile(path):
            print("MISSING  %s/%s (looked in %s)" % (env, name, path))
            bad += 1
        elif os.path.getsize(path) != size or sha256_file(path) != sha:
            print("MISMATCH %s/%s: shipped %s (%d B), clean build of %s %s (%d B)" % (env, name, sha256_file(path)[:12], os.path.getsize(path), (info["commit"] or "?")[:12], sha[:12], size))
            bad += 1
        else:
            print("OK       %s/%s %s (%d B)" % (env, name, sha[:12], size))
    if n == 0:
        print("REFUSED: no file of --envs %s is in the provenance" % a.envs)
        return 2
    print("%d file(s) checked against the clean build of commit %s: %s" % (n, (info["commit"] or "?")[:12], "ALL MATCH" if not bad else "%d problem(s) (see the lines above)" % bad))
    return 1 if bad else 0


def cmd_stamps(a):
    try:
        lits = stamp_literals(a.repo)
        with open(a.image, "rb") as f:
            data = f.read()
    except OSError as ex:
        print("REFUSED: %s" % ex)
        return 2
    if a.env not in DISPLAY_ENVS:
        print("%s has no display code: nothing to check" % a.env)
        return 0
    miss = stamp_problems(a.env, data, lits)
    for x in miss:
        print("MISSING literal %r" % x)
    print("%d literal(s) of %s checked in %s: %s" % (len(lits), STAMP_SOURCE, a.image, "all present" if not miss else "%d MISSING - stale objects" % len(miss)))
    return 1 if miss else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build", help="build envs from a fresh git worktree and write PROVENANCE.txt")
    b.add_argument("--out", required=True)
    b.add_argument("--work", required=True)
    b.add_argument("--rev", default="HEAD")
    b.add_argument("--envs", default=None, help="comma list (default: all seven release / bench envs)")
    b.add_argument("--patch", default=None, help="git patch applied to the fresh tree (a mutant image; recorded, never a release image)")
    b.add_argument("--expect-version", default=None, help="default: FRY_FIRMWARE_VERSION of platformio.ini")
    b.add_argument("--pio", default="pio")
    b.add_argument("--repo", default=DEFAULT_REPO)
    v = sub.add_parser("verify", help="shipped files == the files a clean build recorded")
    v.add_argument("--provenance", required=True)
    v.add_argument("--bin", required=True)
    v.add_argument("--prefix", default="")
    v.add_argument("--envs", default=None)
    v.add_argument("--allow-patch", action="store_true", help="accept a provenance built with --patch (a NOT-FOR-RELEASE mutant bundle); prints that it is patched")
    s = sub.add_parser("stamps", help="display image contains every literal of the display policy source")
    s.add_argument("--repo", default=DEFAULT_REPO)
    s.add_argument("--env", required=True)
    s.add_argument("image")
    a = ap.parse_args(argv)
    return {"build": cmd_build, "verify": cmd_verify, "stamps": cmd_stamps}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
