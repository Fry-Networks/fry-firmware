# Firmware release runbook (fw-v0.4.x, kill switch, A3 revert, flasher move)

Operator procedure for firmware 0.4.0 and later. Everything a field board does with a release
follows from one fact: **every board reads `releases/latest`** — v0.3.x boards with no channel or
strike memory, 0.4.x boards with `channel`, SemVer precedence and strikes (PROTOCOL.md sections 6,
11.5, 11.8). "Latest" is therefore the only lever, and each step below ends by proving where
`releases/latest` points.

Conventions: `REPO=Fry-Networks/fry-firmware`; commands need `gh` (2.20+, `--latest` support) and
`curl`; a repository tag ruleset must restrict `v*` tags (the legacy build.yml path, prove it with a
decoy tag before the first release) — **never tag `v*`**,
firmware releases are `fw-v<X.Y.Z>` only. Work in a scratch directory for downloads.
Only `fw-v*` tags are ever pushed, and a `v*` tag must never be pushed, not even as a test: the legacy `build.yml` route (`tags: ['v*']`, a release job on
`refs/tags/v`) publishes AT ONCE (no draft, straight to `releases/latest`, no bench gate, built with the CI bootstrap token) and no workflow can stop the
push; only the repository tag ruleset (a setting outside this tree) can. `release-fw.yml` is the only workflow a `fw-v*` tag triggers
(`tools/test_release_esp8266_gates.py` pins the tag filters and the release job guard of `build.yml`); `build.yml` itself is unchanged by this release.

```sh
REPO=Fry-Networks/fry-firmware
LATEST_URL=https://github.com/$REPO/releases/latest/download/manifest.json
latest_tag() { gh api "repos/$REPO/releases/latest" --jq .tag_name; }
latest_manifest_sha() { curl -sL "$LATEST_URL" | sha256sum | cut -d' ' -f1; }
# the FIRST redirect (no -L): it must point under releases/download/<tag>/ of the release you expect
latest_manifest_location() { curl -sI "$LATEST_URL" | grep -i '^location:' | head -1; }
```

## 1. Publish fw-v0.4.x (draft → canary → publish with --latest)

1. **Version.** `platformio.ini` `-DFRY_FIRMWARE_VERSION='"X.Y.Z"'` — plain `X.Y.Z`, no prerelease
   tag on anything a 0.3.x board may take (0.3.3's `compareSemver` ignores prerelease tags, so
   `0.4.1-rc.1` would compare *not newer* than `0.4.1`). The release job refuses a tag whose version
   does not match this line. Commit on a branch GitHub Pages does not serve (the flasher moves
   separately, section 5).
2. **Tag → draft.** `git tag fw-vX.Y.Z <commit> && git push origin fw-vX.Y.Z`. `release-fw.yml`
   builds esp32, esp32c3 and esp8266 token-free (`check_no_token`, `check_prod_channel` + its
   `esp32_test` control), runs the native and tool tests, checks the flasher and creates a **DRAFT**
   release with `firmware-esp32.bin`, `firmware-esp32c3.bin`, `firmware-esp8266.bin`, the two
   `-factory.bin` images, `firmware-esp32s3.bin` (+ factory) and `manifest.json` (`builds` = esp32,
   esp32c3, esp8266, esp32s3; `channel: prod`; no rollout key). esp8266 is in the manifest **by the
   committed config**: since 0.4.35 `tools/ota_channels.json` no longer excludes it (0.4.11 to 0.4.34
   the workflow passed `--include-env esp8266`; make_manifest now refuses that flag for an env the
   channel does not exclude, so a stale flag fails the job). esp32s3 is added by a second step with
   the committed literal `--include-env esp32s3`. The 0.3.1/0.3.3 selection code DOES select the
   esp8266 entry (`test_legacy_manifest_select` pins that it takes its own `firmware-esp8266.bin`
   and never another chip's image), so nothing in the repo bounds the 0.3.x ESP8266 fleet. What
   bounds it is an operator-run hardware gate (esp6 gate a, 2026-10-22): the 0.3.3 boards completed
   0 of 6 manifest checks (boot checks skip at blk 32880 < 36864; scheduled checks crash or end
   HTTP -5). A 0.3.x board that ever completes a check would take the update. A draft never resolves
   at `releases/latest`, so nothing ships until step 5. The legacy `build.yml` `v*` route keeps esp8266
   OUT of its (immediately published, token-carrying) manifest with an explicit `--envs` list
   (`tools/test_build_yml_artifacts.py` pins it); never tag `v*` anyway.
   **ESP8266 has one flash slot and no rollback.** Step 3 is the gate for it; the CI size test
   (`tools/test_esp8266_image_size.py`) already refuses an image that cannot fit the OTA staging area.
3. **ESP8266 bench gate on the DRAFT's own bytes (before `--latest`).** What boards will install is the
   draft's `firmware-esp8266.bin` plus its `manifest.json`, so those are the bytes to bench, not a local rebuild.
   ```sh
   mkdir -p draft-assets && cd draft-assets
   gh release download fw-vX.Y.Z --repo $REPO -p firmware-esp8266.bin -p manifest.json   # a draft: needs the repo token
   want=$(python3 -c "import json; print(json.load(open('manifest.json'))['builds']['esp8266']['sha256'])")
   have=$(sha256sum firmware-esp8266.bin | cut -d' ' -f1)
   [ "$want" = "$have" ] && echo "sha256 matches the draft manifest: $have" || { echo "MISMATCH $want $have"; exit 1; }
   size=$(stat -c %s firmware-esp8266.bin)
   [ "$size" -le $((1044464 - 65536)) ] && echo "size $size <= 978928" || { echo "TOO BIG: $size > 978928"; exit 1; }
   ```
   The size bound is the irom0 limit (1,044,464) minus the 64 KiB margin of `tools/test_esp8266_image_size.py`.
   Then, on the bench, with the LAN OTA tools `tools/bench/serve_manifest.py` and `tools/bench/headless_gate.py` (full procedure:
   `docs/BENCH-OTA.md`; both have offline selftests that run in CI). The bench board is an **`esp8266_lab` build** running the previous
   release `<from>`: only lab builds understand the `set_ota_url` serial command, so a prod board cannot be pointed at the LAN
   server and cannot be used for this gate.
   1. Serve exactly the downloaded file:
      `python3 tools/bench/serve_manifest.py --bind <LAN-IP> --allow-client <board-IP> --version X.Y.Z --image esp8266=draft-assets/firmware-esp8266.bin`
      (it refuses a public bind address and an image that does not carry the version as a NUL-delimited string).
   2. Capture while the board takes it over the air:
      `python3 tools/bench/headless_gate.py capture <port> <log> --set-ota-url http://<LAN-IP>:8765/manifest.json --seconds 1500 --stop-after-health 8` (the default `--seconds 1500`). Keep this ONE capture open until the new image has confirmed AND 8 `[health]` lines followed the confirmation (about 900 s past its boot: `kMarkValidSettleMs` + 8 x 30 s; `analyze` FAILs a capture with fewer than 5 such lines spanning 120 s, and the older lab captures that end at the confirmation fail that row, so the release gate re-captures with the CI draft's bytes):
      every serial port open or esptool call resets the board; on the ESP8266 that restarts the settle timer and spends one of the 3 install attempts, and an ESP32 pending image is rolled back by any reset (`docs/BENCH-OTA.md` step 4).
   3. Require PASS from
      `python3 tools/bench/headless_gate.py analyze <log> --profile esp8266 --mode ota --from <from> --to X.Y.Z --lab-baseline`
      (`--from` / `--to` are mandatory parameters, there is no default version: the first boot in the capture must be the `<from>` lab image (`[serial] ready`), exactly one apply, exactly one boot of the new image, no
      rollback / strike / abort line; the ESP8266 has no rollback, so this gate is the only check).
      A PASS has preconditions the capture itself cannot supply: the bench board must be **registered with a reachable production hardwareapi**, because the
      ESP8266 profile requires `api: registered ... token=present` and `poc: slot=<n> put=2xx lease=true`; a board whose register call is refused (a bench
      `apiBase` that answers 404) fails those two rows by construction and must not be waved through. On the WG1 bench (ESP32 AND ESP8266 boards keep the
      non-production `apiBase`: `api: register rejected http=404`, `poc: slot=99 put=404 lease=false`) run `analyze` with `--bench-topology wg1` (`docs/BENCH-OTA.md`
      step 5): the two rows and the PoC-before-the-OTA row are printed as REPORTED-N/A (counted in the RESULT line, never PASS) while no boot of the capture
      registered, the same register outcome is required before and after the OTA, and a capture that shows a real registration is judged normally. Its PASS
      proves the download, the sha check, the apply, the reboot, the version guard and the confirmation of the exact bytes; it is NOT proof of registration, which
      has to be shown separately (a registered board). The image benched here is the CI DRAFT's own asset, built token-free like every release image
      (`tools/check_no_token.py` fails the CI job otherwise); an image built with `tools/check_clean_build.py` is token-free too and is never a release asset.
   4. **Restore the bench board.** It now runs the draft's PROD image, which has no `set_ota_url`, and still holds the plain-http LAN URL
      in NVS: re-flash the `<from>` lab image (`esptool ... write_flash 0x0`), then
      `python3 tools/bench/headless_gate.py capture <port> <log> --set-ota-url "" --seconds 60` to restore the compiled default URL.
      Never leave a bench board on a LAN URL.
   Record the image sha256, the PASS line and the coverage limit in the release notes: the bench is plain http with its own compact
   manifest, so it proves download, sha check, apply, reboot, version guard and confirm on the exact bytes, but not the HTTPS / BearSSL
   path, the GitHub redirect, or a device reading the full prod manifest (the 4096-byte cap assertions and the `blk >= 29808` marker
   stand in for that). A mismatch, an oversized image or a FAIL stops the release: the draft stays a draft, do not run step 5.
4. **Canary.** From the tag (`--ref` takes a branch or tag, not a SHA; the dispatch only works once
   test-channel.yml is on the default branch): `gh workflow run test-channel.yml --repo $REPO --ref fw-vX.Y.Z -f fault=0`
   (the `ota-test` prerelease must exist and stay a prerelease; the job refuses if
   `releases/latest` is `ota-test`). Bench boards run the `*_test` images and read only `ota-test`.
   Run the canary journeys (a fresh flash, an OTA from 0.3.x, a rollback with `fault=1`/`2`/`3`). The ESP32 family has all three. For
   the ESP8266 only one exists: flash an older `esp8266_test` build, let it take `ota-test`, and require
   `headless_gate.py analyze --profile esp8266 --mode ota --from <older> --to X.Y.Z` to PASS, without `--lab-baseline` (the `esp8266_test` baseline is
   prod-like and prints no `[serial] ready`; 0.3.x boards cannot read the test channel and a fault image is refused for the ESP8266, which has one slot and no rollback).
   Preconditions before the next step: hardwareapi healthy (a transport-level outage rolls every
   pending board back after 20 min of Wi-Fi and 0.3.x re-downloads), the ops tripwire owner
   warned, and the kill switch of section 2 rehearsed once on a fork.
5. **Publish.** First capture `latest_tag` and write it down: the release that is `releases/latest` now is the rollback target (the
   kill switch of section 2 re-points `latest` at it). Publishing `fw-vX.Y.Z` makes its `builds.esp8266` entry what every 0.3.x ESP8266
   board reads at `releases/latest` (a legacy `v*` latest has none); nothing in the repository bounds those boards, only their heap
   gate (step 2, esp6 gate a). Then `gh release edit fw-vX.Y.Z --repo $REPO --draft=false --latest`. `--latest` is
   not optional: GitHub otherwise picks "latest" by the tagged commit's date, which is exactly the
   ambiguity the kill switch must never depend on.
6. **Verify (paste the output into the release notes / run log):**
   ```sh
   latest_tag                       # must print fw-vX.Y.Z
   latest_manifest_location         # must point under releases/download/fw-vX.Y.Z/
   gh release download fw-vX.Y.Z --repo $REPO -p manifest.json -O fw-manifest.json
   sha256sum fw-manifest.json; latest_manifest_sha   # the two sha256 must be equal
   python3 -c "import json; m=json.load(open('fw-manifest.json')); assert m['channel']=='prod' and sorted(m['builds'])==['esp32','esp32c3','esp32s3','esp8266'] and 'rollout' not in m and m['firmware_version']=='X.Y.Z', m; print('manifest ok', m['firmware_version'], sorted(m['builds']))"
   ```
   Then the 6-h watch: per-`install_id` version flips 0.3.x ↔ X.Y.Z (a board cycling every ~6 h or
   faster is looping, section 2), asset downloads against fleet size, PoC 401 rate for the new
   `software_version`.

## 2. Kill switch (fw-hold): stop every board from installing anything

`tools/fw-hold/manifest.json` is exactly `{"firmware_version":"0.0.0","channel":"prod","builds":{}}`
(sha256 `01f0bd98846e33c25d15d739215e385dccd7ba70df5bbdcdc690044b0099bedc`). Published as the
manifest of a **normal, non-prerelease release that is latest**, it stops every client:
v0.3.1/0.3.3 get no URL on any chip, 0.4.x see nothing newer (`test/test_fw_hold` proves both on
the file's exact bytes). It only brakes the loop if it *is* latest — hence `--latest`; a hold on a
tag whose commit is older than fw-v0.4.0's, or a prerelease, changes nothing while the operator
believes the loop is stopped.

**When:** boards ping-pong between 0.3.x and 0.4.x (rollback → re-download; from a crash-at-boot
that is a 1–2 min cycle with a slot erase each time), a hardwareapi outage is rolling the fleet
back, or anything else that needs "nobody installs anything now".

Rehearsed live on Fry-Networks/fry-firmware (2026-09-29 02:18Z): with `--latest`, the API's
`releases/latest` became the hold **immediately**, and `latest/download/manifest.json` served the
hold's bytes (sha `01f0bd98…`) at once — even with `--target` pointing at an *older* commit, so
the commit date does not matter when `--latest` is given. A hold therefore reaches boards within
about 1–2 min (a board's next check).

```sh
HOLD=fw-hold-$(date -u +%Y%m%dT%H%M%SZ)
# --target: any commit, an older one is fine (the rehearsal used one); --latest is what makes it latest.
gh release create "$HOLD" tools/fw-hold/manifest.json --repo $REPO --target <any commit> --latest \
  --title fw-hold \
  --notes "Kill switch: an empty manifest so no board updates. See docs/RELEASE-RUNBOOK.md section 2."
# verify - all three must hold before you tell anyone the loop is stopped
latest_tag                          # == $HOLD (immediate)
latest_manifest_location            # under releases/download/$HOLD/
latest_manifest_sha                 # == 01f0bd98846e33c25d15d739215e385dccd7ba70df5bbdcdc690044b0099bedc (immediate)
```
`fw-hold-*` matches no workflow trigger (build.yml `v*`, release-fw.yml `fw-v*`), so nothing
builds or publishes on its own. Do **not** use `--prerelease` (a prerelease is never latest). Do
**not** delete or un-publish fw-v0.4.0 instead: latest would fall back to the v0.3.1 release,
whose manifest lists esp32s3 and esp8266 and whose images mint IOT- keys.

Effect on boards: a 0.3.x board stops at its next check (about 30 s after the reboot that follows
a rollback, otherwise within 6 h); a 0.4.x board sees `not_newer`. Strikes: `0.0.0` is "a
different latest", so 0.4.x boards **clear** the strikes they held (section 4).

### Lifting the hold — publish the fix first, delete the hold last, then wait ~2 min

Deleting the hold while it is latest makes latest fall back to fw-v0.4.0 and the loop resumes.
Rehearsed: `gh release delete … --cleanup-tag` flipped the API's latest back **at once**, but the
`latest/download/…` **redirect stayed cached on the deleted release for ~70 s**, so boards that
checked in that window got a 404 = no update (harmless). Allow ~2 min before counting boards.

```sh
# 1. the fix, per section 1, made latest explicitly - and proven before the hold is touched
gh release edit fw-vX.Y.Z --repo $REPO --draft=false --latest
latest_tag                          # == fw-vX.Y.Z, NOT the hold
latest_manifest_sha                 # == sha256sum of the fw-vX.Y.Z manifest.json asset
# 2. only then the hold (housekeeping: it is no longer latest)
gh release delete "$HOLD" --repo $REPO --cleanup-tag -y
latest_tag                          # still fw-vX.Y.Z (immediate)
sleep 120; latest_manifest_location # under releases/download/fw-vX.Y.Z/ once the ~70 s redirect cache has expired
latest_manifest_sha                 # == the fw-vX.Y.Z manifest sha; a 404 inside the first ~70 s is the cache, retry
```

## 3. A3 revert (branch `iv1/fw-revert-a3`, version 0.4.90) and the ≥ 0.4.91 rule

A3 is 0.3.3 source with the fw-v* release tooling, `confirmGood` on any HTTP answer, rollback
evidence for 0.4.x (`fry_ota/rbk`), version **0.4.90** — plain X.Y.Z so that both parsers rank it
above every 0.4.x shipped so far. It is published exactly like section 1 (tag `fw-v0.4.90` on that
branch; the manifest is esp32 + esp32c3 only; canary on `ota-test` is impossible for 0.3.3 source,
so canary by USB on bench boards).

Consequences to plan for:
- **Every later version must be ≥ 0.4.91** (or 0.5.0): anything below 0.4.90 is "not newer" to a
  board on A3 and never installs.
- 0.3.x boards on ESP32/C3 that never took 0.4.0 also take 0.4.90 (token-free 0.3.3 semantics:
  telemetry `/measurements` stops, PoC and lease keep working on device tokens).
- 0.4.90 is a *different latest* for 0.4.x boards, so their strikes reset (section 4).

## 4. Strike notes (0.4.x boards only)

- A 0.4.x board records one strike per rollback from a version (`fry_ota/badver` + `badn`): the
  version is skipped on the first check after the rollback boot, retried at the next 6-h check,
  and skipped for good at **3** strikes — a bad version costs each board at most 3 downloads,
  ≥ 6 h apart, then silence until a *different* version is published.
- **Any different `firmware_version` clears the strikes** — a hold (`0.0.0`), A3 (`0.4.90`) or a
  fix. A version re-published under the *same* number after a hold therefore gets **3 fresh
  attempts** per board; publish the fix under a new number.
- A restart that is not a failure (restart-to-apply, USB re-key) sets `fry_ota/planrst` and is
  not a strike.
- 0.3.x boards keep no strikes: a rolled-back 0.3.x board re-downloads at its first tick after the
  rollback boot and every 6 h after — only the hold (section 2) stops that.
- Field-readable state: `ota` in 0A / 0xF1 / `/status` is `pending`, `valid` or `rolled_back`;
  `rolled_back` stays for the life of an image after any rollback (the other slot is still marked
  invalid), it is not a fault by itself.

## 5. Flasher move (after the canary): local gate before pushing the commit

After the ESP8266 unhold commit (`patches/flasher/esp8266-unhold.patch`) `manifest.json` and `manifest-fry.json` serve ESP8266 from
`docs/flash/fw/firmware-esp8266.bin` (the release image, offset 0) like the other chips. `docs/flash/manifest-hold.json` and
`docs/flash/fw/hold/` stay untouched: the 0.3.3 way back, behind the dedicated button.

The Pages flasher (`docs/flash/`) keeps serving the previous release until the canary passed; then ESP32, ESP32-C3, ESP32-S3 and
ESP8266 are served from `docs/flash/fw/` at X.Y.Z. Nothing gates that commit BEFORE it lands (`release-fw.yml`'s `flasher-assets` job
only runs on the *next* `fw-v*` tag; `build.yml`'s `flasher-node-tests` job runs the node suite on the push, after the fact), so gate it
locally and paste the output into the commit message.

1. Take the **published** `firmware-<env>.bin` assets (`gh release download fw-vX.Y.Z --repo $REPO -p 'firmware-*.bin'`)
   and confirm each sha256 equals the `builds.<env>.sha256` in the release's `manifest.json` — the asset
   plus the manifest is what boards install, so that is the comparison. Build the tagged commit locally
   (`pio run -e esp32 -e esp32c3 -e esp32s3`, token unset) only if the `bootloader.bin` / `partitions.bin` parts
   changed; otherwise reuse the committed `docs/flash/fw/bootloader-<env>.bin` / `partitions-<env>.bin` (the tool
   verifies them against the published factory image). Same-machine rebuilds were byte-identical in the release evidence, but a CI build may
   differ from a local one, so do not gate on a local `firmware.bin` matching the asset.
2. Lay them out as the release job does (the published asset as `manifest_input/<env>/firmware.bin`, the local `bootloader.bin`,
   `partitions.bin`), copy the published `firmware-<env>-factory.bin` into `docs/flash/fw/` first (the tool
   reuses a factory image that is already there instead of re-merging, and verifies every part against
   it), then write the flasher manifests with `--release-base fw` — the page resolves `fw/manifest.json`
   urls against `docs/flash`, so they must be relative, never the release URL. ESP8266 is built like the other chips now: the
   published `firmware-esp8266.bin` goes in as `manifest_input/esp8266/firmware.bin` (it has no bootloader / partition table; the tool
   writes it to `docs/flash/fw/firmware-esp8266.bin` at offset 0) and `esp8266` is in `--envs` when generating `docs/flash/manifest.json`.
   Do NOT keep `--ewt-merge docs/flash/manifest-hold.json` and do NOT leave `esp8266` out of the EWT `--envs`: a merge appends the held
   build for every chip that was not built, which would put the 0.3.3 parts back under the flasher. Because `tools/ota_channels.json`
   includes `esp8266` in prod OTA from 0.4.35 while `docs/flash/fw/manifest.json` stays the three ESP32-family builds with merged factory
   images (both flasher gates require `fw/manifest.json` to list exactly `esp32`, `esp32c3`, `esp32s3`), generate `docs/flash/fw/manifest.json`
   with the three ESP32-family envs and `docs/flash/manifest.json` with all four:
   ```sh
   python3 tools/make_manifest.py --version X.Y.Z --channel prod --envs esp32,esp32c3,esp32s3 \
     --include-env esp32s3 --release-base fw --build-dir manifest_input \
     --out docs/flash/fw/manifest.json --dist docs/flash/fw \
     --boot-app0 <copy of boot_app0.bin outside docs/flash/fw>
   python3 tools/make_manifest.py --version X.Y.Z --channel prod --envs esp32,esp32c3,esp32s3,esp8266 \
     --include-env esp32s3 --release-base fw --build-dir manifest_input \
     --out /tmp/flasher-ota-4chip.json --dist docs/flash/fw \
     --ewt-out docs/flash/manifest.json \
     --boot-app0 <copy of boot_app0.bin outside docs/flash/fw>
   ```
   `--boot-app0` must NOT point at `docs/flash/fw/boot_app0-*.bin`: the tool copies boot_app0 onto
   those paths and truncates them to 0 bytes when source and destination are the same file.

   **`manifest-fry.json`** (the "all boards" button) is not written by `make_manifest.py`, and nothing else wrote it before: it must
   flash the very same ESP builds as `manifest.json`, plus the catalog (Pico W, Pico 2 W, BK7231N). Right after `make_manifest.py`,
   and after copying the published catalog files (`firmware-rpipicow.uf2`, `firmware-rpipico2w.uf2`, `firmware-bk7231n-app.0x011000.rbl`) over
   `docs/flash/boards/fry-rp2040.uf2`, `fry-rp2350.uf2` and `fry-bk7231n-app.0x011000.rbl`, run
   ```sh
   python3 tools/update_fry_manifest.py --expect-version X.Y.Z --expect-rbl-sha256 <sha256 of the PUBLISHED firmware-bk7231n-app.0x011000.rbl>
   ```
   It copies manifest.json's name, version and every build (ESP8266 included: the released image, no `version` of its own) into
   `manifest-fry.json` and writes the catalog builds fresh (one pinned part each, no `version`, no `serialType`; `screen_presets` are the
   firmware's). It does not take the catalog files on trust: it refuses, and writes nothing, unless manifest.json says X.Y.Z, each Pico
   UF2 carries X.Y.Z inside (the `"fw":"X.Y.Z","chip":"..."` token of its image), lies in the chip's app window and has a valid boot2 /
   IMAGE_DEF, and the BK7231N RBL is the published asset: its sha256 equals the one you pass (copy it from the release page, never compute
   it from the tree) and equals the `PINNED` table of `tools/check_flasher_assets.py`. Run it again with `--check` on a finished tree: it
   re-verifies the files and must say the file is up to date. Never edit `manifest-fry.json` by hand.

   **The pins of the move** (review C16), all in the move commit, all from the release's own assets:
   - `RELEASE_ESP8266` in `tools/check_flasher_assets.py` and `.github/workflows/release-fw.yml`, and the ESP8266 part sha256 in both
     main manifests (`manifest.json` and `manifest-fry.json`): run this after `update_fry_manifest.py` (with the release's own
     `manifest.json` and asset size from step 1, never from this tree):
     ```sh
     python3 tools/refresh_esp8266_manifest_sha.py --release-manifest <the release's manifest.json> --release-size <bytes of firmware-esp8266.bin>
     ```
   - `FLASHER_VERSION` in the `flasher-assets` job of `.github/workflows/release-fw.yml` becomes X.Y.Z. Both gates take the version they
     serve from it, never from the manifests they guard; it is not the tag, because the flasher lags the tag until the canary passed.
     `test/flash/release-fw-flasher-gate.test.mjs` pins that it equals `docs/flash/manifest.json`'s version.
   - If a published bootloader, partition table, boot_app0 or the RBL differs from the committed one, edit `PINNED` in
     `tools/check_flasher_assets.py` and `PIN` in the job's inline script (the same digests, from the release assets; a test pins that the
     two tables are equal).
   - The ESP32 / ESP32-C3 / ESP32-S3 apps and the Pico UF2 files must carry X.Y.Z inside; the gates read the version out of the image, so
     a move commit that forgot to replace an app, or replaced only some of the files, fails both gates.
3. **Gate** (all of it must pass; paste the output):
   ```sh
   python3 tools/check_flasher_assets.py --expect-version X.Y.Z
   node --test test/flash/*.test.mjs
   python3 - <<'EOF'
   import json
   fw = json.load(open("docs/flash/fw/manifest.json"))
   assert sorted(fw["builds"]) == ["esp32", "esp32c3", "esp32s3"], sorted(fw["builds"])
   print("fw/ builds:", sorted(fw["builds"]))
   EOF
   sha256sum docs/flash/fw/firmware-esp8266.bin   # must equal builds.esp8266.sha256 of the published release manifest.json (step 1)
   ```
   `check_flasher_assets.py` reads ALL THREE web manifests (`manifest.json`, `manifest-fry.json`, `manifest-hold.json`): every part
   is the file its chip needs (right name, right chip id in the ESP image header, right UF2 family or RBL header), has the sha256
   claimed, sits at the offset of that chip's partition layout, fits there, and lies nowhere in the NVS window `0x9000..0xE000` or
   any other data partition; the two main manifests flash the same ESP builds; no allow_downgrade except on the hold manifest; and a
   firmware image outside `fw/hold/` must not have the bytes of one inside it (the held ESP8266 image sitting under a release
   name; after the unhold that is the one thing that separates "served" from "still held"). Since round 8 it also looks INSIDE the files and at every key the dialog reads (each failure line carries a tag, listed in
   the checker's docstring): the key sets of the manifests, builds and parts are exact; `new_install_prompt_erase` is the JSON boolean
   `true` and `new_install_improv_wait_time` an integer in 1..120 in all three (a missing or false prompt erases boards that do not
   answer Improv, a wait of 0 switches the downgrade guard off); NaN / Infinity are refused; the bootloader, partition table and
   boot_app0 are the pinned published files; each ESP32-family app is a whole image (XOR checksum, appended SHA-256, no trailing
   bytes) that carries X.Y.Z, `Fry Firmware`, `IMPROV` (and `FRY+DISPLAY` on the ESP32 and S3) and no `set_wg`; the factory image of
   `fw/manifest.json` is exactly the four parts merged at their offsets, and that file is channel `prod` with `olostep_kill` false;
   each Pico UF2 is one contiguous image inside the chip's app window with a valid boot2 CRC (RP2040) or IMAGE_DEF (RP2350) and
   the X.Y.Z token; the RBL is the pinned asset. The ESP8266 image `fw/firmware-esp8266.bin`, which `manifest.json` and `manifest-fry.json` serve, is the release image: its sha256 and size
   equal `RELEASE_ESP8266` (pinned in the move commit from the release's own `manifest.json` and asset list, see step 2), it is no larger
   than the 0xFF000-byte sketch area, it is an ESP8266 whole-flash image (the eboot image, and the app image at 0x1000 with its XOR
   checksum, the size word and the CRC `elf2bin.py` writes into it, ending exactly at the end of the file), it carries
   `"fw":"X.Y.Z","chip":"ESP8266"` once, `Fry Firmware` and `IMPROV`, and no `set_wg`; `manifest-hold.json` stays pinned to the held
   0.3.3 image. The node suite includes the same script `release-fw.yml`'s `flasher-assets` job runs
   (`test/flash/release-fw-flasher-gate.test.mjs` runs it on this tree) and C14's 21 mutants against both gates, so a green suite
   means both gates pass here; the `flasher-v04NN-*.test.mjs` / `release-v04NN*.test.mjs` files pin the release the flasher serves
   (version, legacy hashes), so update their pins in the move commit. Do NOT put `[skip ci]` / `[ci skip]` in the move commit's
   message: `build.yml`'s `flasher-node-tests` job (read-only token, node 22) is the second line behind this local gate, it runs after
   the push (which is the Pages deploy), and those two words skip it. Expected: `check_flasher_assets: OK - flasher serves X.Y.Z, ...`,
   `# fail 0` from node, and `fw/ builds: ['esp32', 'esp32c3', 'esp32s3']`.
4. The ESP Web Tools manifest `version` is X.Y.Z for every chip, ESP8266 included, and its ESP8266 build carries no `version` of its
   own: the install dialog names X.Y.Z for an ESP8266 like for every other chip, and offers no Update or Install to a board that
   already runs a NEWER version than the page (for any chip: the flasher moves only after the OTA canary, so boards run X+1 while
   the page serves X). That decision is made from the board that answered when
   the dialog opened and is made AGAIN when you press Install / Update / Erase User Data: the dialog asks the board once more
   (firmware, version, chip) and, when the answer differs, is missing, or the board answered twice with different answers, goes back
   to the dashboard with "The board changed" and writes nothing; `flash.ts` also refuses when the chip esptool finds is not the chip
   the Improv answer named. (A board swapped behind the same adapter inside the last milliseconds before the first byte is written
   is the one thing no browser page can rule out.) A board that answers with a version that is not a semantic version (or none) is offered nothing ("This page
   cannot tell which version your board runs"), and one that does not answer within about 1.5 s gets the plain Install plus a line that
   the page cannot check that it does not run something newer. `manifest-hold.json` keeps `"version": "0.3.3"` (top level and on its build) and `"allow_downgrade": true`,
   so the dedicated "Connect & Flash 0.3.3 (ESP8266)" button is the way back and downgrades on purpose: "Downgrade to 0.3.3" /
   "Do you want to downgrade to Fry Firmware 0.3.3?", with a line that 0.3.3 is older than what the board runs. The gate above fails
   when the hold manifest loses the field or a main manifest gains it.
