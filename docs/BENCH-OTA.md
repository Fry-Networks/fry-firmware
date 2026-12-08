# Bench OTA of a candidate image (LAN) and the headless continuity gate

Operator procedure for putting a pre-publish candidate on a bench board over the air, from a LAN server that serves exactly the bytes under
test, and deciding PASS / FAIL from the board's own serial log. Used by `docs/RELEASE-RUNBOOK.md` section 1 step 3 (the ESP8266 gate on the
DRAFT's own `firmware-esp8266.bin`, before `--latest`) and for any bench run of a candidate. Nothing here needs the network beyond the bench
LAN, nothing is published, no GitHub, no token.

Tools (all in `tools/bench/`, standard library plus `pyserial` for `capture`; each has an offline selftest that runs with
`python3 tools/test_bench_tools.py` and in CI):

| file | job | writes to a board? |
|---|---|---|
| `tools/bench/serve_manifest.py` | serves `/manifest.json` + `/firmware-<env>.bin` over plain http to the board IP(s) you name | no (it is a server) |
| `tools/bench/headless_gate.py capture` | logs the serial port; optionally sends the ONE documented line `{"cmd":"set_ota_url","url":"..."}` | only that line, only with `--set-ota-url` |
| `tools/bench/headless_gate.py analyze` | decides PASS/FAIL from the capture (markers the firmware itself prints) | no (reads files) |
| `tools/bench/ota_slot.py` | reads two `read_flash` dumps (partition table, otadata) and prints which app slot an ESP32 boots: the offset an app-only write must target | no (reads files) |
| `tools/bench/headless_gate.py control` | negative control: a CYD capture must show the SPI probe the gate greps for | no |
| `tools/bench/fry_test_bench.py` | FRY_TEST button runner for the V2 touch UI (test builds only; see its docstring) | FRY_TEST commands only |

Images: `pio run -e <env>` writes `.pio/build/<env>/firmware.bin`. **Build a bench or release-bundle image in a tree that has never been built before**:
an incremental `.pio` tree can keep a stale object (the display wrapper files include their library code through a macro, which the dependency scanner
does not see, and `pio run -t clean` did not remove the old object), and the image then differs from the source it claims. `tools/check_clean_build.py build
--rev <commit> --work <new dir> --out <new dir>` builds from a fresh `git worktree` with no `.pio`, no build cache and none of your `PLATFORMIO_*` / `FRY_*`
variables, writes `PROVENANCE.txt` (commit, pio version, sha256 + size of every file) and refuses a work directory that exists; build a second time into
another pair of directories and `tools/check_clean_build.py verify --provenance <first>/PROVENANCE.txt --bin <second>` shows the build is reproducible;
`verify --bin <bundle dir> --prefix <version>-` shows the images you ship or flash are those bytes (it also reports an env the record does not cover and a
shipped env the record does not cover, and REFUSES a record whose build failed its own checks, that is not a v2 record, or that was built with `--patch`: a
mutant is checked only with `--allow-patch`, and it says it is patched). Never in a tree that has been built before: copy nothing
from a long-lived `.pio` into a bundle. **A tool-built image carries NO API token** (the tool drops every `FRY_*` variable, so `fry_prebuild` prints
`api token EMPTY`; the message goes on to say registration is disabled, which is not a statement about the board: the client sends no bootstrap header and a board
that already holds its registration is unaffected) **and is never a release asset**: it proves the source-to-bytes link of a token-less build and is the
lab baseline of this bench. The release gate (RUNBOOK step 3) benches the bytes of the CI DRAFT's own asset (built token-free too, by release-fw.yml:
`tools/check_no_token.py` fails the job if a token got compiled in), so no image of this bench brings a credential: the board must already hold its
registration (or run the wg1 topology below). It never benches, ships or publishes an image built here. A bench board needs a **lab** build as its starting image
(`esp32_wroom32_lab`, `esp8266_lab`): only lab builds (`FRY_SERIAL_PROVISION`) understand the `set_ota_url` serial command that points the
board at the LAN manifest, and only they can take it back (`set_ota_url ""`). The board's manifest key is `FRY_BUILD_ENV`: `esp32_wroom32_lab`
looks up `builds.esp32`, `esp8266_lab` looks up `builds.esp8266` (platformio.ini), so the server is given `--image esp32=<file>` /
`--image esp8266=<file>` whichever image it hands out (the candidate's lab build, or the draft's prod `firmware-<env>.bin` for the release gate).
`<from>` below is the version the bench board runs before the OTA, `<to>` the version under test.

## 0. Offline pre-flight (no board, no port)

```
python3 tools/test_bench_tools.py
```
It runs the four selftests (`serve_manifest.py --selftest`, `headless_gate.py selftest`, `fry_test_bench.py --selftest`, `ota_slot.py --selftest`) and a control that a
broken tool makes it fail. `headless_gate.py selftest` also greps `src/core/ota_client.cpp` and `lib/fry_core/ota_boot_flow.cpp`: every
`ota:` log string must be classified as a rollback / strike / abort line (fails the gate) or as benign, so a new message cannot slip through.

## 1. Addresses (never typed from memory)

1. Board IP: it is in the board's own log, `wifi connected ip=<board-ip> rssi=...` (the first capture below shows it). The bench subnets differ per board.
2. This machine's address on that board's subnet, resolved in the same shell that starts the server:
   `ip -4 route get <board-ip>` prints `... dev <if> src <bind-ip>`; use that `src` as `--bind`. If there is no route, or `dev` is a
   tailscale / VPN interface, STOP: the LAN path does not exist.
3. The server refuses `0.0.0.0` / `::` / hostnames and every PUBLIC address: it binds that one address only, and only a private one:
   RFC1918 (10/8, 172.16/12, 192.168/16), CGNAT 100.64/10 (tailscale), link-local 169.254/16, loopback. There is no override flag.

## 2. Baseline on the board (USB, APP-ONLY, never `erase_flash`: the miner key lives in NVS)

ESP32 WROOM (headless, key present): read-only first, then the app region only, **in the slot the board boots**.
An ESP32 that has taken an over-the-air update boots the OTHER app slot: otadata holds a sequence number and the active slot is
`(seq - 1) % 2` (app0 = 0x10000, app1 = 0x1f0000 in `min_spiffs.csv`). An app-only write at `0x10000` to a board that boots app1 (otadata
seq 2, state VALID) lands in the INACTIVE slot and the board keeps running its old image. **Every OTA flips the slot, so read the active
slot again before EVERY app-only write** (the baseline, the restore of step 7.1 and the prod-candidate write of step 7.2). Run these under
`umask 077` (esptool creates its dumps with the process umask, and the NVS dump holds the miner key and the Wi-Fi password):
```
esptool --chip esp32 --port <port> flash_id                                        # read-only
esptool --chip esp32 --port <port> read_flash 0x8000 0xC00  <dir>/ptable.bin       # read-only: the partition table
esptool --chip esp32 --port <port> read_flash 0xE000 0x2000 <dir>/otadata.bin      # read-only: otadata (which slot boots)
python3 -I tools/bench/ota_slot.py --table <dir>/ptable.bin --otadata <dir>/otadata.bin
    # prints e.g.  active_offset=0x1f0000 label=app1 slot=ota_1 seq=2 state=VALID otadata_sector=1 basis=otadata
    # exit 0 = write there; exit 3 = REFUSE (the image is NEW / PENDING_VERIFY / INVALID / ABORTED: let it confirm, power-cycle, read again; or otadata that
    # is NOT blank but holds no valid entry: corrupt, the owner restores it). A REFUSE prints nothing on stdout (the reason is on stderr).
    # exit 2 = a dump is not what the commands above produce: stop, do not guess. Blank otadata (never OTA'd) prints basis=default and 0x10000.
esptool --chip esp32 --port <port> read_flash 0x9000 0x5000 <dir>/nvs-before.bin   # read-only, holds secrets (umask 077 above): never print
esptool --chip esp32 --port <port> --baud 460800 write_flash <active_offset> <from-lab-image>/firmware.bin
```
`ota_slot.py --offset-only` prints just the offset, for `write_flash $(...)`; whether or not it is given, a refusal prints nothing on stdout. It decides the slot as the
bootloader that SHIPS in the esp32 release images does (Arduino-ESP32 2.0.17 / ESP-IDF v4.4.7, `bootloader_common_select_otadata`, read off the disassembly of its ELF): with two
valid otadata entries the higher seq wins, compared as UNSIGNED 32-bit numbers, and EQUAL seqs pick sector 0 (not the signed difference of newer IDF versions);
the slot is `((seq - 1) mod 2^32) % <number of ota_N partitions>` (seq 0 with three slots is ota_0). That bootloader skips an entry whose state is INVALID or ABORTED
and boots the other one; the tool counts such an entry like any other and REFUSES when it wins. The selftest pins the rule (eight cases and a grid against the
instruction sequence); the bootloader ELF is not in this repository, so the rule is not re-proved here. Never erase or write otadata
(0xE000) or NVS (0x9000), never `erase_flash`: the miner key lives in NVS and otadata is the boot state. The gate checks the outcome afterwards:
`analyze --mode ota` fails unless the FIRST boot in the capture shows `<from>` and `[serial] ready` (step 5).
ESP8266 (one slot, no rollback): `flash_id` first (read-only, confirm 4 MB), then the whole image at 0 (its firmware.bin is a complete 0x0 image):
```
esptool --chip esp8266 --port <port> flash_id
esptool --chip esp8266 --port <port> --baud 460800 write_flash 0x0 <from-lab-image>/firmware.bin
```
`<from-lab-image>` is the `esp32_wroom32_lab` / `esp8266_lab` build of the previous release (the `<from>` version). Rollback for an ESP8266 that
ends up broken: the same `write_flash 0x0` of that image.
Close esptool before step 4: one process per port, and none while an applied image is still pending verification (step 4). The fenced ports (`/dev/ttyUSB0`, `/dev/ttyACM0`, `/dev/ttyACM1`) are refused by
`headless_gate.py capture` and `fry_test_bench.py` unless `--allow-fenced-port` is added: that is the operator's decision per board.

## 3. Start the server (foreground, own terminal; it ends by itself)

```
python3 -I tools/bench/serve_manifest.py \
    --bind <bind-ip-from-step-1> --port 8765 \
    --allow-client <board-ip> --allow-client <bind-ip-from-step-1> \
    --version <to> --image esp32=<image under test>/firmware.bin \
    --exit-after-download esp32 --max-seconds 1500
```
For the ESP8266 use `--image esp8266=<file> --exit-after-download esp8266` (the manifest stays under the 4096-byte cap; the image must carry the
version as a NUL-delimited string, which every firmware image does: the server refuses otherwise, and `0.4.3` does not pass for `0.4.35`).
Both images may be served by one process (`--allow-client` for both board IPs, two `--image`), one OTA at a time.

Self-check from this machine (the second `--allow-client` is only for this): `curl -sS http://<bind-ip>:8765/manifest.json` must print
`{"firmware_version":"<to>","channel":"prod","builds":{"esp32":{"url":"http://<bind-ip>:8765/firmware-esp32.bin","sha256":"<64 hex>"}}}`
and the sha256 must equal `sha256sum <image under test>/firmware.bin`. `--print-manifest` shows the same JSON without listening.

## 4. Capture and point the board at the LAN manifest (one continuous capture, opened BEFORE the OTA)

```
python3 -I tools/bench/headless_gate.py capture <port> <dir>/<board>-lan-a.log \
    --set-ota-url http://<bind-ip>:8765/manifest.json --seconds 1500 --stop-after-health 8
```
What happens: opening the port usually resets a CH340 / CP2102 / native-USB board; the tool waits for the lab firmware's `[serial] ready`,
sends the single `set_ota_url` line, and waits for `[serial] {"status":"ok","cmd":"set_ota_url"}` (exit 3 if that never comes: not a lab
image, the baseline write landed in the INACTIVE app slot of an ESP32 that has OTA'd before (step 2, `ota_slot.py`), or the board did not reset on open). On the ESP8266 the first manifest check runs >= 20 s after boot (`ota_first_check.h`, ESP8266 only), so the very first
check already uses the LAN URL; on the server terminal you see `GET /manifest.json` then `GET /firmware-<env>.bin`. The capture stops by
itself only after the image it applied has CONFIRMED and 8 `[health]` lines followed THE CONFIRMATION LINE in the same capture (a confirmation of another
version, or the baseline's, does not count, health lines printed BEFORE the confirmation do not count, and neither does the health count alone; otherwise it
runs to `--seconds`, default 1500; review B11 F1). If the capture ends with fewer than 5 health lines after the confirmation it says so
(`WARNING: ... health line(s) after the confirmation`) and `analyze` will FAIL the row described in step 5.
If the board did not reset on open and no check happened, close the capture, send `{"cmd":"ota_now"}` with
`py -3 tools/provision.py --port <port> cmd --json "{\"cmd\":\"ota_now\"}"` (always pass `--port`: without it the tool auto-resolves
by VID:PID), then start the capture again WITHOUT `--set-ota-url` (the override is already stored in the board's NVS). This fallback is for BEFORE the
apply only: after `ota: applied` do not close or re-open anything (next paragraph).

**The pending-verification window (nothing may touch the port).** The new image boots in PENDING_VERIFY and confirms only after `kMarkValidSettleMs`
(`POC_INTERVAL_MS` 600 s + 60 s = 660 s after its boot, `src/core/ota_client.cpp`; earlier when the early-confirm path applies) with the hardwareapi
answering and one PoC/lease cycle done. **On an ESP32, ANY reset before the confirmation is a rollback**: the bootloader boots the previous image again
at once (seen on the WROOM bench: one esptool `read_flash` during PENDING_VERIFY, and the next boot was `<from>`). The firmware's own
`ota: install attempt N of <to> (decision at attempt 3)` counter does NOT protect against this. On a CH340 / CP2102 board every serial port open or
close (POWERON_RESET) and every esptool call (RTS hard reset on exit, `read_flash` included) IS a reset. A capture that ended at 540 s, followed by an
esptool `read_flash` of otadata, found the board still PENDING_VERIFY and then rolled back. So:
* open ONE capture BEFORE the OTA and keep it open at least `kMarkValidSettleMs` + the post-confirmation window (about 900 s: 660 s settle + the 8 health lines
  `--stop-after-health 8` waits for, 30 s apart) past the new image's boot: `--seconds 1500` (also the default) covers the first check, the download, the settle
  window and that tail;
* **the confirmation is not the end of the proof (review B11 F1).** A capture that stops at `ota: <to> confirmed` (the real ESP8266 and ESP32 captures of the
  0.4.34 -> 0.4.35 bench did exactly that, the confirmation was their last line) has not shown what the confirmed image does next, and `analyze --mode ota`
  FAILs it. In the SAME boot, after the FIRST `ota: <to> confirmed` / `marked valid` line, it needs at least **5** `[health]` lines (uptime strictly rising)
  spanning at least **120 s**, and no banner, ROM reset line, `[boot] reset_reason=`, `[serial] ready`, fault or reset after that line. Why these numbers:
  `[health]` is printed every 30 s (`src/main.cpp`), so 5 lines are 4 intervals, 120 s, the least the two numbers allow together; 120 s is twice the 60 s
  after which the fault image `FRY_TEST_FAULT=3` crashes (`.github/workflows/test-channel.yml`), so a crash-after-confirm image cannot hide in it, and it
  is far longer than the watchdog periods (seconds) of both chips. Five lines also tolerate nothing missing: the rule is on lines, not on a clock alone. More is better: `--stop-after-health 8`
  (210 s) is what the capture waits for by default, 5 / 120 s is the floor the gate enforces. The existing lab captures `esp8266-lan.log`,
  `wroom-clean-c.log` and `wroom-clean-d.log` end at the confirmation and now FAIL this row BY DESIGN; the release gate (RUNBOOK step 3) re-captures with
  the CI draft's bytes using this tool, which keeps the capture open for the window;
* during probation nothing may touch the port: do NOT run esptool or `provision.py` (no `read_flash`, no `ota_now`), and do not close or re-open the
  port, until `ota: <to> confirmed` or `ota: image <to> marked valid` is in the capture (`capture` prints `confirmed=True` when it stops);
* if the capture ends early (timeout, cable, closed terminal) the board is still pending: `capture` says so (`WARNING: ... pending-verification window`),
  and the NEXT port open or esptool call is a reset inside the window, i.e. a rollback. A premature reset shows up as a rollback (the next boot is `<from>`);
  the bench must then START OVER: read the partition table and otadata again (`ota_slot.py`, step 2), write the baseline to the ACTIVE slot, open ONE new
  capture and let it run until the confirmation. Do not read otadata with esptool while the image may still say PENDING_VERIFY (`ota_slot.py` REFUSES such
  a state, so wait for the confirmation and read again);
* **a rollback leaves state in NVS, and the next run inherits it.** The rolled-back attempt records a strike for `<to>`
  (`ota: <to> was rolled back - running <from>, strike N/3 for <to>`) and the install-attempt record of `<to>` stays; at 3 strikes the board skips `<to>`
  for good. NVS is never erased on the bench (it holds the miner key), so a second run on that board prints `ota: previous image keeps strikes for <to>: yes`
  and `ota: install attempt 2 of <to> (decision at attempt 3)` on the first boot of `<to>`, runs the strike branch of the boot decision, and the gate FAILs
  the row `no rollback / strike / abort line after the update` BY DESIGN (it prints the offending line). Such a run, and any run that shows
  `install attempt 2` or more, is not a first-OTA proof: `analyze --mode ota` FAILs the row `a FIRST install attempt of <to>` for any
  `ota: install attempt N of <to>` or `ota: first boot <to> - awaiting confirmation (N/M attempts)` line with N >= 2, and for any
  `ota: crash evidence for <to>:` or `ota: previous image keeps strikes for <to>:` line (the firmware prints those only when an earlier attempt left a record); it prints the line. Clear the strike, do not erase anything: let the baseline (`<from>`) read ONE manifest that names a
  version other than `<to>`, i.e. serve `--version <from>` with the `<from>` image once; the board prints `ota: manifest names <from> - strikes for <to>
  cleared` (seen on the WROOM bench: `manifest names 0.4.34 - strikes for 0.4.35 cleared`). **That pass clears the strike only, NOT the install-attempt
  record**: the record of `<to>` is dropped only when `<to>` has run its probation, i.e. after 8 healthy boots of a CONFIRMED `<to>`
  (`ota: probation over for <to> - 8 boots`; `kProbationMaxBoots`, `lib/fry_core/ota_confirm.h`). A run started before that line prints
  `ota: install attempt N of <to>` with N > 1 on the first boot of `<to>` (at attempt 3: `not confirmed at once`) and the gate FAILs it; this is how
  the WROOM clean run C failed after a strike clear, and run D passed only after `<to>` had confirmed and run 8+ boots. So: clear the strike, then either
  let the confirmed `<to>` run its probation (`ota: probation over for <to>` in a capture, or serial boots until it appears) and re-baseline after that
  line, or accept that the next run shows `install attempt N` and is not a first-OTA proof. Then start over as above;
* `analyze` reports it both ways: a missing confirmation is reported with the last `[health] up=` of the capture (an early end is recognisable), and a
  `<from>` boot after `ota: applied` fails the row `no rollback to <from> after the apply`, naming the cause above.
The capture file is created 0600 (an existing file is tightened to 0600) and redacted on ingest (miner key `FEM-` and `IOT-` families,
WireGuard-style keys, psk/priv/password values; install id cut to 4 chars). `fry_test_bench.py` writes its out file and its `.trace` 0600 and
redacts both key families as well. Never `cat` a capture into a report: use `analyze`.

Expected lines, in order (from the code: `ota_client.cpp` manifest check / apply / confirm, `ota_boot_flow.cpp`):
```
ota: manifest check cur=<from> latest=<to> action=update
ota: downloading ... KB
ota: applied <to> sha=ok
FRY boot v<to> chip=ESP32 mac=... minerkey=FEM-...<last4>
ota: install attempt 1 of <to> ...  /  ota: probation for <to> ...
ota: <to> confirmed      (or: ota: image <to> marked valid after <s>s ...)
[health] up=... (>= 5 of them after the confirmation, 30 s apart, the same boot: no banner, reset or fault)
```
ESP8266: same sequence, no rollback; a failure means `write_flash 0x0` of the `<from>` lab image (step 2). Before the check the `[health] blk=`
lines must be >= 29808 (HEAP_GATE_OTA_MANIFEST_BLOCK; the plain-http lab path does not apply the gate, the number is still the
fleet-relevant evidence).

Coverage limit to state in the report: the LAN bench uses plain http and its own compact manifest (about 200 bytes). It exercises download, sha
check, apply, reboot, version guard and confirm on the exact bytes, but not the HTTPS / BearSSL path, the GitHub redirect, or a real ESP8266
reading the full prod manifest (that read is covered by the manifest size assertion in the workflows and by the heap-gate marker above).

## 5. Decide (offline, reads the capture only; never prints a key, not even its tail)

```
python3 -I tools/bench/headless_gate.py analyze <dir>/<board>-lan-a.log --profile esp32   --mode ota --from <from> --to <to> --lab-baseline
python3 -I tools/bench/headless_gate.py analyze <dir>/<board>-lan-a.log --profile esp8266 --mode ota --from <from> --to <to> --lab-baseline
```
`--from` and `--to` have no default (a stale default would judge the wrong release); `--mode boot` needs `--to` only. In `--mode ota` the FIRST
boot in the captures must run `<from>`; with `--lab-baseline` it must also print `[serial] ready` (a lab image; a capture made with `--set-ota-url` asks
for it by itself, its header says `set_ota_url=yes`): otherwise the gate fails with the reason and points at the active-slot check of step 2 (the baseline
write went to the wrong app slot, or the board is not a lab build, or the capture missed the boot). The lab check is NOT asked for a prod-like
baseline: the `esp8266_test` canary of RUNBOOK step 4 has no `[serial] ready`, so its analyze line has no `--lab-baseline`. `--profile esp32c3`
for the C3 (no display lines allowed). The gate also requires exactly one `ota: applied` line and exactly one boot of the new image after it,
and any rollback / strike / abort line after the update fails (case-insensitive; the pattern list is derived from every `ota:` string of
`ota_client.cpp` / `ota_boot_flow.cpp` and pinned by `headless_gate.py selftest`, which greps the sources). Several captures can be given in
time order (`analyze before.log after.log`). Exit 0 = PASS, 1 = a check failed (the line says which), 2 = unreadable file or missing version.

**What the gate needs AFTER the confirmation (review B11 F1-F4).**
* the row `the boot goes on after the confirmation`: >= 5 `[health]` lines with strictly rising uptime, spanning >= 120 s, in the same boot after the first
  `ota: <to> confirmed` line (why 5 / 120 s: step 4). Real captures that end at the confirmation FAIL it; that is correct. The three lab captures of the
  0.4.34 -> 0.4.35 bench (`esp8266-lan.log`, `wroom-clean-c.log`, `wroom-clean-d.log`) and the fixture `test/fixtures/esp8266_ota_bench_0.4.34_to_0.4.35.log` are
  REAL and end at that line, so `esp8266-lan.log` and `wroom-clean-d.log` FAIL exactly this one row (`RESULT FAIL (28 / 42 checks, 1 failed)`; the other rows still
  pass) and `wroom-clean-c.log` also FAILs the two install-attempt rows it always failed (a strike-cleared re-run, never a first-OTA proof). The extended copy of the fixture used by `headless_gate.py selftest`
  (8 more `[health]` lines appended) is SYNTHETIC and only shows that the tool passes a capture that does have the window. The release gate re-captures with the bytes
  of the CI draft, using the fixed `capture`, and judges that capture; the old PASS lines are not release evidence;
* the row `nothing after the confirmation is a boot or a fault`: no FRY banner, ROM `rst:` / `ets Jan 8 2013` / `rst cause:` line, `[boot] reset_reason=`,
  `[boot] ready`, `[serial] ready`, and no panic text, in the last boot after that line;
* the row `one boot after the apply, counted from independent signals`: a boot is not only a banner (a banner can be eaten by noise). After
  `ota: applied <to>` each of the six signals (FRY banner, ROM reset line, ROM `ets` line, `[boot] reset_reason=`, `[boot] ready`, `[serial] ready`) may appear AT
  MOST ONCE; a second one of any of them is a second, hidden boot and FAILs, even if the banner count says one;
* the row `no panic / Guru Meditation / exception / watchdog / brownout / stack / heap / assert line` (the fault list `FAULT` in `headless_gate.py`) covers the ESP32
  (`Guru Meditation`, `panic`, `abort()`, `Backtrace:`, `task_wdt`, `Task watchdog got triggered`, `Interrupt wdt timeout`, `Brownout detector`, `CORRUPT HEAP`,
  `stack overflow` / `Stack canary` / `Stack smashing`, `assert failed`, `heap_caps_*: Failed to allocate`, `LoadProhibited` / `StoreProhibited` / `InstrFetchProhibited` /
  `IllegalInstruction` / `LoadStoreError` / `IntegerDivideByZero`, `Unhandled debug exception`) and the ESP8266 (`Exception (n):`, `Fatal exception`, `Soft WDT reset`,
  `wdt reset`, `epc1=0x`, `>>>stack>>>`); a ROM `rst cause:` / `rst:0x..` line after the confirmation is a boot signal and FAILs the row above, whatever the cause;
* the ESP32 row `every reset after the first boot is the planned software restart (SW_CPU_RESET) after `ota: applied`, one per boot, none after the last banner` reads
  EVERY `rst:0x.. (REASON)` line of the capture (no 12-line window around the banner): each boot but the last ends with exactly one `SW_CPU_RESET` after its
  `ota: applied`, and the last boot has none; any other reason (an unknown one included) FAILs.

What PASS means for the headless WROOM (all from the firmware's own lines): OTA check/apply/confirm; identical chip, mac and
masked key on every boot (the key is never printed); `wifi connected`, `api: registered ... token=present`, `poc: ... put=2xx lease=true`,
`wg: handshake ok`, `socks5: relay listening <ip>:1080` after the OTA (the ESP32 / C3 line; the ESP8266 prints `socks5: listening :1080` and its profile
does not ask for it; every marker is the printf format of a firmware source literal, pinned by `headless_gate.py selftest`, which greps the sources); >= 6 consecutive `[health]` lines with `vpn=up`, uptime rising, `relayed`
non-decreasing; no panic / watchdog line and no reset other than the planned software restart; and for the display: one
`[ui] probe stored_preset=0 mode=0 preset=none panel=none ...` line per boot, the `[ui] mode=NONE ... sda=- scl=- ...` line,
`no display - UI off, zero polling`, NO `[ui] probe raw`, no preset-stored restart, a `scope=I2cDefault pins=21,22 idle=1 recover=0`
(boots that still probe) or `scope=Off(cached) pins=- idle=- recover=0` (later boots) suffix, and a probe `ms=` no larger than before
(+2 ms jitter). Limit to state in the report: there is no logic analyser on the bench, so "no new GPIO activity" rests on the host tests,
the `scope=... recover=0` line and `ms=`. The ESP8266 profile has no display lines and no rollback; its crash banners are matched by text
(`Soft WDT reset`, `Fatal exception`, `Exception (n):`, `wdt reset`), and the gate also fails on a second boot of the new image.
**ESP8266 boot noise.** The ROM prints its boot text at 74880 baud, and it lands on the same line as the first bytes of the banner: the `FRY boot ` prefix
can arrive garbled (`...FD<noise> v0.4.35 chip=ESP8266 mac=<mac> minerkey=<masked>`; real capture: `test/fixtures/esp8266_ota_bench_0.4.34_to_0.4.35.log`).
The gate counts such a line as a boot banner only when version, chip, a full mac and the masked key are intact AND the very next line is the clean
`[boot] reset_reason=N` line the firmware prints right after the banner; a cut-short tail, a tail followed by anything else, a tail glued to a word, or a
reset_reason line with no banner is no boot, and a `[boot] reset_reason=` line without a banner of its own (a boot hidden by noise) fails the row
`every [boot] reset_reason= line has a boot banner of its own`. Two boots of the new image, noisy or not, still fail "exactly once".

**Bench topology `wg1`.** The bench boards deliberately keep a non-production `apiBase` in NVS, pointing at the WG1 provisioning service, which
answers the `register` call with 404 (the production fleet registers normally). With `--bench-topology wg1` the gate stops asking for what that topology
cannot give: `api: registered ... token=present` and `poc: ... put=2xx lease=true` (and the PoC-before-the-OTA row) are printed as `N/A` lines,
counted in the RESULT line as "reported N/A", never as PASS. In their place it requires an IDENTICAL register outcome on the old and the new boot (the
same `api: register rejected http=N` / `registration failed ... http=N` / `registered`, same http code), and, as always, `wg: handshake ok`,
`socks5: relay listening`, >= 6 consecutive `[health]` lines with `vpn=up`, and the confirmation. Everything else (rollback lines, resets, display
lines) is judged as before; the default without the option is unchanged. **A wg1-topology run is NOT proof of hwapi registration**: the RESULT line says
so, and registration against the real hardwareapi has to be shown separately (RUNBOOK step 3 on a registered board, the step 4 canary). The topology
applies to EVERY profile, the ESP8266 one included: its bench board keeps the same WG1 `apiBase` (`api: register rejected http=404 detail=12`,
`poc: slot=99 put=404 lease=false`, `vpn=up`; the ESP8266 profile asks for no `wg:` / `socks5:` line). One limit is enforced by the tool: the N/A rows apply
only while NO boot of the capture shows `api: registered`; a capture in which the board DID register is judged like any other (token, PoC, PoC before the
OTA), so a token or PoC regression cannot hide behind the flag. Example:
```
python3 -I tools/bench/headless_gate.py analyze <dir>/<board>-lan-a.log --profile esp32 --mode ota --from <from> --to <to> --lab-baseline --bench-topology wg1
```

## 6. Negative controls (a zero needs a control)

* Detector control: capture the CYD (it has `dispMode=3`, no key, no OTA) across one boot, then
  `python3 -I tools/bench/headless_gate.py control <cyd capture>`. It must print `RESULT PASS`: the `[ui] probe raw` line and
  `sck=14 mosi=13 miso=12 cs=15 dc=2` are visible to the grep, so their absence on the WROOM means something.
  (The CYD stays a USB app-only target: no miner key, so it never OTAs.)
* Mutant control: a lab image built with the idle check removed (`lib/fry_ui/display_probe.cpp`, delete the `if (idle) return true;` line in
  `i2cOpen`) and flashed app-only (into the ACTIVE slot, step 2) to the headless WROOM must show `recover=` above 0 in the scope line, and
  `headless_gate.py analyze --mode boot` must then FAIL on `recover=0`. Never serve or ship such an image.
  `headless_gate.py selftest` already proves the gate flips on `recover=3`, `idle=0`, `[ui] probe raw`, `stored_preset=4`, a SPI scope.

## 7. Prod-parity step and clean-up (the lab board must not be left on a LAN URL)

1. Restore the compiled default manifest URL (releases/latest/download/manifest.json) on the board:
   `python3 -I tools/bench/headless_gate.py capture <port> <file> --set-ota-url "" --seconds 60`. This needs a LAB image on the board.
   **After the release gate of RUNBOOK step 3 the board runs the draft's PROD image, which has no `set_ota_url`**: first re-flash the
   `<from>` (or `<to>`) lab image (`write_flash 0x0 <lab image>/firmware.bin` for the ESP8266; for the ESP32 app-only at the offset `ota_slot.py` prints for a FRESH read of
   the dumps of step 2, because the OTA that just ran flipped the active slot), then send
   `set_ota_url ""` as above. Do not leave a bench board holding a plain-http LAN URL.
2. App-only write of the exact PROD candidate, NVS untouched (an app-only write is NVS-equivalent to OTA: OTA touches only the app slot and
   otadata): read the active slot first (step 2, fresh dumps), then
   `esptool --chip esp32 --port <port> --baud 460800 write_flash <active_offset> <prod image>/firmware.bin`
   (esp8266: `write_flash 0x0 <prod image>/firmware.bin`). Then `analyze ... --mode boot --to <to> --profile esp32`
   on the capture of that boot; compare `esptool read_flash 0x9000 0x5000` before/after by namespace names and the `fry_ui` keys only
   (headless: namespace absent before and after), never by value.
3. Stop the server (Ctrl-C, or it ends at `--max-seconds` / after the download).
