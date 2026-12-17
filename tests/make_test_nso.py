#!/usr/bin/env python3
"""Builds a small synthetic NSO0 for tests/host_test.cpp: LZ4-compressed .rodata holding achievement ids,
save names, a DUMMY key-like string and a dynamic symbol table; plain .text and .data. Usage: make_test_nso.py out.nso"""
import struct
import sys


def lz4_len(n):
    out = b""
    while n >= 255:
        out += b"\xff"
        n -= 255
    return out + bytes([n])


def lz4_sequence(literals, match_offset=0, match_len=0):
    lit = len(literals)
    ml = match_len - 4 if match_len else 0
    token = (min(lit, 15) << 4) | (min(ml, 15) if match_len else 0)
    out = bytes([token])
    if lit >= 15:
        out += lz4_len(lit - 15)
    out += literals
    if match_len:
        out += struct.pack("<H", match_offset)
        if ml >= 15:
            out += lz4_len(ml - 15)
    return out


def lz4_block(x, tail):
    """data = x + x + tail: one literal run, one match that copies it, then the tail as last literals."""
    assert len(tail) >= 5 and len(x) >= 12
    return lz4_sequence(x, len(x), len(x)) + lz4_sequence(tail)


def align(n, a):
    return (n + a - 1) // a * a


strings = [
    b"il2cpp_init",                      # engine: Unity
    b"NEW_ACHIEVEMENT_1_5",              # ids
    b"ACH_BOSS_RUSH",
    b"Trophy_AllCollectibles",
    b"AchievementManager",               # class name: not an id
    b"UnlockAchievement",                # method name: not an id
    b"Achievement unlocked: %s",         # text
    b"save:/slot%d.sav",                 # save hints
    b"profile.dat",
    b"textures/rock.dat",                # not a save
    b"DUMMYkey0123456789DUMMYkey012345", # 32 chars: key-like (dummy)
    b"APOSTROPHE",                       # "troph" in a word: nothing
    b"HandleAchievementUnlocked",        # camelCase code name: text, not an id
    "ACH_SECRET_ENDING".encode("utf-16le") + b"\0",   # UTF-16LE id (C# / Unreal literal)
]
x = b"\0".join(strings) + b"\0"
x += b"\0" * (align(len(x), 16) - len(x))

# Tail: padding, then .dynstr and .dynsym (offsets relative to .rodata start, as in the NSO header).
names = [b"",
         b"_ZN2nn2fs13MountSaveDataEPKcm",
         b"_ZN2nn6crypto16DecryptAes128CbcEPvmPKvm",
         b"_ZN17AchievementSystem6UnlockEi",
         b"_ZN8SaveGame5WriteEv",
         b"printf"]
dynstr = b""
name_off = []
for n in names:
    name_off.append(len(dynstr))
    dynstr += n + b"\0"
dynstr += b"\0" * (align(len(dynstr), 8) - len(dynstr))

STT_FUNC = 2
syms = struct.pack("<IBBHQQ", 0, 0, 0, 0, 0, 0)                                   # null symbol
syms += struct.pack("<IBBHQQ", name_off[1], (1 << 4) | STT_FUNC, 0, 0, 0, 0)       # import
syms += struct.pack("<IBBHQQ", name_off[2], (1 << 4) | STT_FUNC, 0, 0, 0, 0)       # import
syms += struct.pack("<IBBHQQ", name_off[3], (1 << 4) | STT_FUNC, 0, 1, 0x1234, 64) # export
syms += struct.pack("<IBBHQQ", name_off[4], (1 << 4) | STT_FUNC, 0, 1, 0x1300, 32) # export
syms += struct.pack("<IBBHQQ", name_off[5], (1 << 4) | STT_FUNC, 0, 0, 0, 0)       # import, not interesting

pad = b"\x01\x02\x03\x04" * 4
dynstr_off = 2 * len(x) + len(pad)
dynsym_off = dynstr_off + len(dynstr)
tail = pad + dynstr + syms + b"\x00" * 16
rodata = x + x + tail
rodata_lz4 = lz4_block(x, tail)

text = b"\x1f\x20\x03\xd5" * 256       # NOPs
data = b"\0\0\0\0" + b"Data_Trophy_Gold\0" + b"\0" * 11

text_mem = 0
rodata_mem = align(len(text), 0x1000)
data_mem = rodata_mem + align(len(rodata), 0x1000)

text_off = 0x100
rodata_file_off = text_off + len(text)
data_file_off = rodata_file_off + len(rodata_lz4)

module_id = bytes(range(0x20))
hdr = b"NSO0" + struct.pack("<III", 0, 0, 0b010)
hdr += struct.pack("<III", text_off, text_mem, len(text)) + struct.pack("<I", 0)
hdr += struct.pack("<III", rodata_file_off, rodata_mem, len(rodata)) + struct.pack("<I", 0)
hdr += struct.pack("<III", data_file_off, data_mem, len(data)) + struct.pack("<I", 0x100)
hdr += module_id
hdr += struct.pack("<III", len(text), len(rodata_lz4), len(data))
hdr += b"\0" * 0x1C
hdr += struct.pack("<II", 0, 0)
hdr += struct.pack("<II", dynstr_off, len(dynstr))
hdr += struct.pack("<II", dynsym_off, len(syms))
hdr += b"\0" * 0x60
assert len(hdr) == 0x100, hex(len(hdr))

with open(sys.argv[1], "wb") as f:
    f.write(hdr + text + rodata_lz4 + data)
