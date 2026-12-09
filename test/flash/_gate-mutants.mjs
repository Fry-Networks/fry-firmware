// The 21 sandbox mutants of review C14 (M1..M21) of the committed flasher tree, as edits of a throwaway copy (_gate-sandbox.mjs).
// After the ESP8266 unhold M2, M10, M11 and M15 are the same defects in the released state: the held bytes under the release name, a per-build
// version on the released build, and the way back's image replaced (the series' versions of those four name the held state).
// Each: [id, what it does, the edit, what tools/check_flasher_assets.py must say, what the flasher-assets job's inline script must say].
import { appendFileSync, copyFileSync, readFileSync, renameSync } from "node:fs";
import { build, clone, standIn } from "./_gate-sandbox.mjs";

const FRY = "manifest-fry.json";
const MAIN = "manifest.json";
const HOLD = "manifest-hold.json";

/** Each mutant: C14's id, what it does, the edit, and what each gate must say (a regex over its stderr). */
export const MUTANTS = [
  ["M1", "manifest-fry.json: wrong sha256 on an ESP32 part", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP32").parts[0].sha256 = "0".repeat(64); w(FRY, m);
  }, /manifest-fry\.json ESP32: fw\/bootloader-esp32\.bin sha256 is [0-9a-f]{64}, the web manifest claims 0{64}/, /manifest-fry\.json ESP32: fw\/bootloader-esp32\.bin sha256 differs from the manifest/],
  ["M2", "the held 0.3.3 bytes under the release name fw/firmware-esp8266.bin (both main manifests re-shaed, so only the content check notices)", ({ j, w, flash, read, write, sha }) => {
    write("fw/firmware-esp8266.bin", readFileSync(flash("fw/hold/firmware-esp8266.bin")));
    for (const f of [MAIN, FRY]) { const m = j(f); build(m, "ESP8266").parts[0].sha256 = sha("fw/firmware-esp8266.bin"); w(f, m); }
  }, /manifest-fry\.json ESP8266: fw\/firmware-esp8266\.bin carries the bytes of the held file fw\/hold\/firmware-esp8266\.bin/, /manifest-fry\.json ESP8266: fw\/firmware-esp8266\.bin carries the bytes of the held file fw\/hold\/firmware-esp8266\.bin/],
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
  ["M10", "manifest.json: the released ESP8266 build says version 0.3.3 of its own (the dialog would ask about 0.3.3)", ({ j, w }) => {
    const m = j(MAIN); build(m, "ESP8266").version = "0.3.3"; w(MAIN, m);
  }, /ESP8266: a released build says version '0\.3\.3', the manifest says '0\.4\.35'/, /manifest\.json ESP8266: a released build carries no other version/],
  ["M11", "manifest-fry.json: the released ESP8266 build says version 0.3.3 of its own", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP8266").version = "0.3.3"; w(FRY, m);
  }, /manifest-fry\.json ESP8266: a released build says version '0\.3\.3', the manifest says '0\.4\.35'/, /manifest-fry\.json ESP8266: a released build carries no other version/],
  ["M12", "manifest-fry.json: the version drifts to 0.4.34", ({ j, w }) => {
    const m = j(FRY); m.version = "0.4.34"; w(FRY, m);
  }, /web manifest manifest-fry\.json says version='0\.4\.34' but the release is '0\.4\.35'/, /manifest-fry\.json: version '0\.4\.34'/],
  ["M13", "manifest-fry.json: the name drifts (a trailing space)", ({ j, w }) => {
    const m = j(FRY); m.name = "Fry Firmware "; w(FRY, m);
  }, /web manifest manifest-fry\.json name='Fry Firmware ' but the firmware reports 'Fry Firmware' over Improv/, /manifest-fry\.json: name 'Fry Firmware ' is not the Improv name 'Fry Firmware'/],
  ["M14", "manifest-hold.json: the top-level version drifts to 0.3.4", ({ j, w }) => {
    const m = j(HOLD); m.version = "0.3.4"; w(HOLD, m);
  }, /web manifest manifest-hold\.json says version='0\.3\.4' but the held release is '0\.3\.3'/, /manifest-hold\.json: version '0\.3\.4'/],
  ["M15", "the way back's image bytes are replaced and manifest-hold.json re-shaed (a different image under fw/hold/)", ({ j, w, flash, sha }) => {
    appendFileSync(flash("fw/hold/firmware-esp8266.bin"), Buffer.from([0xff]));
    const m = j(HOLD); build(m, "ESP8266").parts[0].sha256 = sha("fw/hold/firmware-esp8266.bin"); w(HOLD, m);
  }, /ESP8266: a build served from fw\/hold\/ must be the pinned held image/, /manifest-hold\.json ESP8266 is not the pinned way back/],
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
  }, /manifest-fry\.json ESP32: build says version '0\.3\.3', the manifest says '0\.4\.35'/, /manifest-fry\.json ESP32: build version '0\.3\.3'/],
  ["X11", "manifest-fry.json: the ESP32-C3 build is gone (a chip silently loses its button)", ({ j, w }) => {
    const m = j(FRY); m.builds = m.builds.filter((b) => b.chipFamily !== "ESP32-C3"); w(FRY, m);
  }, /web manifest manifest-fry\.json serves chip families .* it must serve exactly/, /manifest-fry\.json serves chip families .* not exactly/],
  ["X12", "manifest-fry.json: the ESP32 build differs from manifest.json's (an old bootloader part, sha256 and file consistent)", ({ j, w, flash, sha }) => {
    copyFileSync(flash("fw/bootloader-esp32.bin"), flash("fw/bootloader-esp32-old.bin"));
    const m = j(FRY); const p = build(m, "ESP32").parts[0]; p.path = "fw/bootloader-esp32-old.bin"; w(FRY, m);
  }, /manifest-fry\.json ESP32: parts are .*a ESP32 build serves exactly/, /manifest-fry\.json ESP32: parts are .*a ESP32 build serves exactly/],
  // one check each, so that neutralising any single check of either gate is noticed (run-mutants-gates-r7.mjs does exactly that)
  ["X13", "fw/bootloader-esp32c3.bin does not start with 0xe9 (chip id bytes intact, sha256 re-written everywhere)", (s) => {
    const b = s.read("fw/bootloader-esp32c3.bin"); b[0] = 0x00; s.write("fw/bootloader-esp32c3.bin", b); resha(s, "fw/bootloader-esp32c3.bin");
  }, /ESP32-C3: fw\/bootloader-esp32c3\.bin is not an ESP image \(it does not start with 0xe9\)/, /manifest\.json ESP32-C3: the bootloader is not an ESP image for chip id 5/],
  ["X14", "boards/fry-rp2040.uf2: block 0 targets 0x20000000 (RAM, outside the flash window; sha256 re-written)", (s) => {
    const b = s.read("boards/fry-rp2040.uf2"); b.writeUInt32LE(0x20000000, 12); s.write("boards/fry-rp2040.uf2", b); resha(s, "boards/fry-rp2040.uf2");
  }, /manifest-fry\.json RP2040: boards\/fry-rp2040\.uf2 block 0 targets 0x20000000\.\.0x[0-9a-f]+ outside the chip's flash window/, /manifest-fry\.json RP2040: boards\/fry-rp2040\.uf2 is not a UF2 with family id 0xe48bff56/],
  ["X15", "boards/fry-rp2040.uf2: block 3 has no UF2 magic (sha256 re-written)", (s) => {
    const b = s.read("boards/fry-rp2040.uf2"); b.writeUInt32LE(0, 3 * 512); s.write("boards/fry-rp2040.uf2", b); resha(s, "boards/fry-rp2040.uf2");
  }, /manifest-fry\.json RP2040: boards\/fry-rp2040\.uf2 block 3 has bad UF2 magic/, /manifest-fry\.json RP2040: boards\/fry-rp2040\.uf2 is not a UF2 with family id 0xe48bff56/],
  ["X16", "boards/fry-rp2040.uf2: block 1 is numbered 7 (sha256 re-written)", (s) => {
    const b = s.read("boards/fry-rp2040.uf2"); b.writeUInt32LE(7, 512 + 20); s.write("boards/fry-rp2040.uf2", b); resha(s, "boards/fry-rp2040.uf2");
  }, /manifest-fry\.json RP2040: boards\/fry-rp2040\.uf2 block 1 is numbered 7 of \d+, not 1 of \d+/, /manifest-fry\.json RP2040: boards\/fry-rp2040\.uf2 is not a UF2 with family id 0xe48bff56/],
  ["X17", "boards/fry-bk7231n-app.0x011000.rbl: the header says 'xpp' instead of 'app' (sha256 re-written)", (s) => {
    const f = "boards/fry-bk7231n-app.0x011000.rbl"; const b = s.read(f); const at = b.indexOf("app\0", b.length - 160, "latin1"); b[at] = 0x78; s.write(f, b); resha(s, f);
  }, /manifest-fry\.json BK7231N: boards\/fry-bk7231n-app\.0x011000\.rbl RBL header does not name the app of a bk7231n build/, /manifest-fry\.json BK7231N: no RBL app header for a bk7231n build/],
  ["X18", "boards/fry-bk7231n-app.0x011000.rbl: the header also names bl602 (sha256 re-written)", (s) => {
    const f = "boards/fry-bk7231n-app.0x011000.rbl"; const b = s.read(f); const at = b.indexOf("bk7231n\0", b.length - 160, "latin1"); b.write("bl602", at + 9, "latin1"); s.write(f, b); resha(s, f);
  }, /manifest-fry\.json BK7231N: boards\/fry-bk7231n-app\.0x011000\.rbl RBL header names a different Beken or other chip/, /manifest-fry\.json BK7231N: no RBL app header for a bk7231n build/],
  ["X19", "manifest-fry.json: an ESP32 part without a sha256", ({ j, w }) => {
    const m = j(FRY); delete build(m, "ESP32").parts[0].sha256; w(FRY, m);
  }, /manifest-fry\.json ESP32: fw\/bootloader-esp32\.bin has no sha256 in the web manifest/, /manifest-fry\.json ESP32: fw\/bootloader-esp32\.bin sha256 differs from the manifest/],
  ["X20", "fw/bootloader-esp32.bin grows by 28 KB: it runs into the partition table at 0x8000 (sha256 re-written)", (s) => {
    appendFileSync(s.flash("fw/bootloader-esp32.bin"), Buffer.alloc(0x7000)); resha(s, "fw/bootloader-esp32.bin");
  }, /ESP32: the bootloader \(0x1000\.\.0x[0-9a-f]+\) runs into the partition table at 0x8000/, /manifest\.json ESP32: the bootloader or the partition table is too big for its slot/],
  ["X21", "the same bootloader: its span and the partition table's overlap", (s) => {
    appendFileSync(s.flash("fw/bootloader-esp32.bin"), Buffer.alloc(0x7000)); resha(s, "fw/bootloader-esp32.bin");
  }, /ESP32: parts bootloader-esp32\.bin \(0x1000\.\.0x[0-9a-f]+\) and partitions-esp32\.bin \(0x8000\.\.0x[0-9a-f]+\) overlap/, /manifest\.json ESP32: parts bootloader and partitions overlap/],
  ["X22", "fw/partitions-esp32.bin is padded past 0x1000 bytes (sha256 re-written)", (s) => {
    appendFileSync(s.flash("fw/partitions-esp32.bin"), Buffer.alloc(1025, 0xff)); resha(s, "fw/partitions-esp32.bin");
  }, /ESP32: the partition table part is 4097 bytes, more than the 0x1000 it may take/, /manifest\.json ESP32: the bootloader or the partition table is too big for its slot/],
  ["X23", "fw/boot_app0-esp32.bin is one byte over the otadata partition (sha256 re-written)", (s) => {
    appendFileSync(s.flash("fw/boot_app0-esp32.bin"), Buffer.alloc(1)); resha(s, "fw/boot_app0-esp32.bin");
  }, /ESP32: boot_app0 is 8193 bytes, otadata holds 8192/, /manifest\.json ESP32: boot_app0 or the app does not fit its partition/],
  ["X24", "fw/firmware-esp32.bin is 320 KB bigger: it no longer fits partition app0 (sha256 re-written)", (s) => {
    appendFileSync(s.flash("fw/firmware-esp32.bin"), Buffer.alloc(0x50000)); resha(s, "fw/firmware-esp32.bin");
  }, /ESP32: the app is \d+ bytes, partition 'app0' holds 1966080/, /manifest\.json ESP32: boot_app0 or the app does not fit its partition/],
  ["X25", "fw/firmware-esp32.bin is 3 MB bigger: it ends beyond the 4 MB flash (sha256 re-written)", (s) => {
    appendFileSync(s.flash("fw/firmware-esp32.bin"), Buffer.alloc(0x300000)); resha(s, "fw/firmware-esp32.bin");
  }, /ESP32: part firmware-esp32\.bin \(0x10000\.\.0x[0-9a-f]+\) ends beyond the 4 MB flash/, /manifest\.json ESP32: firmware \(0x10000\.\.0x[0-9a-f]+\) lies in the NVS window 0x9000\.\.0xe000 or beyond the 4 MB flash/],
  ["X26", "fw/firmware-esp32.bin is 2.25 MB bigger: it runs over the spiffs data partition (sha256 re-written)", (s) => {
    appendFileSync(s.flash("fw/firmware-esp32.bin"), Buffer.alloc(0x240000)); resha(s, "fw/firmware-esp32.bin");
  }, /ESP32: part firmware-esp32\.bin \(0x10000\.\.0x[0-9a-f]+\) overlaps data partition 'spiffs'/, /manifest\.json ESP32: firmware \(0x10000\.\.0x[0-9a-f]+\) overlaps data partition spiffs/],
  ["X27", "manifest-hold.json: the ESP8266 image is flashed at offset 4096", ({ j, w }) => {
    const m = j(HOLD); build(m, "ESP8266").parts[0].offset = 4096; w(HOLD, m);
  }, /ESP8266: the ESP8266 image is flashed at offset 0, the manifest says 4096/, /manifest-hold\.json ESP8266 is not the pinned held build|manifest-hold\.json ESP8266 is not the pinned way back/],
  ["X28", "the held image fw/hold/firmware-esp8266.bin does not start with 0xe9 (hash re-written everywhere)", (s) => {
    const b = s.read("fw/hold/firmware-esp8266.bin"); b[0] = 0x00; s.write("fw/hold/firmware-esp8266.bin", b);
    for (const f of [MAIN, FRY, HOLD]) { const m = s.j(f); const e = build(m, "ESP8266"); if (e.parts[0].path === "fw/hold/firmware-esp8266.bin") e.parts[0].sha256 = s.sha("fw/hold/firmware-esp8266.bin"); s.w(f, m); }
  }, /ESP8266: fw\/hold\/firmware-esp8266\.bin is not an ESP image \(it does not start with 0xe9\)/, /ESP8266: the held image is not an ESP image/],
  ["X29", "manifest-hold.json loses allow_downgrade (the way back would say Update)", ({ j, w }) => {
    const m = j(HOLD); delete m.allow_downgrade; w(HOLD, m);
  }, /manifest-hold\.json must say allow_downgrade: true/, /manifest-hold\.json lost allow_downgrade/],
  ["X30", "manifest.json carries screen_presets (only manifest-fry.json has the screen chooser)", ({ j, w }) => {
    const m = j(MAIN); m.screen_presets = { ESP32: ["none"] }; w(MAIN, m);
  }, /manifest\.json must not carry screen_presets/, /manifest\.json: screen_presets are not the firmware's/],
  ["X31", "manifest-hold.json lists an ESP32 build next to the ESP8266 one", ({ j, w }) => {
    const m = j(HOLD); m.builds.push({ ...clone(build(j(MAIN), "ESP32")) }); w(HOLD, m);
  }, /manifest-hold\.json: the ESP8266 build must be the pinned held 0\.3\.3 image/, /manifest-hold\.json serves chip families \['ESP8266', 'ESP32'\]/],
  ["X32", "fw/bootloader-esp32c3.bin is missing although both main manifests name it", ({ flash }) => {
    renameSync(flash("fw/bootloader-esp32c3.bin"), flash("fw/bootloader-esp32c3.bin.moved"));
  }, /ESP32-C3: fw\/bootloader-esp32c3\.bin is named by the web manifest but not present/, /manifest\.json ESP32-C3: 'fw\/bootloader-esp32c3\.bin' is named by the manifest but not present/],
  ["X33", "manifest-fry.json: the BK7231N image is flashed at 0x12000, not 0x11000", ({ j, w }) => {
    const m = j(FRY); build(m, "BK7231N").parts[0].offset = 0x12000; w(FRY, m);
  }, /manifest-fry\.json BK7231N: a BK7231N build serves exactly boards\/fry-bk7231n-app\.0x011000\.rbl at offset 0x11000/, /manifest-fry\.json BK7231N: a BK7231N build serves exactly boards\/fry-bk7231n-app\.0x011000\.rbl at offset 0x11000/],
  // the released ESP8266 (after the unhold): the image, its hash and its build in the two main manifests
  ["X34", "fw/firmware-esp8266.bin is an image of another version (0.4.34; both main manifests re-shaed)", (s) => {
    s.write("fw/firmware-esp8266.bin", standIn("0.4.34"));
    for (const f of [MAIN, FRY]) { const m = s.j(f); build(m, "ESP8266").parts[0].sha256 = s.sha("fw/firmware-esp8266.bin"); s.w(f, m); }
  }, /\[marker\] ESP8266: the version string comes from src\/esp8266\/wifi_provisioning\.cpp:121 and is "fw":"0\.4\.35","chip":"ESP8266"/, /\[marker\] manifest\.json ESP8266: the version string comes from src\/esp8266\/wifi_provisioning\.cpp:121 and is "fw":"0\.4\.35","chip":"ESP8266"/],
  ["X35", "manifest-fry.json: the ESP8266 build is back at the held parts while manifest.json serves the release image", ({ j, w }) => {
    const m = j(FRY); build(m, "ESP8266").parts = clone(j(HOLD).builds[0].parts); w(FRY, m);
  }, /ESP8266: manifest\.json and manifest-fry\.json serve different builds/, /manifest-fry\.json ESP8266: ESP8266 is not served at fw\/firmware-esp8266\.bin \(still the held parts\?\)/],
  ["X36", "fw/firmware-esp8266.bin is not an ESP image (JSON text, both main manifests re-shaed)", (s) => {
    s.write("fw/firmware-esp8266.bin", Buffer.from('{"fw":"0.4.35","chip":"ESP8266"}'));
    for (const f of [MAIN, FRY]) { const m = s.j(f); build(m, "ESP8266").parts[0].sha256 = s.sha("fw/firmware-esp8266.bin"); s.w(f, m); }
  }, /\[image\] ESP8266: fw\/firmware-esp8266\.bin is 32 bytes, too short/, /\[image\] manifest\.json ESP8266: fw\/firmware-esp8266\.bin is 32 bytes, too short/],
  ["X37", "manifest.json: a stale ESP8266 sha256 (tools/refresh_esp8266_manifest_sha.py was not run)", ({ j, w }) => {
    const m = j(MAIN); build(m, "ESP8266").parts[0].sha256 = "0".repeat(64); w(MAIN, m);
  }, /ESP8266: fw\/firmware-esp8266\.bin sha256 is [0-9a-f]{64}, the web manifest claims 0{64}/, /manifest\.json ESP8266: the ESP8266 sha256 is not the hash of fw\/firmware-esp8266\.bin/],
  ["X38", "manifest.json: the ESP8266 build is gone (esp8266 left out of --envs)", ({ j, w }) => {
    const m = j(MAIN); m.builds = m.builds.filter((b) => b.chipFamily !== "ESP8266"); w(MAIN, m);
  }, /web manifest manifest\.json serves chip families .* it must serve exactly/, /manifest\.json serves chip families .* not exactly/],
  ["X39", "manifest-hold.json: the way back's ESP8266 build loses its own version (the dialog would compare the board with the main version)", ({ j, w }) => {
    const m = j(HOLD); delete build(m, "ESP8266").version; w(HOLD, m);
  }, /manifest-hold\.json ESP8266: the held build must say "version": '0\.3\.3'/, /manifest-hold\.json ESP8266 is not the pinned way back/],
  ["X40", "manifest.json: the released ESP8266 image is flashed at offset 4096 (the whole-flash image must start at 0)", ({ j, w }) => {
    const m = j(MAIN); build(m, "ESP8266").parts[0].offset = 4096; w(MAIN, m);
  }, /ESP8266: the ESP8266 image is flashed at offset 0, the manifest says 4096/, /manifest\.json ESP8266: the ESP8266 image is flashed at offset 0/],
];
