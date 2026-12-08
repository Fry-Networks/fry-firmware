// node --test test/flash/page-text-truth.test.mjs
// What the page tells people must match what the buttons do:
//  - the screen-preset chooser exists only for the button whose manifest carries screen_presets (manifest-fry.json), and the
//    preset names printed on the page are the ones that manifest offers;
//  - while ESP8266 is held back, every button installs the held release on that chip, so the page says so (card, note, version
//    line) with the version read from manifest-hold.json; once the parts move out of fw/hold/ the held-chip wording must go;
//  - the BK7231N pictures are illustrations, and no unsupported chip (CH32V003) is implied anywhere.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import vm from "node:vm";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const html = readFileSync(path.join(flashDir, "index.html"), "utf8");
const json = (f) => JSON.parse(readFileSync(path.join(flashDir, f), "utf8"));
const decode = (s) => s.replace(/<[^>]+>/g, "").replace(/&amp;/g, "&").replace(/&mdash;/g, "—").replace(/&ldquo;|&rdquo;/g, '"').replace(/\s+/g, " ").trim();

const plain = json("manifest.json");
const hold = json("manifest-hold.json");
const fry = json("manifest-fry.json");
const strip = /<section id="supportedBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
const cards = Object.fromEntries([...strip.matchAll(/<li class="board-card" data-board="([^"]+)"[^>]*>([\s\S]*?)<\/li>/g)].map((m) => [m[1], decode(m[2])]));
const stripNote = decode(/<p class="note">([\s\S]*?)<\/p>/.exec(strip)?.[1] ?? "");
const notes = [...html.matchAll(/<p class="note">([\s\S]*?)<\/p>/g)].map((m) => decode(m[1]));
const script = /<script type="module">([\s\S]*?)<\/script>/.exec(html)?.[1] ?? "";

// ---- screen chooser ----------------------------------------------------------------------------------------------------
const PRESET_WORDS = { none: "none", oled: "OLED", cyd: "CYD", s3tft: "TFT", s3cap: "capacitive touch" };
const list = (names) => { const w = names.map((n) => PRESET_WORDS[n]); return w.length < 2 ? w.join("") : `${w.slice(0, -1).join(", ")} or ${w.at(-1)}`; };

test("the chooser note names the all-boards button as the only place the chooser appears", () => {
  assert.ok(/detected automatically over USB\/serial/.test(stripNote), stripNote);
  assert.ok(stripNote.includes("appears in the install dialog only with the Connect & Flash (all boards) button"), stripNote);
  assert.ok(/The other buttons show no chooser: an ESP32 or ESP32-S3 installed with them gets the same firmware/.test(stripNote), stripNote);
  assert.ok(stripNote.includes('"No screen / auto-detect"'), "says what the board does without the chooser");
  assert.ok(!/After an ESP32 or ESP32-S3 install you pick the screen/.test(html), "stale claim: the chooser follows every ESP32 / ESP32-S3 install");
});

test("the preset names printed on the page are exactly the ones manifest-fry.json offers, per chip", () => {
  for (const [chip, names] of Object.entries(fry.screen_presets)) {
    for (const n of names) assert.ok(n in PRESET_WORDS, `unknown preset ${n}`);
    assert.ok(stripNote.includes(`${chip}: ${list(names)}`), `page lacks "${chip}: ${list(names)}" in: ${stripNote}`);
  }
});

test("the button the page calls 'all boards' is the one whose manifest has screen_presets; the other two have none", () => {
  const btns = [...html.matchAll(/<esp-web-install-button\b[^>]*\bmanifest="([^"]+)"[^>]*>[\s\S]*?<button\b[^>]*>([\s\S]*?)<\/button>/g)].map((m) => ({ manifest: m[1], label: decode(m[2]) }));
  const withChooser = btns.filter((b) => json(b.manifest).screen_presets);
  assert.deepEqual(withChooser.map((b) => b.label), ["Connect & Flash (all boards)"]);
  assert.ok(notes.some((n) => /only button that offers the screen chooser/.test(n)), "the note next to the all-boards button says it is the only one with the chooser");
});

test("the CYD card says the chooser is on the all-boards button", () => {
  assert.ok(cards.cyd.includes("CYD (flash ESP32, then pick the CYD screen)"));
  assert.ok(cards.cyd.includes("the screen chooser is on the all-boards button"), cards.cyd);
});

// ---- held ESP8266 ------------------------------------------------------------------------------------------------------
const esp8266 = plain.builds.find((b) => b.chipFamily === "ESP8266");
const held = esp8266.parts.every((p) => p.path.startsWith("fw/hold/"));

test("ESP8266 wording matches whether the chip is still held (manifest.json parts under fw/hold/)", () => {
  const note = notes.find((n) => n.startsWith("ESP8266?")) ?? "";
  if (held) {
    assert.equal(hold.version, "0.3.3", "update this test and the page text together when the held version changes");
    assert.ok(cards.esp8266.includes(`installs ${hold.version} (0.4 is not out for this chip yet)`), cards.esp8266);
    assert.ok(note.includes(`${hold.version}, from every button on this page`), note);
    assert.ok(note.includes("is for the other boards"), note);
    assert.ok(note.includes(`This button is the dedicated ESP8266 one and always installs ${hold.version}`), note);
    assert.ok(script.includes('(ESP8266: v${held})'), "version line must name the ESP8266 version");
  } else {
    // ESP8266 moved to the current release: none of the held-chip wording may remain.
    assert.ok(!note && !/0\.4 is not out for this chip yet|from every button on this page|ESP8266: v/.test(html), "held-chip wording left behind after ESP8266 moved off fw/hold/");
  }
});

// Run the page's own helper with stubs: the version line only mentions ESP8266 while the parts are held, and a failing or
// missing hold manifest never breaks the line.
const helper = /async function heldEsp8266Version\(\) \{[\s\S]*?\n\}\n/.exec(script)?.[0];
const runHelper = async ({ manifest, fetchImpl }) => {
  const ctx = { manifest, document: { baseURI: "https://example.test/flash/" }, URL, String, fetch: fetchImpl };
  return vm.runInNewContext(`${helper}\nheldEsp8266Version()`, ctx);
};
const okFetch = (version) => async (u) => { assert.equal(String(u), "https://example.test/flash/manifest-hold.json"); return { ok: true, json: async () => ({ version }) }; };

test("heldEsp8266Version: held parts -> the hold manifest version", async () => {
  assert.ok(helper, "helper not found in the inline script");
  const manifest = { builds: [{ chipFamily: "ESP32", parts: [{ path: "fw/firmware-esp32.bin" }] }, { chipFamily: "ESP8266", parts: [{ path: "fw/hold/firmware-esp8266.bin" }] }] };
  assert.equal(await runHelper({ manifest, fetchImpl: okFetch("0.3.3") }), "0.3.3");
});

test("heldEsp8266Version: parts moved off fw/hold/, no ESP8266 build, hold fetch failing or non-ok -> empty (no wording)", async () => {
  const moved = { builds: [{ chipFamily: "ESP8266", parts: [{ path: "fw/firmware-esp8266.bin" }] }] };
  const none = { builds: [{ chipFamily: "ESP32", parts: [{ path: "fw/firmware-esp32.bin" }] }] };
  const heldM = { builds: [{ chipFamily: "ESP8266", parts: [{ path: "fw/hold/firmware-esp8266.bin" }] }] };
  const never = async () => { throw new Error("must not fetch"); };
  assert.equal(await runHelper({ manifest: moved, fetchImpl: never }), "");
  assert.equal(await runHelper({ manifest: none, fetchImpl: never }), "");
  assert.equal(await runHelper({ manifest: heldM, fetchImpl: async () => { throw new Error("offline"); } }), "");
  assert.equal(await runHelper({ manifest: heldM, fetchImpl: async () => ({ ok: false, json: async () => ({}) }) }), "");
  assert.equal(await runHelper({ manifest: { builds: "garbage" }, fetchImpl: never }), "");
});

// ---- BK7231N / unsupported chips ----------------------------------------------------------------------------------------
test("BK7231N pictures are labelled illustrations; the footer credits no BK7231N photo; no CH32V003 anywhere on the page", () => {
  const imgs = [...html.matchAll(/<img\b[^>]*\ssrc="img\/bk7231n\.svg"[^>]*>/g)].map((m) => m[0]);
  assert.equal(imgs.length, 2, "card + section picture");
  for (const t of imgs) assert.match(/\salt="([^"]*)"/.exec(t)[1], /^Illustration of a BK7231N/);
  const credits = /<div id="imageCredits">[\s\S]*?<\/div>/.exec(html)?.[0] ?? "";
  assert.ok(!/<li[^>]*data-img="img\/bk7231n/.test(credits));
  assert.ok(credits.includes("The BK7231N, CYD and ESP32-S3 pictures are original Fry Networks illustrations."));
  assert.ok(!/CH32|WCH/i.test(html));
});
