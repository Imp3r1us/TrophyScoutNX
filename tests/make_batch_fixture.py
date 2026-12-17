#!/usr/bin/env python3
"""Synthetic input for the batch pipeline test (tests/batch_test.sh). Usage: make_batch_fixture.py <test.nso> <dir>

<dir>/games/0100000000001000/  the synthetic NSO (tests/make_test_nso.py), info.txt, three save snapshots, validation.txt
<dir>/games/0100000000002000/  main = random bytes (unsupported format)
<dir>/games/0100000000003000/  no main at all
<dir>/games/0100000000004000/  main.nso with an NSO0 magic but a corrupted body (the main stage fails)
<dir>/lists/                   a Steam-style list (by file name), a PS4-style list (by tid header), a list that only
                               shares the title (rejected) and one whose tid names another game (rejected)
No game data: everything here is made up."""
import gzip
import json
import os
import random
import shutil
import struct
import sys

nso, root = sys.argv[1], sys.argv[2]
rnd = random.Random(1234)


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data if isinstance(data, bytes) else data.encode("utf-8"))


g1 = os.path.join(root, "games", "0100000000001000")
os.makedirs(g1, exist_ok=True)
shutil.copy(nso, os.path.join(g1, "main_copy.nso"))
write(os.path.join(g1, "info.txt"), "title: Test Game One\nversion: 1.0.2\nsteam_appid: 4242\n")
write(os.path.join(g1, "validation.txt"),
      "# kind | achievement | result | date | procedure\n"
      "switch | ACH_BOSS_RUSH | pass | 2026-12-01 | SYNTHETIC record for the test suite (no console involved)\n"
      "pc | ACH_NOT_IN_GAME | pass | 2026-12-01 | SYNTHETIC: never generated, so it must not apply\n")

# Save snapshots: a JSON save, a binary slot, an encrypted-looking file and a gzip file.
enc = bytes(rnd.randrange(256) for _ in range(2048))


def slot(flag, kills_be, stamp, bits):
    b = bytearray(64)
    b[0:4] = b"SLOT"
    b[0x10] = flag                                   # boolean flag
    b[0x20:0x24] = struct.pack(">I", kills_be)       # big-endian counter
    b[0x30:0x34] = struct.pack("<I", stamp)          # unix time
    b[0x38] = bits                                   # bitfield
    return bytes(b)


snaps = [
    ("01_start", None, dict(boss=False, kills=3, play=12.5, saved=1765000000), slot(0, 7, 1765000000, 0b0001)),
    ("02_boss", "earned ACH_BOSS_RUSH", dict(boss=True, kills=4, play=40.25, saved=1765003000), slot(1, 8, 1765003000, 0b0011)),
    ("03_idle", "idle", dict(boss=True, kills=4, play=61.0, saved=1765006000), slot(1, 8, 1765006000, 0b0011)),
]
for label, event, s, b in snaps:
    d = os.path.join(g1, "saves", label)
    save = {"stats": {"bossRush": s["boss"], "kills": s["kills"], "playTime": s["play"]}, "lastSaved": s["saved"],
            "name": "Hero"}
    write(os.path.join(d, "save.json"), json.dumps(save, indent=1))
    write(os.path.join(d, "slot.bin"), b)
    write(os.path.join(d, "enc.dat"), enc[:1024] + bytes([len(label)]) + enc[1025:])
    write(os.path.join(d, "progress.gz"), gzip.compress(json.dumps(s).encode(), mtime=0))
    if event:
        write(os.path.join(d, "snapshot.txt"), "event: %s\n" % event)

write(os.path.join(root, "games", "0100000000002000", "main"), bytes(rnd.randrange(256) for _ in range(4096)))
write(os.path.join(root, "games", "0100000000003000", "info.txt"), "title: Missing Main\n")
with open(nso, "rb") as f:
    hdr = f.read(0x100)
write(os.path.join(root, "games", "0100000000004000", "main.nso"), hdr + b"\xff" * 64)   # segments point past the end

lists = os.path.join(root, "lists")
write(os.path.join(lists, "0100000000001000.txt"),
      "# TrophyScout reference list: id | name | description | hidden\n"
      "# source: Steam 4242 Test Game One\n"
      "# url: https://steamcommunity.com/stats/4242/achievements/?l=english\n"
      "# retrieved: 2026-12-01T00:00:00Z\n"
      "# appid: 4242\n"
      "ACH_BOSS_RUSH | Boss Rush | Beat the boss rush\n"
      "NEW_ACHIEVEMENT_1_5 | Fifth | Do the fifth thing\n"
      "Trophy_AllCollectibles | Collector | Find every collectible\n"
      "ACH_NOT_IN_GAME | Ghost | Not in the Switch code | hidden\n")
write(os.path.join(lists, "ps4_list.txt"),
      "# source: PS4 trophy list (typed by hand)\n"
      "# tid: 0100000000001000\n"
      "Boss Rush | Beat the boss rush (PS4 wording)\n"
      "Platinum | Earn every trophy\n")
write(os.path.join(lists, "same_title.txt"),
      "# source: Steam 999 Test Game One\n# title: Test Game One\n# appid: 999\n"
      "ACH_A | A | a\nACH_B | B | b\n")
write(os.path.join(lists, "other_tid.txt"),
      "# source: another game\n# tid: 0100000000009000\n# title: Test Game One\nACH_BOSS_RUSH | Boss Rush | x\n")
print("fixture in", root)
