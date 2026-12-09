// node --test test/flash/board-catalog-mapping.test.mjs
// Board catalog -> install button -> manifest -> chipFamily build -> the bytes the browser writes.
// For every card on the page this proves which button(s) can install it, that the manifest behind that button serves exactly
// the chip family the card is for (and no other card's), and that the served binaries really are for that chip: image
// header chip ids, partition table agreement with the manifest offsets, UF2 family ids, RBL header. Offsets and sha256 are
// pinned elsewhere (manifest.test.mjs, flasher-v0434-parity.test.mjs); this file pins the wiring and the chip identity, so it
// keeps holding across a release bump of the same layout.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, readdirSync, existsSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const read = (f) => readFileSync(path.join(flashDir, f), "utf8");
const json = (f) => JSON.parse(read(f));
const bytes = (f) => readFileSync(path.join(flashDir, f));
const html = read("index.html");

const PLAIN = "manifest.json";
const HOLD = "manifest-hold.json";
const FRY = "manifest-fry.json";
const MANIFESTS = { [PLAIN]: json(PLAIN), [HOLD]: json(HOLD), [FRY]: json(FRY) };
const familiesOf = (m) => MANIFESTS[m].builds.map((b) => b.chipFamily);
const buildOf = (m, family) => MANIFESTS[m].builds.find((b) => b.chipFamily === family);

// ---- page: cards and install buttons ------------------------------------------------------------------------------------
const strip = /<section id="supportedBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
const cardKeys = [...strip.matchAll(/<li class="board-card" data-board="([^"]+)"/g)].map((m) => m[1]);
const decode = (s) => s.replace(/<[^>]+>/g, "").replace(/&amp;/g, "&").replace(/\s+/g, " ").trim();
const installButtons = [...html.matchAll(/<esp-web-install-button\b[^>]*\bmanifest="([^"]+)"[^>]*>([\s\S]*?)<\/esp-web-install-button>/g)].map((m) => ({
  manifest: m[1],
  label: decode(/<button\b[^>]*\bslot="activate"[^>]*>([\s\S]*?)<\/button>/.exec(m[2])?.[1] ?? ""),
}));

// card -> chip families it needs, and the manifests (= buttons) that must / must not serve them.
// "chooser": the screen_presets list the all-boards manifest must offer for that chip (null = no chooser for it).
const CATALOG = {
  esp32: { families: ["ESP32"], via: [PLAIN, FRY], chooser: { ESP32: ["none", "oled", "cyd"] } },
  "esp32-s3": { families: ["ESP32-S3"], via: [PLAIN, FRY], chooser: { "ESP32-S3": ["none", "oled", "s3tft", "s3cap"] } },
  "esp32-c3": { families: ["ESP32-C3"], via: [PLAIN, FRY], chooser: {} },
  esp8266: { families: ["ESP8266"], via: [PLAIN, HOLD, FRY], chooser: {} },
  pico: { families: ["RP2040", "RP2350"], via: [FRY], chooser: {} },
  bk7231n: { families: ["BK7231N"], via: [FRY], chooser: {} },
  // The CYD has no firmware of its own: it is the ESP32 image plus the "cyd" screen preset chosen in the all-boards dialog.
  cyd: { families: ["ESP32"], via: [PLAIN, FRY], chooser: { ESP32: ["none", "oled", "cyd"] } },
};

test("the cards are exactly the supported catalog: no unmapped card, no CH32V003 or other unsupported-chip card", () => {
  assert.deepEqual([...cardKeys].sort(), Object.keys(CATALOG).sort());
  for (const [name, body] of [["index.html", html], ["README.md", read("README.md")], ["img/SOURCES.md", read("img/SOURCES.md")],
    ...Object.entries(MANIFESTS).map(([f, m]) => [f, JSON.stringify(m)])]) {
    assert.ok(!/CH32|\bWCH\b/i.test(body),`${name} mentions a CH32/WCH chip that is not a supported Fry target`);
  }
});

test("exactly three install buttons, each bound to one manifest, each with the label users see", () => {
  assert.equal(installButtons.length, 3);
  assert.deepEqual(installButtons.map((b) => b.manifest), [PLAIN, HOLD, FRY]);
  assert.deepEqual(installButtons.map((b) => b.label), [
    "Connect & Flash",
    `Connect & Flash ${MANIFESTS[HOLD].version} (ESP8266)`,
    "Connect & Flash (all boards)",
  ]);
});

for (const [card, spec] of Object.entries(CATALOG)) {
  test(`card ${card}: only ${spec.via.join(" / ")} serve ${spec.families.join(" + ")}`, () => {
    for (const m of Object.keys(MANIFESTS)) {
      const served = spec.families.map((f) => familiesOf(m).includes(f));
      if (spec.via.includes(m)) assert.deepEqual(served, spec.families.map(() => true), `${m} must serve ${spec.families}`);
      else assert.deepEqual(served, spec.families.map(() => false), `${m} must NOT serve ${spec.families}`);
    }
    // every button that reaches this card's chip is one of the page's buttons
    for (const m of spec.via) assert.ok(installButtons.some((b) => b.manifest === m), `no install button for ${m}`);
  });

  test(`card ${card}: screen chooser is offered exactly where the page says (${JSON.stringify(spec.chooser)})`, () => {
    for (const m of Object.keys(MANIFESTS)) {
      const sp = MANIFESTS[m].screen_presets;
      for (const f of spec.families) {
        const want = m === FRY ? spec.chooser[f] : undefined;
        assert.deepEqual(sp?.[f], want, `${m} screen_presets for ${f}`);
      }
    }
  });
}

test("screen_presets exist only in manifest-fry.json and only for ESP32 and ESP32-S3", () => {
  assert.equal(MANIFESTS[PLAIN].screen_presets, undefined);
  assert.equal(MANIFESTS[HOLD].screen_presets, undefined);
  assert.deepEqual(Object.keys(MANIFESTS[FRY].screen_presets).sort(), ["ESP32", "ESP32-S3"]);
  assert.ok(MANIFESTS[FRY].screen_presets.ESP32.includes("cyd"), "the CYD card relies on the cyd preset");
});

// ---- the bytes: ESP32 family --------------------------------------------------------------------------------------------
const ESP = {
  ESP32: { x: "esp32", chipId: 0x0000, offsets: [0x1000, 0x8000, 0xe000, 0x10000] },
  "ESP32-C3": { x: "esp32c3", chipId: 0x0005, offsets: [0x0, 0x8000, 0xe000, 0x10000] },
  "ESP32-S3": { x: "esp32s3", chipId: 0x0009, offsets: [0x0, 0x8000, 0xe000, 0x10000] },
};

function partitions(buf) {
  const rows = [];
  for (let o = 0; o + 32 <= buf.length && buf.readUInt16LE(o) === 0x50aa; o += 32) {
    rows.push({ type: buf[o + 2], sub: buf[o + 3], off: buf.readUInt32LE(o + 4), size: buf.readUInt32LE(o + 8), name: buf.subarray(o + 12, o + 28).toString("latin1").replace(/\0.*$/, "") });
  }
  return rows;
}

for (const [family, e] of Object.entries(ESP)) {
  for (const m of [PLAIN, FRY]) {
    test(`${m}: ${family} build is the ${e.x} image set (right files, offsets and chip id in the image headers)`, () => {
      const build = buildOf(m, family);
      assert.ok(build, `${family} build missing in ${m}`);
      assert.deepEqual(build.parts.map((p) => p.path), [`fw/bootloader-${e.x}.bin`, `fw/partitions-${e.x}.bin`, `fw/boot_app0-${e.x}.bin`, `fw/firmware-${e.x}.bin`]);
      assert.deepEqual(build.parts.map((p) => p.offset), e.offsets);
      const [boot, table, otadata, app] = build.parts.map((p) => bytes(p.path));
      for (const [what, img] of [["bootloader", boot], ["app", app]]) {
        assert.equal(img[0], 0xe9, `${what} image magic`);
        assert.equal(img.readUInt16LE(12), e.chipId, `${what} image header chip id is not ${family}`);
      }
      assert.equal(otadata.length, 0x2000, "boot_app0 is the 8 KiB otadata image");
      // the partition table in the build agrees with the manifest offsets: otadata, app0 and NVS are where the manifest says
      const rows = partitions(table);
      const by = Object.fromEntries(rows.map((r) => [r.name, r]));
      assert.equal(by.otadata?.off, build.parts[2].offset);
      assert.equal(by.otadata?.size, otadata.length);
      assert.equal(by.app0?.type, 0, "app0 is an app partition");
      assert.equal(by.app0?.off, build.parts[3].offset);
      assert.ok(app.length <= by.app0.size, `${family} app ${app.length} B does not fit app0 (${by.app0.size} B)`);
      assert.deepEqual([by.nvs?.off, by.nvs?.size], [0x9000, 0x5000], "NVS (miner key) window unchanged");
      for (const p of build.parts) {
        const end = p.offset + bytes(p.path).length;
        assert.ok(end <= 0x9000 || p.offset >= 0xe000, `${p.path} overlaps NVS`);
      }
    });
  }
}

test("the three ESP32-family builds are distinct images (no build points at another chip's files)", () => {
  const paths = Object.keys(ESP).flatMap((f) => buildOf(PLAIN, f).parts.map((p) => p.path));
  assert.equal(new Set(paths).size, paths.length);
  const ids = Object.keys(ESP).map((f) => bytes(buildOf(PLAIN, f).parts[3].path).readUInt16LE(12));
  assert.deepEqual(ids, [0x0000, 0x0005, 0x0009]);
});

// ---- the bytes: ESP8266 (the current release; the 0.3.3 image only behind the dedicated button) ------------------------------
test("ESP8266: manifest.json and manifest-fry.json list the same single whole-flash release image at offset 0; only manifest-hold.json has the 0.3.3 image", () => {
  const [a, b] = [PLAIN, FRY].map((m) => buildOf(m, "ESP8266"));
  assert.deepEqual(a.parts, b.parts);
  const [p] = a.parts;
  assert.equal(a.parts.length, 1);
  assert.equal(p.offset, 0);
  assert.equal(p.path, "fw/firmware-esp8266.bin");
  assert.equal(bytes(p.path)[0], 0xe9);
  const [h] = buildOf(HOLD, "ESP8266").parts;
  assert.equal(h.path, "fw/hold/firmware-esp8266.bin");
  assert.equal(MANIFESTS[HOLD].builds.length, 1, "manifest-hold.json serves ESP8266 only");
});

// ---- the bytes: Pico W / Pico 2 W (UF2) ---------------------------------------------------------------------------------
const UF2 = { RP2040: { file: "boards/fry-rp2040.uf2", family: 0xe48bff56, flashEnd: 0x10200000 }, RP2350: { file: "boards/fry-rp2350.uf2", family: 0xe48bff59, flashEnd: 0x10400000 } };
for (const [chip, u] of Object.entries(UF2)) {
  test(`${chip}: manifest-fry.json serves one UF2 at offset 0 whose blocks all carry the ${chip} family id`, () => {
    const build = buildOf(FRY, chip);
    assert.deepEqual(build.parts.map((p) => [p.path, p.offset]), [[u.file, 0]]);
    const buf = bytes(u.file);
    assert.equal(buf.length % 512, 0, "UF2 is whole 512-byte blocks");
    const n = buf.length / 512;
    assert.ok(n > 0);
    for (let i = 0; i < n; i++) {
      const o = i * 512;
      assert.equal(buf.readUInt32LE(o), 0x0a324655, `block ${i} start magic 0`);
      assert.equal(buf.readUInt32LE(o + 4), 0x9e5d5157, `block ${i} start magic 1`);
      assert.equal(buf.readUInt32LE(o + 508), 0x0ab16f30, `block ${i} end magic`);
      assert.ok(buf.readUInt32LE(o + 8) & 0x2000, `block ${i} carries a family id`);
      assert.equal(buf.readUInt32LE(o + 28), u.family, `block ${i} family id`);
      assert.equal(buf.readUInt32LE(o + 20), i, `block ${i} sequence number`);
      assert.equal(buf.readUInt32LE(o + 24), n, `block ${i} total block count`);
      const addr = buf.readUInt32LE(o + 12);
      assert.ok(addr >= 0x10000000 && addr + buf.readUInt32LE(o + 16) <= u.flashEnd, `block ${i} target ${addr.toString(16)} outside the ${chip} flash window`);
    }
  });
}

test("Pico W and Pico 2 W UF2s are different images (the card's one picture covers two boards, the files must not be swapped)", () => {
  assert.notDeepEqual(bytes(UF2.RP2040.file), bytes(UF2.RP2350.file));
  assert.notEqual(bytes(UF2.RP2040.file).readUInt32LE(28), bytes(UF2.RP2350.file).readUInt32LE(28));
});

// ---- the bytes: BK7231N (RBL app image) ---------------------------------------------------------------------------------
test("BK7231N: manifest-fry.json serves the app .rbl at 0x11000 whose RBL header names the app and the bk7231n build", () => {
  const build = buildOf(FRY, "BK7231N");
  assert.equal(build.parts.length, 1);
  const [p] = build.parts;
  assert.equal(p.offset, 0x11000);
  assert.equal(p.path, "boards/fry-bk7231n-app.0x011000.rbl");
  const buf = bytes(p.path);
  const tail = buf.subarray(buf.length - 160);
  const at = tail.indexOf(Buffer.from("RBL\0", "latin1"));
  assert.ok(at >= 0, "no RBL header in the last 160 bytes");
  const header = tail.subarray(at).toString("latin1");
  assert.ok(header.includes("app\0"), "RBL header name is not app");
  assert.ok(/bk7231n/i.test(header), "RBL header does not name bk7231n");
  assert.ok(!/bk7231[tqu]|bk7238|bk7252|bl602|rtl8710/i.test(header), "RBL header names a different Beken/other chip");
});

test("served binaries live where the catalog says: ESP images in fw/, Pico and BK7231N files only in boards/", () => {
  const listed = (d) => (existsSync(path.join(flashDir, d)) ? readdirSync(path.join(flashDir, d)) : []);
  for (const f of listed("boards")) assert.ok(/^fry-(rp2040\.uf2|rp2350\.uf2|bk7231n-app\.0x011000\.rbl)$/.test(f), `unexpected file boards/${f}`);
  assert.ok(!listed("fw").some((f) => /uf2|rbl|rp2|bk7231/i.test(f)));
});
