// node --test test/flash/release-v0433.test.mjs
//
// Release consistency checks for fw-v0.4.33. The tag gate in release-fw.yml greps platformio.ini for
// the tag version; this proves both ini files agree before a tag is pushed, and that the ESP8266
// hold (0.3.x boards stay on 0.3.3 via the flasher) and the flasher board pictures are intact.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, existsSync, statSync } from "node:fs";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "../..");
const flashDir = path.join(root, "docs/flash");
const read = (p) => readFileSync(p, "utf8");

const VERSION = "0.4.36";
const defineRe = /-DFRY_FIRMWARE_VERSION='"([^"]*)"'/g;
const versionsIn = (file) => [...read(path.join(root, file)).matchAll(defineRe)].map((m) => m[1]);

for (const ini of ["platformio.ini", "platformio.boards.ini"]) {
  test(`${ini} declares FRY_FIRMWARE_VERSION ${VERSION} and no 0.4.31 define`, () => {
    const found = versionsIn(ini);
    assert.ok(found.length > 0, `${ini} has no FRY_FIRMWARE_VERSION define`);
    assert.ok(found.every((v) => v === VERSION), `${ini} versions: ${found.join(",")}`);
    assert.ok(!read(path.join(root, ini)).includes(`-DFRY_FIRMWARE_VERSION='"0.4.31"'`),
      `${ini} still defines 0.4.31`);
  });
}

test("manifest-hold.json keeps ESP8266 on 0.3.3 and its sha256 matches the file", () => {
  const hold = JSON.parse(read(path.join(flashDir, "manifest-hold.json")));
  assert.equal(hold.version, "0.3.3");
  assert.equal(hold.builds.length, 1);
  const b = hold.builds[0];
  assert.equal(b.chipFamily, "ESP8266");
  assert.equal(b.parts.length, 1);
  assert.equal(b.parts[0].path, "fw/hold/firmware-esp8266.bin");
  const bytes = readFileSync(path.join(flashDir, b.parts[0].path));
  assert.equal(createHash("sha256").update(bytes).digest("hex"), b.parts[0].sha256);
});

test("docs/flash/manifest.json ESP8266 build points at the release part, not the fw/hold part", () => {
  const m = JSON.parse(read(path.join(flashDir, "manifest.json")));
  const b = m.builds.find((x) => x.chipFamily === "ESP8266");
  assert.ok(b, "ESP8266 build missing");
  assert.deepEqual(b.parts.map((p) => p.path), ["fw/firmware-esp8266.bin"]);
});

test("every <img> src in docs/flash/index.html board cards exists in docs/flash/img and is non-empty", () => {
  const html = read(path.join(flashDir, "index.html"));
  const strip = /<section id="supportedBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
  const cards = [...strip.matchAll(/<li class="board-card"[^>]*>[\s\S]*?<\/li>/g)].map((m) => m[0]);
  assert.equal(cards.length, 7, "expected 7 board cards");
  for (const card of cards) {
    const src = /<img\b[^>]*\ssrc="([^"]*)"/i.exec(card)?.[1];
    assert.ok(src, "board card without an <img src>");
    assert.match(src, /^img\/[A-Za-z0-9._-]+$/, `unexpected img src ${src}`);
    const file = path.join(flashDir, src);
    assert.ok(existsSync(file), `${src} missing`);
    assert.ok(statSync(file).size > 0, `${src} is empty`);
  }
});
