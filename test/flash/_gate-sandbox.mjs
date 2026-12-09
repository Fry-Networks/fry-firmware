// Shared by the gate tests (not a test itself: the node runner only takes *.test.mjs).
//
// The two release gates of the flasher are run on a THROWAWAY COPY of the files they read, so each test edits the copy and the
// repo's own tree is never touched:
//   - tools/check_flasher_assets.py (the checker; it resolves everything from its own location), and
//   - the inline `python3 - <<'EOF'` script of release-fw.yml's `flasher-assets` job, extracted from the workflow and run with
//     the copy as its working directory (that is how the job runs it, from the repo root).
import { cpSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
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

/** The held 0.3.3 image (fw/hold/firmware-esp8266.bin): the way back, never served under the release name. */
export const HELD_SHA256 = "3f0c56c910bc16bd00ee6c08f6da3ed595b4d3ebe2e6cd7359bfb34aafe8f123";

/** CRC-32/MPEG-2 (poly 0x04C11DB7, init 0xFFFFFFFF, no reflection, no final xor): the CRC tools/elf2bin.py (eboot's crc8266) writes into the image. */
const CRC_TABLE = Array.from({ length: 256 }, (_, i) => {
  let c = (i << 24) >>> 0;
  for (let k = 0; k < 8; k++) c = (c & 0x80000000 ? (c << 1) ^ 0x04c11db7 : c << 1) >>> 0;
  return c;
});
export const crc32mpeg2 = (buf) => {
  let c = 0xffffffff;
  for (const b of buf) c = ((c << 8) ^ CRC_TABLE[((c >>> 24) ^ b) & 0xff]) >>> 0;
  return c >>> 0;
};

/** Where the first app segment's data starts (0x1000 + 8-byte header + 8-byte segment header): elf2bin writes (file size, CRC) into its first 8 bytes. */
export const ESP8266_APP = 0x1000;
export const ESP8266_SLOTS = 0x1010;

/**
 * The ESP8266 whole-flash image `buf` (eboot at 0, app at 0x1000) with everything elf2bin.py computes recomputed: the app's XOR checksum
 * byte (over its segments, the two CRC words counted as zero), the size word at 0x1010 and the CRC at 0x1014 (over the whole file with
 * both words zero). An edit made through this is a valid image again; one made without it is not.
 */
export function sealEsp8266Image(buf) {
  const out = Buffer.from(buf);
  out.fill(0, ESP8266_SLOTS, ESP8266_SLOTS + 8);
  let pos = ESP8266_APP + 8;
  let x = 0xef;
  for (let i = 0; i < out[ESP8266_APP + 1]; i++) {
    const n = out.readUInt32LE(pos + 4);
    pos += 8;
    for (let k = 0; k < n; k++) x ^= out[pos + k];
    pos += n;
  }
  out[pos + 15 - (pos % 16)] = x;
  out.writeUInt32LE(crc32mpeg2(out), ESP8266_SLOTS + 4);
  out.writeUInt32LE(out.length, ESP8266_SLOTS);
  return out;
}

/**
 * A well-formed ESP8266 whole-flash image around `text`: the held image's eboot at 0, then an app image at 0x1000 with three segments, the
 * first being the irom0 text (the 8 CRC slots, then `text`), with the checksum, size word and CRC elf2bin.py would write.
 */
export const esp8266Image = (text) => {
  const eboot = readFileSync(path.join(root, "docs/flash/fw/hold/firmware-esp8266.bin")).subarray(0, ESP8266_APP);
  const data = Buffer.concat([Buffer.alloc(8), Buffer.from(text), Buffer.alloc(4)]);
  const seg = (addr, body) => {
    const h = Buffer.alloc(8);
    h.writeUInt32LE(addr, 0);
    h.writeUInt32LE(body.length, 4);
    return Buffer.concat([h, body]);
  };
  const head = Buffer.from([0xe9, 3, 2, 0x40, 0xc0, 0x00, 0x10, 0x40]);
  let app = Buffer.concat([head, seg(0x40201010, data), seg(0x40100000, Buffer.alloc(32, 0x5a)), seg(0x3ffe8000, Buffer.alloc(24, 0xa5))]);
  app = Buffer.concat([app, Buffer.alloc(16 - (app.length % 16))]);  // the checksum is the last byte of the 16-byte row after the last segment
  return sealEsp8266Image(Buffer.concat([eboot, app]));
};

/**
 * A stand-in for the published ESP8266 image: a well-formed whole-flash image carrying the strings the real firmware has ("Fry Firmware",
 * IMPROV and the src/esp8266/wifi_provisioning.cpp:121 token). The unhold patch cannot carry the release image (the 0.4.x ESP8266 firmware is
 * not in this repo yet), so until it is in the tree every sandbox gets this one, with the main manifests' sha256 and the gates'
 * RELEASE_ESP8266 pin set as tools/refresh_esp8266_manifest_sha.py does for the real one. `extra` is appended to the irom text.
 */
export const standIn = (version, extra = "") => esp8266Image(`Fry Firmware IMPROV {"fw":"${version}","chip":"ESP8266"}${extra}`);

/** The pin line both gates carry (tools/check_flasher_assets.py, the flasher-assets job's inline script): the release image's sha256 and size. */
export const PIN_LINE = /^( *)RELEASE_ESP8266 = \{"sha256": "[0-9a-f]*", "size": \d+\}(.*)$/m;
export const setPinIn = (text, sha, size) => {
  assert.ok(PIN_LINE.test(text), "no RELEASE_ESP8266 line");
  return text.replace(PIN_LINE, (_m, indent, rest) => `${indent}RELEASE_ESP8266 = {"sha256": "${sha}", "size": ${size}}${rest}`);
};
export const pinOf = (text) => {
  const m = /RELEASE_ESP8266 = \{"sha256": "([0-9a-f]*)", "size": (\d+)\}/.exec(text);
  return m && { sha256: m[1], size: Number(m[2]) };
};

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
  // the released ESP8266 image: the tree's own once it has one (anything but the held bytes), else a stand-in; either way the sandbox's pins
  // (the checker's file and the script) follow it when the tree has not pinned it yet, exactly what refresh_esp8266_manifest_sha.py does
  const image = flash("fw/firmware-esp8266.bin");
  if (!existsSync(image) || sha256(readFileSync(image)) === HELD_SHA256) {
    const bytes = standIn(version);
    writeFileSync(image, bytes);
    for (const f of ["manifest.json", "manifest-fry.json"]) {
      const m = JSON.parse(readFileSync(flash(f), "utf8"));
      m.builds.find((b) => b.chipFamily === "ESP8266").parts[0].sha256 = sha256(bytes);
      writeFileSync(flash(f), JSON.stringify(m, null, 2) + "\n");
    }
    writeFileSync(path.join(dir, "tools/check_flasher_assets.py"), setPinIn(readFileSync(path.join(dir, "tools/check_flasher_assets.py"), "utf8"), sha256(bytes), bytes.length));
    script = setPinIn(script, sha256(bytes), bytes.length);
  }
  const self = {
    dir,
    flash,
    version,
    j: (f) => JSON.parse(readFileSync(flash(f), "utf8")),
    w: (f, o) => writeFileSync(flash(f), JSON.stringify(o, null, 2) + "\n"),
    read: (f) => readFileSync(flash(f)),
    write: (f, buf) => writeFileSync(flash(f), buf),
    sha: (f) => sha256(readFileSync(flash(f))),
    // the RELEASE_ESP8266 pin of this sandbox's two gates: set to (sha, size), or to what the served file is now, or unset
    pin: (sha, size) => {
      const c = path.join(dir, "tools/check_flasher_assets.py");
      writeFileSync(c, setPinIn(readFileSync(c, "utf8"), sha, size));
      script = setPinIn(script, sha, size);
    },
    repin: () => { const b = readFileSync(flash("fw/firmware-esp8266.bin")); self.pin(sha256(b), b.length); },
    pinned: () => ({ checker: pinOf(readFileSync(path.join(dir, "tools/check_flasher_assets.py"), "utf8")), script: pinOf(script) }),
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

/** The ESP8266 whole-flash image `buf` with its version token `"fw":"<from>","chip":"ESP8266"` replaced (same length), sealed again (checksum, size word, CRC). */
export function reversionEsp8266Image(buf, from, to) {
  const out = Buffer.from(buf);
  const a = Buffer.from(`"fw":"${from}","chip":"ESP8266"`);
  const b = Buffer.from(`"fw":"${to}","chip":"ESP8266"`);
  assert.equal(a.length, b.length);
  for (let i = out.indexOf(a); i >= 0; i = out.indexOf(a, i + 1)) b.copy(out, i);
  return sealEsp8266Image(out);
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
  if (apps) {
    // the released ESP8266 image moves with the other apps; the move commit pins the new release image (RELEASE_ESP8266) in both gates
    s.write("fw/firmware-esp8266.bin", reversionEsp8266Image(s.read("fw/firmware-esp8266.bin"), from, to));
    newSha["fw/firmware-esp8266.bin"] = s.sha("fw/firmware-esp8266.bin");
    s.repin();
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
