#!/usr/bin/env python3
"""Differential test of tools/lift.py: run sampled game instructions in Unicorn with random state, and write the
translations plus expected results to out/test/ for port/tests/lift_test.cpp to compare."""
import os
os.environ["UC_IGNORE_REG_BREAK"] = "1"
import collections, json, multiprocessing as mp, random, struct, sys, time
from pathlib import Path
import capstone, unicorn as U
from capstone import x86 as X
from unicorn import x86_const as R
sys.path.insert(0, str(Path(__file__).resolve().parent))
from pe import Image
from lift import Lift, Unsupported, base_mnem, regs
ROOT = Path(__file__).resolve().parent.parent
PER_SHAPE, STATES = 5, 10
rnd = random.Random(8190)
DLL = sys.argv[2] if len(sys.argv) > 2 else ''            # usage: lifttest.py <exe>, or <dll> <its short name>; results in out/test or out/test_<name>
FNS = json.load(open(ROOT / ('out/functions_%s.json' % DLL if DLL else 'out/functions.json')))
im = Image(sys.argv[1], FNS['base'] if DLL else None)
md = capstone.Cs(3, capstone.CS_MODE_32)
md.detail = True
SKIP = {'call', 'ret', 'retf', 'int3', 'hlt', 'ud2', 'rdtsc', 'cpuid', 'stmxcsr', 'ldmxcsr', 'jecxz', 'pushal', 'popal', 'loop', 'lcall', 'ljmp', 'wait'}


def shape(i):
    x87 = 0xd8 <= i.opcode[0] <= 0xdf
    return (i.mnemonic, tuple((p.type, p.size) for p in i.operands), (i.opcode[0], i.modrm >> 3 if i.modrm >= 0xc0 else i.modrm >> 3 & 7) if x87 else 0)


def sample(fs):
    """Instructions of these functions, a few of each shape: {shape: {bytes: address}}"""
    per, t0 = collections.defaultdict(dict), time.time()
    for f in fs:
        if time.time() - t0 > 12:
            break
        o = f - im.text[0]
        for i in md.disasm(im.code[o:o + 600], f):
            m = base_mnem(i)
            if m in ('ret', 'int3', 'jmp'):
                break
            if m in SKIP or i.group(capstone.CS_GRP_JUMP) or m in ('push', 'pop') and i.op_str in ('cs', 'ds', 'es', 'ss', 'fs', 'gs'):
                continue
            k = shape(i)
            if len(per[k]) < PER_SHAPE and not any(p.type == X.X86_OP_MEM and p.mem.segment for p in i.operands):
                per[k][bytes(i.bytes)] = f, i.address
    return dict(per)


def collect():
    fs = [int(k, 16) for k in FNS['functions']]
    rnd.shuffle(fs)
    per, picks = collections.defaultdict(dict), []
    with mp.Pool(8) as pool:
        for r in pool.map(sample, [fs[k::8] for k in range(8)]):
            for k, v in r.items():
                per[k].update(v)
    for k in sorted(per, key=str):
        for b, (_, a) in sorted(per[k].items())[:PER_SHAPE]:
            i = next(md.disasm(b, a, 1))
            try:
                picks.append((i, Lift(i).lift()))
            except Unsupported:
                pass
    return picks, per


def main():
    t0 = time.time()
    picks, per = collect()
    print('%d instructions, %d shapes, %.0fs' % (len(picks), len(per), time.time() - t0))

    uc = U.Uc(U.UC_ARCH_X86, U.UC_MODE_32)
    CODE = 0x10000
    uc.mem_map(CODE, 0x1000)
    # mapped up front: one mapping per page makes every further mapping slower. Other addresses are skipped.
    SPANS = [(0x40000, 0x1800000), (0x30000000, 0x40200000)]
    for lo, hi in SPANS:
        uc.mem_map(lo, hi - lo)
    inside = lambda b: any(lo <= b and b + 64 <= hi for lo, hi in SPANS)

    GPR = [R.UC_X86_REG_EAX, R.UC_X86_REG_ECX, R.UC_X86_REG_EDX, R.UC_X86_REG_EBX, R.UC_X86_REG_ESP, R.UC_X86_REG_EBP, R.UC_X86_REG_ESI, R.UC_X86_REG_EDI]
    NAMES = ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi']
    XMM = [R.UC_X86_REG_XMM0 + k for k in range(8)]
    FP = [R.UC_X86_REG_FP0 + k for k in range(8)]
    FB = [(0, 0), (2, 0), (6, 0), (7, 0), (11, 0), (10, 0)]       # cf pf zf sf of df


    def nice():
        return rnd.choice([0.0, 1.0, -1.0, 0.5, rnd.uniform(-10, 10), rnd.uniform(-1e5, 1e5), rnd.uniform(-1, 1), float(rnd.randint(-99999, 99999))])


    def blob(n):
        k = rnd.random()
        if k < .45:
            return b''.join(struct.pack('<f', nice()) for _ in range(n // 4))
        if k < .7:
            return b''.join(struct.pack('<d', nice()) for _ in range(n // 8))
        return rnd.randbytes(n)


    def to80(d):
        q, = struct.unpack('<Q', struct.pack('<d', d))
        s, e, m = q >> 63, q >> 52 & 0x7ff, q & ((1 << 52) - 1)
        return (0, s << 15) if not e and not m else ((1 << 63) | m << 11, s << 15 | (e - 1023 + 16383))


    def from80(t):
        m, se = t
        e, s = se & 0x7fff, -1.0 if se >> 15 else 1.0
        if e == 0x7fff:
            return float('nan') if m << 1 & (1 << 64) - 1 else s * float('inf')
        try:
            return s * (m * 2.0 ** -63) * 2.0 ** (e - 16383)
        except OverflowError:
            return s * float('inf')


    def ea(i, g):
        for p in i.operands:
            if p.type == X.X86_OP_MEM:
                v = p.mem.disp
                for r, sc in ((p.mem.base, 1), (p.mem.index, p.mem.scale)):
                    if r:
                        v += g[NAMES.index(i.reg_name(r))] * sc
                return v & 0xffffffff


    out, skipped = [], collections.Counter()
    for n, (i, _) in enumerate(picks):
        m = base_mnem(i)
        uc.mem_write(CODE, bytes(i.bytes) + b'\x90' * 4)
        uc.ctl_remove_cache(CODE, CODE + 32)
        for _s in range(STATES):
            g = [rnd.choice([rnd.randrange(0x30000000, 0x3ffff000), rnd.getrandbits(32), rnd.randrange(0, 200)]) for _ in range(8)]
            for p in i.operands:                            # pointers stay in a range that can be mapped
                if p.type == X.X86_OP_MEM:
                    if p.mem.base:
                        g[NAMES.index(i.reg_name(p.mem.base))] = rnd.randrange(0x30000000, 0x3ffff000) & ~15
                    if p.mem.index and p.mem.index != p.mem.base:
                        g[NAMES.index(i.reg_name(p.mem.index))] = rnd.randrange(0, 0x1000)
            g[4] = rnd.randrange(0x40000000, 0x40100000) & ~3
            if m.split()[-1][:4] in ('movs', 'stos', 'lods', 'cmps', 'scas') and not i.op_str.startswith('xmm'):
                g[1], g[6], g[7] = rnd.randrange(0, 6), rnd.randrange(0x31000000, 0x31ff0000), rnd.randrange(0x32000000, 0x32ff0000)
            if m in ('shl', 'shr', 'sar', 'rol', 'ror', 'rcl', 'rcr', 'shld', 'shrd') and rnd.random() < .5:
                g[1] = rnd.randrange(0, 40)
            a = ea(i, g)
            blocks = [(x - 32) & 0xffffffff for x in (a if a is not None else g[6], g[7], g[4])]
            if m == 'leave':
                blocks[1] = g[5] = rnd.randrange(0x33000000, 0x33ff0000)
            if not inside(blocks[2]) or (a is not None and not inside(blocks[0])):
                skipped['range'] += 1
                continue
            blocks = [b if inside(b) else 0x34000000 for b in blocks]
            fl = [rnd.getrandbits(1) for _ in range(5)] + [int(rnd.random() < .15)]
            ef = 0x202 | fl[0] | fl[1] << 2 | fl[2] << 6 | fl[3] << 7 | fl[4] << 11 | fl[5] << 10
            xm, st = blob(128), [nice() for _ in range(8)]
            fcw = 0x27f | (rnd.choice([0, 0, 0xc00, 0x400, 0x800]) if m.startswith(('fist', 'frnd')) else 0)   # the CRT changes it only to convert
            for b in blocks:
                uc.mem_write(b, blob(64))
            before = [bytes(uc.mem_read(b, 64)) for b in blocks]
            for r, v in zip(GPR, g):
                uc.reg_write(r, v)
            for k in range(8):
                uc.reg_write(XMM[k], int.from_bytes(xm[16 * k:16 * k + 16], 'little'))
            uc.reg_write(R.UC_X86_REG_FPSW, 0)
            uc.reg_write(R.UC_X86_REG_FPTAG, 0)
            uc.reg_write(R.UC_X86_REG_FPCW, fcw)
            for k in range(8):
                uc.reg_write(FP[k], to80(st[k]))
            uc.reg_write(R.UC_X86_REG_MXCSR, 0x1f80)
            uc.reg_write(R.UC_X86_REG_EFLAGS, ef)
            try:
                uc.emu_start(CODE, CODE + i.size, count=64)
            except U.UcError as e:
                skipped[i.mnemonic + ': ' + str(e)[:40]] += 1
                continue
            if uc.reg_read(R.UC_X86_REG_EIP) != CODE + i.size:
                skipped[i.mnemonic + ': not finished'] += 1
                continue
            e2, sw = uc.reg_read(R.UC_X86_REG_EFLAGS), uc.reg_read(R.UC_X86_REG_FPSW)
            out.append(struct.pack('<I8I6B2x128s8dI3I', n, *g, *fl, xm, *st, fcw, *blocks) + b''.join(before) +
                       struct.pack('<8I6B2x', *(uc.reg_read(r) & 0xffffffff for r in GPR), e2 & 1, e2 >> 2 & 1, e2 >> 6 & 1, e2 >> 7 & 1, e2 >> 11 & 1, e2 >> 10 & 1) +
                       b''.join(uc.reg_read(r).to_bytes(16, 'little') for r in XMM) +
                       struct.pack('<8dI', *(from80(uc.reg_read(r)) for r in FP), sw) + b''.join(bytes(uc.mem_read(b, 64)) for b in blocks))


    def undefined(i):
        m = base_mnem(i)
        if m in ('mul', 'imul'):
            return 'pzs'
        if m.startswith(('fcom', 'fucom')):
            return 'so'
        if m in ('div', 'idiv'):
            return 'cpzso'
        if m in ('bt', 'bts', 'btr', 'btc'):
            return 'pso'
        if m in ('bsf', 'bsr'):
            return 'cpso'
        if m in ('shl', 'sal', 'shr', 'sar', 'rol', 'ror', 'rcl', 'rcr', 'shld', 'shrd'):
            return 'co' if i.operands[0].size < 4 else 'o'
        return ''


    T = ROOT / ('out/test_' + DLL if DLL else 'out/test')
    T.mkdir(exist_ok=True)
    (T / 'cases.bin').write_bytes(b''.join(out))
    with open(T / 'ops.inc', 'w', newline='\n') as f:
        for n, (i, c) in enumerate(picks):
            u, w = regs(c)                                 # also shows that regs() misses nothing
            f.write('static void t%d(Cpu& c) { Loc s; s.c = &c; lv<0x%xu>(s); %s sv<0x%xu>(s); }\n' % (n, u | 63 << 25, c, w | 63 << 25))
        f.write('struct Op { Fn fn; const char *name, *text, *undef; };\nstatic const Op OPS[] = {\n')
        for n, (i, c) in enumerate(picks):
            f.write('{t%d, "%s", "%s %s", "%s"},\n' % (n, i.mnemonic, i.mnemonic, i.op_str, undefined(i)))
        f.write('};\n')
    print('%d cases of %d bytes, %.0fs; skipped %s' % (len(out), len(out[0]), time.time() - t0, dict(skipped.most_common(12))))


if __name__ == '__main__':
    main()
