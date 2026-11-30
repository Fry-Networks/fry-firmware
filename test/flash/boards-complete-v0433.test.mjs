// node --test test/flash/boards-complete-v0433.test.mjs
// v0.4.33 flasher page: every board family has a card with the agreed label, the chip is auto-detected (no menu), the unified
// fry button reads manifest-fry.json, and nothing mentions an ESP32-S2 build. Structure and labels only: the Pico / BK7231N
// binaries are published later and are not required to exist here.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, existsSync } from "node:fs";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const html = readFileSync(path.join(flashDir, "index.html"), "utf8");
const readme = readFileSync(path.join(flashDir, "README.md"), "utf8");
const json = (f) => JSON.parse(readFileSync(path.join(flashDir, f), "utf8"));
const strip = /<section id="supportedBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
const cards = [...strip.matchAll(/<li class="board-card"[^>]*>[\s\S]*?<\/li>/g)].map((m) => m[0]);
const card = (key) => cards.find((c) => new RegExp(`data-board="${key}"`).test(c));
const text = (c) => c.replace(/<[^>]+>/g, "").replace(/&mdash;/g, "—").replace(/\s+/g, " ").trim();

test("at most 8 cards, exactly one img each", () => {
  assert.ok(cards.length >= 7 && cards.length <= 8, `cards ${cards.length}`);
  for (const c of cards) assert.equal((c.match(/<img\b/g) ?? []).length, 1);
});

const LABELS = {
  esp32: "ESP32 WROOM — headless, OLED or CYD touchscreen, one firmware",
  "esp32-s3": "ESP32-S3",
  "esp32-c3": "ESP32-C3 Super Mini",
  esp8266: "ESP8266",
  pico: "Raspberry Pi Pico W / Pico 2 W",
  bk7231n: "BK7231N",
  cyd: "CYD (flash ESP32, then pick the CYD screen)",
};
for (const [key, label] of Object.entries(LABELS)) {
  test(`card ${key} shows "${label}"`, () => {
    const c = card(key);
    assert.ok(c, `card ${key} missing`);
    assert.ok(text(c).includes(label), `got: ${text(c)}`);
  });
}

test("the ESP32-S3 card names headless, TFT and capacitive touch", () => {
  const t = text(card("esp32-s3")).toLowerCase();
  for (const w of ["headless", "tft", "touch"]) assert.ok(t.includes(w), w);
});

test("no ESP32-S2 anywhere in the page, README or manifests", () => {
  for (const [name, body] of [["index.html", html], ["README.md", readme], ["manifest.json", JSON.stringify(json("manifest.json"))],
    ["manifest-fry.json", JSON.stringify(json("manifest-fry.json"))]]) {
    assert.ok(!/ESP32[- ]?S2/i.test(body), `${name} mentions ESP32-S2`);
  }
});

test("the page says the chip is auto-detected and has no board menu", () => {
  assert.ok(/detected automatically over USB\/serial/.test(html));
  assert.ok(!/<select|<option/i.test(html));
});

test("a fry button reads manifest-fry.json, outside #otherBoards and after the strip", () => {
  const i = html.indexOf('manifest="manifest-fry.json"');
  assert.ok(i > 0, "no button for manifest-fry.json");
  assert.ok(i > html.indexOf('<section id="supportedBoards">'));
  const other = /<section id="otherBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
  assert.ok(!other.includes("manifest-fry.json"));
});

test("UF2 and ltchiptool fallbacks are still documented", () => {
  assert.ok(/pip install ltchiptool/.test(html) && /RPI-RP2/.test(html) && /BOOTSEL/.test(html));
});

test("manifest.json stays Espressif-only; manifest-fry.json adds RP2040, RP2350 and BK7231N", () => {
  const fam = (m) => m.builds.map((b) => b.chipFamily);
  assert.deepEqual(fam(json("manifest.json")).sort(), ["ESP32", "ESP32-C3", "ESP32-S3", "ESP8266"]);
  assert.deepEqual(fam(json("manifest-fry.json")).sort(), ["BK7231N", "ESP32", "ESP32-C3", "ESP32-S3", "ESP8266", "RP2040", "RP2350"]);
});

test("new-family parts live under boards/ (never fw/), relative, offset 0", () => {
  for (const b of json("manifest-fry.json").builds.filter((x) => ["RP2040", "RP2350", "BK7231N"].includes(x.chipFamily))) {
    assert.equal(b.parts.length, 1);
    const p = b.parts[0];
    assert.match(p.path, /^boards\/[A-Za-z0-9._-]+$/);
    if (b.chipFamily !== "BK7231N") assert.equal(p.offset, 0);  // UF2 carries its own addresses; BK7231N: see bk7231n-part-v0433.test.mjs
  }
});

test("existing Espressif parts in manifest-fry.json exist and match their sha256", () => {
  for (const b of json("manifest-fry.json").builds.filter((x) => !["RP2040", "RP2350", "BK7231N"].includes(x.chipFamily))) {
    for (const p of b.parts) {
      const f = path.join(flashDir, p.path);
      assert.ok(existsSync(f), p.path);
      assert.equal(createHash("sha256").update(readFileSync(f)).digest("hex"), p.sha256);
    }
  }
});
