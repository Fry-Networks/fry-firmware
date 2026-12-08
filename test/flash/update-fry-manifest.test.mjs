// node --test test/flash/update-fry-manifest.test.mjs
//
// Review C14 F1 (the last bullet): manifest-fry.json (the "all boards" button) was written by nobody. tools/update_fry_manifest.py now
// writes it from manifest.json and the files in docs/flash/boards/ at a flasher move (RELEASE-RUNBOOK.md section 5, step 2), and the
// workflow job that runs the node suite is wired next to the other jobs of build.yml. Run on a throwaway copy.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, writeFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import path from "node:path";
import { build, root, withSandbox } from "./_gate-sandbox.mjs";

const tool = (s, ...args) => spawnSync("python3", ["-I", path.join(s.dir, "tools/update_fry_manifest.py"), ...args], { encoding: "utf8" });

test("on the committed tree the tool changes nothing: --check says up to date, a write is byte-identical", withSandbox((s) => {
  const before = readFileSync(s.flash("manifest-fry.json"), "utf8");
  const c = tool(s, "--check");
  assert.equal(c.status, 0, c.stderr);
  assert.match(c.stdout, /manifest-fry\.json is up to date/);
  const w = tool(s);
  assert.equal(w.status, 0, w.stderr);
  assert.equal(readFileSync(s.flash("manifest-fry.json"), "utf8"), before);
}));

test("a flasher move: manifest.json goes to the next version, the tool brings manifest-fry.json along, and the checker then passes", withSandbox((s) => {
  const m = s.j("manifest.json");
  m.version = "0.4.35";
  s.w("manifest.json", m);
  const ota = s.j("fw/manifest.json");
  ota.firmware_version = "0.4.35"; // make_manifest.py writes this one in the same step
  s.w("fw/manifest.json", ota);
  const lag = spawnSync("python3", ["-I", path.join(s.dir, "tools/check_flasher_assets.py"), "--expect-version", "0.4.35"], { encoding: "utf8" });
  assert.equal(lag.status, 1, "the checker must see manifest-fry.json lagging behind (it says 0.4.34)");
  assert.match(lag.stderr, /web manifest manifest-fry\.json says version='0\.4\.34' but the release is '0\.4\.35'/);
  const c = tool(s, "--check");
  assert.equal(c.status, 1);
  assert.match(c.stderr, /not what manifest\.json and boards\/ produce/);
  const w = tool(s);
  assert.equal(w.status, 0, w.stderr);
  const fry = s.j("manifest-fry.json");
  assert.equal(fry.version, "0.4.35");
  assert.deepEqual(fry.builds.slice(0, 4), m.builds);
  assert.ok(!("allow_downgrade" in fry));
  const r = spawnSync("python3", ["-I", path.join(s.dir, "tools/check_flasher_assets.py"), "--expect-version", "0.4.35"], { encoding: "utf8" });
  assert.equal(r.status, 0, r.stdout + r.stderr);
}));

test("the catalog entries and screen_presets are kept, and a catalog file's new bytes are re-hashed", withSandbox((s) => {
  const before = s.j("manifest-fry.json");
  const rbl = "boards/fry-bk7231n-app.0x011000.rbl";
  const bytes = s.read(rbl);
  bytes[100] ^= 0xff; // the RBL header sits in the last 160 bytes: this is still a valid app image header
  s.write(rbl, bytes);
  const w = tool(s);
  assert.equal(w.status, 0, w.stderr);
  const fry = s.j("manifest-fry.json");
  assert.deepEqual(fry.screen_presets, before.screen_presets);
  assert.deepEqual(fry.builds.map((b) => b.chipFamily), before.builds.map((b) => b.chipFamily));
  assert.equal(build(fry, "BK7231N").parts[0].sha256, s.sha(rbl));
  assert.notEqual(build(fry, "BK7231N").parts[0].sha256, build(before, "BK7231N").parts[0].sha256);
  assert.equal(build(fry, "RP2040").parts[0].sha256, build(before, "RP2040").parts[0].sha256);
  const r = s.checker();
  assert.equal(r.status, 0, r.stdout + r.stderr);
}));

test("it refuses to write when a catalog build or a catalog file is missing, and writes nothing", withSandbox((s) => {
  const before = readFileSync(s.flash("manifest-fry.json"), "utf8");
  const fry = s.j("manifest-fry.json");
  fry.builds = fry.builds.filter((b) => b.chipFamily !== "RP2350");
  s.w("manifest-fry.json", fry);
  const gone = readFileSync(s.flash("manifest-fry.json"), "utf8");
  let r = tool(s);
  assert.equal(r.status, 1);
  assert.match(r.stderr, /must have exactly one RP2350 build to keep/);
  assert.equal(readFileSync(s.flash("manifest-fry.json"), "utf8"), gone);
  writeFileSync(s.flash("manifest-fry.json"), before);
  const p = s.flash("boards/fry-rp2350.uf2");
  const m = s.j("manifest-fry.json");
  build(m, "RP2350").parts[0].path = "boards/fry-rp2350-missing.uf2";
  s.w("manifest-fry.json", m);
  r = tool(s);
  assert.equal(r.status, 1);
  assert.match(r.stderr, /boards\/fry-rp2350-missing\.uf2 is named by manifest-fry\.json but not present/);
  assert.ok(p);
}));

test("the runbook has the move run the tool and the node suite, and build.yml runs the node suite on every push and PR", () => {
  const runbook = readFileSync(path.join(root, "docs/RELEASE-RUNBOOK.md"), "utf8").replace(/\s+/g, " ");
  assert.ok(runbook.includes("python3 tools/update_fry_manifest.py"), "runbook: the tool");
  assert.ok(runbook.includes("Never edit `manifest-fry.json` by hand."), "runbook: no hand edits");
  assert.ok(runbook.includes("node --test test/flash/*.test.mjs"), "runbook: the node suite");
  const yml = readFileSync(path.join(root, ".github/workflows/build.yml"), "utf8");
  const job = /\n {2}flasher-node-tests:\n([\s\S]*?)\n {2}[a-z-]+:\n/.exec(yml)?.[1] ?? "";
  assert.ok(job.includes("run: node --test test/flash/*.test.mjs"), "build.yml: the job runs the suite");
  assert.ok(!/\n {4}if:/.test(job), "build.yml: the job is not limited to tags");
  const on = /\non:\n([\s\S]*?)\n\njobs:/.exec(yml)?.[1] ?? "";
  assert.ok(/push:\n\s+branches: \[main,/.test(on) && /pull_request:/.test(on), "build.yml: runs on push to main and on pull requests");
});
