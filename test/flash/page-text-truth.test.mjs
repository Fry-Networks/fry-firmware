// node --test test/flash/page-text-truth.test.mjs
// What the page tells people must match what the buttons do:
//  - the screen-preset chooser exists only for the button whose manifest carries screen_presets (manifest-fry.json), and the
//    preset names printed on the page are the ones that manifest offers;
//  - while ESP8266 is held back, every button installs the held release on that chip, so the page says so (card, note, version
//    line) with the version read from manifest-hold.json; once the parts move out of fw/hold/ the held-chip wording must go;
//  - the BK7231N pictures are illustrations, and no unsupported chip (CH32V003) is implied anywhere.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, readdirSync } from "node:fs";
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
const readme = readmeText.replace(/\s+/g, " ");
const root = path.resolve(flashDir, "../..");
const decodeNote = (id) => decode(new RegExp(`<p class="note" id="${id}">([\\s\\S]*?)</p>`).exec(html)?.[1] ?? "");
const screenChangeNote = decodeNote("screenChangeNote");
const screenWiringNote = decodeNote("screenWiringNote");
const vendorDir = path.join(flashDir, "vendor/fry-web-tools");
const dialogBundle = readFileSync(path.join(vendorDir, readdirSync(vendorDir).find((n) => /^install-dialog-.*\.js$/.test(n))), "utf8");

// The fork's chooser (wt-webtools src/flashers/display-preset.ts, vendored as vendor/fry-web-tools/install-dialog-*.js): the labels on the
// page are the labels the user sees in the dialog, taken from the shipped bundle, not typed twice.
const KEEP_LABEL = "Keep current screen setting";
const NONE_LABEL = "No screen (OLED auto-detect only)";

test("the chooser labels the page quotes are the labels in the vendored dialog", () => {
  for (const label of [KEEP_LABEL, NONE_LABEL]) assert.ok(dialogBundle.includes(label), `the vendored dialog has no "${label}"`);
  assert.ok(!dialogBundle.includes("No screen / auto-detect"), "the vendored dialog still shows the old first option");
  assert.ok(dialogBundle.includes("The first option sends nothing"), "the vendored dialog does not explain the first option");
  for (const label of [KEEP_LABEL, NONE_LABEL]) assert.ok(chooserNote.includes(label), `#chooserNote does not name "${label}"`);
  assert.ok(readme.includes(`"${KEEP_LABEL}"`) && readme.includes(`"${NONE_LABEL}"`), "README does not name both labels");
});

test("the note says what the chooser does to a stored screen: Keep sends nothing, any other pick replaces it", () => {
  // wt-webtools src/flashers/display-preset.ts: the chooser starts on "keep" (no FRY+DISPLAY line). Firmware lib/fry_ui/display_cmd.h:
  // every FRY+DISPLAY=<name> overwrites dispMode + dispPreset, "none" included (preset 0 + Auto = I2C OLED probe only).
  assert.ok(chooserNote.includes("It starts on Keep current screen setting, which sends nothing: a board keeps the screen it already has stored"), chooserNote);
  assert.ok(chooserNote.includes("a board with none stored only looks for an I2C OLED on its default pins"), chooserNote);
  assert.ok(chooserNote.includes("Any other pick replaces the stored screen, and No screen (OLED auto-detect only) clears it"), chooserNote);
  assert.ok(chooserNote.includes("The other buttons show no chooser: an ESP32 or ESP32-S3 installed with them gets the same firmware and keeps its stored screen"), chooserNote);
  assert.ok(chooserNote.includes("A reinstall keeps the stored screen unless you pick another one in the chooser or erase the board"), chooserNote);
  assert.ok(chooserNote.includes("A CYD, an ESP32-S3 TFT or an ESP32-S3 capacitive-touch screen stays dark until you pick it in the chooser or set it over USB serial"), chooserNote);
  // the serial route names exactly the stored presets that need a pick (everything except none/oled), taken from the manifest
  const needPick = [...new Set(Object.values(fry.screen_presets).flat())].filter((n) => !["none", "oled"].includes(n));
  assert.deepEqual(needPick.sort(), ["cyd", "s3cap", "s3tft"]);
  for (const n of needPick) {
    assert.ok(chooserNote.includes(`FRY+DISPLAY=${n}`), `serial command for ${n} missing`);
    assert.ok(readme.includes(`FRY+DISPLAY=${n}`), `README lacks the serial command for ${n}`);
  }
  // README says the same things
  assert.ok(readme.includes('The chooser starts on "Keep current screen setting", which sends nothing to the board'), "README: keep");
  assert.ok(readme.includes("every other pick sends `FRY+DISPLAY=<preset>` and replaces the stored screen"), "README: other picks replace");
  assert.ok(readme.includes("A board with no screen chosen only looks for an I2C OLED on its default pins"), "README: OLED limit");
  assert.ok(readme.includes("A reinstall keeps the stored screen unless you pick another one in the chooser or erase the board"), "README: reinstall");
  assert.ok(readme.includes("The other buttons show no chooser: an ESP32 or ESP32-S3 installed with them gets the same firmware and keeps its stored screen"), "README: other buttons");
});

test("the old promises are gone: no 'detects its screen by itself', no 'unless you tick Erase', no quoted vendored label, no 'install once'", () => {
  const flat = html.replace(/\s+/g, " ");
  for (const bad of [/detects its screen by itself/, /auto-detects its screen/, /as if you had picked/, /then detects its screen/, /then auto-detects/, /No screen \/ auto-detect/, /unless you tick/i, /install once with the all-boards button/, /picking the chooser.s first \(no-screen\) option does exactly the same/]) {
    assert.ok(!bad.test(flat), `stale text is back in index.html: ${bad}`);
    assert.ok(!bad.test(readme), `stale text is back in README: ${bad}`);
  }
});

test("a board that already runs this version: the dashboard has no Install or Update, the serial route keeps the key (what the dialog really offers)", () => {
  // wt-webtools src/install-dialog.ts: Install / Update are hidden when the device's firmware name and version equal the manifest's
  // (_isSameVersion); what remains is Visit Device, Wi-Fi, Logs & Console, and "Erase User Data" (_startInstall(true): erases, installs,
  // then the screen step). The Update item (older version, same firmware) calls _startInstall(false): no Erase tick.
  assert.ok(screenChangeNote.includes("Changing the screen of a board that already runs this version? Its dialog then has no Install or Update item"), screenChangeNote);
  assert.ok(screenChangeNote.includes("what is left is Visit Device, Wi-Fi, Logs & Console and Erase User Data, which erases the key, the Wi-Fi settings and the stored screen, installs again and then shows the chooser"), screenChangeNote);
  // C12 F6: after an erase the chooser has no "Keep current screen setting" (the vendored dialog drops it), and the page says so
  assert.ok(screenChangeNote.includes('after an erase it has no "Keep current screen setting": pick the screen or Skip'), screenChangeNote);
  assert.ok(dialogBundle.includes("The board was erased, so it has no stored screen."), "the vendored dialog does not explain the erased chooser");
  assert.ok(screenChangeNote.includes("To keep the key, send the preset over USB serial instead (115200 baud)"), screenChangeNote);
  assert.ok(screenChangeNote.includes("the board answers FRY+OK DISPLAY= and restarts"), screenChangeNote);
  assert.ok(screenChangeNote.includes("A board on an older version offers Update, which reinstalls and then shows the chooser; Update has no Erase tick, so Keep current screen setting is how it keeps the screen"), screenChangeNote);
  for (const name of ["cyd", "oled", "s3tft", "s3cap", "none"]) assert.ok(screenChangeNote.includes(name), `serial preset ${name} not named`);
  // the README says it too
  assert.ok(readme.includes("A board that already runs this version gets no Install or Update item in the dialog"), "README");
  assert.ok(readme.includes("Erase User Data, which erases the key, the Wi-Fi settings and the stored screen and then shows the chooser, without \"Keep current screen setting\" because nothing is left to keep"), "README: erased chooser");
  assert.ok(readme.includes("change its screen over USB serial"), "README");
  assert.ok(readme.includes("The dialog's Update (an older version) has no Erase tick"), "README");
  // and the serial protocol it names is the firmware's: request, OK reply, restart (lib/fry_ui/display_cmd.h)
  const cmd = readFileSync(path.join(root, "lib/fry_ui/display_cmd.h"), "utf8");
  assert.ok(cmd.includes("FRY+DISPLAY=<none|oled|cyd|s3tft|s3cap>") && cmd.includes("FRY+OK DISPLAY=<name>") && cmd.includes("115200"), "firmware protocol drifted");
  // the fork's dialog source facts this paragraph relies on are visible in the shipped bundle: the Erase User Data item and the Update item
  for (const word of ["Erase User Data", "Update", "Logs & Console", "Visit Device"]) assert.ok(dialogBundle.includes(word), `vendored dialog has no "${word}"`);
});

test("the wiring the S3 TFT, touch, OLED and CYD presets assume is on the page, and equals the firmware's pin table", () => {
  const src = readFileSync(path.join(root, "lib/fry_ui/display_presets.cpp"), "utf8");
  const assigns = (from, to) => Object.fromEntries([...src.slice(src.indexOf(from), src.indexOf(to, src.indexOf(from))).matchAll(/p\.(\w+) = (\d+);/g)].map((m) => [m[1], Number(m[2])]));
  const tft = assigns("case PRESET_ESP32S3_TFT:", "if (preset == PRESET_ESP32S3_CAPTOUCH)");
  const cap = assigns("if (preset == PRESET_ESP32S3_CAPTOUCH) {", "p.forbidden");
  const oled = assigns("case PRESET_ESP32_OLED:", "p.forbidden");
  const oledS3 = assigns("case PRESET_ESP32S3_OLED:", "p.forbidden");
  assert.deepEqual(tft, { spiSck: 12, spiMosi: 11, spiMiso: 13, tftCs: 10, tftDc: 9, tftRst: 8, tftBl: 14 }, "firmware TFT pins drifted: update the page");
  assert.deepEqual(cap, { touchSda: 4, touchScl: 5, touchRst: 6, touchIrq: 7 }, "firmware touch pins drifted: update the page");
  assert.deepEqual([oled.sda, oled.scl, oledS3.sda, oledS3.scl], [21, 22, 8, 9]);
  const w = screenWiringNote;
  assert.ok(w.includes("Each screen preset assumes one wiring; a board wired differently shows nothing, so do not pick a preset for it"), w);
  assert.ok(w.includes(`ESP32-S3 TFT: an ST7789 240x240 on SPI with SCK ${tft.spiSck}, MOSI ${tft.spiMosi}, MISO ${tft.spiMiso}, CS ${tft.tftCs}, DC ${tft.tftDc}, RST ${tft.tftRst} and backlight ${tft.tftBl}`), w);
  assert.ok(w.includes(`ESP32-S3 capacitive touch: the same ST7789 plus a CST816S, FT6236 or GT911 touch controller on I2C SDA ${cap.touchSda}, SCL ${cap.touchScl}, RST ${cap.touchRst}, IRQ ${cap.touchIrq}`), w);
  assert.ok(w.includes(`OLED: an SSD1306 128x64 on I2C pins ${oled.sda} and ${oled.scl} (ESP32) or ${oledS3.sda} and ${oledS3.scl} (ESP32-S3)`), w);
  assert.ok(w.includes("CYD: the ESP32-2432S028R board (ILI9341 240x320 with an XPT2046 touch panel)"), w);
  assert.ok(/PRESET_ESP32_CYD = 4,\s*\/\/ ESP32-2432S028R: ILI9341 240x320 \+ XPT2046/.test(readFileSync(path.join(root, "lib/fry_ui/display_presets.h"), "utf8")), "firmware CYD comment drifted");
  assert.ok(src.includes("CST816S") && src.includes("FT6236") && src.includes("GT911"), "touch controller list drifted");
  // README has the same table
  const r = readme;
  assert.ok(r.includes(`ESP32-S3 TFT = ST7789 240x240 on SPI SCK ${tft.spiSck}, MOSI ${tft.spiMosi}, MISO ${tft.spiMiso}, CS ${tft.tftCs}, DC ${tft.tftDc}, RST ${tft.tftRst}, backlight ${tft.tftBl}`), "README TFT wiring");
  assert.ok(r.includes(`touch = the same ST7789 plus I2C touch SDA ${cap.touchSda}, SCL ${cap.touchScl}, RST ${cap.touchRst}, IRQ ${cap.touchIrq}`), "README touch wiring");
});

test("the meta description makes no browser-flash promise for a blank Pico", () => {
  const d = /<meta name="description" content="([^"]*)"/.exec(html)?.[1] ?? "";
  assert.ok(d.includes("a Raspberry Pi Pico W / Pico 2 W that already runs firmware (a blank Pico W / Pico 2 W takes a BOOTSEL drag-and-drop)"), d);
  assert.ok(!/ESP8266, Raspberry Pi Pico W/.test(d), "the Pico is listed with the boards that flash straight from the browser");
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
    // what the dialog does is scoped to what it can know (C10 F1): the held build carries its own version (esp8266-build-version.test.mjs),
    // and the dialog uses it only when the board answers Improv; without an answer the chip is unknown when the question is written
    assert.ok(note.includes(`The other two buttons never downgrade: when the install dialog can read what the board runs and it is newer than the version the page installs for it (an ESP8266 on a version after ${hold.version}, one on ${hold.version} is simply up to date; any other board on a release newer than this page's), it offers no Update and says so`), note);
    assert.ok(note.includes("When it cannot read it (a blank board, a 0.3.x one that does not answer, or a board that takes more than about 1.5 seconds to answer), its question names both versions, such as") &&
      new RegExp(`such as .install Fry Firmware 0\\.4\\.x \\(ESP8266: ${hold.version.replace(/\./g, "\\.")}\\).: for an ESP8266, read that as ${hold.version.replace(/\./g, "\\.")}, and any other board gets the first version, and the dialog adds that this page cannot check whether the board runs something newer\. A board that answers with a version that is not a plain version number gets no offer at all, and a line saying so`).test(note), note);
    // C12 F2: the dedicated button is the way back and DOES downgrade, and the page says so plainly, in the words the dialog uses
    assert.ok(note.includes(`This button is the dedicated ESP8266 one and the way back: it installs ${hold.version} even over newer firmware, and the dialog then says "Downgrade to ${hold.version}" and that ${hold.version} is older than what the board runs`), note);
    assert.ok(!note.includes("always installs"), "the old 'always installs' claim is back");
    assert.equal(hold.allow_downgrade, true, "manifest-hold.json must say allow_downgrade: true, or the dialog would call the way back an update");
    assert.ok(dialogBundle.includes("Downgrade to ${this._targetVersion}"), "the vendored dialog has no 'Downgrade to' wording");
    assert.ok(!/names 0\.3\.3 for an ESP8266 on every button/.test(html), "the over-claim 'the dialog names 0.3.3 for an ESP8266 on every button' is back");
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
