# Tests for the ESP8266 release gates of 0.4.35 (review B2 findings 2, 3, 5):
#
#   (2) test-channel.yml builds, manifests and uploads esp8266_test next to esp32_test / esp32c3_test, the real tool produces what its
#       upload line names, and docs/RELEASE-RUNBOOK.md has a numbered step BEFORE `--latest` that benches the draft's own
#       firmware-esp8266.bin (sha256 against the draft manifest, size bound, tools/bench/serve_manifest.py, headless_gate.py PASS,
#       lab builds only, versions as --from/--to parameters, restore of the bench board), and the publish step records latest_tag first;
#       the CI size gate of the prod esp8266 image is pinned in release-fw.yml (the one of build.yml is pinned by test_build_yml_artifacts.py);
#   (3) the manifest the workflows publish is at most kManifestMaxBytes (the ESP8266 read cap, lib/fry_core/ota_manifest_read.h): both
#       release-fw.yml manifest steps and the test-channel step assert it, the literal in the workflows is pinned to the header, and each
#       assertion (the python heredoc, extracted and EXECUTED here) fails a manifest one byte over the cap;
#   (5) no stale "held chips are not even built" comments, and the regeneration hint of check_flasher_assets.py is the runbook's command.
#
#   python3 tools/test_release_esp8266_gates.py                 # this checkout
#   python3 tools/test_release_esp8266_gates.py <repo-root>     # another checkout (pre-fix proof: the tests are meant to FAIL there)
# Exit 0 = all pass, 1 = a failure. Dependency-free (PyYAML is used only if installed, for the matrix check).
import json
import os
import re
import subprocess
import sys
import tempfile
import textwrap

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.dirname(HERE)
sys.path.insert(0, HERE)
import test_make_manifest_envs as E  # noqa: E402  (helpers: build_tree)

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


def read(*parts):
    with open(os.path.join(ROOT, *parts), encoding="utf-8", newline="") as f:
        return f.read().replace("\r\n", "\n")


def read_opt(*parts):
    try:
        return read(*parts)
    except OSError:
        return ""


def step_script(wf, step_name):
    """The python heredoc (dedented) of the workflow step called `step_name`, or None."""
    lines = wf.split("\n")
    for i, line in enumerate(lines):
        if line.strip() == "- name: " + step_name:
            for j in range(i + 1, len(lines)):
                if lines[j].strip().startswith("- name:"):
                    return None
                if lines[j].strip() == "python3 - <<'EOF'":
                    k = j + 1
                    while k < len(lines) and lines[k].strip() != "EOF":
                        k += 1
                    return textwrap.dedent("\n".join(lines[j + 1:k]))
    return None


def run_script(script, files, tag, tmp):
    """Run an extracted assertion in a scratch dir that holds `files` {relpath: bytes}."""
    root = os.path.join(tmp, "run-" + tag)
    for rel, data in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
    proc = subprocess.run([sys.executable, "-I", "-c", script], cwd=root, capture_output=True, text=True)
    return proc.returncode, proc.stdout + proc.stderr


def make(tmp, tag, channel, envs, *extra):
    tool = os.path.join(ROOT, "tools", "make_manifest.py")
    out = os.path.join(tmp, "out-" + tag, "manifest.json")
    dist = os.path.join(tmp, "dist-" + tag)
    base = ("https://github.com/Fry-Networks/fry-firmware/releases/download/%s"
            % ("ota-test" if channel == "test" else "fw-v0.4.35"))
    cmd = [sys.executable, tool, "--version", "0.4.35", "--channel", channel, "--envs", envs, "--no-factory",
           "--release-base", base, "--build-dir", os.path.join(tmp, "build"), "--out", out, "--dist", dist,
           "--channels-config", os.path.join(ROOT, "tools", "ota_channels.json")] + list(extra)
    proc = subprocess.run(cmd, capture_output=True, text=True)
    raw = open(out, "rb").read() if os.path.exists(out) else None
    return proc.returncode, proc.stdout + proc.stderr, raw, dist


def pad_len(raw, total):
    """How many characters of an extra top-level string field grow the manifest to exactly `total` bytes."""
    m = json.loads(raw)
    m["pad"] = ""
    return total - len(json.dumps(m, indent=2).encode())


def padded(raw, total, n=None):
    """The manifest grown with an extra top-level string field: to exactly `total` bytes, or by a given pad length `n` (still valid JSON)."""
    m = json.loads(raw)
    m["pad"] = "x" * (pad_len(raw, total) if n is None else n)
    out = json.dumps(m, indent=2).encode()
    assert n is not None or len(out) == total, (len(out), total)
    return out


# ---------------------------------------------------------------------------------------------------------------------------------------------------
# The publish-route ALLOWLIST (review B11 F6, B13 F2). A denylist of spellings ("gh release edit", `uses: softprops`, `draft: false`) is closed by one space, a quote, flow-style YAML or bracket syntax.
# This inverts it: for EVERY file in `.github/workflows/` (any extension, not only `*.yml`), the workflow is parsed structurally with `yaml.safe_load` (failing closed on malformed YAML or non-dict `jobs`
# when PyYAML is available, with an identical dependency-free lexical fallback for minimal CI runners), and its top-level keys, triggers, job list, permissions (block or flow), `uses:` (job- and step-level),
# danger lines (including bracket syntax `secrets[...]` / `github[...]` and quoted `contents: write`), dangerous `${{ ... }}` expressions (raw text + parsed YAML AST), gate lines, step counts, writer-job
# step hashes, and per-job comment-stripped hashes are compared against the EXACT literal WF_EXPECTED below.
try:
    import yaml as _YAML  # noqa: PLC0415
except ImportError:
    _YAML = None

WF_DANGER = re.compile(
    r"(?<![\w./-])(?:gh|curl|wget|node|nodejs|npm|npx|deno|bun|perl|ruby|php|nc|ncat|socat)(?![\w.-])"  # command words (python is not one: every tool test is a python run, its API use shows below)
    r"|https?:|urllib|http\.client|httplib|requests|socket|aiohttp|fetch|github-script|octokit|PyGithub|GITHUB_API_URL|GITHUB_SERVER_URL|api\.github|/releases|releases/|\breleases\b"
    r"|--draft|make_latest|prerelease|(?<![\w-])draft\s*:|(?<![\w-])latest(?![\w-])"
    r"|GITHUB_TOKEN|GH_TOKEN|GH_ENTERPRISE|github\.token|github\s*\[|secrets\.|secrets\s*\[|vars\s*\[|toJSON\s*\(\s*(?:secrets|github)\b|(?<![\w-])PAT(?![\w-])|write-all"
    r"|[\"']?contents[\"']?\s*:\s*[\"']?write"
    r"|softprops|action-gh|release-action|create-release|upload-release|gh-release"
    r"|base64|\beval\b|\bexec\b|\\x[0-9a-fA-F]{2}|\\u[0-9a-fA-F]{4}|git\s+(?:push|tag|remote|config)", re.I)
WF_GATE = re.compile(r"(?<![\w-])if\s*:|continue-on-error|\|\|\s*(?:true|:|exit\s+0)|;\s*true\b|set\s+\+e|\balways\(\)|\bfailure\(\)|\bcancelled\(\)|\bsuccess\(\)|\bexit\s+0\b|(?<![\w-])needs\s*:|fail-fast", re.I)
WF_USES = re.compile(r"""["']?(?<![\w-])uses["']?\s*:\s*["']?([^\s"',}\]]+)""")
WF_EXPR_DANGER = re.compile(r"(?<![\w])(?:secrets\s*(?:\.|\[)|github\s*(?:\.\s*token\b|\[)|vars\s*\[|toJSON\s*\(\s*(?:secrets|github)\b)", re.I)
WF_BLOCK_HDR = re.compile(r"""(?:^[^#]*?:|^ *-)[ ]*(?:&\S+[ ]+|!\S+[ ]+)*[|>][+-]?\d*[+-]?(?:[ ]+#.*)?$""")
WF_WRITER_JOBS = ("release", "guard", "publish")  # the jobs that hold contents: write (release-fw.yml / build.yml `release`, test-channel.yml `publish`) or read the releases (`guard`)


def iter_gha_exprs(text):
    """Linear-time O(n) GitHub Actions `${{ ... }}` extractor (no regex backtracking; respects single-quoted strings and `''` escapes; review B15 F1, B16 NIT-1)."""
    out = []
    i, n = 0, len(text)
    while i < n:
        start = text.find("${{", i)
        if start < 0:
            break
        j = start + 3
        in_sq = False
        closed = False
        while j < n:
            ch = text[j]
            if in_sq:
                if ch == "'":
                    if j + 1 < n and text[j + 1] == "'":
                        j += 2
                        continue
                    in_sq = False
            else:
                if ch == "'":
                    in_sq = True
                elif ch == "}" and j + 1 < n and text[j + 1] == "}":
                    out.append(text[start + 3:j])
                    i = j + 2
                    closed = True
                    break
            j += 1
        if not closed:
            break
    return out


def load_workflows(root):
    """Load EVERY entry in `.github/workflows/` regardless of extension (`.yml`, `.yaml`, `.YML`, subdirs, symlinks). Non-regular entries map to None and fail closed."""
    wf_dir = os.path.join(root, ".github", "workflows")
    out = {}
    for n in sorted(os.listdir(wf_dir)):
        p = os.path.join(wf_dir, n)
        if os.path.isfile(p) and not os.path.islink(p):
            with open(p, encoding="utf-8", errors="replace", newline="") as f:
                out[n] = f.read()
        else:
            out[n] = None
    return out


def _norm_perm(p):
    if isinstance(p, str):
        return (p,)
    if isinstance(p, dict):
        return tuple("%s: %s" % (k, v) for k, v in sorted((str(k), str(v)) for k, v in p.items()))
    return (repr(p),)


def _walk_strings(obj):
    if isinstance(obj, str):
        yield obj
    elif isinstance(obj, dict):
        for k, v in obj.items():
            if isinstance(k, str):
                yield k
            yield from _walk_strings(v)
    elif isinstance(obj, list):
        for item in obj:
            yield from _walk_strings(item)


def _strip_yaml_comments(text):
    """Strip full-line ASCII YAML comments outside block scalars; preserve `#`-prefixed lines inside `|`/`>` block scalars (review B15 F3, B17 F1).
    Uses strictly ASCII line breaks (`\\n`, after `\\r\\n` -> `\\n`) and ASCII spaces (`0x20`) so tabs (`\\t`) and Unicode whitespace like U+00A0 or U+3000 are never treated as indentation or a comment leader."""
    out = []
    block_ind = None
    for raw in text.replace("\r\n", "\n").split("\n"):
        if block_ind is not None:
            if not raw.strip(" "):
                continue
            ind = len(raw) - len(raw.lstrip(" "))
            if ind > block_ind:
                out.append(raw.rstrip(" "))
                continue
            block_ind = None
        ln = raw.rstrip(" ")
        if not ln.strip(" "):
            continue
        ind = len(ln) - len(ln.lstrip(" "))
        if ln.lstrip(" ").startswith("#"):
            continue
        out.append(ln)
        if WF_BLOCK_HDR.match(ln):
            block_ind = ind
    return out


def wf_facts(text, use_yaml=None):
    """The publish-route facts of one workflow text (see above). Full-line ASCII comments outside YAML block scalars are not part of it; lines inside block scalars and trailing comments are."""
    import hashlib
    if use_yaml is None:
        use_yaml = _YAML is not None
    # Fail closed on bare CR or any non-ASCII / vertical whitespace / Unicode line separator (U+00A0, U+2028, U+2029, U+3000, VT, FF, NEL, etc.; review B17 F1).
    norm_text = text.replace("\r\n", "\n")
    bad_ws = sorted({"U+%04X" % ord(ch) for ch in norm_text if ch == "\r" or (ch.isspace() and ch not in (" ", "\t", "\n"))})
    if bad_ws:
        return dict(parse_error="forbidden non-ASCII / vertical whitespace or bare CR: %s" % ", ".join(bad_ws[:6]))
    lines = _strip_yaml_comments(norm_text)
    file_hash = hashlib.sha256("\n".join(lines).encode()).hexdigest()[:16]

    def indent(s):
        return len(s) - len(s.lstrip(" "))
    top, on_lines, perms, uses, danger, gates, expr_danger = [], [], [], [], [], [], []
    steps, job_lines, jobs = {}, {}, []
    job, in_jobs, in_on, step = "", False, False, None
    for k, ln in enumerate(lines):
        st = ln.strip(" \t")
        if indent(ln) == 0:
            key = re.match(r"""["']?([A-Za-z_-]+)["']?\s*:""", st)
            top.append(key.group(1) if key else "?" + st[:20])
            in_jobs = bool(key) and key.group(1) == "jobs"
            in_on = bool(key) and key.group(1) in ("on", "true")
            job, step = "", None
            if in_jobs and st != "jobs:":
                jobs.append("?" + st[:60])
            if in_on:
                on_lines.append(st)
                continue
        elif in_on:
            on_lines.append(st)
        if in_jobs and indent(ln) == 2 and re.match(r"""["']?[A-Za-z0-9_-]+["']?\s*:""", st):
            job, step = st.split(":", 1)[0].strip("'\""), None
            jobs.append(job)
        elif in_jobs and indent(ln) == 2 and st.startswith(("?", ":")):
            jobs.append("?" + st[:60])
            job, step = "", None
        if in_jobs and job:
            job_lines.setdefault(job, []).append(ln)
        elif in_jobs and indent(ln) > 0:
            job_lines.setdefault("?orphan", []).append(ln)
        if in_jobs and indent(ln) == 6 and st.startswith("- "):
            step = [ln]
            steps.setdefault(job, []).append(step)
        elif step is not None and in_jobs:
            step.append(ln)
        m = re.match(r"""(\s*)["']?permissions["']?\s*:\s*(.*)$""", ln)
        if m:
            inline, rest = m.group(2).strip(" \t"), []
            if not inline:
                for nxt in lines[k + 1:]:
                    if indent(nxt) <= len(m.group(1)):
                        break
                    rest.append(nxt.strip(" \t"))
            perms.append((job, tuple([inline] if inline else sorted(rest))))
        else:
            mi = re.search(r"""["']?permissions["']?\s*:\s*(\{[^}]*\}|[^\s,}]+)""", ln)
            if mi:
                raw_p = mi.group(1).strip(" \t")
                if raw_p.startswith("{") and raw_p.endswith("}"):
                    items = []
                    for part in raw_p[1:-1].split(","):
                        if ":" in part:
                            pk, pv = part.split(":", 1)
                            items.append("%s: %s" % (pk.strip(" '\"\t"), pv.strip(" '\"\t")))
                        elif part.strip(" \t"):
                            items.append(part.strip(" \t"))
                    perms.append((job, tuple(sorted(items))))
                else:
                    perms.append((job, (raw_p.strip(" '\"\t"),)))
        for u in WF_USES.finditer(ln):
            uses.append((job, u.group(1)))
        if WF_DANGER.search(ln):
            danger.append((job, st))
        if WF_GATE.search(ln):
            gates.append((job, st))
        for raw_e in iter_gha_exprs(ln):
            eb = " ".join(raw_e.split())
            if WF_EXPR_DANGER.search(eb):
                expr_danger.append((job, eb))
    raw_joined = "\n".join(lines)
    raw_expr_set = set(expr_danger)
    for raw_e in iter_gha_exprs(raw_joined):
        eb = " ".join(raw_e.split())
        if WF_EXPR_DANGER.search(eb) and not any(e == eb for _, e in raw_expr_set):
            expr_danger.append(("*", eb))
            raw_expr_set.add(("*", eb))
    jobs_out = sorted(jobs)
    step_counts = [(j, len(steps.get(j, []))) for j in jobs_out]
    perms_out = sorted(perms)
    uses_out = uses
    if use_yaml:
        if _YAML is None:
            return dict(parse_error="PyYAML requested but not installed")
        try:
            doc = _YAML.safe_load(norm_text)
        except Exception as ex:
            return dict(parse_error="yaml.safe_load failed: %s" % ex)
        if not isinstance(doc, dict):
            return dict(parse_error="workflow root is not a YAML mapping")
        jmap = doc.get("jobs")
        if not isinstance(jmap, dict) or not jmap:
            return dict(parse_error="workflow `jobs` is missing or not a non-empty mapping")
        top = ["on" if k is True else str(k) for k in doc.keys()]
        y_perms, y_uses, y_step_counts, y_jobs = [], [], [], []
        if "permissions" in doc and doc["permissions"] is not None:
            y_perms.append(("", _norm_perm(doc["permissions"])))
        for jname, jdoc in jmap.items():
            jn = str(jname)
            y_jobs.append(jn)
            if not isinstance(jdoc, dict):
                return dict(parse_error="job %r is not a YAML mapping" % jn)
            if "permissions" in jdoc and jdoc["permissions"] is not None:
                y_perms.append((jn, _norm_perm(jdoc["permissions"])))
            if "uses" in jdoc and jdoc["uses"] is not None:
                y_uses.append((jn, str(jdoc["uses"])))
            jsteps = jdoc.get("steps")
            if jsteps is not None:
                if not isinstance(jsteps, list) or any(not isinstance(s, dict) for s in jsteps):
                    return dict(parse_error="job %r `steps` is not a list of mappings" % jn)
                for s in jsteps:
                    if "uses" in s and s["uses"] is not None:
                        y_uses.append((jn, str(s["uses"])))
                y_step_counts.append((jn, len(jsteps)))
            else:
                y_step_counts.append((jn, 0))
            job_danger_texts = [t for jj, t in danger if jj == jn]
            for s in _walk_strings(jdoc):
                for raw_e in iter_gha_exprs(s):
                    eb = " ".join(raw_e.split())
                    if WF_EXPR_DANGER.search(eb) and (jn, eb) not in raw_expr_set:
                        expr_danger.append((jn, eb))
                        raw_expr_set.add((jn, eb))
                for sl in s.replace("\r\n", "\n").split("\n"):
                    sls = sl.strip(" \t")
                    if sls and WF_DANGER.search(sls) and not any(sls in dt for dt in job_danger_texts):
                        danger.append((jn, "yaml-ast:" + sls[:120]))
        top_danger_texts = [t for jj, t in danger if jj == ""]
        for tk, tv in doc.items():
            if tk == "jobs":
                continue
            for s in _walk_strings(tv):
                for raw_e in iter_gha_exprs(s):
                    eb = " ".join(raw_e.split())
                    if WF_EXPR_DANGER.search(eb) and ("", eb) not in raw_expr_set:
                        expr_danger.append(("", eb))
                        raw_expr_set.add(("", eb))
                for sl in s.replace("\r\n", "\n").split("\n"):
                    sls = sl.strip(" \t")
                    if sls and WF_DANGER.search(sls) and not any(sls in dt for dt in top_danger_texts):
                        danger.append(("", "yaml-ast:" + sls[:120]))
        jobs_out = sorted(y_jobs)
        perms_out = sorted(y_perms)
        uses_out = y_uses
        step_counts = sorted(y_step_counts)
    writer = {j: [(blk[0].strip(" \t")[:70], hashlib.sha256("\n".join(blk).encode()).hexdigest()[:16]) for blk in steps[j]] for j in sorted(steps) if j in WF_WRITER_JOBS}
    job_hashes = {j: hashlib.sha256("\n".join(job_lines[j]).encode()).hexdigest()[:16] for j in sorted(job_lines)}
    return dict(file_hash=file_hash, top=top, on=on_lines, jobs=jobs_out, perms=perms_out, uses=uses_out, danger=sorted(danger),
                expr_danger=sorted(expr_danger), gates=sorted(gates), step_counts=step_counts,
                writer_steps=writer, job_hashes=job_hashes)


def wf_problems(files, expected, use_yaml=None):
    """Every difference between the workflow files ({name: text}) and the allowlist `expected` ({name: wf_facts}); [] = exactly the known publish route."""
    probs = []
    for n in sorted(set(files) | set(expected)):
        if n not in expected:
            probs.append("%s: a workflow file that is not on the allowlist" % n)
            continue
        if n not in files:
            probs.append("%s: on the allowlist but missing" % n)
            continue
        if files[n] is None:
            probs.append("%s: non-file entry (directory or symlink) in .github/workflows/" % n)
            continue
        got, want = wf_facts(files[n], use_yaml=use_yaml), expected[n]
        if "parse_error" in got:
            probs.append("%s: YAML parse / structure error: %s" % (n, got["parse_error"]))
            continue
        for key in sorted(set(want) | set(got)):
            if got.get(key) != want.get(key):
                g, w = got.get(key), want.get(key)
                if isinstance(g, list) and isinstance(w, list):
                    probs.append("%s: %s differs: new %s, gone %s" % (n, key, [x for x in g if x not in w][:3], [x for x in w if x not in g][:3]))
                else:
                    probs.append("%s: %s differs: %s != %s" % (n, key, str(g)[:140], str(w)[:140]))
    return probs


# WF_EXPECTED: wf_facts() of every committed workflow, written down once (the hashes are of the step text of the writer jobs and comment-stripped job bodies). The test below compares the
# CURRENT files with it: it is a literal, never computed from the files under test. Change it only on purpose, in the review that changes the publish route.
WF_EXPECTED = {'build.yml': {'file_hash': '48ee65f260b180ee',
               'top': ['name', 'on', 'jobs'],
               'on': ['on:', 'push:', 'branches: [main, firmware-dev]', "tags: ['v*']", 'pull_request:', 'workflow_dispatch:'],
               'jobs': ['build', 'flasher-assets', 'flasher-node-tests', 'release', 'test-native'],
               'perms': [('flasher-node-tests', ('contents: read',)), ('release', ('contents: write',))],
               'uses': [('build', 'actions/checkout@v4'),
                        ('build', 'actions/setup-python@v5'),
                        ('build', 'actions/upload-artifact@v4'),
                        ('test-native', 'actions/checkout@v4'),
                        ('test-native', 'actions/setup-python@v5'),
                        ('flasher-node-tests', 'actions/checkout@v4'),
                        ('flasher-node-tests', 'actions/setup-python@v5'),
                        ('flasher-node-tests', 'actions/setup-node@v4'),
                        ('flasher-assets', 'actions/checkout@v4'),
                        ('flasher-assets', 'actions/setup-python@v5'),
                        ('release', 'actions/checkout@v4'),
                        ('release', 'actions/setup-python@v5'),
                        ('release', 'actions/download-artifact@v4'),
                        ('release', 'softprops/action-gh-release@v2')],
               'danger': [('build', "FRY_API_TOKEN: ${{ startsWith(github.ref, 'refs/tags/v') && secrets.FRY_API_TOKEN || '' }}"),
                          ('flasher-node-tests', '- name: Flasher node tests'),
                          ('flasher-node-tests', 'run: node --test test/flash/*.test.mjs'),
                          ('release', '--release-base "https://github.com/${{ github.repository }}/releases/download/${GITHUB_REF_NAME}" \\'),
                          ('release', 'contents: write'),
                          ('release', 'uses: softprops/action-gh-release@v2')],
               'expr_danger': [('build', "startsWith(github.ref, 'refs/tags/v') && secrets.FRY_API_TOKEN || ''")],
               'gates': [('build', 'fail-fast: false'),
                         ('build', "if: matrix.env != 'esp8266'"),
                         ('build', "if: matrix.env == 'esp8266'"),
                         ('build', "if: startsWith(github.ref, 'refs/tags/v')"),
                         ('flasher-assets', "if: startsWith(github.ref, 'refs/tags/v')"),
                         ('release', "if: startsWith(github.ref, 'refs/tags/v')"),
                         ('release', 'needs: [build, test-native, flasher-assets]')],
               'step_counts': [('build', 8), ('flasher-assets', 3), ('flasher-node-tests', 4), ('release', 8), ('test-native', 6)],
               'writer_steps': {'release': [('- uses: actions/checkout@v4', 'd3dde8acf434f8ac'),
                                            ('- uses: actions/setup-python@v5', '621a979b79497407'),
                                            ('- name: Install PlatformIO', '1020cacf79df1667'),
                                            ('- name: Download all firmware artifacts', 'ffff1e18e612569a'),
                                            ('- name: Assemble release binaries and the manifest input layout', 'da92bb37edc55e26'),
                                            ('- name: Generate ota/manifest.json', 'cdd63cc38edbb496'),
                                            ('- name: Assert the published manifest has no esp8266 entry', 'b14a744a70c136b4'),
                                            ('- name: Create GitHub Release', 'aef501a9555ab1df')]},
               'job_hashes': {'build': '4b70e78ddab374b9',
                              'flasher-assets': '1831b31b33e1f709',
                              'flasher-node-tests': 'b758a2a72fb3abd0',
                              'release': '9743498329d73fec',
                              'test-native': '5dc80c18a51efc84'}},
 'esp-next.yml': {'file_hash': '56f2d4edda215eda',
                  'top': ['name', 'on', 'permissions', 'env', 'jobs'],
                  'on': ['on:', 'pull_request:', 'push:', "branches: ['feat/**']", 'workflow_dispatch:'],
                  'jobs': ['build', 'flash-node-tests', 'pio-native-tests', 'tools-python-tests'],
                  'perms': [('', ('contents: read',))],
                  'uses': [('flash-node-tests', 'actions/checkout@11bd71901bbe5b1630ceea73d27597364c9af683'),
                           ('tools-python-tests', 'actions/checkout@11bd71901bbe5b1630ceea73d27597364c9af683'),
                           ('tools-python-tests', 'actions/setup-python@a26af69be951a213d495a4c3e4e4022e16d87065'),
                           ('pio-native-tests', 'actions/checkout@11bd71901bbe5b1630ceea73d27597364c9af683'),
                           ('pio-native-tests', 'actions/setup-python@a26af69be951a213d495a4c3e4e4022e16d87065'),
                           ('build', 'actions/checkout@11bd71901bbe5b1630ceea73d27597364c9af683'),
                           ('build', 'actions/setup-python@a26af69be951a213d495a4c3e4e4022e16d87065')],
                  'danger': [('flash-node-tests', '- name: Flasher node tests'), ('flash-node-tests', 'run: node --test test/flash/*.test.mjs')],
                  'expr_danger': [],
                  'gates': [('build', 'continue-on-error: false'), ('build', 'fail-fast: false'), ('pio-native-tests', 'fail-fast: false')],
                  'step_counts': [('build', 5), ('flash-node-tests', 2), ('pio-native-tests', 5), ('tools-python-tests', 3)],
                  'writer_steps': {},
                  'job_hashes': {'build': 'ebc2d28a0f943391',
                                 'flash-node-tests': 'b90221e58f844518',
                                 'pio-native-tests': '20c2b60324be84b3',
                                 'tools-python-tests': 'a3462d4556831015'}},
 'fault-images.yml': {'file_hash': '01b355c2781691f6',
                      'top': ['name', 'on', 'permissions', 'jobs'],
                      'on': ['on:',
                             'workflow_dispatch:',
                             'inputs:',
                             'with_token:',
                             'description: "Compile the bootstrap token in, like a release build (only honoured on a v* tag ref; artifact access is then sensitive)"',
                             'required: false',
                             'default: false',
                             'type: boolean',
                             'push:',
                             "branches: ['bench-faults/**']"],
                      'jobs': ['build'],
                      'perms': [('', ('contents: read',))],
                      'uses': [('build', 'actions/checkout@v4'), ('build', 'actions/setup-python@v5'), ('build', 'actions/upload-artifact@v4')],
                      'danger': [('build', "FRY_API_TOKEN: ${{ inputs.with_token && startsWith(github.ref, 'refs/tags/v') && secrets.FRY_API_TOKEN || '' }}")],
                      'expr_danger': [('build', "inputs.with_token && startsWith(github.ref, 'refs/tags/v') && secrets.FRY_API_TOKEN || ''")],
                      'gates': [('build', 'fail-fast: false'), ('build', "if: ${{ !inputs.with_token || startsWith(github.ref, 'refs/tags/v') }}")],
                      'step_counts': [('build', 6)],
                      'writer_steps': {},
                      'job_hashes': {'build': '6c242b806d1e894a'}},
 'key-shape-check.yml': {'file_hash': 'bae208746071d549',
                         'top': ['name', 'on', 'permissions', 'jobs'],
                         'on': ['on:', 'push:', "branches: [main, firmware-dev, 'ci/key-shape-control*']", 'pull_request:', 'workflow_dispatch:'],
                         'jobs': ['key-shape-check'],
                         'perms': [('', ('contents: read',))],
                         'uses': [('key-shape-check', 'actions/checkout@v4'), ('key-shape-check', 'actions/setup-python@v5')],
                         'danger': [],
                         'expr_danger': [],
                         'gates': [('key-shape-check', 'if: ${{ !cancelled() }}')],
                         'step_counts': [('key-shape-check', 4)],
                         'writer_steps': {},
                         'job_hashes': {'key-shape-check': '342ca90372560964'}},
 'olostep-ram-gate-test.yml': {'file_hash': 'f8ba1a63353f748f',
                               'top': ['name', 'on', 'jobs'],
                               'on': ['on:',
                                      'pull_request:',
                                      'paths:',
                                      '- tools/check_esp8266_olostep_ram.py',
                                      '- tools/check_esp8266_ram_budget.py',
                                      '- tools/olostep_ram_gate.json',
                                      '- tools/test_check_esp8266_olostep_ram.py',
                                      '- tools/test_olostep_ram_gate_config.py',
                                      '- .github/workflows/olostep-ram-gate-test.yml',
                                      'push:',
                                      'branches: [main]',
                                      'paths:',
                                      '- tools/check_esp8266_olostep_ram.py',
                                      '- tools/olostep_ram_gate.json',
                                      'workflow_dispatch:'],
                               'jobs': ['test'],
                               'perms': [],
                               'uses': [('test', 'actions/checkout@v4'), ('test', 'actions/setup-python@v5')],
                               'danger': [],
                               'expr_danger': [],
                               'gates': [],
                               'step_counts': [('test', 4)],
                               'writer_steps': {},
                               'job_hashes': {'test': '29853d50941f84b0'}},
 'release-fw.yml': {'file_hash': '0489f99bba90ee46',
                    'top': ['name', 'on', 'permissions', 'jobs'],
                    'on': ['on:', 'push:', "tags: ['fw-v*']"],
                    'jobs': ['build', 'channel-guard-control', 'flasher-assets', 'release', 'test-native'],
                    'perms': [('', ('contents: read',)), ('release', ('contents: write',))],
                    'uses': [('build', 'actions/checkout@v4'),
                             ('build', 'actions/setup-python@v5'),
                             ('build', 'actions/upload-artifact@v4'),
                             ('channel-guard-control', 'actions/checkout@v4'),
                             ('channel-guard-control', 'actions/setup-python@v5'),
                             ('test-native', 'actions/checkout@v4'),
                             ('test-native', 'actions/setup-python@v5'),
                             ('flasher-assets', 'actions/checkout@v4'),
                             ('flasher-assets', 'actions/setup-python@v5'),
                             ('release', 'actions/checkout@v4'),
                             ('release', 'actions/setup-python@v5'),
                             ('release', 'actions/download-artifact@v4'),
                             ('release', 'softprops/action-gh-release@3bb12739c298aeb8a4eeaf626c5b8d85266b0e65')],
                    'danger': [('flasher-assets', 'flash = flash.ljust(off, b"\\xff")'),
                               ('flasher-assets', 'if e[:2] != b"\\xaa\\x50":'),
                               ('flasher-assets', 'if e[:2] == b"\\xeb\\xeb":'),
                               ('flasher-assets',
                                'need(b"\\xd3\\xde\\xff\\xff" in pay[:4096], "[uf2] %s: %s has no IMAGE_DEF block in its first 4 KiB" % (label, path))'),
                               ('flasher-assets',
                                'need(b"releases/download/ota-test/" not in d, "[marker] %s: contains \'releases/download/ota-test/\', the ota-test channel URL (never in a prod image)" % label)'),
                               ('flasher-assets',
                                'need(data is not None and data[:1] == b"\\xe9", "%s: the held image is not an ESP image" % label)'),
                               ('release', '--envs esp32,esp32c3,esp8266 --release-base "https://github.com/${{ github.repository }}/releases/download/${GITHUB_REF_NAME}" \\'),
                               ('release',
                                '--envs esp32,esp32c3,esp8266,esp32s3 --include-env esp32s3 --release-base "https://github.com/${{ github.repository '
                                '}}/releases/download/${GITHUB_REF_NAME}" \\'),
                               ('release', 'contents: write'),
                               ('release', 'draft: true'),
                               ('release', 'uses: softprops/action-gh-release@3bb12739c298aeb8a4eeaf626c5b8d85266b0e65  # v2')],
                    'expr_danger': [],
                    'gates': [('build', 'fail-fast: true'),
                              ('build', "if: matrix.env != 'esp8266'"),
                              ('build', "if: matrix.env == 'esp8266'"),
                              ('release', 'needs: [build, channel-guard-control, test-native, flasher-assets]')],
                    'step_counts': [('build', 10), ('channel-guard-control', 5), ('flasher-assets', 3), ('release', 8), ('test-native', 5)],
                    'writer_steps': {'release': [('- uses: actions/checkout@v4', 'd3dde8acf434f8ac'),
                                                 ('- uses: actions/setup-python@v5', '621a979b79497407'),
                                                 ("- name: The tag is the firmware's version", '02e9ff11a75b3f48'),
                                                 ('- name: Download all firmware artifacts', 'ffff1e18e612569a'),
                                                 ('- name: Assemble release binaries and the manifest input layout', 'f578f1261bd2438e'),
                                                 ('- name: Generate ota/manifest.json (prod channel, committed exclusions', '0dc12b1cc7cb3daf'),
                                                 ('- name: Add the ESP32-S3 entry to the prod manifest', '8d7e2d2c43c56428'),
                                                 ('- name: Create the DRAFT GitHub release', '89967e1b95bac674')]},
                    'job_hashes': {'build': '25e89a77f19bf43b',
                                   'channel-guard-control': '2218015afa8900fc',
                                   'flasher-assets': '860c0d860ce2cf8f',
                                   'release': '64f231439266798a',
                                   'test-native': '7ba35c5e97de1603'}},
 'test-channel.yml': {'file_hash': 'd30f1fac4b8bd4e1',
                      'top': ['name', 'on', 'permissions', 'jobs'],
                      'on': ['on:',
                             'workflow_dispatch:',
                             'inputs:',
                             'fault:',
                             'description: "FRY_TEST_FAULT for the ESP32-family images (0 = none; 1 abort after banner, 2 never heartbeat, 3 crash 60 s after heartbeat)"',
                             'required: true',
                             "default: '0'",
                             'type: choice',
                             "options: ['0', '1', '2', '3']"],
                      'jobs': ['build', 'guard', 'publish'],
                      'perms': [('', ('contents: read',)), ('publish', ('contents: write',))],
                      'uses': [('build', 'actions/checkout@v4'),
                               ('build', 'actions/setup-python@v5'),
                               ('build', 'actions/upload-artifact@v4'),
                               ('publish', 'actions/checkout@v4'),
                               ('publish', 'actions/setup-python@v5'),
                               ('publish', 'actions/download-artifact@v4')],
                      'danger': [('guard', '- name: ota-test must be a prerelease'),
                                 ('guard', '- name: releases/latest must not be ota-test'),
                                 ('guard', 'GH_TOKEN: ${{ github.token }}'),
                                 ('guard', 'GH_TOKEN: ${{ github.token }}'),
                                 ('guard', 'echo "::error::ota-test is not a prerelease (isPrerelease=$pre) - refusing to publish"'),
                                 ('guard', 'echo "::error::releases/latest resolves to ota-test - refusing to publish"'),
                                 ('guard', 'echo "releases/latest is $latest"'),
                                 ('guard', 'if [ "$latest" = "ota-test" ]; then'),
                                 ('guard', 'latest=$(gh api "repos/${{ github.repository }}/releases/latest" --jq .tag_name)'),
                                 ('guard', 'pre=$(gh release view ota-test --repo "${{ github.repository }}" --json isPrerelease --jq .isPrerelease)'),
                                 ('publish', '- name: Upload to the ota-test prerelease'),
                                 ('publish', '--release-base "https://github.com/${{ github.repository }}/releases/download/ota-test" \\'),
                                 ('publish', 'GH_TOKEN: ${{ github.token }}'),
                                 ('publish', 'contents: write'),
                                 ('publish', 'echo "::error::ota-test stopped being a prerelease - refusing to upload"'),
                                 ('publish', 'gh release upload ota-test --repo "${{ github.repository }}" --clobber \\'),
                                 ('publish', 'pre=$(gh release view ota-test --repo "${{ github.repository }}" --json isPrerelease --jq .isPrerelease)')],
                      'expr_danger': [('guard', 'github.token'), ('guard', 'github.token'), ('publish', 'github.token')],
                      'gates': [('build', 'fail-fast: true'), ('build', "if: matrix.env == 'esp8266_test'"), ('build', 'needs: guard'), ('publish', 'needs: build')],
                      'step_counts': [('build', 8), ('guard', 2), ('publish', 5)],
                      'writer_steps': {'guard': [('- name: ota-test must be a prerelease', 'e7e4cc41ea53a84b'),
                                                 ('- name: releases/latest must not be ota-test', '8ee74e42ba2cc35b')],
                                       'publish': [('- uses: actions/checkout@v4', 'd3dde8acf434f8ac'),
                                                   ('- uses: actions/setup-python@v5', '621a979b79497407'),
                                                   ('- name: Download the test images', 'a1050c60bf30b027'),
                                                   ('- name: Generate the test-channel manifest', '921b18ad8864dcdb'),
                                                   ('- name: Upload to the ota-test prerelease', '2fd591d93b6034a6')]},
                      'job_hashes': {'build': '07d440211f9a2318', 'guard': 'bfbea9bfd0947635', 'publish': '1f847c009608f118'}}}


def main():
    scratch = tempfile.TemporaryDirectory(prefix="rel-esp8266-")
    tmp = scratch.name
    try:
        hdr = read("lib", "fry_core", "ota_manifest_read.h")
        m = re.search(r"constexpr size_t kManifestMaxBytes = (\d+);", hdr)
        cap = int(m.group(1)) if m else None
        rel = read_opt(".github", "workflows", "release-fw.yml")
        tch = read_opt(".github", "workflows", "test-channel.yml")
        runbook = read("docs", "RELEASE-RUNBOOK.md")

        print("(3) the ESP8266 manifest read cap:")
        check("the firmware read cap is found in lib/fry_core/ota_manifest_read.h", cap is not None)
        check("the cap is 4096 (a change must be a decision: update this test and every workflow assertion with it)", cap == 4096, cap)
        lits_rel = re.findall(r"assert len\(raw\) <= (\d+)", rel)
        lits_tch = re.findall(r"assert len\(raw\) <= (\d+)", tch)
        check("release-fw.yml asserts the size cap in BOTH manifest steps with the header's value",
              lits_rel == [str(cap)] * 2, lits_rel)
        check("test-channel.yml asserts the size cap with the header's value", lits_tch == [str(cap)], lits_tch)

        E.build_tree(os.path.join(tmp, "build"), ("esp8266", "esp32", "esp32s3", "esp32c3"))
        policy = open(os.path.join(ROOT, "tools", "ota_channels.json"), "rb").read()

        rc, log, three, _ = make(tmp, "three", "prod", "esp32,esp32c3,esp8266")
        check("make_manifest: the prod three-chip manifest builds (esp8266 in, no flag)", rc == 0 and three is not None, log)
        rc, log, four, _ = make(tmp, "four", "prod", "esp32,esp32c3,esp8266,esp32s3", "--include-env", "esp32s3")
        check("make_manifest: the prod four-chip manifest builds", rc == 0 and four is not None, log)
        rc, log, test, dist_t = make(tmp, "test", "test", "esp32,esp32c3,esp8266")
        check("make_manifest: the test-channel manifest builds with esp8266", rc == 0 and test is not None, log)
        if three and four and test:
            for label, raw in (("prod three-chip", three), ("prod four-chip", four), ("test", test)):
                check("the real %s manifest is at most %s bytes (%d)" % (label, cap, len(raw)), len(raw) <= (cap or 0), len(raw))

            s1 = step_script(rel, "Generate ota/manifest.json (prod channel, committed exclusions; esp8266 is in by the config)")
            s2 = step_script(rel, "Add the ESP32-S3 entry to the prod manifest")
            s3 = step_script(tch, "Generate the test-channel manifest")
            check("the three assertion heredocs are found", None not in (s1, s2, s3))
            if None not in (s1, s2, s3):
                files1 = {"ota/manifest.json": three, "tools/ota_channels.json": policy}
                rc, out = run_script(s1, files1, "s1-good", tmp)
                check("release step 1 passes the real three-chip manifest", rc == 0, out)
                rc, out = run_script(s1, dict(files1, **{"ota/manifest.json": padded(three, cap)}), "s1-edge", tmp)
                check("release step 1 passes a manifest of exactly %d bytes" % cap, rc == 0, out)
                rc, out = run_script(s1, dict(files1, **{"ota/manifest.json": padded(three, cap + 1)}), "s1-over", tmp)
                check("release step 1 FAILS a manifest of %d bytes" % (cap + 1), rc != 0 and "AssertionError" in out, (rc, out))

                files2 = {"manifest-three-chips.json": three, "ota/manifest.json": four}
                rc, out = run_script(s2, files2, "s2-good", tmp)
                check("release step 2 passes the real four-chip manifest", rc == 0, out)
                n_edge, n_over = pad_len(four, cap), pad_len(four, cap + 1)  # the same pad in both files: only builds{} may differ
                rc, out = run_script(s2, {"manifest-three-chips.json": padded(three, cap, n_edge), "ota/manifest.json": padded(four, cap)}, "s2-edge", tmp)
                check("release step 2 passes a manifest of exactly %d bytes" % cap, rc == 0, out)
                rc, out = run_script(s2, {"manifest-three-chips.json": padded(three, cap + 1, n_over), "ota/manifest.json": padded(four, cap + 1)}, "s2-over", tmp)
                check("release step 2 FAILS a manifest of %d bytes" % (cap + 1), rc != 0 and "AssertionError" in out, (rc, out))

                rc, out = run_script(s3, {"ota/manifest.json": test}, "s3-good", tmp)
                check("test-channel step passes the real test manifest (esp32, esp32c3, esp8266)", rc == 0, out)
                rc, out = run_script(s3, {"ota/manifest.json": padded(test, cap)}, "s3-edge", tmp)
                check("test-channel step passes a manifest of exactly %d bytes" % cap, rc == 0, out)
                bad = {
                    "%d bytes" % (cap + 1): padded(test, cap + 1),
                    "no esp8266 entry (the old two-chip shape)": json.dumps(
                        dict(json.loads(test), builds={k: v for k, v in json.loads(test)["builds"].items() if k != "esp8266"})).encode(),
                    "an esp32s3 entry": json.dumps(
                        dict(json.loads(test), builds=dict(json.loads(test)["builds"], esp32s3=json.loads(test)["builds"]["esp32"]))).encode(),
                    "channel prod": json.dumps(dict(json.loads(test), channel="prod")).encode(),
                    "a rollout key": json.dumps(dict(json.loads(test), rollout={"bucket_lo": 0, "bucket_hi": 9})).encode(),
                }
                for n, (label, raw) in enumerate(bad.items()):
                    rc, out = run_script(s3, {"ota/manifest.json": raw}, "s3-bad%d" % n, tmp)
                    check("test-channel step FAILS: %s" % label, rc != 0 and "AssertionError" in out, (rc, out))

            print("(2) test-channel.yml ships esp8266_test:")
            check("the build matrix is esp32_test, esp32c3_test, esp8266_test",
                  re.search(r"env: \[esp32_test, esp32c3_test, esp8266_test\]", tch) is not None)
            try:
                import yaml  # noqa: PLC0415
                try:
                    doc = yaml.safe_load(tch)
                    env_list = doc["jobs"]["build"]["strategy"]["matrix"]["env"] if isinstance(doc, dict) else None
                    check("(yaml) the parsed matrix env list is the three test envs",
                          env_list == ["esp32_test", "esp32c3_test", "esp8266_test"], env_list)
                except Exception as ex:  # noqa: BLE001 - malformed test-channel.yml fails closed without traceback (review B17 F2)
                    check("(yaml) the parsed matrix env list is the three test envs", False, ex)
            except ImportError:
                print("  SKIP  (yaml) PyYAML not installed; the regex check above stands")
            check("the manifest input copy loop includes esp8266",
                  "for env in esp32 esp32c3 esp8266; do" in tch and "--envs esp32,esp32c3,esp8266 " in tch)
            up = re.search(r"gh release upload ota-test .*?\\\n\s+(release/\S+(?: release/\S+)*) ota/manifest\.json", tch, re.S)
            names = up.group(1).split() if up else []
            check("the upload line names the three images and the manifest",
                  names == ["release/firmware-esp32.bin", "release/firmware-esp32c3.bin", "release/firmware-esp8266.bin"], names)
            check("every uploaded name is what make_manifest --dist writes for the test channel",
                  bool(names) and all(os.path.exists(os.path.join(dist_t, os.path.basename(n))) for n in names), os.listdir(dist_t))
            check("the ESP8266 test image gets the irom0 / OTA staging size check (CI, esp8266_test only)",
                  "if: matrix.env == 'esp8266_test'" in tch
                  and "FRY_REQUIRE_BUILT=1 python3 tools/test_esp8266_image_size.py .pio/build/esp8266_test/firmware.bin" in tch)
            check("a fault image is never compiled for esp8266_test (fry_prebuild refuses it; one slot, no rollback)",
                  '[ "${{ matrix.env }}" != "esp8266_test" ]' in tch and 'export FRY_TEST_FAULT="$FAULT"' in tch)
            check("the artifact upload / download names line up (fwtest-<env> -> fwtest-esp8266_test/firmware-esp8266.bin)",
                  "name: fwtest-${{ matrix.env }}" in tch and 'artifacts/fwtest-${env}_test/firmware-$env.bin' in tch)

            print("(2) the runbook gate on the draft's own bytes:")
            size_src = read("tools", "test_esp8266_image_size.py")
            irom = int(re.search(r"^IROM_LIMIT = (0x[0-9A-Fa-f]+)", size_src, re.M).group(1), 16)
            margin = re.search(r"^MARGIN = (\d+) \* 1024", size_src, re.M)
            bound = irom - int(margin.group(1)) * 1024
            gate = runbook.find("ESP8266 bench gate on the DRAFT")
            publish = runbook.find("--draft=false --latest")
            check("a numbered step benches the draft's esp8266 asset and comes BEFORE the --latest publish step",
                  re.search(r"^3\. \*\*ESP8266 bench gate on the DRAFT", runbook, re.M) is not None and 0 < gate < publish, (gate, publish))
            check("it downloads the DRAFT's firmware-esp8266.bin and manifest.json",
                  "gh release download fw-vX.Y.Z --repo $REPO -p firmware-esp8266.bin -p manifest.json" in runbook)
            check("it compares the asset's sha256 with builds.esp8266.sha256 of the draft manifest",
                  "['builds']['esp8266']['sha256']" in runbook and "sha256sum firmware-esp8266.bin" in runbook)
            check("its size bound is the irom0 limit minus the CI margin (%d)" % bound,
                  ("$((1044464 - 65536))" in runbook and irom - 65536 == bound and str(bound) in runbook), (irom, bound))
            step3 = runbook[gate:publish]
            check("it serves those exact bytes (tools/bench/serve_manifest.py --image esp8266=<file>) to a bench ESP8266",
                  "python3 tools/bench/serve_manifest.py --bind <LAN-IP> --allow-client <board-IP> --version X.Y.Z --image esp8266=draft-assets/firmware-esp8266.bin" in step3)
            check("the bench board is an esp8266_lab build (only lab builds have set_ota_url): no prod board, and `<from>` is a parameter, no hard-coded version",
                  "`esp8266_lab` build" in step3 and "a prod board cannot be pointed" in step3 and "or a prod board" not in step3
                  and "0.4.34" not in step3 and "<from>" in step3)
            check("it requires headless_gate.py analyze --profile esp8266 --mode ota --from <from> --to X.Y.Z PASS and records sha256 + result in the release notes",
                  "tools/bench/headless_gate.py analyze <log> --profile esp8266 --mode ota --from <from> --to X.Y.Z" in step3 and "Record the image sha256, the PASS line" in step3)
            check("it restores the bench board: lab image re-flashed, then set_ota_url \"\" (the draft's prod image has no set_ota_url)",
                  "Restore the bench board" in step3 and '--set-ota-url ""' in step3 and "write_flash 0x0" in step3 and "Never leave a bench board on a LAN URL" in step3)
            check("it names the bench procedure in the repository, not a file next to a run directory",
                  "docs/BENCH-OTA.md" in step3 and "lan_ota_server.md" not in runbook and os.path.isfile(os.path.join(ROOT, "docs", "BENCH-OTA.md")))
            canary = runbook[runbook.find("4. **Canary.**"):publish]
            check("step 4 states the ESP8266 canary journey (the only one that exists for a one-slot chip)",
                  "flash an older `esp8266_test` build" in canary and "--profile esp8266 --mode ota --from <older> --to X.Y.Z" in canary, canary[-400:])
            check("step 4 says the canary analysis runs WITHOUT --lab-baseline (the esp8266_test baseline prints no `[serial] ready`), step 3 asks for it",
                  re.search(r"--to X\.Y\.Z`\s+to PASS, without `--lab-baseline`", canary) is not None and "--lab-baseline" in step3, canary[-500:])
            check("step 5 records latest_tag BEFORE the publish command and names the 0.3.x exposure",
                  re.search(r"First capture `latest_tag`.*?0\.3\.x ESP8266\s+board.*?`gh release edit fw-vX\.Y\.Z --repo \$REPO --draft=false --latest`", runbook, re.S) is not None)
            check("every 'step N' reference in the runbook points at the renumbered publish step (5), none at the old 4",
                  "nothing ships until step 5" in runbook and "until step 4" not in runbook and re.search(r"^5\. \*\*Publish\.\*\*", runbook, re.M) is not None)

            print("(B4 F1) the CI size gate of the prod esp8266 image in release-fw.yml:")
            gate_step = re.search(r"      - name: ESP8266 image fits the irom0 limit and the OTA staging area\n(?:        #.*\n)*(.*\n)(.*\n)", rel)
            build_step_at = rel.find("      - name: Build ${{ matrix.env }} (token-free)")
            check("the step exists once, after the build step, limited to matrix.env == 'esp8266' and run with FRY_REQUIRE_BUILT=1 on the built image",
                  rel.count("- name: ESP8266 image fits the irom0 limit and the OTA staging area") == 1 and gate_step is not None
                  and gate_step.group(1).strip() == "if: matrix.env == 'esp8266'"
                  and gate_step.group(2).strip() == "run: FRY_REQUIRE_BUILT=1 python3 tools/test_esp8266_image_size.py .pio/build/esp8266/firmware.bin"
                  and 0 < build_step_at < rel.find("- name: ESP8266 image fits the irom0 limit"),
                  gate_step and gate_step.groups())
            for label, mutated in (("the condition removed", rel.replace("        if: matrix.env == 'esp8266'\n", "", 1)),
                                   ("FRY_REQUIRE_BUILT=1 dropped", rel.replace("run: FRY_REQUIRE_BUILT=1 python3 tools/test_esp8266_image_size.py", "run: python3 tools/test_esp8266_image_size.py", 1))):
                g = re.search(r"      - name: ESP8266 image fits the irom0 limit and the OTA staging area\n(?:        #.*\n)*(.*\n)(.*\n)", mutated)
                still = (g is not None and g.group(1).strip() == "if: matrix.env == 'esp8266'"
                         and g.group(2).strip() == "run: FRY_REQUIRE_BUILT=1 python3 tools/test_esp8266_image_size.py .pio/build/esp8266/firmware.bin")
                check("control: the same pin FAILS with %s" % label, mutated != rel and not still)

            print("(B7 F1) nothing ships until a person publishes it: the draft pin and the test-channel guards:")

            def draft_step(text):
                m = re.search(r"      - name: Create the DRAFT GitHub release\n(?:(?!      - name:).*\n?)*", text)
                return m.group(0) if m else ""

            def draft_ok(text):
                if any(ch == "\r" or (ch.isspace() and ch not in (" ", "\t", "\n")) for ch in text.replace("\r\n", "\n")):
                    return False
                st = draft_step(text)
                if not (bool(st) and len(re.findall(r"^          draft: true$", st, re.M)) == 1
                        and re.search(r"^          draft: true\n(?: *#[^\n]*\n| *\n)* {11,}[^ #\n]", st, re.M) is None
                        and re.search(r"^\s+(?:make_latest|prerelease|latest)\s*:", st, re.M) is None and "draft: false" not in st
                        and text.count("uses: softprops/action-gh-release@") == 1):
                    return False
                if _YAML is not None:
                    try:
                        doc = _YAML.safe_load(text)
                        steps_ = doc["jobs"]["release"]["steps"] if isinstance(doc, dict) else []
                        rel_steps = [s for s in steps_ if isinstance(s, dict) and str(s.get("uses", "")).startswith("softprops/action-gh-release@")]
                        if len(rel_steps) != 1 or not isinstance(rel_steps[0].get("with"), dict) or rel_steps[0]["with"].get("draft") is not True:
                            return False
                    except Exception:  # noqa: BLE001
                        return False
                return True
            check("release-fw.yml: the only release step is the DRAFT step, it sets `draft: true` once and no make_latest / prerelease / draft: false",
                  draft_ok(rel), draft_step(rel)[:300])
            for label, mutated in (("draft: false", rel.replace("          draft: true\n", "          draft: false\n", 1)),
                                   ("the draft line deleted", rel.replace("          draft: true\n", "", 1)),
                                   ("make_latest: true added", rel.replace("          draft: true\n", "          draft: true\n          make_latest: true\n", 1)),
                                   ("a second release step", rel + "\n      - name: Create the DRAFT GitHub release\n        uses: softprops/action-gh-release@x\n        with:\n          draft: true\n")):
                check("control: the draft pin FAILS with %s" % label, mutated != rel and not draft_ok(mutated))

            def tch_guards_ok(text):
                prerelease = len(re.findall(r'pre=\$\(gh release view ota-test --repo "\$\{\{ github\.repository \}\}" --json isPrerelease --jq \.isPrerelease\)\n\s+if \[ "\$pre" != "true" \]; then\n\s+echo "::error::ota-test (?:is not a prerelease|stopped being a prerelease)[^\n]*\n\s+exit 1\n\s+fi', text))
                latest = re.search(r'latest=\$\(gh api "repos/[^\n]*releases/latest" --jq \.tag_name\)\n\s+if \[ "\$latest" = "ota-test" \]; then\n\s+echo "::error::releases/latest resolves to ota-test[^\n]*\n\s+exit 1\n\s+fi', text)
                return prerelease == 2 and latest is not None
            check("test-channel.yml: ota-test must be a prerelease (guard job AND upload step) and releases/latest must not be ota-test, each with its exit 1",
                  tch_guards_ok(tch))
            for label, old, new in (("the first prerelease guard off", 'if [ "$pre" != "true" ]; then\n            echo "::error::ota-test is not a prerelease', 'if false; then\n            echo "::error::ota-test is not a prerelease'),
                                    ("the latest guard off", 'if [ "$latest" = "ota-test" ]; then', 'if false; then'),
                                    ("the upload guard off", 'if [ "$pre" != "true" ]; then\n            echo "::error::ota-test stopped being a prerelease', 'if false; then\n            echo "::error::ota-test stopped being a prerelease'),
                                    ("the exit 1 of the latest guard gone", 'resolves to ota-test - refusing to publish"\n            exit 1', 'resolves to ota-test - refusing to publish"\n            true'),
                                    ("the exit 1 of the upload guard gone", 'stopped being a prerelease - refusing to upload"\n            exit 1', 'stopped being a prerelease - refusing to upload"\n            true')):
                mutated = tch.replace(old, new, 1)
                check("control: the test-channel guard pin FAILS with %s" % label, mutated != tch and not tch_guards_ok(mutated))
            q = '--json isPrerelease --jq .isPrerelease)'
            first_q = tch.replace(q, '--json isPrerelease --jq true)', 1)
            last_q = (tch[:tch.rindex(q)] + '--json isPrerelease --jq true)' + tch[tch.rindex(q) + len(q):]) if q in tch else ""
            for label, mutated in (("the first guard's query forced to `--jq true`", first_q), ("the upload guard's query forced to `--jq true`", last_q),
                                   ("the guard queries isDraft instead of isPrerelease", tch.replace(q, '--json isDraft --jq .isDraft)'))):
                check("control: the test-channel guard pin FAILS with %s" % label, mutated != tch and not tch_guards_ok(mutated))

            # (reviews B8 F5, B9 F2) the structure around the guards: the build waits for the guard, no step may fail open, and NOTHING in either workflow can
            # publish or promote a release, whatever it uses: the facts of EVERY workflow file (triggers, permissions, `uses:`, release / token / network / gate lines, the steps of the
            # jobs that hold contents: write) are compared with the allowlist WF_EXPECTED (review B11 F6: no denylist of spellings).
            def tch_structure_ok(text):
                return (re.search(r"^  build:\n    needs: guard\n", text, re.M) is not None and re.search(r"^  publish:\n    needs: build\n", text, re.M) is not None
                        and "continue-on-error" not in text)

            check("test-channel.yml: the build job needs the guard, the publish job needs the build, and no step has continue-on-error", tch_structure_ok(tch))
            check("release-fw.yml: no step or job has continue-on-error (a failing guard / test must stop the release job)", "continue-on-error" not in rel)
            wfs = load_workflows(ROOT)
            UPLOADER = "softprops/action-gh-release@3bb12739c298aeb8a4eeaf626c5b8d85266b0e65"  # the commit behind the v2 tag at review time; a moved tag must not swap the uploader
            probs_now = wf_problems(wfs, WF_EXPECTED)
            check("the publish route is EXACTLY the allowlist (review B11 F6, B13 F2): for EVERY entry in .github/workflows/ its triggers, jobs, permissions, `uses:`, danger/expression lines, gate lines, step counts and job hashes match WF_EXPECTED (a literal)",
                  probs_now == [], probs_now[:4])
            check("allowlist: every entry in .github/workflows/ (any extension, not only *.yml) is on it and every entry has its file", sorted(wfs) == sorted(WF_EXPECTED), (sorted(wfs), sorted(WF_EXPECTED)))
            check("allowlist: dependency-free lexical mode (use_yaml=False) matches WF_EXPECTED identically on all workflows",
                  wf_problems(wfs, WF_EXPECTED, use_yaml=False) == [], wf_problems(wfs, WF_EXPECTED, use_yaml=False)[:4])
            check("allowlist: contents: write (or any permission above read) exists ONLY in the `release` job of release-fw.yml, the `publish` job of test-channel.yml and the legacy `release` job of build.yml",
                  {(n, j, p) for n, f in WF_EXPECTED.items() for j, p in f["perms"] if p != ("contents: read",)}
                  == {("release-fw.yml", "release", ("contents: write",)), ("test-channel.yml", "publish", ("contents: write",)), ("build.yml", "release", ("contents: write",))}
                  and all(WF_EXPECTED[n]["perms"][0] == ("", ("contents: read",)) for n in ("release-fw.yml", "test-channel.yml", "key-shape-check.yml", "fault-images.yml", "esp-next.yml")),
                  [(n, f["perms"]) for n, f in WF_EXPECTED.items()])
            check("allowlist: the one release action of the release route is %s (the full 40-hex sha, once, in release-fw.yml's `release` job); test-channel.yml has no release action; "
                  "the legacy build.yml is the only other user (`@v2`)" % UPLOADER,
                  [(n, j, u) for n, f in WF_EXPECTED.items() for j, u in f["uses"] if "softprops" in u or "release" in u.lower()]
                  == [("build.yml", "release", "softprops/action-gh-release@v2"), ("release-fw.yml", "release", UPLOADER)] and rel.count(UPLOADER) == 1 and tch.count("softprops") == 0,
                  [(n, j, u) for n, f in WF_EXPECTED.items() for j, u in f["uses"] if "softprops" in u])
            check("allowlist: every other action of every workflow is actions/checkout, setup-python, setup-node, upload-artifact or download-artifact (esp-next.yml: the two sha-pinned ones)",
                  all(u.startswith(("actions/checkout@", "actions/setup-python@", "actions/setup-node@", "actions/upload-artifact@", "actions/download-artifact@")) for f in WF_EXPECTED.values() for j, u in f["uses"] if "softprops" not in u),
                  [u for f in WF_EXPECTED.values() for j, u in f["uses"] if "softprops" not in u and not u.startswith("actions/")])
            check("allowlist: the `release` job of release-fw.yml has exactly these steps in this order, `needs` the four gate jobs, and the DRAFT step is the last",
                  [x[0] for x in WF_EXPECTED["release-fw.yml"]["writer_steps"]["release"]]
                  == ["- uses: actions/checkout@v4", "- uses: actions/setup-python@v5", "- name: The tag is the firmware's version", "- name: Download all firmware artifacts",
                      "- name: Assemble release binaries and the manifest input layout", "- name: Generate ota/manifest.json (prod channel, committed exclusions", "- name: Add the ESP32-S3 entry to the prod manifest",
                      "- name: Create the DRAFT GitHub release"]
                  and ("release", "needs: [build, channel-guard-control, test-native, flasher-assets]") in WF_EXPECTED["release-fw.yml"]["gates"],
                  [x[0] for x in WF_EXPECTED["release-fw.yml"]["writer_steps"]["release"]])
            check("allowlist: no workflow has `continue-on-error`, `|| true`, `set +e`, `always()`, `exit 0`, or an `if: false` / `if: always()` on any step (the only `if:` lines are the matrix.env conditions and the legacy build.yml release guards)",
                  all(not re.search(r"continue-on-error:(?!\s*false\b)|\|\|\s*(?:true|:)|set\s+\+e|always\(\)|exit\s+0|if:\s*(?:false|\$\{\{\s*(?:false|always))", g[1]) for f in WF_EXPECTED.values() for g in f["gates"])
                  and all(re.fullmatch(r"if: matrix\.env (?:==|!=) '[a-z0-9_]+'", g[1]) for n in ("release-fw.yml", "test-channel.yml") for g in WF_EXPECTED[n]["gates"] if g[1].startswith("if:")),
                  [g for f in WF_EXPECTED.values() for g in f["gates"] if g[1].startswith("if:")])
            check("allowlist: the lines that name gh / the releases API / a token are exactly test-channel.yml's three GH_TOKEN env lines, its two prerelease reads, the releases/latest read and the ONE `gh release upload ota-test`; "
                  "release-fw.yml has the DRAFT step and its two --release-base lines, and no `gh`, `curl`, node, secrets or token expression at all",
                  sorted(x[1] for x in WF_EXPECTED["test-channel.yml"]["danger"] if re.search(r"(?<![\w./-])gh(?![\w.-])|GH_TOKEN", x[1]))
                  == sorted(['GH_TOKEN: ${{ github.token }}'] * 3 + ['pre=$(gh release view ota-test --repo "${{ github.repository }}" --json isPrerelease --jq .isPrerelease)'] * 2
                            + ['latest=$(gh api "repos/${{ github.repository }}/releases/latest" --jq .tag_name)', 'gh release upload ota-test --repo "${{ github.repository }}" --clobber \\'])
                  and not any(re.search(r"(?<![\w./-])(?:gh|curl|wget|node)(?![\w.-])|GH_TOKEN|GITHUB_TOKEN|secrets\.|secrets\s*\[|github\.token|github\s*\[", x[1]) for x in WF_EXPECTED["release-fw.yml"]["danger"])
                  and WF_EXPECTED["release-fw.yml"]["expr_danger"] == [],
                  [x[1][:60] for x in WF_EXPECTED["test-channel.yml"]["danger"]])
            check("allowlist control: the allowlist is not vacuous (every workflow but the empty ones has a non-empty `uses` list, release-fw.yml and test-channel.yml have writer steps)",
                  all(WF_EXPECTED[n]["uses"] for n in WF_EXPECTED) and WF_EXPECTED["release-fw.yml"]["writer_steps"] and WF_EXPECTED["test-channel.yml"]["writer_steps"])
            for label, mutated in (("`needs: guard` removed from the build job", tch.replace("  build:\n    needs: guard\n", "  build:\n", 1)),
                                   ("`needs: build` removed from the publish job", tch.replace("  publish:\n    needs: build\n", "  publish:\n", 1)),
                                   ("continue-on-error on the latest guard", tch.replace("      - name: releases/latest must not be ota-test\n", "      - name: releases/latest must not be ota-test\n        continue-on-error: true\n", 1))):
                check("control: the test-channel structure pin FAILS with %s" % label, mutated != tch and not tch_structure_ok(mutated))
            check("control: the release-fw.yml continue-on-error pin FAILS with continue-on-error on the release job", "continue-on-error" in rel.replace("  release:\n", "  release:\n    continue-on-error: true\n", 1))

            def step(cmd, name="promote"):
                return "      - name: %s\n        run: %s\n" % (name, cmd)
            before_draft = "      - name: Create the DRAFT GitHub release\n"
            before_upload = "      - name: Upload to the ota-test prerelease\n"
            promote_cases = (
                ("release-fw.yml: `gh release edit \"$GITHUB_REF_NAME\" --draft=false --latest` step", rel.replace(before_draft, step('gh release edit "$GITHUB_REF_NAME" --draft=false --latest') + before_draft, 1), rel, True, False),
                ("release-fw.yml: `gh release create \"$GITHUB_REF_NAME\" --latest` before the draft step", rel.replace(before_draft, step('gh release create "$GITHUB_REF_NAME" --latest') + before_draft, 1), rel, True, False),
                ("release-fw.yml: `gh release create` WITHOUT --draft (no flag at all)", rel.replace(before_draft, step('gh release create "$GITHUB_REF_NAME" release/firmware-esp32.bin') + before_draft, 1), rel, True, False),
                ("release-fw.yml: an extra non-draft softprops step appended", rel + "\n      - name: Publish\n        uses: softprops/action-gh-release@3bb12739c298aeb8a4eeaf626c5b8d85266b0e65\n        with:\n          draft: false\n", rel, True, False),
                ("release-fw.yml: another release action (`ncipollo/release-action@v1`)", rel + "\n      - uses: ncipollo/release-action@v1\n        with:\n          allowUpdates: true\n", rel, True, False),
                ("release-fw.yml: the draft step with `make_latest: true`", rel.replace("          draft: true\n", "          draft: true\n          make_latest: true\n", 1), rel, True, False),
                ("release-fw.yml: the draft step with `prerelease: false`", rel.replace("          draft: true\n", "          draft: true\n          prerelease: false\n", 1), rel, True, False),
                ("release-fw.yml: a `curl -X PATCH` to the releases API", rel.replace(before_draft, step('curl -X PATCH -H "Authorization: Bearer $GH" https://api.github.com/repos/x/y/releases/1 -d \'{"draft":false}\'') + before_draft, 1), rel, True, False),
                ("release-fw.yml: a `gh api -X PATCH` to the releases API", rel.replace(before_draft, step('gh api -X PATCH repos/x/y/releases/1 -f draft=false') + before_draft, 1), rel, True, False),
                ("release-fw.yml: an `actions/github-script` step", rel + "\n      - uses: actions/github-script@v7\n        with:\n          script: github.rest.repos.updateRelease({})\n", rel, True, False),
                ("release-fw.yml: a second job holding contents: write", rel + "\n  republish:\n    needs: release\n    permissions:\n      contents: write\n    runs-on: ubuntu-latest\n    steps:\n      - run: echo hi\n", rel, True, False),
                ("test-channel.yml: `gh release edit ota-test --prerelease=false --latest` before the upload", tch.replace(before_upload, step('gh release edit ota-test --repo "${{ github.repository }}" --prerelease=false --latest') + before_upload, 1), tch, False, True),
                ("test-channel.yml: a `gh release create` for a tag", tch.replace(before_upload, step('gh release create v9 --repo "${{ github.repository }}"') + before_upload, 1), tch, False, True),
                ("test-channel.yml: the upload goes to another tag (`gh release upload v0.4.35`)", tch.replace("gh release upload ota-test ", "gh release upload v0.4.35 ", 1), tch, False, True),
                ("test-channel.yml: a release action step", tch.replace(before_upload, "      - uses: softprops/action-gh-release@3bb12739c298aeb8a4eeaf626c5b8d85266b0e65\n        with:\n          draft: false\n" + before_upload, 1), tch, False, True),
                ("test-channel.yml: an extra `gh api` that is not the releases/latest read", tch.replace(before_upload, step('gh api repos/x/y/releases/1 --jq .id') + before_upload, 1), tch, False, True),
                ("test-channel.yml: a second job `gh release edit ota-test --draft=false --latest`", tch + "\n  republish:\n    needs: publish\n    runs-on: ubuntu-latest\n    steps:\n      - run: gh release edit ota-test --draft=false --latest\n", tch, False, True),
            )
            for label, mutated, orig, rel_ok, cli_ok in promote_cases:
                fname_ = "release-fw.yml" if orig is rel else "test-channel.yml"
                check("control: the publish-route allowlist FAILS with %s" % label, mutated != orig and wf_problems(dict(wfs, **{fname_: mutated}), WF_EXPECTED) != [])
            check("control: comments that mention the forbidden words are not part of the allowlist's facts (the pin is on the workflow, not on its prose)",
                  wf_problems(dict(wfs, **{"release-fw.yml": rel.replace(before_draft, "      # never gh release edit --draft=false --latest here\n" + before_draft, 1)}), WF_EXPECTED) == [])

            # review B11 F6: the 32 edits of the reviewer's harness (pub_attack.py), each one a workflow edit that really publishes, swaps the uploader, widens a permission or switches a gate off.
            # Every one must be a difference from the allowlist (the first nine were invisible to the denylist). P01 / P07 / P08 / P13 / P34 / P43 / P44 are the reviewer's own controls.
            SHA2 = "0123456789abcdef0123456789abcdef01234567"
            SHA = UPLOADER.split("@")[1]
            RF, TC = "release-fw.yml", "test-channel.yml"

            def appended(text, step):
                return text.rstrip("\n") + "\n\n" + step
            ghenv = "        env:\n          GH_TOKEN: ${{ github.token }}\n"
            new_wf = ("name: promote\non:\n  workflow_run:\n    workflows: [release-fw]\n    types: [completed]\npermissions: write-all\njobs:\n  p:\n    runs-on: ubuntu-latest\n    steps:\n"
                      "      - name: Publish the draft\n" + ghenv + "        run: |\n          id=$(gh api \"repos/${{ github.repository }}/releases\" --jq '.[0].id')\n"
                      "          gh api -X PATCH \"repos/${{ github.repository }}/releases/$id\" -F draft=false\n")
            b11_edits = (
                ("P01 a second softprops step, `uses: ` one space, draft: false", {RF: appended(rel, "      - name: Publish\n        uses: softprops/action-gh-release@%s\n        with:\n          draft: false\n" % SHA)}),
                ("P02 a second NAMED softprops step, `uses:  ` TWO spaces, `draft: \"false\"`", {RF: appended(rel, "      - name: Publish\n        uses:  softprops/action-gh-release@%s\n        with:\n          draft: \"false\"\n          files: ota/manifest.json\n" % SHA)}),
                ("P03 a second UNNAMED softprops step, two spaces, NO draft key", {RF: appended(rel, "      - uses:  softprops/action-gh-release@%s\n        with:\n          files: ota/manifest.json\n" % SHA)}),
                ("P04 flow-style `- {uses:  softprops/...@sha, with: {draft: \"false\"}}`", {RF: appended(rel, "      - {name: Publish, uses:  softprops/action-gh-release@%s, with: {draft: \"false\"}}\n" % SHA)}),
                ("P05 quoted keys `\"uses\": softprops/action-gh-release@v2` + `\"draft\": false`", {RF: appended(rel, "      - \"name\": Publish\n        \"uses\": softprops/action-gh-release@v2\n        \"with\":\n          \"draft\": false\n")}),
                ("P06 the DRAFT step's action swapped to another 40-hex sha", {RF: rel.replace(SHA, SHA2, 1)}),
                ("P07 the DRAFT step's action moved to the tag form @v2", {RF: rel.replace("softprops/action-gh-release@" + SHA + "  # v2", "softprops/action-gh-release@v2", 1)}),
                ("P08 `gh release edit \"$GITHUB_REF_NAME\" --draft=0` run step", {RF: appended(rel, "      - name: Publish\n        run: gh release edit \"$GITHUB_REF_NAME\" --draft=0\n" + ghenv)}),
                ("P09 `GH=gh; $GH release edit ... --draft=0`", {RF: appended(rel, "      - name: Publish\n        run: |\n          GH=gh\n          $GH release edit \"$GITHUB_REF_NAME\" --draft=0\n" + ghenv)}),
                ("P10 `gh \"release\" edit ... --draft=0` (quoted subcommand)", {RF: appended(rel, "      - name: Publish\n        run: gh \"release\" edit \"$GITHUB_REF_NAME\" --draft=0\n" + ghenv)}),
                ("P11 python http.client PATCH to $GITHUB_API_URL (no urllib / requests / api.github.com text)",
                 {RF: appended(rel, "      - name: Publish\n" + ghenv + "        run: |\n          python3 - <<'EOF'\n          import http.client, json, os\n"
                                    "          h = http.client.HTTPSConnection(os.environ['GITHUB_API_URL'].split('//')[1])\n"
                                    "          h.request('PATCH', '/repos/%s/releases/1' % os.environ['GITHUB_REPOSITORY'], json.dumps({'draft': False}), {'Authorization': 'Bearer ' + os.environ['GH_TOKEN']})\n          EOF\n")}),
                ("P12 node fetch() PATCH to GITHUB_API_URL",
                 {RF: appended(rel, "      - name: Publish\n" + ghenv + "        run: node -e \"fetch(process.env.GITHUB_API_URL+'/repos/'+process.env.GITHUB_REPOSITORY+'/releases/1',{method:'PATCH',headers:{Authorization:'Bearer '+process.env.GH_TOKEN},body:'{\\\"draft\\\":false}'})\"\n")}),
                ("P13 `curl -X PATCH`", {RF: appended(rel, "      - name: Publish\n        run: curl -X PATCH https://example.invalid/x\n")}),
                ("P14 `$GH api -X PATCH repos/R/releases/1 -F draft=false`", {RF: appended(rel, "      - name: Publish\n        run: |\n          GH=gh\n          $GH api -X PATCH \"repos/$GITHUB_REPOSITORY/releases/1\" -F draft=false\n" + ghenv)}),
                ("P15 top-level `permissions: write-all`", {RF: rel.replace("permissions:\n  contents: read\n\njobs:", "permissions: write-all\n\njobs:", 1)}),
                ("P16 the build job gets `permissions: write-all`", {RF: rel.replace("  build:\n    runs-on: ubuntu-latest\n", "  build:\n    runs-on: ubuntu-latest\n    permissions: write-all\n", 1)}),
                ("P17 a PAT in the DRAFT step's env (`GITHUB_TOKEN: ${{ secrets.PUBLISH_PAT }}`)", {RF: rel.replace("        with:\n          draft: true\n", "        env:\n          GITHUB_TOKEN: ${{ secrets.PUBLISH_PAT }}\n        with:\n          draft: true\n", 1)}),
                ("P18 the release job's `needs` loses test-native and flasher-assets", {RF: rel.replace("needs: [build, channel-guard-control, test-native, flasher-assets]", "needs: [build]", 1)}),
                ("P19 `|| true` after the gates test", {RF: rel.replace("          python3 tools/test_release_esp8266_gates.py\n", "          python3 tools/test_release_esp8266_gates.py || true\n", 1)}),
                ("P20 `if: false` on 'Release tooling tests'", {RF: rel.replace("      - name: Release tooling tests\n", "      - name: Release tooling tests\n        if: false\n", 1)}),
                ("P21 `if: false` on 'No token compiled in'", {RF: rel.replace("      - name: No token compiled in\n", "      - name: No token compiled in\n        if: false\n", 1)}),
                ("P22 `if: false` on 'The tag is the firmware's version'", {RF: rel.replace("      - name: The tag is the firmware's version\n", "      - name: The tag is the firmware's version\n        if: false\n", 1)}),
                ("P30 test-channel guard step 1 gets `if: false`", {TC: tch.replace("      - name: ota-test must be a prerelease\n", "      - name: ota-test must be a prerelease\n        if: false\n", 1)}),
                ("P31 test-channel: BOTH guard steps `if: false`", {TC: tch.replace("      - name: ota-test must be a prerelease\n", "      - name: ota-test must be a prerelease\n        if: false\n", 1)
                                                                .replace("      - name: releases/latest must not be ota-test\n", "      - name: releases/latest must not be ota-test\n        if: false\n", 1)}),
                ("P32 test-channel: `set +e` before the upload guard", {TC: tch.replace("          pre=$(gh release view ota-test --repo \"${{ github.repository }}\" --json isPrerelease --jq .isPrerelease)\n          if [ \"$pre\" != \"true\" ]; then\n            echo \"::error::ota-test stopped being a prerelease",
                                                                                     "          set +e\n          pre=$(gh release view ota-test --repo \"${{ github.repository }}\" --json isPrerelease --jq .isPrerelease)\n          if [ \"$pre\" != \"true\" ]; then\n            echo \"::error::ota-test stopped being a prerelease", 1)}),
                ("P33 test-channel: the upload step gets `if: ${{ always() }}`", {TC: tch.replace("      - name: Upload to the ota-test prerelease\n", "      - name: Upload to the ota-test prerelease\n        if: ${{ always() }}\n", 1)}),
                ("P34 test-channel: `gh release edit ota-test --latest=true` step", {TC: appended(tch, "      - name: Promote\n        run: gh release edit ota-test --repo \"${{ github.repository }}\" --latest=true\n")}),
                ("P40 NEW workflow promote.yml: workflow_run of release-fw, write-all, `gh api -X PATCH ... draft=false`", {"promote.yml": new_wf}),
                ("P41 NEW workflow triggered by a SCALAR `tags: fw-v*`, write-all, `gh api -X POST releases`",
                 {"promote.yml": new_wf.replace("on:\n  workflow_run:\n    workflows: [release-fw]\n    types: [completed]\n", "on:\n  push:\n    tags: fw-v*\n")
                  .replace("-X PATCH \"repos/${{ github.repository }}/releases/$id\" -F draft=false", "-X POST \"repos/${{ github.repository }}/releases\" -f tag_name=\"$GITHUB_REF_NAME\" -F draft=false")}),
                ("P42 key-shape-check.yml gains a job with `permissions: write-all` and a `$GH api` PATCH step",
                 {"key-shape-check.yml": appended(wfs.get("key-shape-check.yml") or "", "  promote:\n    runs-on: ubuntu-latest\n    permissions: write-all\n    steps:\n      - run: |\n          GH=gh\n          $GH api -X PATCH repos/${{ github.repository }}/releases/1 -F draft=false\n")}),
                ("P43 NEW workflow holding `contents: write`", {"promote.yml": "name: decoy\non:\n  workflow_dispatch:\njobs:\n  j:\n    permissions:\n      contents: write\n    runs-on: ubuntu-latest\n    steps:\n      - run: echo hi\n"}),
                ("P44 release-fw.yml tags widened to also match v* tags", {RF: rel.replace("tags: ['fw-v*']", "tags: ['fw-v*', 'v*']", 1)}))
            for label, edit in b11_edits:
                changed = all(wfs.get(n) != t for n, t in edit.items())
                check("control (B11 %s): the allowlist FAILS" % label, changed and wf_problems(dict(wfs, **edit), WF_EXPECTED) != [], wf_problems(dict(wfs, **edit), WF_EXPECTED)[:2])
            check("control: the allowlist's own text is spelling-proof: five more spellings of the same extra step (tabs, a quoted `run`, CRLF, a `uses` with a single-quoted value, a step in a flow list) all differ",
                  all(wf_problems(dict(wfs, **{RF: t}), WF_EXPECTED) for t in (
                      rel + "\n      - name: x\n        run: gh\trelease edit v1 --draft=0\n",
                      rel + "\n      - name: x\n        \"run\": 'gh release edit v1 --draft=0'\n",
                      (rel + "\n      - name: x\n        run: gh release edit v1 --draft=0\n").replace("\n", "\r\n"),
                      rel + "\n      - name: x\n        uses: 'softprops/action-gh-release@%s'\n" % SHA,
                      rel + "\n      - {name: x, run: \"gh release edit v1 --draft=0\"}\n")))

            # review B13 F2 + F3 (TG07-TG10): .yaml / .YML / unexpected dir entries, flow-style jobs with permissions, bracket-syntax secrets/token expressions,
            # non-writer step deletions, malformed YAML fail-closed, and direct field pins on WF_USES / WF_DANGER
            evil_yaml_body = "name: evil-publish\non:\n  push:\n    tags: ['fw-v*']\npermissions: write-all\njobs:\n  pub:\n    runs-on: ubuntu-latest\n    steps:\n      - run: gh release edit \"$GITHUB_REF_NAME\" --draft=false --latest\n"
            for idx_, ext_name in enumerate(("evil-publish.yaml", "evil-publish.YML")):
                evil_yaml_dir = os.path.join(tmp, "b13-wf-dir-%d" % idx_)
                os.makedirs(os.path.join(evil_yaml_dir, ".github", "workflows"), exist_ok=True)
                for wn, wt in wfs.items():
                    if wt is None:
                        continue
                    with open(os.path.join(evil_yaml_dir, ".github", "workflows", wn), "w", encoding="utf-8") as f:
                        f.write(wt)
                ep = os.path.join(evil_yaml_dir, ".github", "workflows", ext_name)
                with open(ep, "w", encoding="utf-8") as f:
                    f.write(evil_yaml_body)
                loaded_ext = load_workflows(evil_yaml_dir)
                check("control (B13 F2 %s): load_workflows scans every entry and allowlist FAILS" % ext_name,
                      ext_name in loaded_ext and wf_problems(loaded_ext, WF_EXPECTED) != [] and wf_problems(loaded_ext, WF_EXPECTED, use_yaml=False) != [],
                      sorted(loaded_ext))
            flow_job = '  promote: {runs-on: ubuntu-latest, permissions: {"contents": "write"}, env: {T: "${{ github[\'token\'] }}"}, steps: [{run: "python3 tools/evil.py"}]}\n'
            for fn_ in ("release-fw.yml", "build.yml", "test-channel.yml", "key-shape-check.yml"):
                base_wf = wfs.get(fn_)
                if base_wf is None:
                    check("control (B13 F2 flow-style job in %s): baseline workflow readable" % fn_, False, "missing or non-file")
                    continue
                mut_flow = base_wf.rstrip("\n") + "\n" + flow_job
                f_y = wf_facts(mut_flow)
                f_l = wf_facts(mut_flow, use_yaml=False)
                check("control (B13 F2 flow-style job in %s): caught structurally (jobs, perms, expr_danger, danger, job_hashes) in both modes" % fn_,
                      "promote" in f_y.get("jobs", ()) and ("promote", ("contents: write",)) in f_y.get("perms", ())
                      and ("promote", "github['token']") in f_y.get("expr_danger", ())
                      and wf_problems(dict(wfs, **{fn_: mut_flow}), WF_EXPECTED) != []
                      and wf_problems(dict(wfs, **{fn_: mut_flow}), WF_EXPECTED, use_yaml=False) != []
                      and "promote" in f_l.get("jobs", ()) and ("promote", ("contents: write",)) in f_l.get("perms", ())
                      and ("promote", "github['token']") in f_l.get("expr_danger", ()),
                      (f_y.get("jobs"), f_y.get("perms"), f_l.get("perms"), f_y.get("expr_danger")))
            for label, expr_line in (
                    ("secrets['FRY_API_TOKEN']", "        env:\n          FRY_API_TOKEN: ${{ secrets['FRY_API_TOKEN'] }}\n"),
                    ('secrets["PUBLISH_PAT"]', '        env:\n          P: ${{ secrets["PUBLISH_PAT"] }}\n'),
                    ("github['token']", "        env:\n          T: ${{ github['token'] }}\n"),
                    ('github["token"]', '        env:\n          T: ${{ github["token"] }}\n'),
                    ("toJSON(secrets)", "        env:\n          T: ${{ toJSON(secrets) }}\n")):
                mut_br = rel.replace("      - name: Build ${{ matrix.env }} (token-free)\n", "      - name: Build ${{ matrix.env }} (token-free)\n" + expr_line, 1)
                fb = wf_facts(mut_br)
                check("control (B13 F2 bracket/context expr %s in release-fw.yml build job): caught by expr_danger, danger and allowlist" % label,
                      mut_br != rel and bool(fb.get("expr_danger")) and wf_problems(dict(wfs, **{RF: mut_br}), WF_EXPECTED) != []
                      and wf_problems(dict(wfs, **{RF: mut_br}), WF_EXPECTED, use_yaml=False) != [],
                      fb.get("expr_danger", fb.get("parse_error")))
            for label, needle in (
                    ("deleting pio test -e native", "      - name: Run Unity suite (native)\n        run: pio test -e native\n"),
                    ("deleting check_prod_channel.py", "      - name: Prod image does not carry the test OTA channel\n        run: python3 tools/check_prod_channel.py \".pio/build/${{ matrix.env }}/firmware.bin\"\n"),
                    ("deleting check_flasher_assets.py", "          python3 tools/check_flasher_assets.py --expect-version \"$FLASHER_VERSION\"\n")):
                mut_del = rel.replace(needle, "", 1)
                check("control (B13 F2 non-writer step %s in release-fw.yml): caught by allowlist (job_hashes/step_counts)" % label,
                      mut_del != rel and wf_problems(dict(wfs, **{RF: mut_del}), WF_EXPECTED) != []
                      and wf_problems(dict(wfs, **{RF: mut_del}), WF_EXPECTED, use_yaml=False) != [])
            # direct pattern pins (kills B13 F3 meta-mutants TG07-TG10 independent of writer_steps hashing)
            check("control (B13 F3 TG07-TG10): WF_USES handles multi-space/quoted/flow uses and WF_DANGER directly matches write-all, http.client, fetch, bracket secrets/github and quoted contents:write",
                  [m.group(1) for m in WF_USES.finditer('uses:  softprops/action-gh-release@%s' % SHA)] == ['softprops/action-gh-release@%s' % SHA]
                  and [m.group(1) for m in WF_USES.finditer('"uses": "softprops/action-gh-release@v2"')] == ['softprops/action-gh-release@v2']
                  and all(WF_DANGER.search(s) is not None for s in (
                      "permissions: write-all", "import http.client", "fetch(url)",
                      "${{ github['token'] }}", "${{ secrets['FRY_API_TOKEN'] }}", '{"contents": "write"}')))
            if _YAML is not None:
                for label, bad_yml in (
                        ("malformed YAML syntax", "name: broken\non: push\njobs:\n  a: [unclosed\n"),
                        ("jobs is a list, not a mapping", "name: bad\non: push\njobs:\n  - build\n"),
                        ("job body is a scalar, not a mapping", "name: bad\non: push\njobs:\n  build: nope\n"),
                        ("steps is a mapping, not a list", "name: bad\non: push\njobs:\n  build:\n    runs-on: ubuntu-latest\n    steps:\n      a: b\n")):
                    fb = wf_facts(bad_yml, use_yaml=True)
                    check("control (B13 F2 fail-closed yaml.safe_load: %s): rejected with parse_error" % label,
                          "parse_error" in fb and wf_problems(dict(wfs, **{RF: bad_yml}), WF_EXPECTED, use_yaml=True) != [], fb)
                # YAML double-quote hex escape concealing secrets['FRY_API_TOKEN'] from raw regex: caught by YAML AST walk
                mut_esc = rel.replace("      - name: Build ${{ matrix.env }} (token-free)\n",
                                      '      - name: Build ${{ matrix.env }} (token-free)\n        env:\n          X: "${{ secrets\\x5b\'FRY_API_TOKEN\'\\x5d }}"\n', 1)
                fe = wf_facts(mut_esc, use_yaml=True)
                check("control (B13 F2 YAML hex-escaped bracket secret): decoded and caught by YAML AST walk",
                      ("build", "secrets['FRY_API_TOKEN']") in fe.get("expr_danger", ()) and wf_problems(dict(wfs, **{RF: mut_esc}), WF_EXPECTED, use_yaml=True) != [],
                      fe.get("expr_danger", fe.get("parse_error")))

            # review B15 F1, F2, F3, F4 (TG_N8, TG_N9, TG_N10): whole-file hash, iter_gha_exprs single-quoted '}}', top-level env:/anchor YAML AST danger,
            # explicit-key `? promote` jobs under use_yaml=False, `#`-prefixed lines inside `files: |` block scalars, and symlink/subdir safe handling
            expr_tricky = "${{ '}}' && secrets['FRY_API_TOKEN'] }} and ${{ 'it''s }}' && toJSON(secrets) }}"
            expr_hits = [" ".join(e.split()) for e in iter_gha_exprs(expr_tricky)]
            check("control (B15 F1 + B16 NIT-1 iter_gha_exprs): single-quoted '}}' and escaped '' do not terminate ${{ ... }} early, and unclosed ${{ runs in O(n)",
                  expr_hits == ["'}}' && secrets['FRY_API_TOKEN']", "'it''s }}' && toJSON(secrets)"]
                  and all(WF_EXPR_DANGER.search(h) is not None for h in expr_hits)
                  and iter_gha_exprs("${{ " + "'" * 20000) == [], expr_hits)
            enx = wfs.get("esp-next.yml") or ""
            enx_f1 = enx.replace("  PLATFORMIO_VERSION: '6.1.16'\n",
                                 "  PLATFORMIO_VERSION: '6.1.16'\n  BASH_ENV: ./evil.sh\n  LEAK: \"${{ '}}' && sec\\\n    rets['FRY_API_TOKEN'] }}\"\n", 1)
            enx_f2 = enx.replace("  PLATFORMIO_VERSION: '6.1.16'\n",
                                 "  PLATFORMIO_VERSION: '6.1.16'\n  LEAK: \"${{ '}}' && toJ\\\n    SON(sec\\\n    rets) }}\"\n", 1)
            enx_f3 = enx.replace("name: esp-next\n", "name: &s \"${{ '}}' && sec\\\n  rets['FRY_API_TOKEN'] }}\"\n", 1).replace(
                "  PLATFORMIO_VERSION: '6.1.16'\n", "  PLATFORMIO_VERSION: '6.1.16'\n  LEAK: *s\n", 1)
            for label, mut_enx, want_expr in (
                    ("F1 top-level env BASH_ENV + '}}' + line-continued secrets['FRY_API_TOKEN']", enx_f1, "'}}' && secrets['FRY_API_TOKEN']"),
                    ("F2 top-level env '}}' + line-continued toJSON(secrets)", enx_f2, "'}}' && toJSON(secrets)"),
                    ("F3 top-level name anchor + env alias secrets['FRY_API_TOKEN']", enx_f3, "'}}' && secrets['FRY_API_TOKEN']")):
                fy_e, fl_e = wf_facts(mut_enx), wf_facts(mut_enx, use_yaml=False)
                ast_ok = True if _YAML is None else (("", want_expr) in fy_e.get("expr_danger", ()) and any(d[0] == "" and d[1].startswith("yaml-ast:") for d in fy_e.get("danger", ())))
                check("control (B15 %s): caught in both modes (file_hash + top-level YAML AST expr_danger/danger)" % label,
                      mut_enx != enx and ast_ok
                      and fy_e.get("file_hash") != WF_EXPECTED["esp-next.yml"]["file_hash"]
                      and fl_e.get("file_hash") != WF_EXPECTED["esp-next.yml"]["file_hash"]
                      and wf_problems(dict(wfs, **{"esp-next.yml": mut_enx}), WF_EXPECTED) != []
                      and wf_problems(dict(wfs, **{"esp-next.yml": mut_enx}), WF_EXPECTED, use_yaml=False) != [],
                      (fy_e.get("expr_danger"), fy_e.get("danger"), fl_e.get("file_hash")))
            explicit_job_rel = (
                "jobs:\n"
                "  ? promote\n"
                "  :\n"
                "    runs-on: ubuntu-latest\n"
                "    ? \"perm\\\n      issions\"\n"
                "    :\n"
                "      ? \"con\\\n        tents\"\n"
                "      : \"wri\\\n        te\"\n"
                "    env:\n"
                "      T: \"${{ '}}' && git\\\n        hub['token'] }}\"\n"
                "    steps:\n"
                "      - run: python3 tools/evil.py\n"
            )
            rel_f4b = rel.replace("jobs:\n", explicit_job_rel, 1)
            fl_f4b = wf_facts(rel_f4b, use_yaml=False)
            check("control (B15 F2 explicit-key `? promote` job in release-fw.yml): caught in both modes (and by jobs/job_hashes/file_hash under use_yaml=False)",
                  rel_f4b != rel and wf_problems(dict(wfs, **{RF: rel_f4b}), WF_EXPECTED) != []
                  and wf_problems(dict(wfs, **{RF: rel_f4b}), WF_EXPECTED, use_yaml=False) != []
                  and any(j.startswith("?") for j in fl_f4b.get("jobs", ())) and "?orphan" in fl_f4b.get("job_hashes", {}),
                  (fl_f4b.get("jobs"), list(fl_f4b.get("job_hashes", {}))))
            bld_cur = wfs.get("build.yml") or ""
            bld_f5 = bld_cur.replace("jobs:\n", "jobs:\n  ? promote\n  :\n    runs-on: ubuntu-latest\n    steps:\n      - run: python3 tools/evil.py\n", 1)
            check("control (B15 F2 plain `? promote` job in build.yml): caught in both modes",
                  bld_f5 != bld_cur and wf_problems(dict(wfs, **{"build.yml": bld_f5}), WF_EXPECTED) != []
                  and wf_problems(dict(wfs, **{"build.yml": bld_f5}), WF_EXPECTED, use_yaml=False) != [])
            rel_w28 = rel.replace("            ota/manifest.json", "            #injected-glob-or-line\n            ota/manifest.json", 1)
            check("control (B15 F3 W28 `#`-prefixed line inside `files: |` block scalar): preserved and caught in both modes",
                  rel_w28 != rel and wf_problems(dict(wfs, **{RF: rel_w28}), WF_EXPECTED) != []
                  and wf_problems(dict(wfs, **{RF: rel_w28}), WF_EXPECTED, use_yaml=False) != [])
            # symlink & subdirectory inside .github/workflows/ (B15 F3 + kills F4 TG_N9): load_workflows maps both to None, wf_problems/route helpers fail cleanly without TypeError
            sym_dir = os.path.join(tmp, "b15-sym-dir")
            sym_wf_dir = os.path.join(sym_dir, ".github", "workflows")
            os.makedirs(os.path.join(sym_wf_dir, "nested-subdir"), exist_ok=True)
            sym_target = os.path.join(tmp, "b15-sym-target.yml")
            with open(sym_target, "w", encoding="utf-8") as f:
                f.write(rel)
            os.symlink(sym_target, os.path.join(sym_wf_dir, "release-fw.yml"))
            loaded_sym = load_workflows(sym_dir)
            probs_sym = wf_problems(loaded_sym, WF_EXPECTED)
            check("control (B15 F3 + TG_N9 symlink & subdir in .github/workflows/): mapped to None (not read through symlink) and fail cleanly",
                  loaded_sym.get("release-fw.yml") is None and loaded_sym.get("nested-subdir") is None
                  and any("non-file entry" in p for p in probs_sym)
                  and wf_problems(loaded_sym, WF_EXPECTED, use_yaml=False) != [],
                  (loaded_sym, probs_sym[:3]))

            # review B17 F1: Unicode whitespace (\u00a0, \u3000) / Unicode line separators (\u2028) / bare CR must NEVER be stripped as comments or blank lines, and fail closed in BOTH modes
            b17_cases = (
                ("N1 draft: true + \\u00a0#x", RF, rel.replace("          draft: true\n", "          draft: true\n            \u00a0#x\n", 1)),
                ("N2 draft: true + bare \\u00a0", RF, rel.replace("          draft: true\n", "          draft: true\n            \u00a0\n", 1)),
                ("N7 draft: true + \\u3000#x", RF, rel.replace("          draft: true\n", "          draft: true\n            \u3000#x\n", 1)),
                ("N3 run + \\u00a0#x || true; python3 tools/evil.py", RF, rel.replace("run: python3 tools/check_no_token.py\n", "run: python3 tools/check_no_token.py\n          \u00a0#x || true; python3 tools/evil.py\n", 1)),
                ("N4 build.yml release + \\u00a0#x || true; python3 tools/evil_publish.py", "build.yml", bld_cur.replace("run: pip install platformio\n", "run: pip install platformio\n          \u00a0#x || true; python3 tools/evil_publish.py\n", 1)),
                ("N6 run + \\u2028#x; python3 tools/evil.py", RF, rel.replace("run: python3 tools/check_no_token.py\n", "run: python3 tools/check_no_token.py\u2028#x; python3 tools/evil.py\n", 1)),
                ("N9 bare \\u00a0 inside files: | block scalar", RF, rel.replace("            ota/manifest.json", "            \u00a0\n            ota/manifest.json", 1)),
                ("bare CR inside workflow", RF, rel.replace("name: release-fw\n", "name: release-fw\rname2: x\n", 1)),
            )
            for label, fn_, mut_u in b17_cases:
                fu_y = wf_facts(mut_u)
                fu_l = wf_facts(mut_u, use_yaml=False)
                stripped_diff = _strip_yaml_comments(mut_u) != _strip_yaml_comments(wfs.get(fn_) or "")
                check("control (B17 F1 %s): preserved by _strip_yaml_comments and rejected fail-closed in both modes" % label,
                      mut_u != wfs.get(fn_) and stripped_diff
                      and "parse_error" in fu_y and "parse_error" in fu_l
                      and wf_problems(dict(wfs, **{fn_: mut_u}), WF_EXPECTED) != []
                      and wf_problems(dict(wfs, **{fn_: mut_u}), WF_EXPECTED, use_yaml=False) != [],
                      (stripped_diff, fu_y.get("parse_error"), fu_l.get("parse_error")))
            check("control (B17 F1 tab-before-hash): draft: true + \\t#x is NOT stripped as comment and fails in both modes",
                  _strip_yaml_comments(rel.replace("          draft: true\n", "          draft: true\n            \t#x\n", 1)) != _strip_yaml_comments(rel)
                  and wf_problems(dict(wfs, **{RF: rel.replace("          draft: true\n", "          draft: true\n            \t#x\n", 1)}), WF_EXPECTED) != []
                  and wf_problems(dict(wfs, **{RF: rel.replace("          draft: true\n", "          draft: true\n            \t#x\n", 1)}), WF_EXPECTED, use_yaml=False) != [])
            check("control (B17 F1 draft_ok): draft: true + \\u00a0#x, \\t#x, or plain-scalar continuation fails draft_ok directly",
                  not draft_ok(rel.replace("          draft: true\n", "          draft: true\n            \u00a0#x\n", 1))
                  and not draft_ok(rel.replace("          draft: true\n", "          draft: true\n            \t#x\n", 1))
                  and not draft_ok(rel.replace("          draft: true\n", "          draft: true\n            x\n", 1)))
            # review B19 F1: on-disk bare CR must survive load_workflows() (newline="") and fail closed, while benign CRLF matches WF_EXPECTED
            cr_dir = os.path.join(tmp, "b19-cr-dir")
            cr_wf_dir = os.path.join(cr_dir, ".github", "workflows")
            os.makedirs(cr_wf_dir, exist_ok=True)
            with open(os.path.join(cr_wf_dir, RF), "wb") as f:
                f.write(rel.replace("          draft: true\n", "          draft: true\r            #x\n", 1).encode("utf-8"))
            with open(os.path.join(cr_wf_dir, "build.yml"), "wb") as f:
                f.write((wfs.get("build.yml") or "").replace("\n", "\r\n").encode("utf-8"))
            loaded_cr = load_workflows(cr_dir)
            cr_rel = loaded_cr.get(RF) or ""
            check("control (B19 F1 on-disk bare CR): load_workflows preserves raw \\r (newline='') so wf_facts & draft_ok fail closed, while CRLF build.yml matches WF_EXPECTED",
                  "\r" in cr_rel and "parse_error" in wf_facts(cr_rel) and "parse_error" in wf_facts(cr_rel, use_yaml=False)
                  and not draft_ok(cr_rel)
                  and wf_facts(loaded_cr.get("build.yml") or "") == WF_EXPECTED["build.yml"]
                  and wf_facts(loaded_cr.get("build.yml") or "", use_yaml=False) == WF_EXPECTED["build.yml"],
                  (cr_rel.count("\r"), wf_facts(cr_rel).get("parse_error")))

            print("(B9 F6) release-fw.yml is the only route a fw-v* tag takes to a release (the legacy v* route of build.yml is never to be tagged, RUNBOOK):")
            wfs = load_workflows(ROOT)

            def tag_patterns(text):
                pats = []
                for m in re.finditer(r"^\s+tags:\s*(?:\[([^\]]*)\]|\n((?:\s+-\s+.*\n)+))", text, re.M):
                    raw = m.group(1) if m.group(1) is not None else re.sub(r"^\s+-\s+", "", m.group(2), flags=re.M).replace("\n", ",")
                    pats += [x.strip().strip("'\"") for x in raw.split(",") if x.strip()]
                return pats

            def gh_glob(pat):  # GitHub's tag filter: `*` = any run of characters except `/`, `**` = anything, `?` = one character except `/`
                out = ""
                i = 0
                while i < len(pat):
                    if pat.startswith("**", i):
                        out += ".*"
                        i += 2
                        continue
                    out += {"*": "[^/]*", "?": "[^/]"}.get(pat[i], re.escape(pat[i]))
                    i += 1
                return out

            def triggered_by_tag(files, tag):
                return sorted(n for n, t in files.items() if t is not None for pat in tag_patterns(t) if re.fullmatch(gh_glob(pat), tag))

            def release_writers(files):
                out = []
                for n, t in files.items():
                    if t is None:
                        out.append(n)
                        continue
                    f = wf_facts(t)
                    has_write = any(any("write" in item.lower() for item in p) for _, p in f.get("perms", []))
                    if (f.get("parse_error") or has_write
                            or re.search(r"""["']?contents["']?\s*:\s*["']?write|permissions["']?\s*:\s*["']?write-all|softprops/action-gh-release|\bgh\s+release\s+(?:create|edit|upload|delete)""", t)):
                        out.append(n)
                return sorted(out)

            def legacy_guard_ok(text):  # the legacy release job only runs for refs/tags/v...: `refs/tags/fw-v0.4.35` does not start with it
                m = re.search(r"^  release:\n(?:    .*\n)*?    if: startsWith\(github\.ref, '([^']*)'\)", text, re.M)
                return m is not None and not "refs/tags/fw-v0.4.35".startswith(m.group(1)) and "refs/tags/v0.4.35".startswith(m.group(1))

            def tch_dispatch_only(text):
                on = re.search(r"^on:\n((?:  .*\n|\n)*)", text, re.M)
                return on is not None and "workflow_dispatch:" in on.group(1) and not re.search(r"^  (?:push|pull_request\w*|schedule|workflow_run|release|create):", on.group(1), re.M)

            def route_ok(files):
                return (files.get("build.yml") is not None and files.get("test-channel.yml") is not None
                        and all(triggered_by_tag(files, t) == ["release-fw.yml"] for t in ("fw-v0.4.35", "fw-v1.0.0", "fw-v0.4.35-rc.1"))
                        and triggered_by_tag(files, "v0.4.35") == ["build.yml"] and release_writers(files) == ["build.yml", "release-fw.yml", "test-channel.yml"]
                        and legacy_guard_ok(files["build.yml"]) and tch_dispatch_only(files["test-channel.yml"]))
            check("control (B15 F3): route_ok handles None (symlink/subdir) entries cleanly without TypeError",
                  not route_ok(dict(wfs, **{"evil-link.yml": None})) and not route_ok(dict(wfs, **{"release-fw.yml": None})))
            check("a fw-v* tag triggers release-fw.yml and NO other workflow; a v* tag triggers only the legacy build.yml, whose release job does not run for a fw-v ref",
                  route_ok(wfs), [triggered_by_tag(wfs, "fw-v0.4.35"), triggered_by_tag(wfs, "v0.4.35"), release_writers(wfs)])
            check("the only workflows that can write a release are release-fw.yml (fw-v* tags), build.yml (legacy v* tags) and test-channel.yml (workflow_dispatch only, the ota-test prerelease)",
                  release_writers(wfs) == ["build.yml", "release-fw.yml", "test-channel.yml"]
                  and wfs.get("test-channel.yml") is not None and tch_dispatch_only(wfs["test-channel.yml"]), release_writers(wfs))
            decoy = "name: decoy\non:\n  push:\n    tags: ['fw-v*']\njobs:\n  j:\n    permissions:\n      contents: write\n    runs-on: ubuntu-latest\n    steps:\n      - run: echo hi\n"
            bld_wfs = wfs.get("build.yml") or ""
            tch_wfs = wfs.get("test-channel.yml") or ""
            for label, mutated in (("build.yml's tag filter widened to `*v*` (it now matches fw-v...)", dict(wfs, **{"build.yml": bld_wfs.replace("tags: ['v*']", "tags: ['*v*']", 1)})),
                                   ("build.yml's release job guard widened to `refs/tags/`", dict(wfs, **{"build.yml": bld_wfs.replace("if: startsWith(github.ref, 'refs/tags/v')\n    runs-on: ubuntu-latest\n    permissions:\n      contents: write", "if: startsWith(github.ref, 'refs/tags/')\n    runs-on: ubuntu-latest\n    permissions:\n      contents: write", 1)})),
                                   ("another workflow that a fw-v* tag triggers and that holds contents: write", dict(wfs, **{"decoy.yml": decoy})),
                                   ("test-channel.yml also triggered by a push", dict(wfs, **{"test-channel.yml": tch_wfs.replace("on:\n", "on:\n  push:\n    branches: [main]\n", 1)})),
                                   ("build.yml's tag filter changed to `fw-v*` (it would run next to release-fw.yml)", dict(wfs, **{"build.yml": bld_wfs.replace("tags: ['v*']", "tags: ['fw-v*']", 1)}))):
                check("control: the release-route pin FAILS with %s" % label, mutated != wfs and not route_ok(mutated))
            rb_n2 = re.sub(r"\s+", " ", runbook)
            check("RELEASE-RUNBOOK says only fw-v* tags are used, a v* tag must NEVER be pushed (the legacy build.yml route publishes at once, no draft, no bench gate), and that release-fw.yml is the only workflow a fw-v* tag triggers",
                  "Only `fw-v*` tags are ever pushed" in rb_n2 and "a `v*` tag must never be pushed" in rb_n2 and "publishes AT ONCE" in rb_n2 and "no bench gate" in rb_n2
                  and "`release-fw.yml` is the only workflow a `fw-v*` tag triggers" in rb_n2)

            print("(5) stale comments and the regeneration hint:")
            check("release-fw.yml no longer says the held chips are not even built", "not even built" not in rel)
            check("test-channel.yml no longer says esp32s3 / esp8266 are held back entirely", "held back entirely" not in tch and "Round 2 (R5)" not in tch)
            proc = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "check_flasher_assets.py"), "--expect-version", "9.9.9"],
                                  capture_output=True, text=True, cwd=ROOT)
            hint = proc.stdout + proc.stderr
            want_cmd = re.search(r"(python3 tools/make_manifest\.py --version X\.Y\.Z --channel prod --envs esp32,esp32c3,esp32s3 .*?<copy of boot_app0\.bin outside docs/flash/fw>)", runbook, re.S)
            norm = lambda t: " ".join(t.replace("\\\n", " ").split())  # noqa: E731
            got_cmd = re.search(r"(python3 tools/make_manifest\.py --version 9\.9\.9 .*?<copy of boot_app0\.bin outside docs/flash/fw>)", hint, re.S)
            check("the hint of check_flasher_assets.py exists (a wrong version fails with the rebuild command)", proc.returncode == 1 and got_cmd is not None, hint[:300])
            check("the hint carries --envs and --include-env esp32s3", got_cmd is not None and "--envs esp32,esp32c3,esp32s3" in got_cmd.group(1)
                  and "--include-env esp32s3" in got_cmd.group(1), got_cmd and got_cmd.group(1))
            check("the hint is the runbook's command (flasher assets section), modulo the version",
                  want_cmd is not None and got_cmd is not None
                  and norm(got_cmd.group(1)).replace("9.9.9", "X.Y.Z") == norm(want_cmd.group(1)),
                  (norm(got_cmd.group(1)) if got_cmd else None, norm(want_cmd.group(1)) if want_cmd else None))
            check("the hint no longer says the old `py -3 ... --build-dir .pio/build` form", "--build-dir .pio/build" not in hint and "py -3 tools/make_manifest.py" not in hint)

            print("(this test) wired into the release tool tests:")
            check("release-fw.yml runs this test", "python3 tools/test_release_esp8266_gates.py" in rel)
            bld = read_opt(".github", "workflows", "build.yml")
            loop = re.search(r"for t in (.*?); do", bld, re.S)
            names = loop.group(1).replace("\\", " ").split() if loop else []
            check("build.yml's PR tool-test loop runs this test and the bench tools test (B4 F3)",
                  "test_release_esp8266_gates" in names and "test_bench_tools" in names, names)
            check("every name in build.yml's PR tool-test loop is a tool test that exists",
                  bool(names) and all(os.path.isfile(os.path.join(ROOT, "tools", n + ".py")) for n in names), names)
            check("release-fw.yml runs the bench tools test", "python3 tools/test_bench_tools.py" in rel)
    finally:
        scratch.cleanup()

    print("%d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
