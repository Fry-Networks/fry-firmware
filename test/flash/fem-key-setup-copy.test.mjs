// node --test test/flash/fem-key-setup-copy.test.mjs
//
// Regression test for T2-NEW-1: docs/flash/index.html and docs/setup/esp32/index.html must not
// falsely claim that a fresh/keyless 0.4.x ESP32 board can be provisioned from desktop Chrome
// without Android via Connect to Wi-Fi -> Visit Device. Instead, both pages must accurately
// document Android Fry App v0.4.11+ (single Provision screen, uninstalling <0.4.0 first) for
// fresh/erased 0.4.x boards, and leaving Erase device unchecked / using Chrome Connect to Wi-Fi
// for already-keyed boards.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "../..");
const flashPath = process.env.FLASH_HTML || path.join(root, "docs/flash/index.html");
const setupPath = process.env.SETUP_ESP32_HTML || path.join(root, "docs/setup/esp32/index.html");

const flashRaw = readFileSync(flashPath, "utf8");
const setupRaw = readFileSync(setupPath, "utf8");

const strip = (html) =>
  html
    .replace(/<!--[\s\S]*?-->/g, " ")
    .replace(/<style[\s\S]*?<\/style>/gi, " ")
    .replace(/<script[\s\S]*?<\/script>/gi, " ")
    .replace(/<\/?(?:strong|em|code|a|span)\b[^>]*>/gi, "")
    .replace(/<[^>]+>/g, " ")
    .replace(/&nbsp;/g, " ")
    .replace(/&mdash;/g, "—")
    .replace(/&rsquo;/g, "'")
    .replace(/&ldquo;|&rdquo;/g, '"')
    .replace(/&amp;/g, "&")
    .replace(/&lt;/g, "<")
    .replace(/&gt;/g, ">")
    .replace(/\s+/g, " ")
    .trim();

const flashText = strip(flashRaw);
const setupText = strip(setupRaw);
const ANDROID_RELEASE_URL = "https://github.com/Fry-Networks/fry-app-android/releases/latest";

test("docs/flash/index.html removes the stale keyless Chrome Wi-Fi claim", () => {
  assert.ok(
    !/No Android\?\s*After flashing choose Connect to Wi-Fi,\s*then Visit Device to register your miner key/i.test(flashText),
    "stale 'No Android? After flashing choose Connect to Wi-Fi, then Visit Device...' claim is still present",
  );
  assert.ok(
    !/Give it Wi-Fi\.\s*Either straight from this page with Connect to Wi-Fi,\s*or with the Android app/i.test(flashText),
    "stale '#nextSteps' step 1 claiming keyless Connect to Wi-Fi from Chrome is still present",
  );
});

test("docs/flash/index.html accurately documents 0.4.x FEM- key requirements, Android Fry App v0.4.11+, and Erase device unchecked", () => {
  assert.match(flashText, /0\.4\.x.*ESP32,\s*ESP32-S3,\s*and ESP32-C3.*FEM-.*before joining Wi-Fi/i, "must state 0.4.x ESP32, ESP32-S3, and ESP32-C3 boards require FEM- key before joining Wi-Fi");
  assert.ok(flashRaw.includes(ANDROID_RELEASE_URL), `must link ${ANDROID_RELEASE_URL}`);
  assert.match(flashText, /Android Fry App v0\.4\.11\+/i, "must name Android Fry App v0.4.11+");
  assert.match(flashText, /uninstall any (?:app )?(?:older than |<)0\.4\.0/i, "must instruct uninstalling any <0.4.0 app first");
  assert.match(flashText, /Wi-Fi.*Algorand wallet.*FEM-.*Provision/i, "must describe entering Wi-Fi, Algorand wallet, and FEM- key on the single Provision screen");
  assert.match(flashText, /Leave Erase device unchecked/i, "must instruct leaving Erase device unchecked when upgrading an already-keyed board");
  assert.match(flashText, /Connect to Wi-Fi works on boards that already have a FEM- key saved/i, "must scope desktop Chrome Connect to Wi-Fi to already-keyed boards");
});

test("docs/setup/esp32/index.html removes the stale keyless browser and self-generated/no-Generate-Free-FEM-Key claims", () => {
  assert.ok(!/From the browser,\s*with no phone/i.test(setupText), "stale 'From the browser, with no phone' heading is still present");
  assert.ok(!/Chrome\/Edge desktop browser alone is enough/i.test(setupText), "stale 'Chrome/Edge desktop browser alone is enough' note is still present");
  assert.ok(!/no phone required/i.test(setupText), "stale 'no phone required' lede is still present");
  assert.ok(
    !/Straight after flashing,\s*choose Connect to Wi-Fi in the same dialog/i.test(setupText),
    "stale keyless 'Straight after flashing, choose Connect to Wi-Fi' paragraph is still present",
  );
  assert.ok(
    !/It is generated once,\s*on the board itself/i.test(setupText),
    "stale unqualified 'It is generated once, on the board itself' claim in #key is still present",
  );
  assert.ok(
    !/Do not press "Generate Free FEM Key"/i.test(setupText),
    "stale 'Do not press \"Generate Free FEM Key\"' warning in #register is still present",
  );
  assert.ok(
    !/must NOT use the dashboard(?:'|&#x27;)s (?:'|&#x27;)Generate Free FEM Key(?:'|&#x27;) button/i.test(setupText),
    "stale 'must NOT use the dashboard's Generate Free FEM Key button' contradiction in #register is still present",
  );
});

test("docs/setup/esp32/index.html accurately documents 0.4.x FEM- key requirements, Generate Free FEM Key, Android Fry App v0.4.11+, and Erase device unchecked", () => {
  assert.match(setupText, /0\.4\.x.*ESP32,\s*ESP32-S3,\s*and ESP32-C3.*FEM-.*before joining Wi-Fi/i, "must state 0.4.x ESP32, ESP32-S3, and ESP32-C3 boards require FEM- key before joining Wi-Fi");
  assert.ok(setupRaw.includes(ANDROID_RELEASE_URL), `must link ${ANDROID_RELEASE_URL}`);
  assert.match(setupText, /Android Fry App v0\.4\.11\+/i, "must name Android Fry App v0.4.11+");
  assert.match(setupText, /uninstall any (?:app )?(?:older than |<)0\.4\.0/i, "must instruct uninstalling any <0.4.0 app first");
  assert.match(setupText, /Wi-Fi.*Algorand wallet.*FEM-.*Provision/i, "must describe entering Wi-Fi, Algorand wallet, and FEM- key on the single Provision screen");
  assert.match(setupText, /Leave Erase device unchecked/i, "must instruct leaving Erase device unchecked when upgrading an already-keyed board");
  assert.match(setupText, /Connect to Wi-Fi works on boards that already have a FEM- key saved/i, "must scope desktop Chrome Connect to Wi-Fi to already-keyed boards");
  assert.match(setupText, /do not generate a miner key on the board itself/i, "must clarify fresh/erased 0.4.x boards do not self-generate a key");
  assert.match(setupText, /dashboard\.frynetworks\.com.*Devices.*Generate Free FEM Key/i, "must document Generate Free FEM Key under Devices on dashboard.frynetworks.com");
  assert.match(setupText, /unused FEM- key/i, "must note using an existing unused FEM- key as an option");
  assert.match(setupText, /legacy 0\.3\.x.*ESP8266.*already-keyed/i, "must distinguish legacy 0.3.x / ESP8266 / already-keyed boards");
  // Preserve existing anchors, single IOT- mention invariant, and external-link rel hardening
  for (const id of ["legacy-key", "provision", "key", "register"]) {
    assert.ok(setupRaw.includes(`id="${id}"`), `#${id} anchor must be preserved`);
  }
  assert.equal((setupRaw.match(/IOT-/g) || []).length, 1, "legacy IOT- prefix must still appear exactly once");
  for (const m of setupRaw.matchAll(/<a\b[^>]*href="https:\/\/[^"]*"[^>]*>/gi)) {
    assert.match(m[0], /\brel="[^"]*\bnoopener\b[^"]*\bnoreferrer\b[^"]*"/i, `external link missing rel="noopener noreferrer": ${m[0]}`);
  }
});
