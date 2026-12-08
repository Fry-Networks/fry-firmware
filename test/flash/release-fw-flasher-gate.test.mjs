// node --test test/flash/release-fw-flasher-gate.test.mjs
//
// Review C9 F6 / C10 F4: .github/workflows/release-fw.yml's `flasher-assets` job (needed by `release`, so a red gate blocks the next
// fw-v* tag) carries an inline Python assertion about the flasher manifests. Nothing ran it before a tag. This test extracts that very
// script from the workflow and runs it on a throwaway copy of the files it reads: the repo's own tree passes, and each way the
// held ESP8266 could drift (parts changed, the held file edited, the hold manifest widened, the build losing its version) fails.
//
// While ESP8266 is held the script asserts that manifest.json's ESP8266 parts ARE the held parts under fw/hold/ and that their sha256
// is the file's. patches/flasher/esp8266-unhold.patch replaces the script AND this test with the released-image version.
import { test } from "node:test";
import assert from "node:assert/strict";
import { cpSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { tmpdir } from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "../..");

/** The inline `python3 - <<'EOF'` script of the flasher-assets job, dedented as the shell sees it. */
function gateScript() {
  const yml = readFileSync(path.join(root, ".github/workflows/release-fw.yml"), "utf8");
  const from = yml.indexOf("\n  flasher-assets:\n");
  const to = yml.indexOf("\n  release:\n");
  assert.ok(from > 0 && to > from, "flasher-assets job not found");
  const m = /python3 - <<'EOF'\n([\s\S]*?)\n\s*EOF\n/.exec(yml.slice(from, to));
  assert.ok(m, "the job has no inline python script");
  const lines = m[1].split("\n");
  const indent = /^ */.exec(lines[0])[0].length;
  return lines.map((l) => l.slice(indent)).join("\n") + "\n";
}
const SCRIPT = gateScript();

function sandbox() {
  const dir = mkdtempSync(path.join(tmpdir(), "release-fw-gate-"));
  mkdirSync(path.join(dir, "docs/flash"), { recursive: true });
  for (const f of ["manifest.json", "manifest-hold.json", "manifest-fry.json"]) cpSync(path.join(root, "docs/flash", f), path.join(dir, "docs/flash", f));
  cpSync(path.join(root, "docs/flash/fw/hold"), path.join(dir, "docs/flash/fw/hold"), { recursive: true });
  return {
    dir,
    j: (f) => JSON.parse(readFileSync(path.join(dir, "docs/flash", f), "utf8")),
    w: (f, o) => writeFileSync(path.join(dir, "docs/flash", f), JSON.stringify(o, null, 2) + "\n"),
    run: () => spawnSync("python3", ["-I", "-"], { input: SCRIPT, cwd: dir, encoding: "utf8" }),
  };
}
const withSandbox = (fn) => () => {
  const s = sandbox();
  try { fn(s); } finally { rmSync(s.dir, { recursive: true, force: true }); }
};
const esp8266 = (m) => m.builds.find((b) => b.chipFamily === "ESP8266");

test("the extracted gate script is the one the workflow runs: it holds the ESP8266 assertions", () => {
  for (const needle of ['assert sorted(held) == ["ESP8266"], sorted(held)', 'assert b["parts"] == held[b["chipFamily"]], b["chipFamily"]', 'assert p["path"].startswith("fw/hold/"), p["path"]', "hashlib.sha256(data).hexdigest() == p[\"sha256\"]"]) {
    assert.ok(SCRIPT.includes(needle), needle);
  }
});

test("the repo's own tree passes the gate script", () => {
  const r = spawnSync("python3", ["-I", "-"], { input: SCRIPT, cwd: root, encoding: "utf8" });
  assert.equal(r.status, 0, r.stderr);
  assert.match(r.stdout, /^held: \['ESP8266'\] at 0\.3\.3 - served: /);
});

test("control: an untouched copy passes (so the failures below are caused by the mutation)", withSandbox(({ run }) => {
  assert.equal(run().status, 0);
}));

// C12 F2: the dedicated 0.3.3 button is the way back and says allow_downgrade: true; without it the dialog would treat the page as
// lagging behind the board and offer nothing, so the way back would silently disappear. The main buttons must never carry it.
test("mutant: manifest-hold.json loses allow_downgrade -> the gate fails", withSandbox(({ run, j, w }) => {
  const m = j("manifest-hold.json");
  delete m.allow_downgrade;
  w("manifest-hold.json", m);
  const r = run();
  assert.equal(r.status, 1);
  assert.match(r.stderr, /manifest-hold\.json lost allow_downgrade/);
}));

test("mutant: allow_downgrade is not literally true in manifest-hold.json -> the gate fails", withSandbox(({ run, j, w }) => {
  const m = j("manifest-hold.json");
  m.allow_downgrade = "true";
  w("manifest-hold.json", m);
  assert.equal(run().status, 1);
}));

for (const name of ["manifest.json", "manifest-fry.json"]) {
  test(`mutant: ${name} (a main button) gains allow_downgrade -> the gate fails`, withSandbox(({ run, j, w }) => {
    const m = j(name);
    m.allow_downgrade = true;
    w(name, m);
    const r = run();
    assert.equal(r.status, 1);
    assert.match(r.stderr, new RegExp(name.replace(".", "\\.")));
  }));
}

test("mutant: manifest.json's ESP8266 parts are no longer the held parts -> the gate fails", withSandbox(({ run, j, w }) => {
  const m = j("manifest.json");
  esp8266(m).parts[0].path = "fw/firmware-esp8266.bin";
  w("manifest.json", m);
  const r = run();
  assert.equal(r.status, 1);
  assert.match(r.stderr, /AssertionError/);
}));

test("mutant: a byte of the held image is edited (its sha256 no longer matches the manifest) -> the gate fails", withSandbox(({ dir, run }) => {
  const f = path.join(dir, "docs/flash/fw/hold/firmware-esp8266.bin");
  const data = readFileSync(f);
  data[data.length - 1] ^= 0xff;
  writeFileSync(f, data);
  assert.equal(run().status, 1);
}));

test("mutant: the hold manifest lists a second chip -> the gate fails", withSandbox(({ run, j, w }) => {
  const h = j("manifest-hold.json");
  h.builds.push({ ...esp8266(h), chipFamily: "ESP32" });
  w("manifest-hold.json", h);
  assert.equal(run().status, 1);
}));

test("mutant: the held parts move out of fw/hold/ in both manifests -> the gate fails", withSandbox(({ run, j, w }) => {
  for (const f of ["manifest.json", "manifest-hold.json"]) {
    const m = j(f);
    esp8266(m).parts[0].path = "fw/firmware-esp8266.bin";
    w(f, m);
  }
  assert.equal(run().status, 1);
}));

test("documented gap (runbook section 5, step 3): CI does not check the held build's own version; the local gate and esp8266-build-version.test.mjs do", withSandbox(({ run, j, w }) => {
  const m = j("manifest.json");
  delete esp8266(m).version;
  w("manifest.json", m);
  assert.equal(run().status, 0, "the CI script now checks the version: update the runbook's 'superset' wording and this test");
  const runbook = readFileSync(path.join(root, "docs/RELEASE-RUNBOOK.md"), "utf8").replace(/\s+/g, " ");
  assert.ok(runbook.includes("it also checks the held build's own `version`, which CI does not"), "runbook does not state the gap");
}));
