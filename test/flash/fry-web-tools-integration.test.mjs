// node --test test/flash/fry-web-tools-integration.test.mjs
// How the Pages flasher wires the Fry web flasher (fry-web-tools): the stable 10.5.2 script path is a one-line shim over the
// self-hosted bundle, manifest-fry.json is a strict superset of manifest.json, and its screen chooser names match what the firmware's
// `FRY+DISPLAY=` command accepts (lib/fry_ui/display_cmd.h).
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, readdirSync, existsSync } from "node:fs";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "../..");
const flashDir = path.join(root, "docs/flash");
const read = (p) => readFileSync(p, "utf8");
const json = (f) => JSON.parse(read(path.join(flashDir, f)));
const html = read(path.join(flashDir, "index.html"));

test("the page loads the 10.5.2 script path, self-hosted", () => {
  assert.ok(/<script type="module" src="vendor\/esp-web-tools-10\.5\.2\/install-button\.js">/.test(html));
  assert.ok(!/<script[^>]+src="https?:/i.test(html));
});

test("the 10.5.2 path is a commented one-line shim importing ../fry-web-tools/install-button.js", () => {
  const lines = read(path.join(flashDir, "vendor/esp-web-tools-10.5.2/install-button.js")).split("\n").filter((l) => l.trim());
  assert.equal(lines.length, 2);
  assert.ok(lines[0].startsWith("//") && /fry/i.test(lines[0]) && /10\.5\.2/.test(lines[0]));
  assert.equal(lines[1], 'import "../fry-web-tools/install-button.js";');
});

test("manifest-fry.json carries every manifest.json build unchanged, same name/version/flags", () => {
  const base = json("manifest.json");
  const fry = json("manifest-fry.json");
  for (const k of ["name", "version", "new_install_prompt_erase", "new_install_improv_wait_time"]) assert.equal(fry[k], base[k], k);
  for (const b of base.builds) assert.deepEqual(fry.builds.find((x) => x.chipFamily === b.chipFamily), b, b.chipFamily);
});

test("screen_presets match the names the firmware command accepts per chip", () => {
  const sp = json("manifest-fry.json").screen_presets;
  assert.deepEqual(Object.keys(sp).sort(), ["ESP32", "ESP32-S3"]);
  const src = read(path.join(root, "lib/fry_ui/display_cmd.h"));
  const rows = [...src.matchAll(/\{"(\w+)", PRESET_\w+, Chip::(\w+), (true|false)\}/g)].map((m) => ({ name: m[1], chip: m[2], any: m[3] === "true" }));
  const accepted = (chip) => rows.filter((r) => r.any || r.chip === chip).map((r) => r.name).sort();
  assert.deepEqual([...sp.ESP32].sort(), accepted("Esp32"));
  assert.deepEqual([...sp["ESP32-S3"]].sort(), accepted("Esp32S3"));
});

test("the firmware reply and request literals are the documented protocol", () => {
  const src = read(path.join(root, "lib/fry_ui/display_cmd.h"));
  for (const lit of ['"FRY+DISPLAY="', '"FRY+OK DISPLAY=%s"', '"FRY+ERR %s"']) assert.ok(src.includes(lit), lit);
});

// ---- vendored bundle (vendor/fry-web-tools = dist/web of Fry-Networks/fry-web-tools) ----------------------------------------
const vendorDir = path.join(flashDir, "vendor/fry-web-tools");
const walk = (d) => readdirSync(d, { withFileTypes: true }).flatMap((e) =>
  e.isDirectory() ? walk(path.join(d, e.name)) : [path.join(d, e.name)]);
const sha = (f) => createHash("sha256").update(readFileSync(f)).digest("hex");

function buildInfo() {
  const f = path.join(vendorDir, "BUILD-INFO.txt");
  assert.ok(existsSync(f), "vendor/fry-web-tools/BUILD-INFO.txt missing");
  const text = read(f);
  const sums = new Map([...text.matchAll(/^([0-9a-f]{64})  (\S+)$/gm)].map((m) => [m[2], m[1]]));
  return { text, sums };
}

test("BUILD-INFO.txt names the upstream repo, commit, version and licence", () => {
  const { text } = buildInfo();
  for (const needle of ["Fry-Networks/fry-web-tools", "f77c64f", "1.0.0-fry.1", "Apache-2.0"]) assert.ok(text.includes(needle), needle);
  // the six fork changes on top of f77c64f are named, with their fork commits and the src tree the bundle was built from
  assert.match(text, /^Commit: f77c64f \+ six fork changes \(Fry-Networks\/fry-web-tools patch series webtools-sync\.patch: screen-chooser commit [0-9a-f]{7}, per-build version commit [0-9a-f]{7}, honest-offer commit [0-9a-f]{7}, screen-step commit [0-9a-f]{7}, no-downgrade commit [0-9a-f]{7}, no-build-notice commit [0-9a-f]{7}; src tree [0-9a-f]{12}\)/m);
  // and says what the last two do (C12 F1, F2, F3, F6)
  for (const needle of ["NEWER version than the one the manifest installs on its chip", '"allow_downgrade": true', "Downgrade to <version>", "no build for", "does not offer \"Keep current screen setting\""]) assert.ok(text.includes(needle), needle);
});

test("every vendored file is listed in BUILD-INFO.txt with a matching sha256, and nothing else is listed", () => {
  const { sums } = buildInfo();
  const files = walk(vendorDir).map((f) => path.relative(vendorDir, f).split(path.sep).join("/")).filter((f) => f !== "BUILD-INFO.txt");
  assert.ok(files.length >= 20, `only ${files.length} vendored files`);
  assert.deepEqual([...sums.keys()].sort(), files.sort());
  for (const [name, h] of sums) assert.equal(sha(path.join(vendorDir, name)), h, name);
});

test("the 10.5.2 shim resolves to the vendored install-button.js (the built fry-web-tools entry)", () => {
  const target = path.resolve(path.join(flashDir, "vendor/esp-web-tools-10.5.2"), "../fry-web-tools/install-button.js");
  assert.equal(target, path.join(vendorDir, "install-button.js"));
  assert.ok(existsSync(target));
  assert.equal(sha(target), "a1f1721263c9696fee8fadf5298d499f910fd4af3eb731441c2ae689b60f12d1");
});

test("the vendored bundle imports no code from a URL", () => {
  for (const f of walk(vendorDir).filter((x) => x.endsWith(".js"))) {
    assert.ok(!/\bimport\s*(?:\(|[^;]*?from\s*)["']https?:/.test(read(f)), `${f} imports code from a URL`);
  }
});

test("the vendored dialog is the one with the keep-current chooser: first option sends nothing, label without 'auto-detect' promise", () => {
  const dialog = readdirSync(vendorDir).filter((n) => /^install-dialog-.*\.js$/.test(n));
  assert.equal(dialog.length, 1, dialog.join(","));
  const code = read(path.join(vendorDir, dialog[0]));
  for (const s of ["Keep current screen setting", "No screen (OLED auto-detect only)", "The first option sends nothing"]) assert.ok(code.includes(s), s);
  assert.ok(!code.includes("No screen / auto-detect"));
  // the entry names the dialog chunk: install-button.js loads exactly the vendored chunk
  assert.ok(read(path.join(vendorDir, "install-button.js")).includes(dialog[0]), "install-button.js does not load the vendored dialog chunk");
});

test("every relative import in the vendored bundle resolves to a vendored file", () => {
  const present = new Set(readdirSync(vendorDir));
  let checked = 0;
  for (const f of walk(vendorDir).filter((x) => x.endsWith(".js"))) {
    for (const m of read(f).matchAll(/(?:from\s*|import\s*\(?\s*|import\s*)["']\.\/([^"']+)["']/g)) {
      checked++;
      assert.ok(present.has(m[1]), `${path.basename(f)} imports ./${m[1]}, which is not vendored`);
    }
  }
  assert.ok(checked >= 20, `only ${checked} relative imports found`);
});

test("the vendored dialog knows a build's own version: the same-version check and the update prompt both use it (C8 F2)", () => {
  const dialog = readdirSync(vendorDir).filter((n) => /^install-dialog-.*\.js$/.test(n));
  const code = read(path.join(vendorDir, dialog[0]));
  // src/install-dialog.ts: _isSameVersion compares with _targetVersion (util/target-version.ts), the prompt prints it
  assert.ok(code.includes("this._info.version===this._targetVersion"), "same-version check does not use the build's version");
  assert.ok(code.includes("get _targetVersion()"), "no _targetVersion getter");
  assert.ok((code.match(/this\._targetVersion/g) ?? []).length >= 2, "the update prompt does not print _targetVersion");
  assert.ok(!/this\._info\.version===this\._manifest\.version/.test(code), "the old same-version check is back");
  // the lookup is by the device's chip family and ignores empty / non-string versions
  assert.ok(/builds\.find\(\(\w+=>\w+\.chipFamily===\w+\)\)/.test(code), "no per-chip build lookup");
  assert.ok(/"string"==typeof \w+&&""!==\w+\?\w+:void 0/.test(code), "empty / non-string build version is not ignored");
  assert.ok(/null!==\(\w+=\w+\(\w+,\w+\)\)&&void 0!==\w+\?\w+:\w+\.version/.test(code), "a build without a version no longer falls back to the manifest's");
});

test("the vendored dialog never prints one version for an unidentified chip, never offers a downgrade by accident, and says so when it does (C10 F1, F2; C12 F1, F2, F3, F6)", () => {
  const dialog = readdirSync(vendorDir).filter((n) => /^install-dialog-.*\.js$/.test(n));
  const code = read(path.join(vendorDir, dialog[0]));
  const flat = code.replace(/\s+/g, " ");
  // src/util/target-version.ts versionLabel: with no known chip the confirm text lists every build whose version differs from the manifest's
  assert.ok(code.includes("get _versionLabel()"), "no _versionLabel getter");
  assert.ok(/return \w+\.size\?`\$\{\w+\.version\} \(\$\{\[\.\.\.\w+\]\.map\(\(\(\[\w+,\w+\]\)=>`\$\{\w+\}: \$\{\w+\}`\)\)\.join\(", "\)\}\)`:\w+\.version/.test(code), "versionLabel no longer builds '<version> (<chip>: <version>, ...)'");
  assert.ok(/\$\{this\._manifest\.name\}&nbsp;\$\{this\._versionLabel\}\?/.test(code), "the confirm text does not print _versionLabel");
  assert.ok(!/\$\{this\._manifest\.name\}&nbsp;\$\{this\._manifest\.version\}\?/.test(code), "the confirm text prints the bare manifest version again");
  // C12 F1: the no-downgrade rule is general (isTargetBelowDevice): any chip, a board that runs this firmware and a parseable newer version
  assert.ok(!code.includes("_isHeldBelowDevice"), "the held-chip-only guard is back");
  assert.ok(code.includes("get _isTargetBelowDevice(){return this._isSameFirmware&&!this._hasNoBuild&&"), "no general _isTargetBelowDevice getter that leaves a chip with no build to the no-firmware line");
  assert.ok(code.includes("get _isNewerThanPage(){return this._isTargetBelowDevice&&!"), "no _isNewerThanPage (below the device, no allow_downgrade)");
  assert.ok(flat.includes("This page holds ${this._info.chipFamily} at ${this._targetVersion}`:r`This page installs ${this._targetVersion}`"), "no 'This page holds <chip> at X / This page installs X' headline");
  assert.ok(flat.includes("Your board runs ${this._info.version}, which is newer, so nothing is offered."), "no 'which is newer' explanation");
  assert.ok(/\$\{this\._isSameVersion\|\|this\._isNewerThanPage\|\|this\._hasNoBuild\?"":/.test(code), "the Install/Update item is not guarded by _isSameVersion, _isNewerThanPage and _hasNoBuild");
  assert.ok(code.includes("${this._isSameVersion&&!this._hasNoBuild?"), "Erase User Data is not limited to a same-version board with a build");
  // C12 F2: only a manifest that says allow_downgrade: true gets "Downgrade", and its confirm text, never "update to"
  assert.ok(code.includes("get _isDowngrade(){return this._isTargetBelowDevice&&"), "no _isDowngrade getter");
  assert.ok(/\.allow_downgrade/.test(code) || code.includes("allow_downgrade"), "the bundle never reads allow_downgrade");
  assert.ok(code.includes("${this._isDowngrade?`Downgrade to ${this._targetVersion}`:this._isSameFirmware?\"Update\":\"Install\"}"), "the dashboard item is not 'Downgrade to X' / Update / Install");
  assert.ok(flat.includes("is OLDER than the ${this._info.version} your board runs."), "no 'is OLDER than' line");
  // the confirm page (src/install-dialog.ts _renderInstall): "downgrade to" / "Downgrade" only for isUpdate && _isDowngrade, never for a plain update
  assert.ok(/=\w+&&this\._isDowngrade;/.test(code), "the confirm page's isDowngrade is not 'is an update and _isDowngrade'");
  assert.ok(/const \w+=\w+\?"downgrade to":\w+\?"update to":"install";/.test(code), "the confirm text does not pick 'downgrade to' / 'update to' / 'install'");
  assert.ok(/\$\{\w+\?"Downgrade":"Install"\}/.test(code), "the confirm button is not Downgrade / Install");
  assert.ok(flat.includes("${this._versionLabel} is OLDER than the ${this._info.version} your board runs."), "the confirm text has no 'is OLDER' line");
  // C12 F3: a chip the manifest has no build for is offered nothing
  assert.ok(flat.includes("This button has no firmware for ${this._info.chipFamily}"), "no 'no firmware for <chip>' line");
  assert.ok(code.includes("get _hasNoBuild()"), "no _hasNoBuild getter");
});

test("the vendored chooser drops 'Keep current screen setting' after an erase and waits for a real pick (C12 F6)", () => {
  const dialog = readdirSync(vendorDir).filter((n) => /^install-dialog-.*\.js$/.test(n));
  const flat = read(path.join(vendorDir, dialog[0])).replace(/\s+/g, " ");
  assert.ok(flat.includes("The board was erased, so it has no stored screen."), "no erased-board chooser text");
  // Apply: disabled while busy, or after an erase while the choice is still the KEEP_CURRENT sentinel (minified name: \w+)
  assert.ok(/\?disabled=\$\{this\._screenBusy\|\|\w+&&this\._screenChoice===\w+\}/.test(flat), "Apply is not disabled on 'keep' after an erase");
});

test("the vendored screen step ends on the dashboard, not on the confirm page of the install that just finished (C10 F3)", () => {
  const dialog = readdirSync(vendorDir).filter((n) => /^install-dialog-.*\.js$/.test(n));
  const code = read(path.join(vendorDir, dialog[0]));
  // src/install-dialog.ts _renderScreen finish(): state DASHBOARD, then _initialize(true); INSTALL would reset the confirm step
  assert.ok(/async\(\)=>\{this\._state="DASHBOARD",await this\._initialize\(!0\),this\.requestUpdate\(\)\}/.test(code), "the screen step's finish() no longer ends on DASHBOARD");
  assert.ok(!/async\(\)=>\{this\._state="INSTALL",await this\._initialize\(!0\)/.test(code), "the screen step ends on INSTALL again");
});
