// Shared by the gate tests (not a test itself: the node runner only takes *.test.mjs).
//
// The two release gates of the flasher are run on a THROWAWAY COPY of the files they read, so each test edits the copy and the
// repo's own tree is never touched:
//   - tools/check_flasher_assets.py (the checker; it resolves everything from its own location), and
//   - the inline `python3 - <<'EOF'` script of release-fw.yml's `flasher-assets` job, extracted from the workflow and run with
//     the copy as its working directory (that is how the job runs it, from the repo root).
import { cpSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { tmpdir } from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import assert from "node:assert/strict";

const here = path.dirname(fileURLToPath(import.meta.url));
export const root = path.resolve(here, "../..");

/** The inline script of the flasher-assets job of `workflow` (default: this repo's release-fw.yml), dedented as the shell sees it. */
export function gateScript(base = root) {
  const yml = readFileSync(path.join(base, ".github/workflows/release-fw.yml"), "utf8");
  const from = yml.indexOf("\n  flasher-assets:\n");
  const to = yml.indexOf("\n  release:\n");
  assert.ok(from > 0 && to > from, "flasher-assets job not found");
  const m = /python3 - <<'EOF'\n([\s\S]*?)\n\s*EOF\n/.exec(yml.slice(from, to));
  assert.ok(m, "the job has no inline python script");
  const lines = m[1].split("\n");
  const indent = /^ */.exec(lines[0])[0].length;
  return lines.map((l) => l.slice(indent)).join("\n") + "\n";
}

/**
 * The version the flasher may serve, as committed in the `flasher-assets` job's env (FLASHER_VERSION). Both gates take their expectation
 * from it and never from the manifests they guard (review C16-12); the sandbox runs them with it, so a mutation of the data that moves
 * the versions consistently (A16/A17 of C16) still fails.
 */
export function flasherVersion(base = root) {
  const yml = readFileSync(path.join(base, ".github/workflows/release-fw.yml"), "utf8");
  const job = yml.slice(yml.indexOf("\n  flasher-assets:\n"), yml.indexOf("\n  release:\n"));
  const m = /^ +FLASHER_VERSION: "([^"]*)"$/m.exec(job);
  assert.ok(m, "the flasher-assets job has no FLASHER_VERSION in its env");
  return m[1];
}

export const sha256 = (buf) => createHash("sha256").update(buf).digest("hex");

/** What both gates read, copied: the manifests and every served file, the Improv glue (the name), and the gate programs. */
export function sandbox({ script = gateScript(), base = root } = {}) {
  const dir = mkdtempSync(path.join(tmpdir(), "flasher-gates-"));
  for (const d of ["tools", "src/core", "docs/flash"]) mkdirSync(path.join(dir, d), { recursive: true });
  for (const f of ["tools/check_flasher_assets.py", "tools/make_manifest.py", "tools/update_fry_manifest.py", "src/core/improv_serial_glue.cpp"]) {
    cpSync(path.join(base, f), path.join(dir, f));
  }
  for (const f of ["manifest.json", "manifest-fry.json", "manifest-hold.json"]) cpSync(path.join(base, "docs/flash", f), path.join(dir, "docs/flash", f));
  for (const d of ["fw", "boards"]) cpSync(path.join(base, "docs/flash", d), path.join(dir, "docs/flash", d), { recursive: true });
  const flash = (f) => path.join(dir, "docs/flash", f);
  const version = flasherVersion(base);
  const self = {
    dir,
    flash,
    version,
    j: (f) => JSON.parse(readFileSync(flash(f), "utf8")),
    w: (f, o) => writeFileSync(flash(f), JSON.stringify(o, null, 2) + "\n"),
    read: (f) => readFileSync(flash(f)),
    write: (f, buf) => writeFileSync(flash(f), buf),
    sha: (f) => sha256(readFileSync(flash(f))),
    checker: (v = self.version) => spawnSync("python3", ["-I", path.join(dir, "tools/check_flasher_assets.py"), "--expect-version", v], { encoding: "utf8" }),
    gate: (env = {}) => spawnSync("python3", ["-I", "-"], { input: script, cwd: dir, encoding: "utf8", env: { ...process.env, FLASHER_VERSION: self.version, ...env } }),
  };
  return self;
}

export const withSandbox = (fn, opts) => () => {
  const s = sandbox(opts);
  try { fn(s); } finally { rmSync(s.dir, { recursive: true, force: true }); }
};

/** The ESP application image `buf` with its XOR checksum byte and appended SHA-256 recomputed (an edit that is a valid image again). */
export function sealEspImage(buf) {
  const out = Buffer.from(buf);
  let pos = 24;
  let x = 0xef;
  for (let i = 0; i < out[1]; i++) {
    const n = out.readUInt32LE(pos + 4);
    pos += 8;
    for (let k = 0; k < n; k++) x ^= out[pos + k];
    pos += n;
  }
  const c = pos + 15 - (pos % 16);
  out[c] = x;
  createHash("sha256").update(out.subarray(0, c + 1)).digest().copy(out, c + 1);
  return out;
}

/** The ESP application image `buf` with every `\0<from>\0` replaced by `\0<to>\0` (same length), sealed again. */
export function reversionEspImage(buf, from, to) {
  const out = Buffer.from(buf);
  const a = Buffer.from(`\0${from}\0`);
  const b = Buffer.from(`\0${to}\0`);
  assert.equal(a.length, b.length);
  for (let i = out.indexOf(a); i >= 0; i = out.indexOf(a, i + 1)) b.copy(out, i);
  return sealEspImage(out);
}

/** The UF2 `buf` with `from` replaced by `to` (same length) in its payload, wherever the text crosses a block boundary or not. */
export function reversionUf2(buf, from, to) {
  const out = Buffer.from(buf);
  const n = out.length / 512;
  const sizes = [];
  const pieces = [];
  for (let i = 0; i < n; i++) {
    const size = out.readUInt32LE(i * 512 + 16);
    sizes.push(size);
    pieces.push(out.subarray(i * 512 + 32, i * 512 + 32 + size));
  }
  const payload = Buffer.concat(pieces);
  const a = Buffer.from(from);
  const b = Buffer.from(to);
  assert.equal(a.length, b.length);
  for (let i = payload.indexOf(a); i >= 0; i = payload.indexOf(a, i + 1)) b.copy(payload, i);
  let at = 0;
  for (let i = 0; i < n; i++) {
    payload.copy(out, i * 512 + 32, at, at + sizes[i]);
    at += sizes[i];
  }
  return out;
}

const CHIP_SUFFIX = { ESP32: ["esp32", 0x1000], "ESP32-C3": ["esp32c3", 0], "ESP32-S3": ["esp32s3", 0] };
const merged = (s, family) => {
  const [suffix, boot] = CHIP_SUFFIX[family];
  let image = Buffer.alloc(0);
  for (const [off, kind] of [[boot, "bootloader"], [0x8000, "partitions"], [0xe000, "boot_app0"], [0x10000, "firmware"]]) {
    const part = s.read(`fw/${kind}-${suffix}.bin`);
    if (image.length < off) image = Buffer.concat([image, Buffer.alloc(off - image.length, 0xff)]);
    image = Buffer.concat([image.subarray(0, off), part, image.subarray(off + part.length)]);
  }
  return image;
};

/**
 * A flasher move to version `to`, as the runbook does it (section 5), on the sandbox `s`: the three ESP32-family apps and, unless
 * `catalog: false` (and `fry: false` leaves manifest-fry.json to the tool), the two Pico UF2 files carry the new version, the factory images are re-merged, and manifests and fw/manifest.json
 * say `to` with every sha256 re-written. The RBL is unchanged (its version is not inside it; it is pinned by sha). The held ESP8266
 * stays as it is.
 */
export function moveTo(s, to, { apps = true, catalog = true, fry = true } = {}) {
  const from = s.j("manifest.json").version;
  const ota = s.j("fw/manifest.json");
  ota.firmware_version = to;
  const newSha = {};
  if (apps) {
    for (const [family, [suffix]] of Object.entries(CHIP_SUFFIX)) {
      s.write(`fw/firmware-${suffix}.bin`, reversionEspImage(s.read(`fw/firmware-${suffix}.bin`), from, to));
      s.write(`fw/firmware-${suffix}-factory.bin`, merged(s, family));
      const env = ota.builds[suffix];
      env.sha256 = s.sha(`fw/firmware-${suffix}.bin`);
      env.factory.sha256 = s.sha(`fw/firmware-${suffix}-factory.bin`);
      newSha[`fw/firmware-${suffix}.bin`] = env.sha256;
    }
  }
  if (catalog) {
    for (const [f, chip] of [["boards/fry-rp2040.uf2", "RP2040"], ["boards/fry-rp2350.uf2", "RP2350"]]) {
      s.write(f, reversionUf2(s.read(f), `"fw":"${from}","chip":"${chip}"`, `"fw":"${to}","chip":"${chip}"`));
      newSha[f] = s.sha(f);
    }
  }
  s.w("fw/manifest.json", ota);
  for (const f of fry ? ["manifest.json", "manifest-fry.json"] : ["manifest.json"]) {
    const m = s.j(f);
    m.version = to;
    for (const b of m.builds) for (const p of b.parts) if (newSha[p.path]) p.sha256 = newSha[p.path];
    s.w(f, m);
  }
}

export const build = (m, family) => m.builds.find((b) => b.chipFamily === family);
export const clone = (x) => JSON.parse(JSON.stringify(x));

/**
 * The runbook's flasher-move gate (docs/RELEASE-RUNBOOK.md section 5, step 3): the fenced sh block, dedented, with the one line that
 * would start the node suite from inside the node suite replaced by a no-op. `node` is that line, kept so a test can say it is there.
 */
export function runbookGate(base = root) {
  const md = readFileSync(path.join(base, "docs/RELEASE-RUNBOOK.md"), "utf8");
  const from = md.indexOf("3. **Gate**");
  assert.ok(from > 0, "runbook step 3 (Gate) not found");
  const fence = /```sh\n([\s\S]*?)```/.exec(md.slice(from));
  assert.ok(fence, "runbook step 3 has no sh block");
  const text = fence[1].split("\n").map((l) => l.replace(/^ {3}/, "")).join("\n");
  const node = "node --test test/flash/*.test.mjs";
  return { text, node, runnable: (version) => text.replace("X.Y.Z", version).replace(node, ": the node suite runs the block that contains this line") };
}

/** Run the runbook's gate block as an operator does (bash -e, from the repo root) in the sandbox `s`. */
export const runRunbookGate = (s, base = root) => spawnSync("bash", ["-e", "-c", runbookGate(base).runnable(s.version)], { cwd: s.dir, encoding: "utf8" });
