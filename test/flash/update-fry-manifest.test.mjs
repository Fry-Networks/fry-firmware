// node --test test/flash/update-fry-manifest.test.mjs
//
// Review C14 F1 (the last bullet): manifest-fry.json (the "all boards" button) was written by nobody. tools/update_fry_manifest.py now
// writes it from manifest.json and the files in docs/flash/boards/ at a flasher move (RELEASE-RUNBOOK.md section 5, step 2), and the
// workflow job that runs the node suite is wired next to the other jobs of build.yml. Run on a throwaway copy.
//
// Review C16-04 (round 8): the tool used to keep the old catalog builds and only re-hash their files, and --check only compared the tool
// with itself, so a 0.4.35 move that left the Pico and BK7231N files at 0.4.34 was stamped with the new version and reported "up to date"
// by the tool, --check and both gates. The tool now takes the version the move is for (and the published RBL's sha256), verifies every
// catalog file with the release gates' own functions, writes nothing when one is stale, and --check runs the same verification.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, writeFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import path from "node:path";
import { build, moveTo, reversionUf2, root, withSandbox } from "./_gate-sandbox.mjs";

const RBL = "boards/fry-bk7231n-app.0x011000.rbl";
/** Run the tool the way the runbook says: the version of the move and the published RBL's sha256 (here: the file's own, unless given). */
const tool = (s, extra = [], { version = s.j("manifest.json").version, rbl = s.sha(RBL) } = {}) =>
  spawnSync("python3", ["-I", path.join(s.dir, "tools/update_fry_manifest.py"), "--expect-version", version, "--expect-rbl-sha256", rbl, ...extra], { encoding: "utf8" });

test("on the committed tree the tool changes nothing: --check says up to date, a write is byte-identical", withSandbox((s) => {
  const before = readFileSync(s.flash("manifest-fry.json"), "utf8");
  const c = tool(s, ["--check"]);
  assert.equal(c.status, 0, c.stderr);
  assert.match(c.stdout, /manifest-fry\.json is up to date \(catalog files verified for 0\.4\.36\)/);
  const w = tool(s);
  assert.equal(w.status, 0, w.stderr);
  assert.equal(readFileSync(s.flash("manifest-fry.json"), "utf8"), before);
}));

test("both arguments are required, and malformed ones are refused before anything is read", withSandbox((s) => {
  const bare = spawnSync("python3", ["-I", path.join(s.dir, "tools/update_fry_manifest.py"), "--check"], { encoding: "utf8" });
  assert.notEqual(bare.status, 0);
  assert.match(bare.stderr, /--expect-version.*--expect-rbl-sha256.*required|required: --expect-version/s);
  assert.match(tool(s, [], { version: "0.4.35-rc1" }).stderr, /--expect-version '0\.4\.35-rc1' is not a plain X\.Y\.Z/);
  assert.match(tool(s, [], { version: "0.04.3" }).stderr, /--expect-version '0\.04\.3' is not a plain X\.Y\.Z/);
  assert.match(tool(s, [], { rbl: "ABC" }).stderr, /--expect-rbl-sha256 must be 64 lower-case hex digits/);
}));

test("C18-02 / C18-04 / C17: update_fry_manifest refuses UF2 files with NOT_MAIN_FLASH, non-256B blocks, ota-test URL, or stripped RP2350 IMAGE_DEF", withSandbox((s) => {
  const before = readFileSync(s.flash("manifest-fry.json"), "utf8");
  const rblSha = s.sha(RBL);
  const rp2040Orig = s.read("boards/fry-rp2040.uf2");
  const rp2350Orig = s.read("boards/fry-rp2350.uf2");

  // 1. UF2_FLAG_NOT_MAIN_FLASH (0x0001)
  const notMain = Buffer.from(rp2040Orig);
  notMain.writeUInt32LE(notMain.readUInt32LE(8) | 0x0001, 8);
  s.write("boards/fry-rp2040.uf2", notMain);
  let r = tool(s, [], { rbl: rblSha });
  assert.equal(r.status, 1);
  assert.match(r.stderr, /UF2_FLAG_NOT_MAIN_FLASH/);
  assert.equal(readFileSync(s.flash("manifest-fry.json"), "utf8"), before);

  // 2. Non-256-byte UF2 payload (128 bytes)
  const blk0 = Buffer.from(rp2040Orig.subarray(0, 512));
  blk0.writeUInt32LE(128, 16);
  const badSize = Buffer.concat([blk0, rp2040Orig.subarray(512)]);
  s.write("boards/fry-rp2040.uf2", badSize);
  r = tool(s, [], { rbl: rblSha });
  assert.equal(r.status, 1);
  assert.match(r.stderr, /payload size 128, expected 256/);
  assert.equal(readFileSync(s.flash("manifest-fry.json"), "utf8"), before);

  // 3. ota-test channel URL in RP2040 UF2
  const otaUf2 = Buffer.from(rp2040Orig);
  const needle = Buffer.from("releases/download/ota-test/");
  const zero = Buffer.alloc(needle.length + 2);
  let placed = false;
  for (let i = 4; i < otaUf2.length / 512; i++) {
    const pay = otaUf2.subarray(i * 512 + 32, i * 512 + 32 + 256);
    const at = pay.indexOf(zero);
    if (at >= 0) { needle.copy(pay, at + 1); placed = true; break; }
  }
  assert.ok(placed);
  s.write("boards/fry-rp2040.uf2", otaUf2);
  r = tool(s, [], { rbl: rblSha });
  assert.equal(r.status, 1);
  assert.match(r.stderr, /releases\/download\/ota-test\//);
  assert.equal(readFileSync(s.flash("manifest-fry.json"), "utf8"), before);
  s.write("boards/fry-rp2040.uf2", rp2040Orig);

  // 4. Stripped RP2350 IMAGE_DEF
  const noDef = Buffer.from(rp2350Orig);
  const magic = Buffer.from([0xd3, 0xde, 0xff, 0xff]);
  for (let i = 0; i < Math.min(16, noDef.length / 512); i++) {
    const pay = noDef.subarray(i * 512 + 32, i * 512 + 32 + 256);
    for (let at = pay.indexOf(magic); at >= 0; at = pay.indexOf(magic, at + 1)) pay.fill(0, at, at + 4);
  }
  s.write("boards/fry-rp2350.uf2", noDef);
  r = tool(s, [], { rbl: rblSha });
  assert.equal(r.status, 1);
  assert.match(r.stderr, /IMAGE_DEF/);
  assert.equal(readFileSync(s.flash("manifest-fry.json"), "utf8"), before);
}));

test("a flasher move: every file is re-versioned, the tool brings manifest-fry.json along, and both gates then pass", withSandbox((s) => {
  const m0 = s.j("manifest.json");
  moveTo(s, "0.4.37", { fry: false });
  const lag = s.checker("0.4.37");
  assert.equal(lag.status, 1, "the checker must see manifest-fry.json lagging behind (it says 0.4.36)");
  assert.match(lag.stderr, /web manifest manifest-fry\.json says version='0\.4\.36' but the release is '0\.4\.37'/);
  const c = tool(s, ["--check"]);
  assert.equal(c.status, 1);
  assert.match(c.stderr, /not what manifest\.json and boards\/ produce/);
  const w = tool(s);
  assert.equal(w.status, 0, w.stderr);
  const fry = s.j("manifest-fry.json");
  assert.equal(fry.version, "0.4.37");
  assert.deepEqual(fry.builds.slice(0, 4), s.j("manifest.json").builds);
  assert.ok(!("allow_downgrade" in fry));
  assert.notEqual(s.j("manifest.json").version, m0.version);
  const r = s.checker("0.4.37");
  assert.equal(r.status, 0, r.stdout + r.stderr);
  const g = s.gate({ FLASHER_VERSION: "0.4.37" });
  assert.equal(g.status, 0, g.stdout + g.stderr);
  assert.match(g.stdout, /^esp8266: served at fw\/firmware-esp8266\.bin, which reports 0\.4\.37 - way back: \['ESP8266'\] at 0\.3\.3/);
  assert.equal(tool(s, ["--check"], { version: "0.4.37" }).status, 0);
}));

// C16 F02: the move that replaced the three ESP32 apps and forgot the catalog. Every statement about it was "OK" before.
test("C16 F02: a 0.4.37 move whose Pico and Pico 2 files are still 0.4.36 is refused by the tool, by --check, and by both gates", withSandbox((s) => {
  moveTo(s, "0.4.37", { catalog: false });
  const w = tool(s);
  assert.equal(w.status, 1);
  assert.match(w.stderr, /the catalog is not the release's, nothing was written/);
  assert.match(w.stderr, /\[uf2\] RP2040: boards\/fry-rp2040\.uf2 its image carries b'"fw":"0\.4\.37","chip":"RP2040"' 0 times/);
  assert.match(w.stderr, /\[uf2\] RP2350: boards\/fry-rp2350\.uf2 its image carries b'"fw":"0\.4\.37","chip":"RP2350"' 0 times/);
  assert.equal(tool(s, ["--check"]).status, 1, "--check must re-validate the files, not only compare the tool with itself");
  const before = readFileSync(s.flash("manifest-fry.json"), "utf8");
  assert.equal(before, JSON.stringify(s.j("manifest-fry.json"), null, 2) + "\n", "the failed run wrote nothing");
  // hand-edit manifest-fry.json to 0.4.37 (what the old tool did): both gates see the stale files
  const fry = s.j("manifest-fry.json");
  fry.version = "0.4.37";
  s.w("manifest-fry.json", fry);
  const c = s.checker("0.4.37");
  assert.equal(c.status, 1);
  assert.match(c.stderr, /\[uf2\] manifest-fry\.json RP2040: boards\/fry-rp2040\.uf2 its image carries b'"fw":"0\.4\.37","chip":"RP2040"' 0 times/);
  const g = s.gate({ FLASHER_VERSION: "0.4.37" });
  assert.notEqual(g.status, 0);
  assert.match(g.stderr, /\[marker\] manifest-fry\.json RP2040 boards\/fry-rp2040\.uf2: carries b'"fw":"0\.4\.37","chip":"RP2040"' 0 times/);
}));

test("the Pico files may be new while the BK7231N RBL is the published asset of the move: the digest comes from the release, not from the tree", withSandbox((s) => {
  moveTo(s, "0.4.37");
  const stale = tool(s, [], { version: "0.4.37", rbl: "0".repeat(64) });
  assert.equal(stale.status, 1);
  assert.match(stale.stderr, /\[pin\] BK7231N: boards\/fry-bk7231n-app\.0x011000\.rbl has sha256 [0-9a-f]{64}, the published asset has 0{64}/);
  assert.match(stale.stderr, /\[pin\] the PINNED table of tools\/check_flasher_assets\.py \(and PIN in release-fw\.yml\) says [0-9a-f]{64} for boards\/fry-bk7231n-app\.0x011000\.rbl, the published asset is 0{64}/);
  // a new RBL copied over the old one, the pin tables not edited: the file now differs from the PINNED sha although it matches the asset
  const bytes = s.read(RBL);
  bytes[100] ^= 0xff; // the RBL header sits in the last 160 bytes: this is still a valid app image header
  s.write(RBL, bytes);
  const r = tool(s, [], { version: "0.4.37" });
  assert.equal(r.status, 1);
  assert.match(r.stderr, /\[pin\] the PINNED table .* says [0-9a-f]{64} for boards\/fry-bk7231n-app\.0x011000\.rbl, the published asset is [0-9a-f]{64}: edit both in this commit/);
  const c = s.checker("0.4.37");
  assert.match(c.stderr, /\[pin\] manifest-fry\.json BK7231N: boards\/fry-bk7231n-app\.0x011000\.rbl is not the pinned published file/);
}));

test("the catalog entries are written fresh (no version, no serialType, one pinned part) and screen_presets are the firmware's", withSandbox((s) => {
  const before = s.j("manifest-fry.json");
  // an old tool kept whatever the file had: a stale label on a catalog build, a serialType
  const stained = s.j("manifest-fry.json");
  build(stained, "RP2040").version = "0.4.20";
  build(stained, "BK7231N").version = "0.0.1";
  build(stained, "BK7231N").serialType = "cdc";
  s.w("manifest-fry.json", stained);
  assert.equal(tool(s, ["--check"]).status, 1, "--check sees that the file is not what the tool writes");
  const w = tool(s);
  assert.equal(w.status, 0, w.stderr);
  assert.deepEqual(s.j("manifest-fry.json"), before);
  assert.equal(readFileSync(s.flash("manifest-fry.json"), "utf8"), JSON.stringify(before, null, 2) + "\n");
}));

test("it refuses to write when a catalog file is missing, and writes nothing", withSandbox((s) => {
  const before = readFileSync(s.flash("manifest-fry.json"), "utf8");
  const sha = s.sha(RBL);
  const uf2 = s.flash("boards/fry-rp2350.uf2");
  const bytes = s.read("boards/fry-rp2350.uf2");
  s.write("boards/fry-rp2350.uf2", Buffer.alloc(0));
  const r = tool(s, [], { rbl: sha });
  assert.equal(r.status, 1);
  assert.match(r.stderr, /RP2350: boards\/fry-rp2350\.uf2 is not a whole number of 512-byte UF2 blocks/);
  assert.equal(readFileSync(s.flash("manifest-fry.json"), "utf8"), before);
  writeFileSync(uf2, bytes);
  const gone = s.flash("boards/fry-rp2040.uf2");
  writeFileSync(gone, reversionUf2(s.read("boards/fry-rp2040.uf2"), '"fw":"0.4.36"', '"fw":"0.4.35"'));
  const stale = tool(s, [], { rbl: sha });
  assert.equal(stale.status, 1);
  assert.match(stale.stderr, /\[uf2\] RP2040: boards\/fry-rp2040\.uf2 its image carries b'"fw":"0\.4\.36","chip":"RP2040"' 0 times/);
  assert.equal(readFileSync(s.flash("manifest-fry.json"), "utf8"), before);
}));

test("manifest.json must be the version of the move: a tool run for the wrong version writes nothing", withSandbox((s) => {
  const r = tool(s, [], { version: "0.4.37" });
  assert.equal(r.status, 1);
  assert.match(r.stderr, /manifest\.json says version '0\.4\.36', this move is for '0\.4\.37'/);
}));

test("the runbook has the move run the tool and the node suite, and build.yml runs the node suite on every push and PR", () => {
  const runbook = readFileSync(path.join(root, "docs/RELEASE-RUNBOOK.md"), "utf8").replace(/\s+/g, " ");
  assert.ok(runbook.includes("python3 tools/update_fry_manifest.py --expect-version X.Y.Z --expect-rbl-sha256"), "runbook: the tool, with the version and the published RBL digest");
  assert.ok(runbook.includes("Never edit `manifest-fry.json` by hand."), "runbook: no hand edits");
  assert.ok(runbook.includes("node --test test/flash/*.test.mjs"), "runbook: the node suite");
  const yml = readFileSync(path.join(root, ".github/workflows/build.yml"), "utf8");
  const job = /\n {2}flasher-node-tests:\n([\s\S]*?)\n {2}[a-z-]+:\n/.exec(yml)?.[1] ?? "";
  assert.ok(job.includes("run: node --test test/flash/*.test.mjs"), "build.yml: the job runs the suite");
  assert.ok(!/\n {4}if:/.test(job), "build.yml: the job is not limited to tags");
  const on = /\non:\n([\s\S]*?)\n\njobs:/.exec(yml)?.[1] ?? "";
  assert.ok(/push:\n\s+branches: \[main,/.test(on) && /pull_request:/.test(on), "build.yml: runs on push to main and on pull requests");
});
