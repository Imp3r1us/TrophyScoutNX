#!/usr/bin/env python3
"""Turns a Level-5 game's PlayStation trophy config into TrophyScout rules (source/level5_rules.cpp).

usage: level5_trophy_rules.py <trophy_config.cfg.bin> <switch main: NSO or decompressed image>

trophy_config.cfg.bin comes from the PS3 / Vita / PS4 version (Ni no Kuni PS3: HS02_ADAT.SDAT -> PSARC ->
data/rc/system/system_base.hpk.zarc -> HPK). It is a big-endian Level-5 cfg.bin: TROPHY_CONFIG_ADD
[trophy, ..., condition], the condition a base64 expression in reverse Polish order:
  35 <crc u32> <len u16> <argc u8> {28 <len u16> <n u8> <tokens>}*  call a function
  32 <u32> int   34 <u32> hash   70 >   71 >=   78 ==   8F &&
Function names come from the Switch main: the engine hashes names with CRC-32 without the final xor.
Prints one rule per trophy ("10 = GetGlobalIntFlag(#99D921EB) >= 50"); anything it can't express is an error.
"""
import base64
import re
import struct
import sys
import zlib

OPS = {0x70: '>', 0x71: '>=', 0x78: '=='}


def lz4_block(src, size):
    out = bytearray()
    i = 0
    while i < len(src):
        t = src[i]
        i += 1
        n = t >> 4
        if n == 15:
            while True:
                b = src[i]
                i += 1
                n += b
                if b != 255:
                    break
        out += src[i:i + n]
        i += n
        if i >= len(src) or len(out) >= size:
            break
        off = src[i] | (src[i + 1] << 8)
        i += 2
        m = t & 15
        if m == 15:
            while True:
                b = src[i]
                i += 1
                m += b
                if b != 255:
                    break
        m += 4
        st = len(out) - off
        for k in range(m):
            out.append(out[st + k])
    return bytes(out)


def load_main(path):
    d = open(path, 'rb').read()
    if d[:4] != b'NSO0':
        return d
    flags = struct.unpack_from('<I', d, 0xC)[0]
    parts = []
    for k in range(3):
        foff, moff, msize = struct.unpack_from('<III', d, 0x10 + k * 0x10)
        csize = struct.unpack_from('<I', d, 0x60 + k * 4)[0]
        raw = d[foff:foff + csize]
        parts.append((moff, lz4_block(raw, msize) if flags & (1 << k) else raw))
    img = bytearray(max(m + len(x) for m, x in parts))
    for m, x in parts:
        img[m:m + len(x)] = x
    return bytes(img)


def cfg_entries(cfg):
    n, so, sl, _ = struct.unpack_from('>IIII', cfg, 0)
    st = cfg[so:so + sl]
    p = 16
    for _ in range(n):
        cnt = cfg[p + 4]
        types = [(cfg[p + 5 + k // 4] >> ((k % 4) * 2)) & 3 for k in range(cnt)]
        q = p + 4 + ((1 + (cnt + 3) // 4 + 3) // 4) * 4
        vals = []
        for t in types:
            v = struct.unpack_from('>I', cfg, q)[0]
            q += 4
            if t == 0 and v != 0xFFFFFFFF:
                vals.append(st[v:st.index(b'\0', v)])
            elif t == 1:
                vals.append(struct.unpack('>i', struct.pack('>I', v))[0])
            else:
                vals.append(v)
        yield vals
        p = q


def parse(b, i, end, names):
    out = []
    while i < end:
        op = b[i]
        if op == 0x35:
            crc, alen = struct.unpack_from('>IH', b, i + 1)
            argc = b[i + 7]
            j = i + 8
            args = []
            for _ in range(argc):
                if b[j] != 0x28:
                    raise ValueError('argument marker %02X' % b[j])
                ln = struct.unpack_from('>H', b, j + 1)[0]
                a = parse(b, j + 4, j + 3 + ln, names)
                if len(a) != 1 or a[0][0] not in ('int', 'hash'):
                    raise ValueError('argument is not a constant')
                args.append(a[0])
                j += 3 + ln
            if j != i + 7 + alen:
                raise ValueError('call length')
            if crc not in names:
                raise ValueError('function %08X not in main' % crc)
            out.append(('call', names[crc], args))
            i = j
        elif op in (0x32, 0x34):
            out.append(('int' if op == 0x32 else 'hash', struct.unpack_from('>I', b, i + 1)[0]))
            i += 5
        else:
            out.append(('op', op))
            i += 1
    return out


def call_text(c):
    return '%s(%s)' % (c[1], ', '.join(('#%08X' % v) if k == 'hash' else str(struct.unpack('>i', struct.pack('>I', v))[0])
                                       for k, v in c[2]))


def rule_text(rpn):
    """RPN of comparisons joined by && -> "a op b && c op d"."""
    stack = []
    for t in rpn:
        if t[0] in ('call', 'int', 'hash'):
            stack.append(t)
            continue
        op = t[1]
        if op == 0x8F:
            b, a = stack.pop(), stack.pop()
            if a[0] != 'term' or b[0] != 'term':
                raise ValueError('&& of non-comparisons')
            stack.append(('term', a[1] + ' && ' + b[1]))
        elif op in OPS:
            b, a = stack.pop(), stack.pop()
            if a[0] != 'call':
                raise ValueError('comparison without a call on the left')
            rhs = call_text(b) if b[0] == 'call' else str(struct.unpack('>i', struct.pack('>I', b[1]))[0])
            stack.append(('term', '%s %s %s' % (call_text(a), OPS[op], rhs)))
        else:
            raise ValueError('operator %02X not known' % op)
    if len(stack) != 1:
        raise ValueError('expression leaves %d values' % len(stack))
    s = stack[0]
    return s[1] if s[0] == 'term' else call_text(s) if s[0] == 'call' else None


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    cfg = open(sys.argv[1], 'rb').read()
    img = load_main(sys.argv[2])
    names = {}
    for m in re.finditer(rb'[A-Za-z_][A-Za-z0-9_]{2,60}', img):
        names.setdefault(zlib.crc32(m.group()) ^ 0xFFFFFFFF, m.group().decode())
    bad = 0
    for vals in cfg_entries(cfg):
        if len(vals) != 7 or not isinstance(vals[6], bytes):
            continue
        b = base64.b64decode(vals[6])
        try:
            print('%d = %s' % (vals[0], rule_text(parse(b, 6, 5 + b[4], names))))
        except (ValueError, IndexError) as e:
            bad += 1
            print('# %d: %s' % (vals[0], e))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
