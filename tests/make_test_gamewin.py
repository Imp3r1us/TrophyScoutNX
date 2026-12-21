# Writes a small GameMaker FORM file (bytecode 16, like Undertale's game.win) for the gmvm tests:
#   scripts  0 trophy_init, 1 achievement_get_state (a query: left out), 2 trophy_unlock (the unlock, runner number 2)
#   code     an object event calling trophy_unlock("ruins"), ("mouse") after a number and a double, with a variable
#            (no string), and "ruins" again: 4 string calls, ids ruins, mouse
#   trophy_init  the ids' own order and numbers: ["mouse", "ruins"], then "1" "mouse" "2" "ruins"
# usage: make_test_gamewin.py <out file> [bytecode version]
import struct, sys

out = sys.argv[1]
bc = int(sys.argv[2]) if len(sys.argv) > 2 else 16
strings = ["trophy_init", "achievement_get_state", "trophy_unlock", "gml_Script_trophy_init",
           "gml_Script_trophy_unlock", "gml_Object_obj_awarder_Step_0", "ruins", "mouse", "1", "2"]
S = {s: i for i, s in enumerate(strings)}

chunks = []   # (name, builder(base) -> bytes); pointers are absolute, so lay out sizes first
def u32(*v): return struct.pack("<%dI" % len(v), *v)

# Bytecode of the object event: call sites at known offsets within the blob.
code = b""
calls = []
def emit(w, extra=b""):
    global code
    code += u32(w) + extra
def push_s(name): emit(0xC0060000, u32(S[name]))
def call():
    calls.append(len(code)); emit(0xD9020001, u32(0))   # operand: offset to the next call (patched below)
push_s("ruins"); emit(0x07000000); call(); emit(0x9E000000)
emit(0x840F0003)                                        # pushi 3
emit(0xC0000000, struct.pack("<d", 1.5))                # push.d 1.5 (12 bytes)
emit(0x9E000000)
push_s("mouse"); emit(0x07000000); call(); emit(0x9E000000)
emit(0xC0050000, u32(0)); call(); emit(0x9E000000)      # push.v: not a string
push_s("ruins"); emit(0x07000000); call(); emit(0x9E000000)
emit(0x9D000000)                                        # exit
for k in range(len(calls) - 1):
    o = calls[k]
    code = code[:o + 4] + u32(calls[k + 1] - o) + code[o + 8:]
tiny = u32(0x9D000000)   # the scripts' own code: exit
def ps(name): return u32(0xC0060000, S[name])
init = u32(0x840F0000) + ps("mouse") + u32(0x840F0000) + ps("ruins") + ps("1") + ps("mouse") + ps("2") + ps("ruins") + u32(0x9D000000)   # trophy_init

# Layout: FORM header, GEN8, SCPT, CODE (entries then blobs), FUNC, STRG.
gen8 = bytes([0, bc]) + b"\0" * 62
def chunk_size_scpt(): return 4 + 3 * 4 + 3 * 8
def chunk_size_code(): return 4 + 3 * 4 + 3 * 20 + len(init) + len(tiny) + len(code)
def chunk_size_func(): return 4 + 12
strg_body = b"".join(u32(len(s)) + s.encode() + b"\0" for s in strings)
def chunk_size_strg(): return 4 + 4 * len(strings) + len(strg_body)
off = 8
bases = {}
for name, size in (("GEN8", len(gen8)), ("SCPT", chunk_size_scpt()), ("CODE", chunk_size_code()),
                   ("FUNC", chunk_size_func()), ("STRG", chunk_size_strg())):
    bases[name] = off + 8
    off += 8 + size
total = off
strg_at = []   # absolute offset of each string's length word
p = bases["STRG"] + 4 + 4 * len(strings)
for s in strings:
    strg_at.append(p); p += 4 + len(s) + 1
def sp(name): return strg_at[S[name]] + 4   # name pointers point at the characters

b = bases["SCPT"]
scpt = u32(3, b + 16, b + 24, b + 32) + u32(sp("trophy_init"), 0) + u32(sp("achievement_get_state"), 0) + u32(sp("trophy_unlock"), 1)
b = bases["CODE"]
entries_at = [b + 16 + 20 * i for i in range(3)]
blobs_at = b + 16 + 60
blob_starts = [blobs_at, blobs_at + len(init), blobs_at + len(init) + len(tiny)]
blob_lens = [len(init), len(tiny), len(code)]
names = ["gml_Script_trophy_init", "gml_Script_trophy_unlock", "gml_Object_obj_awarder_Step_0"]
code_chunk = u32(3, *entries_at)
for i in range(3):
    rel = blob_starts[i] - (entries_at[i] + 12)
    code_chunk += u32(sp(names[i]), blob_lens[i]) + struct.pack("<HHiI", 0, 0, rel, 0)
code_chunk += init + tiny + code
func = u32(1, sp("trophy_unlock"), len(calls), blob_starts[2] + calls[0])
strg = u32(len(strings), *strg_at) + strg_body

body = b""
for name, data in (("GEN8", gen8), ("SCPT", scpt), ("CODE", code_chunk), ("FUNC", func), ("STRG", strg)):
    assert len(body) + 16 == bases[name], name
    body += name.encode() + u32(len(data)) + data
assert len(body) + 8 == total
open(out, "wb").write(b"FORM" + u32(len(body)) + body)
