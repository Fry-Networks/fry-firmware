// node --test test/flash/docs-match-page.test.mjs
//
// Reviews C7 F4 / F5: two docs around the flasher said things the page does not do. docs/SETUP.md told people to "pick your board from the
// dropdown" (the page has no board menu: cards and three buttons), and docs/flash/fw/README.md said the directory is "intentionally empty"
// while it holds the committed release binaries. These tests tie both files to the page and to the directory.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, readdirSync, statSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "../..");
const flashDir = path.join(root, "docs/flash");
const read = (p) => readFileSync(p, "utf8");
const json = (f) => JSON.parse(read(path.join(flashDir, f)));
const html = read(path.join(flashDir, "index.html"));
const flat = (s) => s.replace(/\s+/g, " ");
const decode = (s) => s.replace(/<[^>]+>/g, "").replace(/&amp;/g, "&").replace(/\s+/g, " ").trim();

const buttonLabels = [...html.matchAll(/<button slot="activate"[^>]*>([\s\S]*?)<\/button>/g)].map((m) => decode(m[1]));

// ---- docs/SETUP.md ------------------------------------------------------------------------------------------------------
const setup = flat(read(path.join(root, "docs/SETUP.md")));

test("SETUP.md: the page has no <select>, and SETUP.md no longer sends people to a dropdown", () => {
  assert.ok(!/<select\b/i.test(html), "the flasher page grew a <select>: SETUP.md may need a dropdown step again");
  assert.ok(!/dropdown|drop-down|pick your board from/i.test(setup), "SETUP.md still describes a board dropdown");
});

test("SETUP.md names the page's real parts: the Supported boards cards and the buttons by their labels", () => {
  assert.ok(/<h2>Supported boards<\/h2>/.test(html));
  assert.ok(setup.includes("Find your board among the cards under **Supported boards**"), "cards step");
  assert.ok(setup.includes("There is no board menu: the page detects the chip over USB"), "no menu");
  assert.deepEqual(buttonLabels, ["Connect & Flash", "Connect & Flash 0.3.3 (ESP8266)", "Connect & Flash (all boards)"]);
  assert.ok(setup.includes("Click **Connect & Flash** (ESP32, ESP32-S3, ESP32-C3 and ESP8266, which is installed at 0.3.3)"), "plain button step");
  assert.ok(setup.includes("click **Connect & Flash (all boards)** instead"), "all-boards button step");
  // what the plain button serves is what manifest.json lists
  const chips = json("manifest.json").builds.map((b) => b.chipFamily).sort();
  assert.deepEqual(chips, ["ESP32", "ESP32-C3", "ESP32-S3", "ESP8266"]);
  // and the all-boards button is the only one with the Pico / BK7231N builds and the screen presets
  const fry = json("manifest-fry.json");
  assert.ok(fry.builds.some((b) => b.chipFamily === "RP2040") && fry.builds.some((b) => b.chipFamily === "BK7231N") && fry.screen_presets);
  assert.ok(setup.includes("a Pico W / Pico 2 W, a BK7231N, or to pick a CYD / ESP32-S3 screen"), "all-boards use");
});

test("SETUP.md step 4 names what the dialog really shows (C9 F2): 'Installation complete!', not a message no page prints", () => {
  assert.ok(!setup.includes("flashed and verified"), "SETUP.md promises 'flashed and verified', which no page or bundle shows");
  assert.ok(setup.includes("4. Wait for the install dialog to say `Installation complete!` and press **Next**."), "step 4");
  // C11 F2: on the all-boards button an ESP32 / ESP32-S3 shows the chooser INSTEAD of "Installation complete!" (the dialog's FINISHED handler
  // goes straight to the screen step), and Skip or Apply ends on the dashboard that lists the board
  assert.ok(setup.includes("On **Connect & Flash (all boards)** an ESP32 or ESP32-S3 shows **Select your screen** instead of that message (the first option, \"Keep current screen setting\", changes nothing; Skip or Apply ends on the dashboard that lists your board)"), "screen step");
  assert.ok(setup.includes("A Pico W, Pico 2 W or BK7231N says `Installation complete! The board is rebooting into the new firmware.` and offers **Close**."), "reboot notice");
  // every string it quotes is in the vendored dialog (src/install-dialog.ts), and the 'flashed and verified' text is nowhere on the page
  const vendorDir = path.join(flashDir, "vendor/fry-web-tools");
  const chunk = readdirSync(vendorDir).filter((n) => /^install-dialog-.*\.js$/.test(n));
  assert.equal(chunk.length, 1);
  const code = read(path.join(vendorDir, chunk[0]));
  for (const s of ["Installation complete!", "Installation complete! The board is rebooting into the new firmware.", "Select your screen", "Keep current screen setting"]) assert.ok(code.includes(s), `the vendored dialog has no "${s}"`);
  assert.ok(!html.includes("flashed and verified"), "the page does not print 'flashed and verified'");
});

// ---- docs/flash/fw/README.md --------------------------------------------------------------------------------------------
const fwDir = path.join(flashDir, "fw");
const fwReadme = flat(read(path.join(fwDir, "README.md")));
const walk = (d, rel = "") => readdirSync(d).flatMap((n) => (statSync(path.join(d, n)).isDirectory() ? walk(path.join(d, n), `${rel}${n}/`) : [`${rel}${n}`]));
const fwFiles = walk(fwDir).filter((f) => f !== "README.md" && f !== ".gitkeep");

test("fw/README.md no longer says the directory is empty, and the directory really holds the committed release files", () => {
  assert.ok(!/intentionally empty/i.test(fwReadme), "README still says the directory is empty");
  assert.ok(!/Do not hand-commit/i.test(fwReadme), "README still forbids committing the files that are committed");
  assert.ok(fwReadme.includes("This directory is not empty in source control"), "README does not say it holds files");
  assert.ok(fwFiles.length >= 20, `only ${fwFiles.length} files under fw/`);
});

test("fw/README.md: every file or glob it names exists, and 'the page does not read fw/manifest.json' is true", () => {
  for (const f of ["manifest.json", "hold/firmware-esp8266.bin", "firmware-esp8266.bin"]) assert.ok(fwFiles.includes(f), `${f} missing`);
  for (const env of ["esp32", "esp32c3", "esp32s3"]) {
    for (const stem of ["firmware", "bootloader", "partitions", "boot_app0"]) assert.ok(fwFiles.includes(`${stem}-${env}.bin`), `${stem}-${env}.bin missing`);
    assert.ok(fwFiles.includes(`firmware-${env}-factory.bin`), `firmware-${env}-factory.bin missing`);
  }
  assert.ok(fwReadme.includes("The page itself does not read it: it loads `../manifest.json`"), "README claim");
  assert.ok(!/fetch\([^)]*fw\/manifest\.json/.test(html) && !/["']fw\/manifest\.json["']/.test(html), "the page reads fw/manifest.json");
  assert.ok(/MANIFEST_URL = new URL\("manifest\.json", document\.baseURI\)/.test(html), "the page's MANIFEST_URL is not manifest.json");
});

test("fw/README.md: the url base and the hash claim are true (C9 F3)", () => {
  // fw/manifest.json urls are relative to docs/flash/ (they start with fw/), not to fw/, as the README now says
  const urls = [];
  for (const b of Object.values(json("fw/manifest.json").builds)) urls.push(b.url, ...(b.factory ? [b.factory.url] : []));
  assert.ok(urls.length >= 4 && urls.every((u) => u.startsWith("fw/")), urls.join(","));
  assert.ok(fwReadme.includes("all relative to `docs/flash/` (they start with `fw/`, so they name files in this directory)"), "README url base");
  assert.ok(!fwReadme.includes("all relative to this directory"), "README: the 'relative to this directory' error is back");
  // the files no manifest lists carry no hash anywhere, and the README does not claim a gate for them
  assert.ok(fwReadme.includes("the ones a manifest lists are generated and hashed"), "README hash claim: scoped to the listed files");
  // C11 F4: no manifest hashes them, and the one gate that does read fw/hold/ is named and scoped (firmware-* only, refusing a copy under a release name)
  assert.ok(fwReadme.includes("No manifest hashes the files listed above as not referenced; the only gate that reads anything there is `tools/check_flasher_assets.py`, which hashes `fw/hold/firmware-*` to refuse a copy of them under a release name."), "README: unhashed files");
  assert.ok(!fwReadme.includes("no gate looks at them"), "README: the 'no gate looks at them' claim is back");
  assert.ok(!fwReadme.includes("(`sha256` in every manifest), and the gate fails when a byte differs"), "README: the over-claim is back");
});

test("fw/README.md: the files it lists as unreferenced are exactly the files no manifest references", () => {
  const referenced = new Set();
  for (const f of ["manifest.json", "manifest-hold.json", "manifest-fry.json"]) {
    for (const b of json(f).builds) for (const p of b.parts) if (p.path.startsWith("fw/")) referenced.add(p.path.slice(3));
  }
  const fwManifest = json("fw/manifest.json");
  for (const b of Object.values(fwManifest.builds)) {
    referenced.add(b.url.replace(/^fw\//, ""));
    if (b.factory) referenced.add(b.factory.url.replace(/^fw\//, ""));
  }
  const unreferenced = fwFiles.filter((f) => f !== "manifest.json" && !referenced.has(f)).sort();
  assert.deepEqual(unreferenced, [
    "firmware-esp8266.bin",
    "hold/boot_app0-esp32s3.bin",
    "hold/bootloader-esp32s3.bin",
    "hold/firmware-esp32s3.bin",
    "hold/partitions-esp32s3.bin",
  ], "the set of unreferenced files changed: update fw/README.md and this list together");
  assert.ok(fwReadme.includes("Not referenced by any manifest today: `firmware-esp8266.bin` here (the same bytes as `hold/firmware-esp8266.bin`) and the `hold/*-esp32s3.bin` files"), "README list");
  // and the claim "same bytes" holds
  assert.ok(readFileSync(path.join(fwDir, "firmware-esp8266.bin")).equals(readFileSync(path.join(fwDir, "hold/firmware-esp8266.bin"))), "firmware-esp8266.bin differs from the held copy");
});
