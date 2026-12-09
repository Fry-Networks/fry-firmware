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
  // the nine fork changes on top of f77c64f are named, with their fork commits and the src tree the bundle was built from
  assert.match(text, /^Commit: f77c64f \+ nine fork changes \(Fry-Networks\/fry-web-tools patch series webtools-sync\.patch: screen-chooser commit [0-9a-f]{7}, per-build version commit [0-9a-f]{7}, honest-offer commit [0-9a-f]{7}, screen-step commit [0-9a-f]{7}, no-downgrade commit [0-9a-f]{7}, no-build-notice commit [0-9a-f]{7}, unreadable-version commit [0-9a-f]{7}, board-guard commit [0-9a-f]{7}, confirm-and-pico-guard commit [0-9a-f]{7}; src tree [0-9a-f]{12}\)/m);
  // and says what the last two do (C12 F1, F2, F3, F6)
  for (const needle of ["NEWER version than the one the manifest installs on its chip", '"allow_downgrade": true', "Downgrade to <version>", "no build for", "does not offer \"Keep current screen setting\"",
    // C14 F2, F3, F4, F5
    "fails closed: nothing is offered and a line says so", "semver precedence", "a board that does not answer Improv in time gets a line that the page cannot check that it is not newer", "linked only when it is http(s)",
    // C16 (round 8)
    "asks the board again", "returns to the dashboard with a \"The board changed\" line", "flash.ts refuses when the chip esptool finds is not the chip the Improv answer named", "is hashed in the browser and refused on a mismatch", "ignoring case and spaces", "names no chip is \"version unknown\"",
    // C18 (round 9)
    "Confirm is guarded by an in-flight lock so double-clicking cannot bypass expectChip", "flashPicoFromSerial enforces expectChip across BOOTSEL", "conflicting Improv answers suppress all install/erase items"]) assert.ok(text.includes(needle), needle);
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
  assert.equal(sha(target), "b2fbacbe208888e469998930d6febe2fa84e7718947a1c0fb578ed013630d0a5");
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
  assert.ok(/get _isTargetBelowDevice\(\)\{(?:var [\w,$]+;)?return this\._isSameFirmware&&!\(null===\(\w+=this\._client\)\|\|void 0===\w+\?void 0:\w+\.conflict\)&&!this\._hasNoBuild&&![\w$]+\(this\._info\.chipFamily\)&&/.test(code), "no general _isTargetBelowDevice getter that excludes conflicts, no-build and unknown-chip boards");
  assert.ok(code.includes("get _isNewerThanPage(){return this._isTargetBelowDevice&&!"), "no _isNewerThanPage (below the device, no allow_downgrade)");
  assert.ok(flat.includes("This page holds ${this._info.chipFamily} at ${this._targetVersion}`:r`This page installs ${this._targetVersion}`"), "no 'This page holds <chip> at X / This page installs X' headline");
  assert.ok(flat.includes("Your board runs ${this._info.version}, which is newer, so nothing is offered."), "no 'which is newer' explanation");
  assert.ok(/\$\{this\._isSameVersion\|\|this\._isNewerThanPage\|\|this\._hasNoBuild\|\|this\._isVersionUnknown\?"":/.test(code), "the Install/Update item is not guarded by _isSameVersion, _isNewerThanPage, _hasNoBuild and _isVersionUnknown");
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
  assert.ok(flat.includes("${this._versionLabel} is OLDER than the ${this._deviceVersionText} your board runs."), "the confirm text has no 'is OLDER' line");
  // C12 F3: a chip the manifest has no build for is offered nothing
  assert.ok(flat.includes("This button has no firmware for ${this._info.chipFamily}"), "no 'no firmware for <chip>' line");
  assert.ok(code.includes("get _hasNoBuild()"), "no _hasNoBuild getter");
});

test("the vendored dialog fails closed on a version it cannot read, says so when the board sends none, and links only web addresses (C14 F2, F3, F4, F5)", () => {
  const dialog = readdirSync(vendorDir).filter((n) => /^install-dialog-.*\.js$/.test(n));
  const code = read(path.join(vendorDir, dialog[0]));
  const flat = code.replace(/\s+/g, " ");
  // F3: strict semantic versions (semver.org's expression, one tolerated v / V), not "dotted numbers, anything else never newer"
  assert.ok(code.includes("/^[vV]?(0|[1-9]\\d*)\\.(0|[1-9]\\d*)\\.(0|[1-9]\\d*)(?:-((?:0|[1-9]\\d*|\\d*[a-zA-Z-][0-9a-zA-Z-]*)"), "the version parser is not the strict semver expression");
  assert.ok(!/\^v\?\(\\d\+\(\?:\\\.\\d\+\)\*\)/.test(code), "the lenient dotted-number parser is back");
  // F2: the guard reads the board's version through a string check, and an answer without one prints "(version unknown)", never throws
  assert.ok(/"string"==typeof \w+\?\w+\.exec\(\w+\):null/.test(code), "the parser does not check that the version is a string");
  assert.ok(code.includes('get _reportedVersion(){') && code.includes('"(version unknown)"'), "no _reportedVersion / '(version unknown)' fallback");
  // F3: what cannot be read is neither offered nor called newer: _isVersionUnknown fails closed on any Improv conflict, or when same firmware + build + not same version and chip/board/target cannot be read
  assert.ok(/get _isVersionUnknown\(\)\{(?:var [\w,$]+;)?return!!\(null===\(\w+=this\._client\)\|\|void 0===\w+\?void 0:\w+\.conflict\)\|\|this\._isSameFirmware&&!this\._hasNoBuild&&!this\._isSameVersion&&\((\w+)=this\._manifest,(\w+)=this\._info\.chipFamily,(\w+)=this\._info\.version,[\w$]+\(\2\)\|\|![\w$]+\(\3\)\|\|![\w$]+\([\w$]+\(\1,\2\)\)\)\}/.test(code), "_isVersionUnknown does not fail closed on Improv conflict or unreadable chip/version");
  assert.ok(flat.includes("This page cannot tell which version your board runs"), "no 'cannot tell which version' headline");
  assert.ok(/Your board reported \$\{void 0===this\._reportedVersion\?"no version":`"\$\{this\._reportedVersion\}"`\}\$\{[\w$]+\(this\._info\.chipFamily\)\?" and did not say which chip it is":""\}, which this page cannot compare with the \$\{this\._targetVersion\} it installs here, so nothing is offered: it could not tell whether that would be a downgrade\./.test(flat), "the unknown-version line is not the honest one");
  // F4: no Improv answer in time -> its own line on the dashboard and again on the confirm page
  const notice = "Your board did not say which version it runs (a blank board never does), so this page cannot check that it is not newer than this one. Install replaces whatever is on the board.";
  assert.ok(code.includes(notice), "no notice text");
  assert.ok(flat.includes('<div slot="headline">Version not reported</div> <div slot="supporting-text">${In}</div>'.replace("${In}", "${" + /(\w+)="Your board did not say/.exec(code)[1] + "}")), "the no-answer dashboard has no 'Version not reported' item");
  assert.ok(flat.includes('${this._info?"":r`<br /><br />${' + /(\w+)="Your board did not say/.exec(code)[1] + "}`}"), "the confirm page does not repeat the notice for a board that sent no info");
  // F5: a board-reported URL goes into an href only through the http(s) filter
  assert.ok(/=\w+=>\{if\("string"==typeof \w+\)try\{const\{protocol:\w+\}=new URL\(\w+\);return"http:"===\w+\|\|"https:"===\w+\?\w+:void 0\}catch\{return\}\}/.test(code), "no http(s) filter");
  assert.ok(/get _nextUrl\(\)\{var \w+;return \w+\(null===\(\w+=this\._client\)\|\|void 0===\w+\?void 0:\w+\.nextUrl\)\}/.test(code), "_nextUrl is not the filtered client.nextUrl");
  assert.ok(flat.includes("href=${this._nextUrl}") && flat.includes("href=${this._deviceUrl}"), "a Visit Device link does not use the filtered URL");
  assert.ok(!/href=\$\{this\._client\.nextUrl\}/.test(code), "the raw board-reported URL is in an href again");
  assert.ok(!/\?\?this\._client\?\.networkState/.test(code), "the unfiltered network-state URL fallback is back");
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

// Review C16 (round 8): the dialog decides once, when it opens, and decided for the board that answered then. The vendored code re-asks the
// board before it writes, and flash.ts refuses a chip other than the one the dashboard was built for; a part with a sha256 is hashed
// in the browser; the name guard ignores case and spaces; a board with no chip is "version unknown"; funding_url goes through httpUrl.
test("the vendored dialog re-reads the board before it writes, passes the chip it was built for to flash.ts, and refuses a changed board (C16-01)", () => {
  const dialog = readdirSync(vendorDir).filter((n) => /^install-dialog-.*\.js$/.test(n));
  const code = read(path.join(vendorDir, dialog[0]));
  const flat = code.replace(/\s+/g, " ");
  // _confirmInstall guards re-entrancy with _confirming, asks _boardChange first, and goes back to the dashboard when the board changed; nothing closes before
  assert.ok(/async _confirmInstall\(\)\{(?:var \w+;)?if\(!this\._confirming&&!this\._installConfirmed\)\{this\._confirming=!0;try\{const (\w+)=await this\._boardChange\(\);if\(\1\)return this\._boardChanged=\1,this\._installConfirmed=!1,void\(this\._state="DASHBOARD"\);this\._boardChanged=void 0;const (\w+)=this\._client\?null===\((\w+)=this\._info\)\|\|void 0===\3\?void 0:\3\.chipFamily:void 0;/.test(code), "_confirmInstall does not guard re-entrancy with _confirming, ask _boardChange first, and read the chip before closing the client");
  assert.ok(/\?disabled=\$\{this\._confirming\}/.test(flat), "Confirm buttons are not disabled while _confirming is in flight");
  assert.ok(/await t\.requestInfo\(1500\)\}catch\{return t\.error=0,"It did not answer when this page asked again/.test(code), "_boardChange does not ask the board again (or does not fail closed when it does not answer)");
  assert.ok(/\(null==\w+\?void 0:\w+\.firmware\)!==\w+\.firmware\|\|\(null==\w+\?void 0:\w+\.version\)!==\w+\.version\|\|\(null==\w+\?void 0:\w+\.chipFamily\)!==\w+\.chipFamily/.test(code), "_boardChange does not compare firmware, version and chip");
  assert.ok(flat.includes('<div slot="headline">The board changed</div> <div slot="supporting-text">${this._boardChanged}</div>'), "the dashboard has no 'The board changed' item");
  // the chip goes to flash.ts, which refuses on a mismatch (the ESP, the Pico and the Beken probe)
  assert.ok(/chooseBootsel:this\._chooseBootsel,expectChip:\w+\}/.test(code), "the dialog does not pass expectChip to flash()");
  assert.ok(code.includes('error:"board_changed"') && /The board changed: the dialog was built for \$\{\w+\} and \$\{\w+\} is connected now\. Nothing was written\./.test(code), "flash.ts has no board_changed error");
  assert.ok(/\(null==\w+\?void 0:\w+\.expectChip\)&&\w+\.expectChip!==\w+\)return await \w+\(\w+,\w+\),await \w+\.disconnect\(\),void \w+\(\w+\(\w+\.expectChip,\w+\)\)/.test(code), "flash.ts does not compare expectChip with the chip esptool found, release the port, and report board_changed");
  assert.ok(/"BK7231N"===\w+\.expectChip/.test(code), "the Beken probe is not limited to a board that answered Improv as BK7231N (or did not answer)");
  // the Improv client is the watching one: every device-info answer is recorded, and a disagreement is a conflict
  assert.ok(/class \w+ extends \w+\{constructor\(\w+,\w+\)\{super\(\w+,\w+\),this\.answers=\[\]/.test(code) || code.includes("this.answers=[]"), "no watching Improv client");
  assert.ok(code.includes("get conflict()"), "the watching client has no conflict getter");
});

test("the vendored bundle hashes every downloaded part against the manifest's sha256 before anything is written (C16-08)", () => {
  const files = readdirSync(vendorDir).filter((n) => /\.js$/.test(n));
  const all = files.map((n) => read(path.join(vendorDir, n))).join("\n");
  assert.ok(all.includes("crypto.subtle.digest") || /\.subtle\)?\.digest\(/.test(all) || all.includes('"SHA-256"'), "no SHA-256 digest in the bundle");
  assert.ok(all.includes("does not match the sha256 in the manifest"), "no mismatch message");
  assert.ok(all.includes("is not a SHA-256 digest") && all.includes("cannot check"), "no fail-closed messages (bad digest / no SubtleCrypto)");
  // the ESP download (flash.ts) and the Pico / Beken download (web-flow) both verify
  const flash = read(path.join(vendorDir, readdirSync(vendorDir).find((n) => /^install-dialog-.*\.js$/.test(n))));
  const web = read(path.join(vendorDir, readdirSync(vendorDir).find((n) => /^web-flow-.*\.js$/.test(n))));
  assert.ok(/await \w+\(\w+,\w+\)/.test(flash) && flash.includes("does not match the sha256"), "flash.ts does not verify its parts");
  assert.ok(/^import\{v as (\w+)\}from"\.\/install-dialog-[\w-]+\.js"/.test(web) && /new Uint8Array\(await \w+\.arrayBuffer\(\)\);return await \w+\(\w+,\w+\),\{data:\w+,offset:\w+\.offset\}/.test(web), "web-flow does not run the shared part check on what it downloads");
});

test("the vendored dialog compares the firmware name ignoring case and spaces, and links funding_url only through the http(s) filter (C16-09, C16-11)", () => {
  const dialog = readdirSync(vendorDir).filter((n) => /^install-dialog-.*\.js$/.test(n));
  const code = read(path.join(vendorDir, dialog[0]));
  const flat = code.replace(/\s+/g, " ");
  assert.ok(/get _isSameFirmware\(\)\{.*?:\((\w+)=this\._info\.firmware,(\w+)=this\._manifest\.name,.*?trim\(\)\.toLowerCase\(\)/.test(code) || code.includes("trim().toLowerCase()"), "the name guard is not trim + case-insensitive");
  assert.ok(!/this\._info\.firmware===this\._manifest\.name/.test(code), "the exact === name guard is back");
  assert.ok(/get _isSameVersion\(\)\{(?:var \w+;)?return this\._isSameFirmware&&!\(null===\(\w+=this\._client\)\|\|void 0===\w+\?void 0:\w+\.conflict\)&&![\w$]+\(this\._info\.chipFamily\)&&this\._info\.version===this\._targetVersion\}/.test(code), "a same-version board with conflict or no chip is 'up to date' again");
  assert.ok(/this\._isSameFirmware&&\w+\(this\._manifest\.funding_url\)\?/.test(flat), "funding_url is not filtered");
  assert.ok(!/href=\$\{this\._manifest\.funding_url\}/.test(code), "the raw funding_url is in an href again");
  assert.ok(flat.includes("encodeURIComponent(this._manifest.home_assistant_domain)"), "home_assistant_domain is concatenated into the link unescaped");
});

test("the vendored bundle enforces expectChip across Pico BOOTSEL (usb and fs) and rebases post-swap Improv answers cleanly (C18-01, C18-03, C18-06)", () => {
  const dialog = read(path.join(vendorDir, readdirSync(vendorDir).find((n) => /^install-dialog-.*\.js$/.test(n))));
  const web = read(path.join(vendorDir, readdirSync(vendorDir).find((n) => /^web-flow-.*\.js$/.test(n))));
  assert.ok(dialog.includes("rebaseToLatest("), "WatchedImprovSerial is missing rebaseToLatest()");
  assert.ok(/\{expectChip:\w+\.expectChip\}/.test(dialog) || /\{expectChip:null==\w+\?void 0:\w+\.expectChip\}/.test(dialog), "flash.ts does not pass expectChip to flashPicoFromSerial");
  assert.ok(/if\(\w+\.expectChip&&\w+!==\w+\.expectChip\)return void \w+\(\w+,`The board changed: the dialog was built for \$\{\w+\.expectChip\} and \$\{\w+\} is connected now\. Nothing was written\./.test(web), "web-flow does not abort with board_changed on RP2040/RP2350 mismatch");
  assert.ok(web.includes('"board_changed"'), "web-flow does not emit FlashError.BOARD_CHANGED");
  assert.ok(/\w+\.expectChip\?\w+\.builds\.find\(\(\w+=>\w+\.chipFamily===\w+\.expectChip\)\):\w+\.builds\.find/.test(web), "web-flow fs fallback does not select expectChip build");
});
