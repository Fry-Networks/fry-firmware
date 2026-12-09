// The mutants of review C16-03 against the ESP8266 release image the unhold branch serves: B02, B12, B13, B14, B15 and F06, F07, F08 of the
// review (each passed BOTH gates and the node suite: any 0xE9 file carrying "fw":"<version>","chip":"ESP8266" was accepted), and one row per
// check the gates make of that image now (the eboot and app checksums, the size word and the CRC elf2bin.py writes, the end of the file, the
// irom0 text, the markers, the ceiling) and per pin. The rows of the series' table (_gate-mutants-c16.mjs) cover everything else.
//
// A row edits the served image and re-writes the sha256 in both main manifests (as a careless or hostile move commit would), nothing else. The
// driver (flasher-gates-all-manifests.test.mjs) runs every row of UNHOLD_MUTANTS twice: with the gates' RELEASE_ESP8266 pin left as the move
// commit set it (as C16 ran them: the pin may add a line, the stated reason must still be there) and with the pin moved to the mutated file
// (an operator who pinned the wrong file: then only the content rules can notice). A row of UNHOLD_PINS handles the pin itself.
import { build, crc32mpeg2, esp8266Image, sealEsp8266Image, standIn, ESP8266_SLOTS } from "./_gate-sandbox.mjs";

const MAIN = "manifest.json";
const FRY = "manifest-fry.json";
const REL = "fw/firmware-esp8266.bin";

/** Serve `buf` as the ESP8266 release image: the file, and its sha256 in both main manifests (what tools/refresh_esp8266_manifest_sha.py does, minus the pin). */
export const serve = (s, buf) => {
  s.write(REL, buf);
  for (const f of [MAIN, FRY]) { const m = s.j(f); build(m, "ESP8266").parts[0].sha256 = s.sha(REL); s.w(f, m); }
};

/** `buf` with the size word and the CRC elf2bin.py writes recomputed (the app checksum byte is left alone). */
const fixCrc = (buf) => {
  const out = Buffer.from(buf);
  out.fill(0, ESP8266_SLOTS, ESP8266_SLOTS + 8);
  out.writeUInt32LE(crc32mpeg2(out), ESP8266_SLOTS + 4);
  out.writeUInt32LE(out.length, ESP8266_SLOTS);
  return out;
};
const tag = (v, chip = "ESP8266") => `{"fw":"${v}","chip":"${chip}"}`;
const held = (s) => s.read("fw/hold/firmware-esp8266.bin");

// one line per check; the third and fourth fields are what the checker and the inline script must say
const IMG = (why) => [new RegExp(`\\[image\\] (?:manifest-fry\\.json )?ESP8266: fw/firmware-esp8266\\.bin ${why}`), new RegExp(`\\[image\\] manifest(?:-fry)?\\.json ESP8266: fw/firmware-esp8266\\.bin ${why}`)];
const MARK = (why) => [new RegExp(`\\[marker\\] (?:manifest-fry\\.json )?ESP8266: ${why}`), new RegExp(`\\[marker\\] manifest(?:-fry)?\\.json ESP8266 fw/firmware-esp8266\\.bin: ${why}`)];

export const UNHOLD_MUTANTS = [
  // ---- the review's rows --------------------------------------------------------------------------------------------------------
  ["B02", "the lab image (serial provisioning, no Improv, 'Fry Firmware' absent) that carries the exact version string natively",
    (s) => serve(s, esp8266Image(`set_wg serial provisioning ${tag(s.version)}`)), ...MARK("(?:fw/firmware-esp8266\\.bin )?(?:contains b?'set_wg'|does not contain b?'IMPROV')")],
  ["B12", "a 3.2 MB file that is a well-formed image (it would overwrite the LittleFS with the miner key)",
    (s) => serve(s, esp8266Image(`Fry Firmware IMPROV ${tag(s.version)}${" ".repeat(3_200_000)}`)), ...IMG("is \\d+ bytes, the sketch area ends at 1044480")],
  ["B13", "an ESP32 app with the version string appended",
    (s) => serve(s, Buffer.concat([s.read("fw/firmware-esp32.bin"), Buffer.from(tag(s.version))])), ...IMG("is \\d+ bytes, the sketch area ends at 1044480")],
  ["B13b", "an ESP32-C3 app cut to the ceiling with the version string at its end (no eboot, no ESP8266 segment layout)",
    (s) => serve(s, Buffer.concat([s.read("fw/firmware-esp32c3.bin").subarray(0, 0xff000 - 64), Buffer.from(tag(s.version))])), ...IMG("(?:eboot image|app image)")],
  ["B14", "0xE9 and the exact version string only (40 bytes)",
    (s) => serve(s, Buffer.concat([Buffer.from([0xe9]), Buffer.from(tag(s.version))])), ...IMG("is \\d+ bytes, too short")],
  ["B15", "the held 0.3.3 image with the version string spliced to the served one (one byte dropped after it to keep the length)",
    (s) => {
      const h = held(s);
      const from = Buffer.from('"fw":"0.3.3","chip":"ESP8266"');
      const at = h.indexOf(from);
      serve(s, Buffer.concat([h.subarray(0, at), Buffer.from(`"fw":"${s.version}","chip":"ESP8266"`), h.subarray(at + from.length + 1)]));
    }, ...IMG("app image")],
  ["F06", "the next release's image (it says 0.4.36) under a 0.4.35 flasher",
    (s) => serve(s, standIn("0.4.36")), ...MARK("(?:fw/firmware-esp8266\\.bin )?carries b?'\"fw\":\"0\\.4\\.35\",\"chip\":\"ESP8266\"' 0 times")],
  ["F07", "the held 0.3.3 image under the release name",
    (s) => serve(s, held(s)), /carries the bytes of the held file fw\/hold\/firmware-esp8266\.bin/, /carries the bytes of the held file fw\/hold\/firmware-esp8266\.bin/],
  ["F08", "the version string is right and the chip inside it is not (\"chip\":\"ESP32\")",
    (s) => serve(s, esp8266Image(`Fry Firmware IMPROV ${tag(s.version, "ESP32")}`)), ...MARK("(?:fw/firmware-esp8266\\.bin )?carries b?'\"fw\":\"0\\.4\\.35\",\"chip\":\"ESP8266\"' 0 times")],
  // ---- one row per check of the image -------------------------------------------------------------------------------------------
  ["U01", "the eboot image's checksum byte is wrong (everything else re-sealed)",
    (s) => { const b = standIn(s.version); b[0xdaf] ^= 1; serve(s, sealEsp8266Image(b)); }, ...IMG("eboot image")],
  ["U02", "the app image's checksum byte is wrong (CRC re-computed)",
    (s) => { const b = standIn(s.version); b[b.length - 1] ^= 1; serve(s, fixCrc(b)); }, ...IMG("app image.*checksum byte")],
  ["U03", "one byte of the app's text is flipped and the checksum and CRC are not re-computed (an edited image)",
    (s) => { const b = standIn(s.version); b[0x1020] ^= 0x20; serve(s, b); }, ...IMG("app image")],
  ["U04", "the CRC word is wrong (checksum and size right)",
    (s) => { const b = standIn(s.version); b[ESP8266_SLOTS + 4] ^= 1; serve(s, b); }, ...IMG("app image: the (?:CRC word is|size word or the CRC word is wrong)")],
  ["U05", "the size word is wrong (checksum and CRC right)",
    (s) => { const b = standIn(s.version); b.writeUInt32LE(b.length + 16, ESP8266_SLOTS); serve(s, b); }, ...IMG("app image: the (?:size word is|size word or the CRC word is wrong)")],
  ["U06", "16 bytes after the app image (its checksum is not the last byte of the file)",
    (s) => serve(s, fixCrc(Buffer.concat([standIn(s.version), Buffer.alloc(16, 0xff)]))), ...IMG("app image (?:ends at|has a wrong checksum byte, or does not end exactly)")],
  ["U07", "the app image is cut short (a segment runs past the end of the file)",
    (s) => serve(s, standIn(s.version).subarray(0, -20)), ...IMG("app image .*runs past the end of the")],
  ["U08", "the app's first segment is not the irom0 text at 0x40201010",
    (s) => { const b = standIn(s.version); b.writeUInt32LE(0x40200000, 0x1008); serve(s, sealEsp8266Image(b)); }, ...IMG("(?:app image: )?(?:its|the) first segment is not the irom0 text at 0x40201010")],
  ["U09", "no eboot image at 0 (the file starts with the app)",
    (s) => serve(s, standIn(s.version).subarray(0x1000)), ...IMG("is \\d+ bytes, too short|eboot image")],
  ["U10", "'IMPROV' is not in the image",
    (s) => serve(s, esp8266Image(`Fry Firmware ${tag(s.version)}`)), ...MARK("(?:fw/firmware-esp8266\\.bin )?does not contain b?'IMPROV'")],
  ["U11", "'Fry Firmware' is not in the image",
    (s) => serve(s, esp8266Image(`IMPROV ${tag(s.version)}`)), ...MARK("(?:fw/firmware-esp8266\\.bin )?does not contain b?'Fry Firmware'")],
  ["U12", "the lab build's provisioning command set_wg is in an otherwise right image",
    (s) => serve(s, standIn(s.version, " set_wg ")), ...MARK("(?:fw/firmware-esp8266\\.bin )?contains b?'set_wg'")],
  ["U13", "the version string is in the image twice",
    (s) => serve(s, standIn(s.version, ` ${tag(s.version)}`)), ...MARK("(?:fw/firmware-esp8266\\.bin )?carries b?'\"fw\":\"0\\.4\\.35\",\"chip\":\"ESP8266\"' 2 times")],
  ["U14", "an image of the previous release (0.4.34), well formed",
    (s) => serve(s, standIn("0.4.34")), ...MARK("(?:fw/firmware-esp8266\\.bin )?carries b?'\"fw\":\"0\\.4\\.35\",\"chip\":\"ESP8266\"' 0 times")],
  ["U15", "one byte over the ceiling: the sketch area ends at 0xFF000 (1044480 bytes)",
    (s) => { const base = standIn(s.version).length; serve(s, esp8266Image(`Fry Firmware IMPROV ${tag(s.version)}${" ".repeat(0xff000 - base + 16)}`)); }, ...IMG("is \\d+ bytes, the sketch area ends at 1044480")],
  ["C18-G1b", "an esp8266_test image carrying the ota-test channel URL (otherwise valid 0.4.35 image)",
    (s) => serve(s, standIn(s.version, " https://github.com/Fry-Networks/fry-firmware/releases/download/ota-test/manifest.json ")), ...MARK("(?:fw/firmware-esp8266\\.bin )?contains b?'releases/download/ota-test/'")],
];

/** Rows about the pin itself: they run once, with the pin as the row leaves it. [id, what, edit, what the checker says, what the script says] */
export const UNHOLD_PINS = [
  ["P01", "another well-formed 0.4.35 image (different bytes, re-hashed in the manifests), the pin still the release's",
    (s) => serve(s, standIn(s.version, " a different build of the same version")), /\[pin\] (?:manifest-fry\.json )?ESP8266: fw\/firmware-esp8266\.bin is not the pinned release image/, /\[pin\] manifest(?:-fry)?\.json ESP8266: fw\/firmware-esp8266\.bin is not the pinned release image/],
  ["P02", "the pin's size is one off (the sha256 is right)",
    (s) => { const p = s.pinned().checker; s.pin(p.sha256, p.size + 1); }, /\[pin\] (?:manifest-fry\.json )?ESP8266: fw\/firmware-esp8266\.bin is not the pinned release image/, /\[pin\] manifest(?:-fry)?\.json ESP8266: fw\/firmware-esp8266\.bin is not the pinned release image/],
  ["P03", "the pin is not set (the move commit forgot tools/refresh_esp8266_manifest_sha.py)",
    (s) => s.pin("", 0), /\[pin\] (?:manifest-fry\.json )?ESP8266: RELEASE_ESP8266 is not set/, /\[pin\] manifest(?:-fry)?\.json ESP8266: RELEASE_ESP8266 is not set/],
  ["C18-G8", "G-NEW-8: both main manifests reverted back to the held fw/hold/firmware-esp8266.bin (0.3.3)",
    (s) => {
      const holdBuild = s.j("manifest-hold.json").builds[0];
      for (const f of [MAIN, FRY]) {
        const m = s.j(f);
        const i = m.builds.findIndex((b) => b.chipFamily === "ESP8266");
        m.builds[i] = JSON.parse(JSON.stringify(holdBuild));
        s.w(f, m);
      }
    }, /ESP8266: after the ESP8266 unhold, main manifests must serve fw\/firmware-esp8266\.bin/, /manifest\.json ESP8266: ESP8266 is not served at fw\/firmware-esp8266\.bin \(still the held parts\?\)/],
];

/** Controls: the same edits that are harmless pass, so a row above fails for its reason and not because any change of the image does. */
export const UNHOLD_HARMLESS = [
  ["U-ok1", "another well-formed 0.4.35 image of different bytes, pinned (the pin is a value, not a place)",
    (s) => { serve(s, standIn(s.version, " a different build of the same version")); s.repin(); }],
  ["U-ok2", "an image just under the ceiling (0xFF000 bytes), pinned",
    (s) => { const base = standIn(s.version).length; serve(s, esp8266Image(`Fry Firmware IMPROV ${tag(s.version)}${" ".repeat(0xff000 - base - 16)}`)); s.repin(); }],
];
