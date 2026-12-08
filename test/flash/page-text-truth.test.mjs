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
const decode = (s) => s.replace(/<[^>]+>/g, "").replace(/&amp;/g, "&").replace(/&mdash;/g, "—").replace(/&rsquo;/g, "'").replace(/&ldquo;|&rdquo;/g, '"').replace(/\s+/g, " ").trim();

const plain = json("manifest.json");
const hold = json("manifest-hold.json");
const fry = json("manifest-fry.json");
const strip = /<section id="supportedBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
const cards = Object.fromEntries([...strip.matchAll(/<li class="board-card" data-board="([^"]+)"[^>]*>([\s\S]*?)<\/li>/g)].map((m) => [m[1], decode(m[2])]));
const chooserNote = decode(/<p class="note" id="chooserNote">([\s\S]*?)<\/p>/.exec(html)?.[1] ?? "");
const notes = [...html.matchAll(/<p class="note">([\s\S]*?)<\/p>/g)].map((m) => decode(m[1]));
const script = /<script type="module">([\s\S]*?)<\/script>/.exec(html)?.[1] ?? "";

// ---- screen chooser ----------------------------------------------------------------------------------------------------
const PRESET_WORDS = { none: "none", oled: "OLED", cyd: "CYD", s3tft: "TFT", s3cap: "capacitive touch" };
const list = (names) => { const w = names.map((n) => PRESET_WORDS[n]); return w.length < 2 ? w.join("") : `${w.slice(0, -1).join(", ")} or ${w.at(-1)}`; };

test("the chooser note names the all-boards button as the only place the chooser appears", () => {
  assert.ok(chooserNote, "#chooserNote missing");
  assert.ok(/detected automatically over USB\/serial/.test(chooserNote), chooserNote);
  assert.ok(chooserNote.includes("appears in the install dialog only with the Connect & Flash (all boards) button"), chooserNote);
  assert.ok(/The other buttons show no chooser: an ESP32 or ESP32-S3 installed with them gets the same firmware/.test(chooserNote), chooserNote);
  assert.ok(!/After an ESP32 or ESP32-S3 install you pick the screen/.test(html), "stale claim: the chooser follows every ESP32 / ESP32-S3 install");
});

const readmeText = readFileSync(path.join(flashDir, "README.md"), "utf8");

test("the note says what a board with no screen chosen really does: it only looks for an I2C OLED", () => {
  // lib/fry_ui/display_presets.h/.cpp probeScope(): no preset + display_mode Auto = I2cDefault, only the bounded I2C probe on the default
  // pins; SPI / TFT / touch pins are driven only for a stored preset. FRY+DISPLAY=none stores exactly that (lib/fry_ui/display_cmd.h).
  assert.ok(chooserNote.includes("an ESP32 or ESP32-S3 installed with them gets the same firmware, with no screen chosen"), chooserNote);
  assert.ok(chooserNote.includes("A board with no screen chosen only looks for an I2C OLED on its default pins"), chooserNote);
  assert.ok(chooserNote.includes("only looks for an I2C OLED on its default pins; picking the chooser's first (no-screen) option does exactly the same"), chooserNote);
  // the label itself comes from the vendored fork (src/flashers/display-preset.ts): this repo's page and README do not quote it
  assert.ok(!/No screen \/ auto-detect/.test(html), "index.html quotes the vendored chooser label");
  assert.ok(!/No screen \/ auto-detect/.test(readmeText), "README quotes the vendored chooser label");
  assert.ok(chooserNote.includes("A CYD, an ESP32-S3 TFT or an ESP32-S3 capacitive-touch screen stays dark until you pick it in the chooser (install once with the all-boards button)"), chooserNote);
  // the serial route names exactly the stored presets that need a pick (everything except none/oled), taken from the manifest
  const needPick = [...new Set(Object.values(fry.screen_presets).flat())].filter((n) => !["none", "oled"].includes(n));
  assert.deepEqual(needPick.sort(), ["cyd", "s3cap", "s3tft"]);
  for (const n of needPick) assert.ok(chooserNote.includes(`FRY+DISPLAY=${n}`), `serial command for ${n} missing`);
  // a stored choice survives an update unless Erase is ticked (the parts never touch the config partition)
  assert.ok(chooserNote.includes("A board that already has a stored screen choice keeps it, unless you tick Erase in the install dialog"), chooserNote);
  // the old, false promises must not come back anywhere
  for (const bad of [/detects its screen by itself/, /auto-detects its screen/, /as if you had picked/, /then detects its screen/]) {
    assert.ok(!bad.test(html.replace(/\s+/g, " ")), `false claim is back in index.html: ${bad}`);
  }
  const readme = readmeText.replace(/\s+/g, " ");
  for (const bad of [/detects its screen by itself/, /auto-detects its screen/, /then auto-detects/]) assert.ok(!bad.test(readme), `false claim is back in README: ${bad}`);
  assert.ok(readme.includes("A board with no screen chosen only looks for an I2C OLED on its default pins"), "README");
  assert.ok(readme.includes("picking the chooser's first (no-screen) option does exactly the same"), "README");
  assert.ok(readme.includes("A board that already has a stored screen choice keeps it"), "README must say the stored choice survives");
  for (const n of needPick) assert.ok(readme.includes(`FRY+DISPLAY=${n}`), `README lacks the serial command for ${n}`);
});

test("the preset names printed on the page are exactly the ones manifest-fry.json offers, per chip", () => {
  for (const [chip, names] of Object.entries(fry.screen_presets)) {
    for (const n of names) assert.ok(n in PRESET_WORDS, `unknown preset ${n}`);
    assert.ok(chooserNote.includes(`${chip}: ${list(names)}`), `page lacks "${chip}: ${list(names)}" in: ${chooserNote}`);
  }
});

test("the button the page calls 'all boards' is the one whose manifest has screen_presets; the other two have none", () => {
  const btns = [...html.matchAll(/<esp-web-install-button\b[^>]*\bmanifest="([^"]+)"[^>]*>[\s\S]*?<button\b[^>]*>([\s\S]*?)<\/button>/g)].map((m) => ({ manifest: m[1], label: decode(m[2]) }));
  const withChooser = btns.filter((b) => json(b.manifest).screen_presets);
  assert.deepEqual(withChooser.map((b) => b.label), ["Connect & Flash (all boards)"]);
  assert.ok(notes.some((n) => /only button that offers the screen chooser/.test(n)), "the note next to the all-boards button says it is the only one with the chooser");
});

test("the CYD, TFT and touch cards tell the user to pick their screen in the all-boards chooser", () => {
  // only the OLED is found without a stored preset, so every card whose screen needs one must say where to pick it
  assert.ok(cards.cyd.includes("CYD (flash ESP32, then pick the CYD screen)"));
  assert.ok(cards.cyd.includes("— in the all-boards chooser"), cards.cyd);
  const s3 = cards["esp32-s3"];
  assert.ok(/TFT/.test(s3) && /touch/.test(s3), s3);
  assert.ok(s3.includes("pick in the all-boards chooser"), s3);
  // the plain ESP32 / C3 / ESP8266 / Pico / BK cards do not claim a chooser
  for (const k of ["esp32-c3", "esp8266", "pico", "bk7231n"]) assert.ok(!/chooser/.test(cards[k]), `${k}: ${cards[k]}`);
});

test("a card names every screen its chip's presets offer (the ESP32-S3 card used to leave out OLED)", () => {
  const WORD = { oled: /OLED/, cyd: /CYD/, s3tft: /TFT/, s3cap: /touch/i };
  const cardOf = { ESP32: "esp32", "ESP32-S3": "esp32-s3" };
  for (const [chip, names] of Object.entries(fry.screen_presets)) {
    for (const n of names.filter((x) => x !== "none")) assert.match(cards[cardOf[chip]], WORD[n], `${chip} card does not mention preset ${n}: ${cards[cardOf[chip]]}`);
  }
});

test("the meta description names every board family the page installs", () => {
  const d = /<meta name="description" content="([^"]*)"/.exec(html)?.[1] ?? "";
  for (const w of ["ESP32,", "ESP32-S3", "ESP32-C3", "ESP8266", "Raspberry Pi Pico W / Pico 2 W", "BK7231N"]) assert.ok(d.includes(w), `meta description lacks ${w}: ${d}`);
});

test("#otherBoards does not claim the board files are on the releases page; it says where they are", () => {
  const sec = /<section id="otherBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
  const text = decode(sec);
  assert.ok(!/same firmware files are published/.test(text), "false claim is back");
  assert.ok(text.includes("The files they need are linked in the steps; they are the exact files the button installs, served from this site's boards/ folder"), text);
  assert.ok(!/no download links/.test(text), "the fallback now links the files; the old sentence is stale");
  for (const c of ["RP2040", "RP2350", "BK7231N"]) {
    const b = fry.builds.find((x) => x.chipFamily === c);
    assert.ok(b.parts.every((p) => p.path.startsWith("boards/")), `${c} parts are not under boards/`);
  }
  const readme = readFileSync(path.join(flashDir, "README.md"), "utf8").replace(/\s+/g, " ");
  assert.ok(!/release files from the GitHub releases page/.test(readme), "README repeats the false claim");
});

// ---- held ESP8266 ------------------------------------------------------------------------------------------------------
const esp8266 = plain.builds.find((b) => b.chipFamily === "ESP8266");
const held = esp8266.parts.every((p) => p.path.startsWith("fw/hold/"));

test("ESP8266 wording matches whether the chip is still held (manifest.json parts under fw/hold/)", () => {
  const note = notes.find((n) => n.startsWith("ESP8266?")) ?? "";
  if (held) {
    assert.equal(hold.version, "0.3.3", "update this test and the page text together when the held version changes");
    assert.ok(cards.esp8266.includes(`installs ${hold.version} (held here on purpose)`), cards.esp8266);
    assert.ok(note.includes(`This flasher installs ${hold.version} on ESP8266 (held here on purpose), from every button on this page`), note);
    assert.ok(!/0\.4 is not out/.test(html), "0.4 for ESP8266 is released; this flasher holds the chip back on purpose");
    assert.ok(note.includes("is for the other boards"), note);
    assert.ok(note.includes(`This button is the dedicated ESP8266 one and always installs ${hold.version}`), note);
    assert.ok(script.includes('(ESP8266: v${held})'), "version line must name the ESP8266 version");
  } else {
    // ESP8266 moved to the current release: none of the held-chip wording may remain.
    assert.ok(!note && !/0\.4 is not out|held here on purpose|from every button on this page|ESP8266: v/.test(html), "held-chip wording left behind after ESP8266 moved off fw/hold/");
  }
});

// Run the page's own helper with stubs: the version line only mentions ESP8266 while the parts are held, and a failing or
// missing hold manifest never breaks the line.
const helper = /async function heldEsp8266Version\(timeoutMs = 4000\) \{[\s\S]*?\n\}\n/.exec(script)?.[0];
const runHelper = async ({ manifest, fetchImpl, timeoutMs }) => {
  const ctx = { manifest, document: { baseURI: "https://example.test/flash/" }, URL, String, fetch: fetchImpl, AbortController, setTimeout, clearTimeout };
  return vm.runInNewContext(`${helper}\nheldEsp8266Version(${timeoutMs ?? ""})`, ctx);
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

test("heldEsp8266Version: a stalled hold-manifest fetch is cut off after the timeout (it delays the version line by at most that long)", async () => {
  const heldM = { builds: [{ chipFamily: "ESP8266", parts: [{ path: "fw/hold/firmware-esp8266.bin" }] }] };
  let signal;
  const stalled = (_u, init) => new Promise((_res, rej) => { signal = init.signal; init.signal.addEventListener("abort", () => rej(new Error("aborted"))); });
  const t0 = Date.now();
  assert.equal(await runHelper({ manifest: heldM, fetchImpl: stalled, timeoutMs: 40 }), "");
  assert.ok(Date.now() - t0 < 1500, "the stalled fetch was not cut off");
  assert.ok(signal && signal.aborted, "the fetch got no abort signal");
  // a fast answer is not cut off, and the page's default is a few seconds, not zero
  assert.equal(await runHelper({ manifest: heldM, fetchImpl: okFetch("0.3.3"), timeoutMs: 40 }), "0.3.3");
  assert.match(script, /async function heldEsp8266Version\(timeoutMs = (\d+)\)/);
  assert.ok(Number(/timeoutMs = (\d+)/.exec(script)[1]) >= 1000);
  // the comment says what is true: the fetch can delay the line (up to the timeout), it does not "never" hold it back
  assert.ok(html.includes("so a stalled request delays the version line by at most that long"), "comment above heldEsp8266Version");
  assert.ok(!/can never hold the version line back/.test(html), "the 'never' claim is back");
});

test("README intro: all three buttons load the Fry web flasher, each manifest has its own role, ESP8266 is held on every button", () => {
  const readme = readFileSync(path.join(flashDir, "README.md"), "utf8").replace(/\s+/g, " ");
  const head = readme.slice(0, readme.indexOf("## Boards that are not flashed"));
  assert.ok(head.includes("All three install buttons load the Fry web flasher vendored under"), head);
  assert.ok(head.includes("The button's manifest decides what it installs"), head);
  assert.ok(head.includes("`manifest-hold.json`: ESP8266 only (the dedicated 0.3.3 button)"), head);
  assert.ok(head.includes("this flasher installs 0.3.3 on an ESP8266 from every button"), head);
  // the stale reading (only manifest-hold.json serves ESP8266) must not be back
  assert.ok(!/served by `?manifest-hold\.json`?/.test(readme), "stale 'served by manifest-hold.json'");
  // the manifests it names are the ones the page's three buttons use, and the ESP8266 part is the same file in all three
  const used = [...html.matchAll(/<esp-web-install-button manifest="([^"]+)"/g)].map((m) => m[1]);
  assert.deepEqual(used, ["manifest.json", "manifest-hold.json", "manifest-fry.json"]);
  for (const m of used) assert.ok(head.includes(`\`${m}\``), `README intro does not name ${m}`);
  const e = (m) => JSON.stringify(json(m).builds.find((b) => b.chipFamily === "ESP8266").parts);
  assert.equal(e("manifest.json"), e("manifest-hold.json"));
  assert.equal(e("manifest-fry.json"), e("manifest-hold.json"));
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
