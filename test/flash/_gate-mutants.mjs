// The 21 sandbox mutants of review C14 (M1..M21) of the committed flasher tree, as edits of a throwaway copy (_gate-sandbox.mjs).
// Each: [id, what it does, the edit, what tools/check_flasher_assets.py must say, what the flasher-assets job's inline script must say].
import { appendFileSync, copyFileSync } from "node:fs";
import { build, clone } from "./_gate-sandbox.mjs";

const FRY = "manifest-fry.json";
const MAIN = "manifest.json";
const HOLD = "manifest-hold.json";

/** Each mutant: C14's id, what it does, the edit, and what each gate must say (a regex over its stderr). */
export const MUTANTS = [
  ["M1", "manifest-fry.json: wrong sha256 on an ESP32 part", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP32").parts[0].sha256 = "0".repeat(64); w(FRY, m);
  }, /manifest-fry\.json ESP32: fw\/bootloader-esp32\.bin sha256 is [0-9a-f]{64}, the web manifest claims 0{64}/, /manifest-fry\.json ESP32: fw\/bootloader-esp32\.bin sha256 differs from the manifest/],
  ["M2", "manifest-fry.json: ESP8266 points at the held bytes under the release name fw/firmware-esp8266.bin (sha consistent)", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP8266").parts[0].path = "fw/firmware-esp8266.bin"; w(FRY, m);
  }, /manifest-fry\.json ESP8266: fw\/firmware-esp8266\.bin carries the bytes of the held file fw\/hold\/firmware-esp8266\.bin/, /manifest-fry\.json ESP8266 is not the pinned held build/],
  ["M3", "manifest-fry.json: ESP32-S3 serves the ESP32-C3 files (chip family)", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP32-S3").parts = clone(build(m, "ESP32-C3").parts); w(FRY, m);
  }, /manifest-fry\.json ESP32-S3: parts are .*a ESP32-S3 build serves exactly/, /manifest-fry\.json ESP32-S3: parts are .*a ESP32-S3 build serves exactly/],
  ["M4", "manifest-fry.json: a part file does not exist", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP32-C3").parts[3].path = "fw/firmware-esp32c3-GONE.bin"; w(FRY, m);
  }, /manifest-fry\.json ESP32-C3: fw\/firmware-esp32c3-GONE\.bin is named by the web manifest but not present/, /manifest-fry\.json ESP32-C3: parts are .*a ESP32-C3 build serves exactly/],
  ["M5", "manifest-fry.json: the ESP32 app part at 0x9000, inside the NVS window", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP32").parts[3].offset = 0x9000; w(FRY, m);
  }, /manifest-fry\.json ESP32: part firmware-esp32\.bin \(0x9000\.\.0x[0-9a-f]+\) lies inside the NVS window 0x9000\.\.0xe000/, /manifest-fry\.json ESP32: firmware \(0x9000\.\.0x[0-9a-f]+\) lies in the NVS window 0x9000\.\.0xe000/],
  ["M6", "catalog: manifest-fry.json RP2040 entry points at the RP2350 UF2 (sha consistent)", ({ j, w }) => {
    const m = j(FRY); build(m, "RP2040").parts = clone(build(m, "RP2350").parts); w(FRY, m);
  }, /manifest-fry\.json RP2040: a RP2040 build serves exactly boards\/fry-rp2040\.uf2 at offset 0x0/, /manifest-fry\.json RP2040: a RP2040 build serves exactly boards\/fry-rp2040\.uf2 at offset 0/],
  ["M7", "catalog: boards/fry-rp2040.uf2 bytes changed and the sha256 updated", ({ dir, j, w, flash, sha }) => {
    appendFileSync(flash("boards/fry-rp2040.uf2"), Buffer.alloc(16));
    const m = j(FRY); build(m, "RP2040").parts[0].sha256 = sha("boards/fry-rp2040.uf2"); w(FRY, m);
  }, /manifest-fry\.json RP2040: boards\/fry-rp2040\.uf2 is not a whole number of 512-byte UF2 blocks/, /manifest-fry\.json RP2040: boards\/fry-rp2040\.uf2 is not a UF2 with family id 0xe48bff56/],
  ["M8", "manifest.json: ESP32-S3 serves the ESP32-C3 files (chip family)", ({ j, w }) => {
    const m = j(MAIN); build(m, "ESP32-S3").parts = clone(build(m, "ESP32-C3").parts); w(MAIN, m);
  }, /ESP32-S3: parts are .*a ESP32-S3 build serves exactly/, /manifest\.json ESP32-S3: parts are .*a ESP32-S3 build serves exactly/],
  ["M9", "manifest.json: the ESP32 serves the S3 parts at the S3 bootloader offset", ({ j, w }) => {
    const m = j(MAIN); const parts = clone(build(m, "ESP32-S3").parts); parts[0].offset = 0x1000; build(m, "ESP32").parts = parts; w(MAIN, m);
  }, /ESP32: parts are .*a ESP32 build serves exactly/, /manifest\.json ESP32: parts are .*a ESP32 build serves exactly/],
  ["M10", "manifest.json: the held ESP8266 build loses its version", ({ j, w }) => {
    const m = j(MAIN); delete build(m, "ESP8266").version; w(MAIN, m);
  }, /ESP8266: the held build must say "version": '0\.3\.3'/, /manifest\.json ESP8266 is not the pinned held build/],
  ["M11", "manifest-fry.json: the held ESP8266 build loses its version", ({ j, w }) => {
    const m = j(FRY); delete build(m, "ESP8266").version; w(FRY, m);
  }, /manifest-fry\.json ESP8266: the held build must say "version": '0\.3\.3'/, /manifest-fry\.json ESP8266 is not the pinned held build/],
  ["M12", "manifest-fry.json: the version drifts to 0.4.33", ({ j, w }) => {
    const m = j(FRY); m.version = "0.4.33"; w(FRY, m);
  }, /web manifest manifest-fry\.json says version='0\.4\.33' but the release is '0\.4\.34'/, /manifest-fry\.json: version '0\.4\.33'/],
  ["M13", "manifest-fry.json: the name drifts (a trailing space)", ({ j, w }) => {
    const m = j(FRY); m.name = "Fry Firmware "; w(FRY, m);
  }, /web manifest manifest-fry\.json name='Fry Firmware ' but the firmware reports 'Fry Firmware' over Improv/, /manifest-fry\.json: name 'Fry Firmware ' is not the Improv name 'Fry Firmware'/],
  ["M14", "manifest-hold.json: the top-level version drifts to 0.3.4", ({ j, w }) => {
    const m = j(HOLD); m.version = "0.3.4"; w(HOLD, m);
  }, /web manifest manifest-hold\.json says version='0\.3\.4' but the held release is '0\.3\.3'/, /manifest-hold\.json: version '0\.3\.4'/],
  ["M15", "the held image bytes are replaced and all three manifests re-shaed (a different image under fw/hold/)", ({ j, w, flash, sha }) => {
    appendFileSync(flash("fw/hold/firmware-esp8266.bin"), Buffer.from([0xff]));
    for (const f of [MAIN, HOLD, FRY]) { const m = j(f); build(m, "ESP8266").parts[0].sha256 = sha("fw/hold/firmware-esp8266.bin"); w(f, m); }
  }, /ESP8266: a build served from fw\/hold\/ must be the pinned held image/, /ESP8266 is not the pinned held build/],
  ["M16", "manifest-fry.json: screen_presets for the wrong chip", ({ j, w }) => {
    const m = j(FRY); m.screen_presets["ESP32-C3"] = ["cyd"]; w(FRY, m);
  }, /manifest-fry\.json screen_presets are .*the firmware command accepts/, /manifest-fry\.json: screen_presets are not the firmware's/],
  ["M17", "manifest-fry.json: allow_downgrade: false present", ({ j, w }) => {
    const m = j(FRY); m.allow_downgrade = false; w(FRY, m);
  }, /manifest-fry\.json must not carry allow_downgrade \(False\)/, /manifest-fry\.json carries allow_downgrade/],
  ["M18", "manifest-hold.json: a duplicate ESP8266 build", ({ j, w }) => {
    const m = j(HOLD); m.builds.push(clone(m.builds[0])); w(HOLD, m);
  }, /web manifest manifest-hold\.json serves chip families \['ESP8266', 'ESP8266'\]/, /manifest-hold\.json serves chip families \['ESP8266', 'ESP8266'\]/],
  ["M19", "manifest-fry.json: a part path that escapes with ../", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP32").parts[0].path = "../flash/fw/bootloader-esp32.bin"; w(FRY, m);
  }, /manifest-fry\.json ESP32: part path '\.\.\/flash\/fw\/bootloader-esp32\.bin' has an empty, '\.' or '\.\.' segment/, /manifest-fry\.json ESP32: part path '\.\.\/flash\/fw\/bootloader-esp32\.bin' is not a plain relative path/],
  ["M20", "manifest-fry.json: a part path that is a third-party https URL", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP32").parts[0].path = "https://example.invalid/bootloader-esp32.bin"; w(FRY, m);
  }, /manifest-fry\.json ESP32: part path 'https:\/\/example\.invalid\/bootloader-esp32\.bin' is not a relative path inside docs\/flash/, /manifest-fry\.json ESP32: part path 'https:\/\/example\.invalid\/bootloader-esp32\.bin' is not a plain relative path/],
  ["M21", "manifest.json: the same third-party https URL as a part path", ({ j, w }) => {
    const m = j(MAIN); build(m, "ESP32").parts[0].path = "https://example.invalid/bootloader-esp32.bin"; w(MAIN, m);
  }, /ESP32: part path 'https:\/\/example\.invalid\/bootloader-esp32\.bin' is not a relative path inside docs\/flash/, /manifest\.json ESP32: part path 'https:\/\/example\.invalid\/bootloader-esp32\.bin' is not a plain relative path/],
];


/** Re-sha every manifest entry that names `rel` (so only the content check can notice the swap). */
function resha(s, rel) {
  for (const f of [MAIN, FRY, HOLD]) {
    const m = s.j(f);
    for (const b of m.builds) for (const p of b.parts) if (p.path === rel) p.sha256 = s.sha(rel);
    s.w(f, m);
  }
}

/** More ways a wrong file reaches a manifest that C14's 21 did not try: by CONTENT (the sha256 is made to agree), by layout, by shape. */
export const EXTRA_MUTANTS = [
  ["X1", "fw/bootloader-esp32s3.bin holds the ESP32-C3 bootloader (same name, sha256 re-written everywhere)", (s) => {
    copyFileSync(s.flash("fw/bootloader-esp32c3.bin"), s.flash("fw/bootloader-esp32s3.bin")); resha(s, "fw/bootloader-esp32s3.bin");
  }, /ESP32-S3: fw\/bootloader-esp32s3\.bin is built for ESP chip id 0x0005, not 0x0009/, /ESP32-S3: the bootloader is not an ESP image for chip id 9/],
  ["X2", "fw/firmware-esp32.bin holds the ESP32-S3 app (same name, sha256 re-written everywhere)", (s) => {
    copyFileSync(s.flash("fw/firmware-esp32s3.bin"), s.flash("fw/firmware-esp32.bin")); resha(s, "fw/firmware-esp32.bin");
  }, /ESP32: fw\/firmware-esp32\.bin is built for ESP chip id 0x0009, not 0x0000/, /ESP32: the app is not an ESP image for chip id 0/],
  ["X3", "fw/partitions-esp32.bin has its nvs partition moved to 0xa000 (sha256 re-written)", (s) => {
    const b = s.read("fw/partitions-esp32.bin");
    for (let i = 0; i + 32 <= b.length; i += 32) if (b.subarray(i + 12, i + 16).toString("latin1") === "nvs\0") b.writeUInt32LE(0xa000, i + 4);
    s.write("fw/partitions-esp32.bin", b); resha(s, "fw/partitions-esp32.bin");
  }, /ESP32: fw\/partitions-esp32\.bin has no nvs partition at 0x9000\.\.0xe000/, /ESP32: the partition table has no nvs partition at 0x9000\.\.0xe000/],
  ["X4", "boards/fry-rp2040.uf2 holds the RP2350 UF2 (family id of the other chip, sha256 consistent)", (s) => {
    copyFileSync(s.flash("boards/fry-rp2350.uf2"), s.flash("boards/fry-rp2040.uf2")); resha(s, "boards/fry-rp2040.uf2");
  }, /manifest-fry\.json RP2040: boards\/fry-rp2040\.uf2 block 0 carries UF2 family 0xe48bff59, not 0xe48bff56/, /manifest-fry\.json RP2040: boards\/fry-rp2040\.uf2 is not a UF2 with family id 0xe48bff56/],
  ["X5", "boards/fry-bk7231n-app.0x011000.rbl is replaced by bytes with no RBL header (sha256 consistent)", (s) => {
    s.write("boards/fry-bk7231n-app.0x011000.rbl", Buffer.alloc(4096, 0x41)); resha(s, "boards/fry-bk7231n-app.0x011000.rbl");
  }, /manifest-fry\.json BK7231N: boards\/fry-bk7231n-app\.0x011000\.rbl has no RBL header in its last 160 bytes/, /manifest-fry\.json BK7231N: no RBL app header for a bk7231n build/],
  ["X6", "manifest-fry.json: a part path written with percent-escaped dots (new URL() reads %2e%2e as '..')", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP32").parts[0].path = "fw/%2e%2e/fw/bootloader-esp32.bin"; w(FRY, m);
  }, /manifest-fry\.json ESP32: part path 'fw\/%2e%2e\/fw\/bootloader-esp32\.bin' has an empty/, /manifest-fry\.json ESP32: part path 'fw\/%2e%2e\/fw\/bootloader-esp32\.bin' is not a plain relative path/],
  ["X7", "manifest.json: the ESP32 app offset is the string \"0x10000\"", ({ j, w }) => {
    const m = j(MAIN); build(m, "ESP32").parts[3].offset = "0x10000"; w(MAIN, m);
  }, /ESP32: a part \('fw\/firmware-esp32\.bin'\) is missing path or offset, or the offset is not a non-negative integer/, /manifest\.json ESP32: an offset is not an integer/],
  ["X8", "manifest.json: the ESP32-C3 app offset is 0x20000, not the app partition's 0x10000", ({ j, w }) => {
    const m = j(MAIN); build(m, "ESP32-C3").parts[3].offset = 0x20000; w(MAIN, m);
  }, /ESP32-C3: the app part is at 0x20000, the ESP32-C3 layout puts it at 0x10000/, /manifest\.json ESP32-C3: part offsets \['0x0', '0x8000', '0xe000', '0x20000'\], the ESP32-C3 layout is/],
  ["X9", "manifest-fry.json: the ESP32-S3 build drops its boot_app0 part", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP32-S3").parts.splice(2, 1); w(FRY, m);
  }, /manifest-fry\.json ESP32-S3: parts are .*a ESP32-S3 build serves exactly/, /manifest-fry\.json ESP32-S3: parts are .*a ESP32-S3 build serves exactly/],
  ["X10", "manifest-fry.json: an ESP32 build says version 0.3.3 of its own", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP32").version = "0.3.3"; w(FRY, m);
  }, /manifest-fry\.json ESP32: build says version '0\.3\.3', the manifest says '0\.4\.34'/, /manifest-fry\.json ESP32: build version '0\.3\.3'/],
  ["X11", "manifest-fry.json: the ESP32-C3 build is gone (a chip silently loses its button)", ({ j, w }) => {
    const m = j(FRY); m.builds = m.builds.filter((b) => b.chipFamily !== "ESP32-C3"); w(FRY, m);
  }, /web manifest manifest-fry\.json serves chip families .* it must serve exactly/, /manifest-fry\.json serves chip families .* not exactly/],
  ["X12", "manifest-fry.json: the ESP32 build differs from manifest.json's (an old bootloader part, sha256 and file consistent)", ({ j, w, flash, sha }) => {
    copyFileSync(flash("fw/bootloader-esp32.bin"), flash("fw/bootloader-esp32-old.bin"));
    const m = j(FRY); const p = build(m, "ESP32").parts[0]; p.path = "fw/bootloader-esp32-old.bin"; w(FRY, m);
  }, /manifest-fry\.json ESP32: parts are .*a ESP32 build serves exactly/, /manifest-fry\.json ESP32: parts are .*a ESP32 build serves exactly/],
];
