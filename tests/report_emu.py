# Runs the hook code TrophyScout writes (a cave and the direct-report routine, from tests/report_emit) in the Unicorn
# emulator: without TrophyNX's port (the game must go on untouched, the bit set for the memory rule), with it (the
# message the module reads), and with the bit already set (nothing sent). usage: report_emu.py <dir with the .bin files>
import struct, sys
from unicorn import *
from unicorn.arm64_const import *
D = sys.argv[1]
REP, CAVE, COUNTER, BACK = 0x266A4D0, 0x266A590, 0x3CA3480, 0x364624
STACK, TLS = 0x3E00000, 0x3F00000
fails = 0
def check(c, m):
    global fails
    print(("ok   " if c else "FAIL ") + m); fails += 0 if c else 1

def run(cave_file, value, port, preset=0, reg=1, nzcv=0):
    mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    mu.mem_map(0, 0x4000000, UC_PROT_ALL)
    mu.mem_write(REP, open(D + "/rep.bin", "rb").read())
    mu.mem_write(CAVE, open(D + "/" + cave_file, "rb").read())
    mu.mem_write(TLS, b"\xAA" * 0x100)
    if preset: mu.mem_write(COUNTER + 4 + preset[0], bytes([preset[1]]))
    regs = {}
    for i in range(29):
        v = 0x1000 + i * 0x111
        if i == reg: v = value
        mu.reg_write(UC_ARM64_REG_X0 + i, v); regs[i] = v
    mu.reg_write(UC_ARM64_REG_X29, 0x2929); mu.reg_write(UC_ARM64_REG_X30, 0x3030)
    mu.reg_write(UC_ARM64_REG_SP, STACK)
    mu.reg_write(UC_ARM64_REG_NZCV, nzcv)
    mu.reg_write(UC_ARM64_REG_TPIDRRO_EL0, TLS)
    svcs, msg = [], {}
    def intr(uc, intno, _):
        pc = uc.reg_read(UC_ARM64_REG_PC)
        imm = (struct.unpack("<I", uc.mem_read(pc - 4, 4))[0] >> 5) & 0xFFFF
        svcs.append(imm)
        if imm == 0x1F:
            name = bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X1), 12)).split(b"\0")[0]
            msg["name"] = name
            if port: uc.reg_write(UC_ARM64_REG_X0, 0); uc.reg_write(UC_ARM64_REG_X1, 0x1234)
            else: uc.reg_write(UC_ARM64_REG_X0, 0xE401); uc.reg_write(UC_ARM64_REG_X1, 0xDEADBEEF)
        elif imm == 0x21:
            msg["handle"] = uc.reg_read(UC_ARM64_REG_X0)
            msg["words"] = struct.unpack("<11I", uc.mem_read(TLS, 44))
            uc.reg_write(UC_ARM64_REG_X0, 0)
        elif imm == 0x16:
            msg["closed"] = uc.reg_read(UC_ARM64_REG_X0); uc.reg_write(UC_ARM64_REG_X0, 0)
        else:
            uc.emu_stop()
        # Horizon's kernel zeroes x8-x17 on the way back from every svc (Atmosphere's SvcHandler64): what the routine
        # keeps in them across a call is lost on the console (0.15.20-0.15.21 sent mask 0, offset 0: ignored)
        for r in range(8, 18): uc.reg_write(UC_ARM64_REG_X0 + r, 0)
    mu.hook_add(UC_HOOK_INTR, intr)
    mu.emu_start(CAVE, BACK, count=500)
    pc = mu.reg_read(UC_ARM64_REG_PC)
    same = all(mu.reg_read(UC_ARM64_REG_X0 + i) == regs[i] for i in range(9))   # x8 too: a method's indirect result
    kept = all(mu.reg_read(UC_ARM64_REG_X0 + i) == regs[i] for i in range(18, 29))
    mid = all(mu.reg_read(UC_ARM64_REG_X0 + i) == regs[i] for i in range(29))   # x9-x17 too
    out = dict(pc=pc, svcs=svcs, msg=msg, same=same, kept=kept,
               fp=mu.reg_read(UC_ARM64_REG_X29) == 0x2929 and mu.reg_read(UC_ARM64_REG_X30) == 0x3030,
               sp=mu.reg_read(UC_ARM64_REG_SP), tls=bytes(mu.mem_read(TLS, 0x100)),
               bits=bytes(mu.mem_read(COUNTER + 4, 8)), mid=mid, nzcv=mu.reg_read(UC_ARM64_REG_NZCV))
    return out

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
print("ALL PASSED" if not fails else f"{fails} FAILED"); sys.exit(1 if fails else 0)
