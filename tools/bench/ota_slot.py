#!/usr/bin/env python3
"""Which app slot does an ESP32 boot? Read-only helper for app-only writes on the bench (standard library only; never touches a board).

An ESP32 that has taken an over-the-air update boots the OTHER app slot: otadata holds a sequence number, and the active slot is
(seq - 1) % <number of ota_N app partitions> (ota_0 = app0 at 0x10000, ota_1 = app1 at 0x1f0000 in min_spiffs.csv). Writing a candidate to
0x10000 "app-only" lands in the INACTIVE slot of such a board, which keeps running the old image (found on the bench, 0.4.35). Every OTA flips
the active slot, so the answer must be re-read before EVERY app-only write.

  esptool --chip esp32 --port <port> read_flash 0x8000 0xC00  <dir>/ptable.bin     # read-only: the partition table
  esptool --chip esp32 --port <port> read_flash 0xE000 0x2000 <dir>/otadata.bin    # read-only: the two otadata sectors
  python3 tools/bench/ota_slot.py --table <dir>/ptable.bin --otadata <dir>/otadata.bin [--offset-only]
  esptool --chip esp32 --port <port> --baud 460800 write_flash <active_offset> <image>/firmware.bin     # app only
  python3 tools/bench/ota_slot.py --selftest

Never erase or write otadata (0xE000) or NVS (0x9000): the miner key lives in NVS and otadata is the board's boot state.

How the active slot is derived (ESP-IDF bootloader rules, from the partition table and the two 4 KiB otadata sectors):
  * an otadata entry is {u32 seq, u8 label[20], u32 state, u32 crc}; it counts only if seq != 0xFFFFFFFF and
    crc == crc32(seq, init 0xFFFFFFFF) (zlib.crc32 of the 4 seq bytes with start value 0xFFFFFFFF, the form esp-idf and otatool use);
  * of the entries that count, the NEWER one wins exactly as the bootloader decides it (esp-idf bootloader_common_get_active_otadata): with both sectors
    counting, sector 0 wins only if (int32)(seq0 - seq1) > 0, so EQUAL seqs pick sector 1 and a wrapped counter still orders; the slot is
    ((seq - 1) mod 2^32) % number of ota_N partitions, taken from the table (C unsigned arithmetic: seq 0 with 3 slots is ota_0, not ota_2).
    The IDF sources are not in this repository: the selftest pins this rule, it does not prove it against the bootloader;
  * both sectors blank (the board never OTA'd): the bootloader boots the factory app if the table has one, else ota_0 (basis=default);
  * otadata that is NOT blank but has no entry with a valid CRC (corrupt, or a bad read): the boot state is unknown, so REFUSE (exit 3),
    never "ota_0" - a board in that state may not even boot, and the owner restores otadata, never the bench;
  * the answer is only safe to write to when the state is VALID or UNDEFINED. NEW, PENDING_VERIFY, INVALID and ABORTED mean the board is
    on probation or rolling back: the tool exits 3 (REFUSE) - let the image confirm, or re-read after a boot.
Exit codes: 0 = active slot printed and safe to write; 2 = unreadable or malformed dumps (nothing is guessed); 3 = REFUSE (state above).
A REFUSE prints NOTHING on stdout (no `active_offset=` line a script could parse and write to): the reason and the facts go to stderr.
"""
import argparse
import hashlib
import io
import os
import struct
import sys
import tempfile
import zlib

TABLE_LEN = 0xC00  # read_flash 0x8000 0xC00: 96 entries of 32 bytes (the last is the MD5 entry or blank)
OTADATA_LEN = 0x2000  # two 4 KiB sectors
OTADATA_SECTOR = 0x1000
OTADATA_OFFSET = 0xE000
ENTRY = 32
MAGIC = b"\xaa\x50"
MD5_MAGIC = b"\xeb\xeb"
TYPE_APP, TYPE_DATA = 0, 1
SUB_FACTORY, SUB_OTA_FIRST, SUB_OTA_LAST, SUB_DATA_OTA = 0x00, 0x10, 0x1F, 0x00
BLANK = 0xFFFFFFFF
STATES = {0: "NEW", 1: "PENDING_VERIFY", 2: "VALID", 3: "INVALID", 4: "ABORTED", BLANK: "UNDEFINED"}
WRITABLE_STATES = (2, BLANK)  # VALID, UNDEFINED


class SlotError(Exception):
    """The dumps are not what the documented read_flash commands produce: nothing is guessed (exit 2)."""


def otadata_crc(seq):
    return zlib.crc32(struct.pack("<I", seq), 0xFFFFFFFF) & 0xFFFFFFFF


def parse_table(data):
    """-> list of dict(type, subtype, offset, size, label). Verifies the length, the magic of every entry and the MD5 entry if present."""
    if len(data) != TABLE_LEN:
        raise SlotError("partition table dump is %d bytes, expected %d (esptool read_flash 0x8000 0xC00)" % (len(data), TABLE_LEN))
    parts = []
    for i in range(0, TABLE_LEN, ENTRY):
        e = data[i:i + ENTRY]
        if e == b"\xff" * ENTRY:
            break
        if e[:2] == MD5_MAGIC:
            if hashlib.md5(data[:i]).digest() != e[16:32]:
                raise SlotError("partition table MD5 entry does not match the entries before it (corrupt dump, or not a table)")
            break
        if e[:2] != MAGIC:
            raise SlotError("partition table entry %d has magic %s, expected aa50 (is this a dump of 0x8000?)" % (i // ENTRY, e[:2].hex()))
        _, ptype, sub, offset, size, label, _flags = struct.unpack("<2sBBII16sI", e)
        parts.append(dict(type=ptype, subtype=sub, offset=offset, size=size, label=label.split(b"\0", 1)[0].decode("ascii", "replace")))
    if not parts:
        raise SlotError("the partition table dump holds no entry (blank flash at 0x8000?)")
    return parts


def parse_otadata(data):
    """-> two dicts per sector: seq, state, valid (counts for the bootloader), blank."""
    if len(data) != OTADATA_LEN:
        raise SlotError("otadata dump is %d bytes, expected %d (esptool read_flash 0xE000 0x2000)" % (len(data), OTADATA_LEN))
    out = []
    for s in range(2):
        raw = data[s * OTADATA_SECTOR:s * OTADATA_SECTOR + ENTRY]
        seq, _label, state, crc = struct.unpack("<I20sII", raw)
        out.append(dict(seq=seq, state=state, blank=raw == b"\xff" * ENTRY, valid=seq != BLANK and crc == otadata_crc(seq)))
    return out


def active_slot(table, otadata, otadata_offset=OTADATA_OFFSET):
    """-> dict(offset, label, slot, basis, seq, state, sector, refuse, note). Raises SlotError when the inputs cannot be trusted."""
    apps = sorted((p for p in table if p["type"] == TYPE_APP and SUB_OTA_FIRST <= p["subtype"] <= SUB_OTA_LAST), key=lambda p: p["subtype"])
    factory = next((p for p in table if p["type"] == TYPE_APP and p["subtype"] == SUB_FACTORY), None)
    od_part = next((p for p in table if p["type"] == TYPE_DATA and p["subtype"] == SUB_DATA_OTA), None)
    if not apps and factory is None:
        raise SlotError("the partition table has no app partition")

    def pick(p, basis, **kw):
        slot = "factory" if p["subtype"] == SUB_FACTORY else "ota_%d" % (p["subtype"] - SUB_OTA_FIRST)
        r = dict(offset=p["offset"], label=p["label"], slot=slot, basis=basis, seq=None, state=None, sector=None, refuse=None, note=None)
        r.update(kw)
        return r

    if od_part is None:
        return pick(factory or apps[0], "no-otadata", note="the table has no otadata partition: the bootloader boots %s" % ("the factory app" if factory else "ota_0"))
    if od_part["offset"] != otadata_offset or od_part["size"] != OTADATA_LEN:
        raise SlotError("the table puts otadata at 0x%x size 0x%x, the dump is of 0x%x size 0x%x: dump the table's region instead (--otadata-offset)"
                        % (od_part["offset"], od_part["size"], otadata_offset, OTADATA_LEN))
    if not apps:
        raise SlotError("the table has otadata but no ota_N app partition")
    counted = [(e, s) for s, e in enumerate(otadata) if e["valid"]]
    if not counted:
        target = factory or apps[0]
        if all(e["blank"] for e in otadata):
            return pick(target, "default", note="otadata is blank (never OTA'd): the bootloader boots %s" % ("the factory app" if factory else "ota_0"))
        return pick(target, "corrupt-otadata", refuse="otadata is not blank but no entry has a valid CRC (corrupt, or a bad read): the boot state is unknown, so no slot is "
                    "named. Power-cycle and read the dumps again; if it stays like this the owner restores otadata - never erase or write it from the bench")
    best, sector = counted[0]
    if len(counted) == 2:  # the bootloader's rule: sector 0 only when the 32-bit difference seq0 - seq1 is positive as a signed number; equal seqs pick sector 1
        diff = (counted[0][0]["seq"] - counted[1][0]["seq"]) & 0xFFFFFFFF
        best, sector = counted[0] if 0 < diff < 0x80000000 else counted[1]
    idx = ((best["seq"] - 1) & 0xFFFFFFFF) % len(apps)
    part = apps[idx]
    state = STATES.get(best["state"], "0x%x" % best["state"])
    refuse = None
    if best["state"] not in WRITABLE_STATES:
        refuse = ("otadata state is %s: the image is not confirmed (or was rejected). Let it confirm or roll back, power-cycle, read the dumps again; "
                  "do not write now" % state)
    return pick(part, "otadata", seq=best["seq"], state=state, sector=sector, refuse=refuse)


def describe(r):
    return "active_offset=0x%x label=%s slot=%s seq=%s state=%s otadata_sector=%s basis=%s" % (
        r["offset"], r["label"], r["slot"], "-" if r["seq"] is None else r["seq"], r["state"] or "-", "-" if r["sector"] is None else r["sector"], r["basis"])


def run(a):
    try:
        with open(a.table, "rb") as f:
            tdata = f.read()
        with open(a.otadata, "rb") as f:
            odata = f.read()
    except OSError as e:
        print("ota_slot: cannot read a dump: %s" % e, file=sys.stderr)
        return 2
    try:
        r = active_slot(parse_table(tdata), parse_otadata(odata), a.otadata_offset)
    except SlotError as e:
        print("ota_slot: %s" % e, file=sys.stderr)
        return 2
    if r["refuse"]:
        print("ota_slot: REFUSE: %s" % r["refuse"], file=sys.stderr)
        print("ota_slot: facts: slot=%s seq=%s state=%s otadata_sector=%s basis=%s (no offset is printed on a refusal)"
              % (r["slot"], "-" if r["seq"] is None else r["seq"], r["state"] or "-", "-" if r["sector"] is None else r["sector"], r["basis"]), file=sys.stderr)
        return 3
    if r["note"]:
        print("ota_slot: note: %s" % r["note"], file=sys.stderr)
    print("0x%x" % r["offset"] if a.offset_only else describe(r))
    return 0


# ----------------------------------------------------------------------------------------------------------------- selftest
def build_table(entries, md5=True):
    """entries: (type, subtype, offset, size, label). Written the way gen_esp32part.py does: entries, then the MD5 entry, then 0xFF."""
    body = b"".join(struct.pack("<2sBBII16sI", MAGIC, t, s, o, z, lab.encode().ljust(16, b"\0"), 0) for t, s, o, z, lab in entries)
    if md5:
        body += MD5_MAGIC + b"\xff" * 14 + hashlib.md5(body).digest()
    return body + b"\xff" * (TABLE_LEN - len(body))


MIN_SPIFFS = [(1, 2, 0x9000, 0x5000, "nvs"), (1, 0, 0xE000, 0x2000, "otadata"), (0, 0x10, 0x10000, 0x1E0000, "app0"), (0, 0x11, 0x1F0000, 0x1E0000, "app1"),
              (1, 0x82, 0x3D0000, 0x20000, "spiffs"), (1, 3, 0x3F0000, 0x10000, "coredump")]
FACTORY = [(1, 2, 0x9000, 0x5000, "nvs"), (1, 0, 0xE000, 0x2000, "otadata"), (0, 0x00, 0x10000, 0x100000, "factory"), (0, 0x10, 0x110000, 0x100000, "ota_0"),
           (0, 0x11, 0x210000, 0x100000, "ota_1")]
THREE = [(1, 2, 0x9000, 0x5000, "nvs"), (1, 0, 0xE000, 0x2000, "otadata"), (0, 0x10, 0x10000, 0x100000, "a0"), (0, 0x11, 0x110000, 0x100000, "a1"),
         (0, 0x12, 0x210000, 0x100000, "a2")]
NO_OTADATA = [(1, 2, 0x9000, 0x5000, "nvs"), (0, 0x00, 0x10000, 0x100000, "factory")]


def sector(seq, state=2, crc=None):
    """One 4 KiB otadata sector; seq None = erased."""
    if seq is None:
        return b"\xff" * OTADATA_SECTOR
    return struct.pack("<I20sII", seq, b"\xff" * 20, state, otadata_crc(seq) if crc is None else crc) + b"\xff" * (OTADATA_SECTOR - ENTRY)


def selftest():
    bad = 0

    def report(name, ok, detail=""):
        nonlocal bad
        print("%s selftest: %s%s" % ("PASS" if ok else "FAIL", name, "" if ok else " - " + str(detail)))
        bad += 0 if ok else 1

    def slot(table, s0, s1):
        return active_slot(parse_table(build_table(table)), parse_otadata(s0 + s1))

    def refused(fn):
        try:
            fn()
        except SlotError as e:
            return str(e)
        return None

    report("otadata crc of seq 1 / 2 is the esp-idf value (4743989a / 55f63774)", (otadata_crc(1), otadata_crc(2)) == (0x4743989A, 0x55F63774), hex(otadata_crc(1)))
    t = parse_table(build_table(MIN_SPIFFS))
    report("min_spiffs table: app0 0x10000, app1 0x1f0000, otadata 0xe000 size 0x2000",
           {p["label"]: (p["offset"], p["size"]) for p in t if p["label"] in ("app0", "app1", "otadata")} ==
           {"app0": (0x10000, 0x1E0000), "app1": (0x1F0000, 0x1E0000), "otadata": (0xE000, 0x2000)}, t)
    report("a table without the MD5 entry parses as well", len(parse_table(build_table(MIN_SPIFFS, md5=False))) == len(MIN_SPIFFS))

    r = slot(MIN_SPIFFS, sector(1), sector(None))
    report("seq 1 (sector 0, VALID) -> app0 0x10000", (r["offset"], r["label"], r["seq"], r["state"], r["sector"], r["basis"], r["refuse"]) == (0x10000, "app0", 1, "VALID", 0, "otadata", None), r)
    r = slot(MIN_SPIFFS, sector(1), sector(2))
    report("seq 1 + seq 2 (the board that OTA'd once, state VALID) -> app1 0x1f0000, NOT 0x10000 (the bench incident)",
           (r["offset"], r["label"], r["seq"], r["state"], r["sector"], r["refuse"]) == (0x1F0000, "app1", 2, "VALID", 1, None), r)
    r = slot(MIN_SPIFFS, sector(None), sector(2))
    report("seq 2 alone in sector 1 -> app1", r["offset"] == 0x1F0000, r)
    r = slot(MIN_SPIFFS, sector(3), sector(2))
    report("seq 3 in sector 0 beats seq 2 in sector 1: (3-1)%2 = 0 -> app0 (the highest seq wins, not the sector order)", (r["offset"], r["sector"]) == (0x10000, 0), r)
    r = slot(MIN_SPIFFS, sector(3), sector(4))
    report("seq 4 -> app1 again (every OTA flips the slot)", r["offset"] == 0x1F0000, r)

    r = slot(MIN_SPIFFS, sector(None), sector(None))
    report("blank otadata (never OTA'd) -> default ota_0 app0 0x10000, basis=default", (r["offset"], r["basis"], r["seq"], r["refuse"]) == (0x10000, "default", None, None) and "blank" in r["note"], r)
    r = slot(FACTORY, sector(None), sector(None))
    report("blank otadata with a factory app in the table -> the factory app", (r["offset"], r["slot"], r["basis"]) == (0x10000, "factory", "default"), r)
    r = slot(MIN_SPIFFS, sector(2, crc=0x12345678), sector(None))
    report("a lone entry with a bad CRC is not blank and not valid -> REFUSE (corrupt otadata), not ota_0", (r["basis"], r["refuse"] is not None) == ("corrupt-otadata", True) and "no entry has a valid CRC" in r["refuse"], r)
    r = slot(MIN_SPIFFS, sector(1), sector(2, crc=0))
    report("the NEWEST entry has a bad CRC: it is ignored, the older valid one (seq 1 -> app0) decides", (r["offset"], r["seq"], r["sector"]) == (0x10000, 1, 0), r)
    r = slot(MIN_SPIFFS, sector(5, crc=0), sector(None))
    report("seq 5 with a wrong CRC is no entry at all: REFUSE (not app0 by (5-1)%2, not the default)", r["basis"] == "corrupt-otadata" and r["refuse"] is not None, r)
    r = slot(FACTORY, sector(2, crc=0x12345678), sector(None))
    report("corrupt otadata is REFUSED with a factory app in the table too", r["basis"] == "corrupt-otadata" and r["refuse"] is not None, r)
    r = slot(MIN_SPIFFS, sector(2, crc=0), sector(7, crc=0))
    report("two corrupt entries (neither valid) -> REFUSE", r["refuse"] is not None, r)
    r = slot(MIN_SPIFFS, b"\x00" * OTADATA_SECTOR, sector(None))
    report("a sector of zeros next to a blank one is not blank -> REFUSE", r["refuse"] is not None and r["basis"] == "corrupt-otadata", r)
    r = slot(MIN_SPIFFS, sector(None), sector(None))
    report("control: two blank sectors still give the default (no refusal)", r["refuse"] is None and r["basis"] == "default", r)

    for st, name in ((0, "NEW"), (1, "PENDING_VERIFY"), (3, "INVALID"), (4, "ABORTED")):
        r = slot(MIN_SPIFFS, sector(1), sector(2, state=st))
        report("state %s on the newest entry -> REFUSE (slot facts still reported: app1)" % name, r["refuse"] is not None and name in r["refuse"] and r["offset"] == 0x1F0000, r)
    r = slot(MIN_SPIFFS, sector(1), sector(2, state=BLANK))
    report("state UNDEFINED (0xffffffff) with a valid CRC is writable", r["refuse"] is None and r["state"] == "UNDEFINED" and r["offset"] == 0x1F0000, r)

    r = slot(THREE, sector(3), sector(None))
    report("three ota slots: seq 3 -> a2 0x210000", (r["offset"], r["slot"]) == (0x210000, "ota_2"), r)
    r = slot(THREE, sector(None), sector(4))
    report("three ota slots: seq 4 wraps to a0 0x10000", (r["offset"], r["slot"]) == (0x10000, "ota_0"), r)
    # the bootloader's C semantics (review B9 F5): equal seqs pick sector 1, the 32-bit signed difference orders a wrapped counter, (seq - 1) is unsigned
    r = slot(MIN_SPIFFS, sector(2, state=0), sector(2, state=2))
    report("equal seq in both sectors: sector 1 wins (the bootloader's (int32)(seq0 - seq1) > 0 is false) -> its state VALID is judged, writable, app1",
           (r["sector"], r["state"], r["offset"], r["refuse"]) == (1, "VALID", 0x1F0000, None), r)
    r = slot(MIN_SPIFFS, sector(2, state=2), sector(2, state=0))
    report("equal seq, sector 0 VALID and sector 1 NEW: sector 1 wins, its state NEW is judged -> REFUSE (the tie-break decides the writable question)",
           (r["sector"], r["state"], r["offset"]) == (1, "NEW", 0x1F0000) and r["refuse"] is not None and "NEW" in r["refuse"], r)
    r = slot(MIN_SPIFFS, sector(1), sector(0xFFFFFFFE))
    report("a wrapped counter: seq 1 in sector 0 is NEWER than seq 0xFFFFFFFE in sector 1 ((int32)(1 - 0xFFFFFFFE) = 3 > 0) -> sector 0, app0",
           (r["sector"], r["seq"], r["offset"]) == (0, 1, 0x10000), r)
    r = slot(MIN_SPIFFS, sector(0xFFFFFFFE), sector(1))
    report("a wrapped counter, mirrored: sector 1 (seq 1) is newer than sector 0 (seq 0xFFFFFFFE) -> sector 1, app0",
           (r["sector"], r["seq"], r["offset"]) == (1, 1, 0x10000), r)
    r = slot(THREE, sector(0), sector(None))
    report("three ota slots, seq 0 (valid CRC): ((0 - 1) mod 2^32) % 3 = 0 in C -> a0 0x10000 (a Python (0 - 1) % 3 would say a2)", (r["offset"], r["slot"]) == (0x10000, "ota_0"), r)
    r = slot(MIN_SPIFFS, sector(0), sector(None))
    report("two ota slots, seq 0: 0xFFFFFFFF % 2 = 1 -> app1 0x1f0000", r["offset"] == 0x1F0000, r)
    r = slot(NO_OTADATA, sector(None), sector(None))
    report("a table without an otadata partition -> the factory app, basis=no-otadata", (r["offset"], r["basis"]) == (0x10000, "no-otadata"), r)

    # malformed input is an error, never a guess
    report("a table dump of the wrong length is refused", refused(lambda: parse_table(build_table(MIN_SPIFFS)[:0x400])) is not None)
    report("a table dump that is all 0xff (blank flash) is refused", refused(lambda: parse_table(b"\xff" * TABLE_LEN)) is not None)
    report("a table dump of zeros (bad magic) is refused", "magic" in (refused(lambda: parse_table(b"\0" * TABLE_LEN)) or ""))
    tampered = bytearray(build_table(MIN_SPIFFS))
    tampered[8] ^= 0x01  # a size byte of entry 0: the MD5 entry no longer matches
    report("a table whose MD5 entry does not match is refused", "MD5" in (refused(lambda: parse_table(bytes(tampered))) or ""))
    report("an otadata dump of one sector is refused", refused(lambda: parse_otadata(sector(1))) is not None)
    report("a table that puts otadata elsewhere than the dumped 0xe000 is refused",
           "otadata at 0xd000" in (refused(lambda: active_slot(parse_table(build_table([(1, 0, 0xD000, 0x2000, "otadata"), (0, 0x10, 0x10000, 0x1E0000, "app0")])),
                                                               parse_otadata(sector(1) + sector(2)))) or ""))
    report("a table with no app partition is refused", refused(lambda: active_slot(parse_table(build_table([(1, 0, 0xE000, 0x2000, "otadata")])), parse_otadata(sector(1) + sector(2)))) is not None)

    # the command line: exit codes and what goes to stdout (an `--offset-only` caller must never capture anything on a refusal)
    with tempfile.TemporaryDirectory(prefix="ota-slot-selftest-") as td:
        def put(name, data):
            p = os.path.join(td, name)
            with open(p, "wb") as f:
                f.write(data)
            return p

        tp = put("ptable.bin", build_table(MIN_SPIFFS))
        ok_od = put("od-ok.bin", sector(1) + sector(2))
        busy_od = put("od-busy.bin", sector(1) + sector(2, state=1))

        def cli(*args):
            out, err = io.StringIO(), io.StringIO()
            old = sys.stdout, sys.stderr
            sys.stdout, sys.stderr = out, err
            try:
                code = main(list(args))
            finally:
                sys.stdout, sys.stderr = old
            return code, out.getvalue(), err.getvalue()

        code, out, err = cli("--table", tp, "--otadata", ok_od)
        report("cli: seq 2 prints the facts line, exit 0", code == 0 and out.startswith("active_offset=0x1f0000 label=app1 slot=ota_1 seq=2 state=VALID otadata_sector=1 basis=otadata"), (code, out, err))
        code, out, err = cli("--table", tp, "--otadata", ok_od, "--offset-only")
        report("cli: --offset-only prints exactly the offset", (code, out) == (0, "0x1f0000\n"), (code, out, err))
        code, out, err = cli("--table", tp, "--otadata", busy_od, "--offset-only")
        report("cli: a REFUSE exits 3 and prints nothing on stdout under --offset-only (nothing to capture into a write command)", code == 3 and out == "" and "REFUSE" in err, (code, out, err))
        code, out, err = cli("--table", tp, "--otadata", busy_od)
        report("cli: a REFUSE without --offset-only exits 3 and prints NOTHING on stdout (no active_offset= line to parse); the reason and the facts are on stderr",
               code == 3 and out == "" and "active_offset" not in out and "REFUSE" in err and "state=PENDING_VERIFY" in err and "0x1f0000" not in err, (code, out, err))
        code, out, err = cli("--table", tp, "--otadata", put("od-garbage.bin", b"\x00" * OTADATA_LEN))
        report("cli: corrupt (non-blank, all invalid) otadata exits 3, nothing on stdout, the reason says corrupt", code == 3 and out == "" and "not blank" in err and "no entry has a valid CRC" in err, (code, out, err))
        code, out, err = cli("--table", tp, "--otadata", put("od-garbage2.bin", b"\x00" * OTADATA_LEN), "--offset-only")
        report("cli: ... also with --offset-only (nothing to capture into a write command)", code == 3 and out == "", (code, out, err))
        code, out, err = cli("--table", tp, "--otadata", put("od-short.bin", sector(1)))
        report("cli: a malformed dump exits 2 with a message, no offset", code == 2 and out == "" and "otadata dump" in err, (code, out, err))
        code, out, err = cli("--table", os.path.join(td, "missing.bin"), "--otadata", ok_od)
        report("cli: a missing file exits 2", code == 2 and out == "", (code, out, err))
        code, out, err = cli("--table", tp, "--otadata", put("od-blank.bin", sector(None) + sector(None)), "--offset-only")
        report("cli: blank otadata -> 0x10000, exit 0, the note goes to stderr only", (code, out) == (0, "0x10000\n") and "blank" in err, (code, out, err))
    print("selftest %s" % ("FAILED" if bad else "OK"))
    return 1 if bad else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="Print the app slot an ESP32 boots, from read_flash dumps of the partition table and otadata (read-only).")
    ap.add_argument("--table", help="dump of 0x8000..+0xC00")
    ap.add_argument("--otadata", help="dump of 0xE000..+0x2000")
    ap.add_argument("--otadata-offset", type=lambda s: int(s, 0), default=OTADATA_OFFSET, help="where the otadata dump was read (default 0xE000)")
    ap.add_argument("--offset-only", action="store_true", help="print only the offset (0x...) on stdout; a refusal prints nothing there")
    ap.add_argument("--selftest", action="store_true", help="offline self-test with fixture dumps")
    a = ap.parse_args(argv)
    if a.selftest:
        return selftest()
    if not a.table or not a.otadata:
        ap.error("--table and --otadata are required (or --selftest)")
    return run(a)


if __name__ == "__main__":
    sys.exit(main())
