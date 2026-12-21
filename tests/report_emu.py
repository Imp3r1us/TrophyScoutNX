# Runs the hook code TrophyScout writes (caves, the direct-report routine and the resync trigger, from
# tests/report_emit) in the Unicorn emulator: without TrophyNX's port (the game must go on untouched, the bit set for
# the memory rule), with it (the message the module reads), with the bit already set (nothing sent), with the game's
# sessions used up (0x10801, latched: no more svcs that run), the string caves (System.String, an object's id field,
# a bool that must be true, a C string) and the resync trigger's cadence and guard.
# Like Horizon's kernel, every svc zeroes x8-x17 on its way back.
# usage: report_emu.py <dir with the .bin files>
import struct, sys
from unicorn import *
from unicorn.arm64_const import *
D = sys.argv[1]
REP, CAVE, COUNTER, BACK = 0x266A4D0, 0x266A5D0, 0x3CA3480, 0x364624
CAVE_PAGE = 0x266BFE0   # gmvmpage.bin's cave
STATUS, STATE, RESYNC, MARK = 0x3CA34C0, 0x3CA3500, 0x1000000, 0x3C00000
STACK, TLS, OBJ = 0x3E00000, 0x3F00000, 0x3D00000
fails = 0
def check(c, m):
    global fails
    print(("ok   " if c else "FAIL ") + m); fails += 0 if c else 1

def fnv(units):
    h = 0x811C9DC5
    for u in units: h = ((h ^ u) * 0x01000193) & 0xFFFFFFFF
    return h

def load(name): return open(D + "/" + name, "rb").read()

class Game:
    """One process: memory survives between calls (the bits, the status words, the resync's state)."""
    def __init__(self, cave_file, rep_file="rep.bin", extra=(), cave=CAVE):
        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.mem_map(0, 0x4000000, UC_PROT_ALL)
        self.mu.mem_write(REP, load(rep_file))
        self.cave = cave
        self.mu.mem_write(cave, load(cave_file))
        for at, data in extra: self.mu.mem_write(at, data)
        self.port = False
        self.svcs, self.msg = [], {}
        self.mu.hook_add(UC_HOOK_INTR, self.intr)

    def intr(self, uc, intno, _):
        pc = uc.reg_read(UC_ARM64_REG_PC)
        imm = (struct.unpack("<I", uc.mem_read(pc - 4, 4))[0] >> 5) & 0xFFFF
        self.svcs.append(imm)
        if imm == 0x1F:
            self.msg["name"] = bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X1), 12)).split(b"\0")[0]
            rc = {True: 0, False: 0xE401, "limit": 0x10801}[self.port]
            uc.reg_write(UC_ARM64_REG_X0, rc); uc.reg_write(UC_ARM64_REG_X1, 0x1234 if rc == 0 else 0xDEADBEEF)
        elif imm == 0x21:
            self.msg["handle"] = uc.reg_read(UC_ARM64_REG_X0)
            self.msg["words"] = struct.unpack("<11I", uc.mem_read(TLS, 44))
            uc.reg_write(UC_ARM64_REG_X0, 0)
        elif imm == 0x16:
            self.msg["closed"] = uc.reg_read(UC_ARM64_REG_X0); uc.reg_write(UC_ARM64_REG_X0, 0)
        else:
            uc.emu_stop()   # the test resync's "crash"
        # Horizon's kernel zeroes x8-x17 on the way back from every svc (Atmosphere's SvcHandler64): what the routine
        # keeps in them across a call is lost on the console (0.15.20-0.15.21 sent mask 0, offset 0: ignored)
        for r in range(8, 18): uc.reg_write(UC_ARM64_REG_X0 + r, 0)

    def call(self, regs_in, port=False, nzcv=0, preset=()):
        mu = self.mu
        self.port, self.svcs, self.msg = port, [], {}
        mu.mem_write(TLS, b"\xAA" * 0x100)
        for at, data in preset: mu.mem_write(at, data)
        regs = {}
        for i in range(29):
            v = regs_in.get(i, 0x1000 + i * 0x111)
            mu.reg_write(UC_ARM64_REG_X0 + i, v); regs[i] = v
        mu.reg_write(UC_ARM64_REG_X29, 0x2929); mu.reg_write(UC_ARM64_REG_X30, 0x3030)
        mu.reg_write(UC_ARM64_REG_SP, STACK)
        mu.reg_write(UC_ARM64_REG_NZCV, nzcv)
        mu.reg_write(UC_ARM64_REG_TPIDRRO_EL0, TLS)
        mu.emu_start(self.cave, BACK, count=5000)
        rd = lambda i: mu.reg_read(UC_ARM64_REG_X0 + i)
        return dict(pc=mu.reg_read(UC_ARM64_REG_PC), svcs=list(self.svcs), msg=dict(self.msg),
                    same=all(rd(i) == regs[i] for i in range(9)),   # x8 too: a method's indirect result
                    kept=all(rd(i) == regs[i] for i in range(18, 29)),
                    mid=all(rd(i) == regs[i] for i in range(29)),   # x9-x17 too
                    fp=mu.reg_read(UC_ARM64_REG_X29) == 0x2929 and mu.reg_read(UC_ARM64_REG_X30) == 0x3030,
                    sp=mu.reg_read(UC_ARM64_REG_SP), tls=bytes(mu.mem_read(TLS, 0x100)), nzcv=mu.reg_read(UC_ARM64_REG_NZCV))

    def u32(self, at): return struct.unpack("<I", self.mu.mem_read(at, 4))[0]
    def bytes_at(self, at, n): return bytes(self.mu.mem_read(at, n))

def run(cave_file, value, port, preset=0, reg=1, nzcv=0):
    g = Game(cave_file)
    r = g.call({reg: value}, port=port, nzcv=nzcv, preset=[(COUNTER + 4 + preset[0], bytes([preset[1]]))] if preset else ())
    r["bits"] = g.bytes_at(COUNTER + 4, 8)
    return r

# ---- direct report from the enum and event caves -------------------------------------------------------------------
for f, val, byte, mask in (("cave.bin", 13, 1, 0x20), ("ev.bin", 0, 1, 0x20)):
    tag = f.split(".")[0]
    r = run(f, val, port=False)
    check(r["pc"] == BACK, f"{tag}, no port: reaches the branch back to the game")
    check(r["svcs"] == [0x1F] and r["msg"].get("name") == b"tnx:hook", f"{tag}, no port: one ConnectToNamedPort(tnx:hook), nothing else")
    check(r["same"] and r["kept"] and r["fp"], f"{tag}, no port: x0-x8, x18-x30 unchanged")
    check(r["sp"] == STACK - 0x20, f"{tag}, no port: stack balanced (only the moved sub sp, #0x20)")
    check(r["tls"] == b"\xAA" * 0x100, f"{tag}, no port: the game's IPC buffer untouched")
    check(r["bits"][byte] == mask, f"{tag}, no port: the bit is still set (memory fallback)")
    r = run(f, val, port=True)
    w = r["msg"].get("words", ())
    check(r["pc"] == BACK and r["svcs"] == [0x1F, 0x21, 0x16], f"{tag}, port: connect, send, close, back to the game")
    check(r["msg"].get("handle") == 0x1234 and r["msg"].get("closed") == 0x1234, f"{tag}, port: sends on and closes its own session")
    check(len(w) == 11 and w[0] == 4 and w[1] == 0x80000006 and w[2] == 1 and w[5] == 0x48584E54 and w[6] == 1,
          f"{tag}, port: request header, send-PID, 'TNXH' v1")
    check(w[7:9] == (0xCF0D70A5, 0x4A23A522) and w[9] == COUNTER + 4 + byte and w[10] == mask,
          f"{tag}, port: build id, offset main+{COUNTER + 4 + byte:X}, mask {mask:#x}")
    check(r["same"] and r["kept"] and r["fp"] and r["sp"] == STACK - 0x20, f"{tag}, port: registers and stack restored")
    r = run(f, val, port=True, preset=(byte, mask))
    check(r["pc"] == BACK and r["svcs"] == [], f"{tag}, bit already set: no report at all")
# Inside a function (GTA Trilogy's unlock queue): x8-x17 and the flags may be live; the cave keeps them all, also
# across the svcs that zero x8-x17. The moved instruction is a nop here, so every register must come back as it was.
for port in (False, True):
    tag = "mid, " + ("port" if port else "no port")
    r = run("mid.bin", 13, port=port, reg=19, nzcv=0x60000000)
    check(r["pc"] == BACK and r["svcs"] == ([0x1F, 0x21, 0x16] if port else [0x1F]), f"{tag}: reaches the branch back to the game")
    check(r["mid"] and r["fp"] and r["sp"] == STACK, f"{tag}: x0-x30 (x9-x17 too) and the stack as they were")
    check(r["nzcv"] == 0x60000000, f"{tag}: the flags as they were (Z and C set)")
    check(r["bits"][1] == 0x20, f"{tag}: bit 13 set")
r = run("mid.bin", 200, port=True, reg=19, nzcv=0x80000000)
check(r["pc"] == BACK and r["svcs"] == [] and r["bits"] == b"\0" * 8 and r["mid"] and r["nzcv"] == 0x80000000,
      "mid, value out of range: nothing set, registers and flags kept")
r = run("cave.bin", 200, port=True)
check(r["pc"] == BACK and r["svcs"] == [] and r["bits"] == b"\0" * 8, "value out of range: nothing set, nothing sent")

# ---- 0x10801 (LimitReached) latch: the status words, then no more svcs that run ------------------------------------
for f, reg, nzcv in (("cave.bin", 1, 0), ("mid.bin", 19, 0x60000000)):
    tag = "latch, " + f.split(".")[0]
    g = Game(f, rep_file="rep_st.bin")
    r = g.call({reg: 3}, port="limit", nzcv=nzcv)
    st = struct.unpack("<4I", g.bytes_at(STATUS, 16))
    check(r["pc"] == BACK and r["svcs"] == [0x1F], f"{tag}: 0x10801 on connect: no send, no close, back to the game")
    check(st == (1, 0x10801, 0, 0x10801), f"{tag}: status: 1 attempt, connect 0x10801, latched (got {[hex(x) for x in st]})")
    check(g.bytes_at(COUNTER + 4, 1)[0] == 0x08, f"{tag}: bit 3 set all the same")
    keep = r["mid"] if f == "mid.bin" else r["same"] and r["kept"]
    check(keep and r["fp"] and r["nzcv"] == nzcv if f == "mid.bin" else keep and r["fp"], f"{tag}: registers (and flags, mid) kept")
    for v in (5, 9, 17):   # a resync's burst: every new bit after the latch
        r = g.call({reg: v}, port=True, nzcv=nzcv)
        check(r["pc"] == BACK and r["svcs"] == [], f"{tag}: new bit {v} after the latch: no svc at all")
        check(r["sp"] == (STACK if f == "mid.bin" else STACK - 0x20) and r["fp"] and
              (r["mid"] and r["nzcv"] == nzcv if f == "mid.bin" else r["same"] and r["kept"]),
              f"{tag}: bit {v}: registers, flags and stack kept")
    bits = g.bytes_at(COUNTER + 4, 4)
    check(bits[0] == 0x28 and bits[1] == 0x02 and bits[2] == 0x02, f"{tag}: bits 3, 5, 9, 17 all set for polling")
    check(g.u32(STATUS) == 1, f"{tag}: attempts stay at 1 once latched")
g = Game("cave.bin", rep_file="rep_st.bin")
r = g.call({1: 3}, port=False)
r2 = g.call({1: 4}, port=True)
st = struct.unpack("<4I", g.bytes_at(STATUS, 16))
check(r["svcs"] == [0x1F] and r2["svcs"] == [0x1F, 0x21, 0x16] and st == (2, 0, 0, 0),
      "no latch for 0xE401 (no port yet): the next bit connects and sends")

# ---- string caves --------------------------------------------------------------------------------------------------
NAMES = ["ACH_A", "ACH_B", "\u00dcn\u00ef"]
def sysstring(at, s):
    units = s.encode("utf-16-le")
    return (at, b"\0" * 0x10 + struct.pack("<I", len(units) // 2) + units)
STR = [OBJ + 0x100 * i for i in range(4)]
STRINGS = [sysstring(STR[i], s) for i, s in enumerate(NAMES + ["ACH_Z"])]
def strcheck(tag, g, r, idx, sent, stack=STACK - 0x20, name=None):
    bits = g.bytes_at(COUNTER + 8, 1)[0]
    check(r["pc"] == BACK and r["svcs"] == sent, f"{tag}: back to the game, svcs {[hex(x) for x in sent]}")
    check(r["same"] and r["kept"] and r["fp"] and r["sp"] == stack, f"{tag}: x0-x8, x18-x30 and the stack kept")
    check(bits == (1 << idx if idx is not None else 0), f"{tag}: bits {bits:#04x}")
    if name is not None:
        check(g.u32(COUNTER + 4) == fnv([ord(c) for c in name]),   # the names here are all in the BMP
              f"{tag}: last name's hash kept at counter + 4")
for i, n in enumerate(NAMES):
    g = Game("str16.bin", extra=STRINGS)
    r = g.call({0: STR[i]}, port=True)
    strcheck(f"System.String {n!r}", g, r, i, [0x1F, 0x21, 0x16], name=n)
    w = r["msg"].get("words", ())
    check(len(w) == 11 and w[9] == COUNTER + 8 and w[10] == 1 << i, f"System.String {n!r}: report offset main+{COUNTER + 8:X}, mask {1 << i:#x}")
g = Game("str16.bin", extra=STRINGS)
strcheck("System.String not in the table", g, g.call({0: STR[3]}, port=True), None, [], name="ACH_Z")
strcheck("System.String null", g, g.call({0: 0}, port=True), None, [])
check(g.u32(COUNTER) == 2, "System.String: the call counter counts every call (2)")
# An object whose id string is a field (x16 loads it: free at a function's entry)
OBJS = [(OBJ + 0x1000, struct.pack("<Q", 0) * 3 + struct.pack("<Q", STR[1])),   # +0x18: ACH_B
        (OBJ + 0x1100, struct.pack("<Q", 0) * 3 + struct.pack("<Q", 0)),        # +0x18: null
        (OBJ + 0x1200, struct.pack("<Q", 0) * 3 + struct.pack("<Q", OBJ + 0x1300)),   # not a string: length 0x10000
        (OBJ + 0x1300, b"\0" * 0x10 + struct.pack("<I", 0x10000))]
g = Game("strobj.bin", extra=STRINGS + OBJS)
strcheck("object id field (ACH_B at +0x18), no port", g, g.call({1: OBJ + 0x1000}, port=False), 1, [0x1F])
g = Game("strobj.bin", extra=STRINGS + OBJS)
strcheck("object id field, null object", g, g.call({1: 0}, port=True), None, [])
strcheck("object id field, null field", g, g.call({1: OBJ + 0x1100}, port=True), None, [])
strcheck("object id field, not a string (length > 256): no endless loop", g, g.call({1: OBJ + 0x1200}, port=True), None, [])
# require_true: OnAcquired(bool) counts only when the bool is true (cbz w2)
g = Game("strtrue.bin", extra=STRINGS)
strcheck("require_true, w2 = 0", g, g.call({1: STR[2], 2: 0}, port=True), None, [])
strcheck("require_true, w2 = 0x100000000 (only w2 counts)", g, g.call({1: STR[2], 2: 0x100000000}, port=True), None, [])
strcheck("require_true, w2 = 1", g, g.call({1: STR[2], 2: 1}, port=True), 2, [0x1F, 0x21, 0x16])
check(g.u32(COUNTER) == 3, "require_true: the call counter counts every call (3)")
# C strings (native games), FNV over the bytes
CSTR = [(OBJ + 0x2000 + 0x40 * i, n.encode("utf-8") + b"\0") for i, n in enumerate(NAMES + ["ACH_Z"])]
for i, n in enumerate(NAMES):
    g = Game("cstr.bin", extra=CSTR)
    r = g.call({0: OBJ + 0x2000 + 0x40 * i}, port=i == 0)
    bits = g.bytes_at(COUNTER + 8, 1)[0]
    check(r["pc"] == BACK and r["svcs"] == ([0x1F, 0x21, 0x16] if i == 0 else [0x1F]) and bits == 1 << i and
          r["same"] and r["kept"] and r["fp"] and r["sp"] == STACK - 0x20, f"C string {n!r}: bit {i}, registers and stack kept")
g = Game("cstr.bin", extra=CSTR)
r = g.call({0: OBJ + 0x20C0}, port=True)
check(r["pc"] == BACK and r["svcs"] == [] and g.bytes_at(COUNTER + 8, 1)[0] == 0, "C string not in the table: nothing set, nothing sent")

# ---- GameMaker string caves: RValue {RefString* at +0, kind at +12 (1 = string)}, RefString {const char* at +0} ----
GOT, GMOBJ, GMARR, SCRIPT = 0x3D03000, 0x3D03100, 0x3D03200, 0x5C0000
def rvalue(at, kind, chars_at):   # the RValue at `at`, its RefString at +0x20
    return [(at, struct.pack("<QII", at + 0x20, 0, kind)), (at + 0x20, struct.pack("<Q", chars_at))]
RV = [OBJ + 0x4000 + 0x40 * i for i in range(4)]
GMSTR = CSTR + rvalue(RV[0], 1, OBJ + 0x2040) + rvalue(RV[1], 1, OBJ + 0x20C0) + rvalue(RV[2], 0, OBJ + 0x2040)
def scripts(index):   # the runner's script array, loaded: [GOT] -> object, [object + 8] -> array
    return [(GOT, struct.pack("<Q", GMOBJ)), (GMOBJ + 8, struct.pack("<Q", GMARR)), (GMARR + 8 * index, struct.pack("<Q", SCRIPT))]
# YYC: gml_Script_x(self, other, result, argc w3, args x4: RValue**)
g = Game("gmyyc.bin", extra=GMSTR + [(OBJ + 0x4800, struct.pack("<Q", RV[0]))])
strcheck("GameMaker YYC 'ACH_B'", g, g.call({3: 1, 4: OBJ + 0x4800}, port=True), 1, [0x1F, 0x21, 0x16], name="ACH_B")
strcheck("GameMaker YYC, argc 0", g, g.call({3: 0, 4: OBJ + 0x4800}, port=True), 1, [])
# gmvmpage.bin: the cave 0x20 bytes before a page end, so its counter adrp (after the VM check) is on the next page
for f, index, at in (("gmvm.bin", 5, CAVE), ("gmvmbig.bin", 5000, CAVE), ("gmvmpage.bin", 5, CAVE_PAGE)):
    tag = f"GameMaker VM (script {index}{', cave at a page end' if at != CAVE else ''})"
    g = Game(f, extra=GMSTR, cave=at)   # not loaded yet: the GOT slot is 0
    strcheck(f"{tag}, scripts not loaded", g, g.call({0: SCRIPT, 1: 1, 2: RV[0]}, port=True), None, [])
    g = Game(f, extra=GMSTR + scripts(index), cave=at)
    strcheck(f"{tag}, another script", g, g.call({0: SCRIPT + 0x100, 1: 1, 2: RV[0]}, port=True), None, [])
    check(g.u32(COUNTER) == 0, f"{tag}: other scripts aren't counted")
    strcheck(f"{tag}, argc 0", g, g.call({0: SCRIPT, 1: 0, 2: RV[0]}, port=True), None, [])
    strcheck(f"{tag}, a number, not a string", g, g.call({0: SCRIPT, 1: 1, 2: RV[2]}, port=True), None, [])
    strcheck(f"{tag}, a name not in the table", g, g.call({0: SCRIPT, 1: 1, 2: RV[1]}, port=True), None, [])
    r = g.call({0: SCRIPT, 1: 1, 2: RV[0]}, port=True)
    strcheck(f"{tag}, 'ACH_B'", g, r, 1, [0x1F, 0x21, 0x16], name="ACH_B")
    w = r["msg"].get("words", ())
    check(len(w) == 11 and w[9] == COUNTER + 8 and w[10] == 2, f"{tag}: report offset main+{COUNTER + 8:X}, mask 0x2")
    strcheck(f"{tag}, 'ACH_B' again: no report", g, g.call({0: SCRIPT, 1: 1, 2: RV[0]}, port=True), 1, [])
    check(g.u32(COUNTER) == 5, f"{tag}: only this script's calls are counted (5)")

# ---- the resync trigger ------------------------------------------------------------------------------------------
# The test resync: counts its calls at MARK, keeps x0 (its argument) at MARK + 8, then clobbers x0-x17 and the flags
# (a callee may) and returns. "crash" mode: an svc that stops the emulator, like a crash inside the resync.
def movz(rd, v, sh=0): return 0xD2800000 | (sh << 21) | ((v & 0xFFFF) << 5) | rd
def resync_code(crash=False):
    c = [movz(9, MARK & 0xFFFF), 0xF2A00000 | (((MARK >> 16) & 0xFFFF) << 5) | 9,   # x9 = MARK
         0xB940012A, 0x1100054A, 0xB900012A,                                      # (*MARK)++
         0xF9000520]                                                              # str x0, [x9, #8]
    if crash: c.append(0xD4001FE1)                                                # svc 0xFF
    c += [movz(r, 0x5500 + r) for r in range(18)] + [0xF100001F]                  # clobber x0-x17; cmp x0, #0
    c.append(0xD65F03C0)
    return (RESYNC, struct.pack("<%dI" % len(c), *c))
g = Game("resync.bin", extra=[resync_code()])
calls_at = []
for n in range(1, 300):
    r = g.call({0: 0xAAAA0000 + n})
    if g.u32(MARK) != len(calls_at): calls_at.append(n)
    if not (r["pc"] == BACK and r["same"] and r["kept"] and r["fp"] and r["sp"] == STACK - 0x20):
        check(False, f"resync, run {n}: x0-x8, x18-x30 and the stack kept"); break
else:
    check(True, "resync: 299 runs, x0-x8, x18-x30 and the stack kept on each (the resync clobbers x0-x17)")
check(calls_at == [16, 256], f"resync: called on the 16th and 256th runs only (got {calls_at})")
check(g.u32(STATE) == 299 and g.u32(STATE + 4) == 0 and g.u32(STATE + 8) == 2,
      "resync: state words: 299 runs, not running, 2 calls started")
check(struct.unpack("<Q", g.bytes_at(MARK + 8, 8))[0] == 0, "resync: called with x0 = 0 (its moves)")
# Re-entrancy: while it runs (state + 4 set), the trigger neither counts nor calls.
g = Game("resync.bin", extra=[resync_code()])
r = g.call({}, preset=[(STATE, struct.pack("<3I", 15, 1, 0))])
check(r["pc"] == BACK and g.u32(MARK) == 0 and g.u32(STATE) == 15 and g.u32(STATE + 8) == 0,
      "resync: running set: no call, the run counter untouched")
# A resync that never returns (crash, throw): running stays 1 and calls started 1, the sentinel the check reads;
# the trigger never calls it again.
g = Game("resync.bin", extra=[resync_code(crash=True)])
for n in range(1, 16): g.call({})
r = g.call({})
check(r["pc"] != BACK and g.u32(MARK) == 1, "resync crash: the 16th run calls it and never comes back")
check(g.u32(STATE + 4) == 1 and g.u32(STATE + 8) == 1, "resync crash: sentinel left set (running 1, 1 call started, 0 returned)")
for n in range(17, 300): g.call({})
check(g.u32(MARK) == 1 and g.u32(STATE) == 16, "resync crash: not called again (the 256th run included), runs no longer counted")
print("ALL PASSED" if not fails else f"{fails} FAILED"); sys.exit(1 if fails else 0)
