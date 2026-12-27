#!/usr/bin/env python3
"""Recompile JustCause2.exe to C++: one function `void f_<address>(Cpu&)` per entry of out/functions.json.

A body is everything reachable from the entry without passing through another entry; flags are computed only where a
later instruction reads them. Registers are local variables (Loc in cpu.h) that are read from the Cpu at the start and after
calls and written back before calls and returns, only where they may have changed. Output is derived from the player's exe and git-ignored: out/recomp/r_NNN.cpp.
"""
import argparse, collections, json, multiprocessing as mp, struct, sys, time
import zlib
from pathlib import Path
import capstone
from capstone import x86 as X
sys.path.insert(0, str(Path(__file__).resolve().parent))
from pe import Image
from lift import Lift, Unsupported, flags, base_mnem, regs, CC, CX, SP
ROOT = Path(__file__).resolve().parent.parent


def init(exe, out, fns, prefix):
    global PRE, im, md, funcs, tables, LO, HI, OUT, SETJMP
    j = json.load(open(fns))
    im, OUT, PRE = Image(exe, j['base'] if prefix else None), Path(out), prefix
    LO, HI = j['text']
    funcs = {int(k, 16) for k in j['functions']}
    if not prefix:
        no_lost_wake()
    tables = {int(k, 16): v[1] for k, v in j['tables'].items()}
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True
    # thunks (jmp [import]) to setjmp, which has to be expanded where it is called
    SETJMP = {t for t in funcs if im.code[t - LO:t - LO + 2] == b'\xff\x25' and
              im.imports().get(struct.unpack_from('<I', im.code, t - LO + 2)[0], ('', ''))[1] == '_setjmp3'}


def no_lost_wake():
    """A mistake of the game itself. Its condition variable (0xa9e7a0: a count of those who wait, an event that wakes all of them) lets go of its lock
    and only then clears the event, when the last one has woken. If another thread has just joined and been called in between, the call is lost and that
    thread sleeps for ever. The two steps, 12 and 14 bytes that lie one after the other, change places: the event is cleared under the lock."""
    at = 0xa9e7fb - LO
    b = bytes(im.code[at:at + 26])
    if zlib.crc32(b) != 0xe47e695:
        return print('the condition variable is not where it is expected; left as it is')
    unlock, clear = b[:12], b[12:]
    rel = struct.unpack_from('<i', unlock, 5)[0] - len(clear)                      # the call within the moved part
    im.code = im.code[:at] + clear + unlock[:5] + struct.pack('<i', rel) + unlock[9:] + im.code[at + 26:]


def jumps(i):
    return i.group(capstone.CS_GRP_JUMP) or i.id == X.X86_INS_LOOP


def entry_flags(t, memo={}):
    """The flags a function reads before it sets them. Real functions read none, but some pointers that discover.py finds
    in data are not functions and point into the middle of one, which is then split there."""
    if t in memo:
        return memo[t]
    memo[t], va, live, got = 0, t, 63, 0
    for _ in range(40):
        i = next(md.disasm(im.code[va - LO:va - LO + 16], va, 1), None) if LO <= va < HI else None
        if i is None or not live or base_mnem(i) in ('call', 'ret'):
            break
        f = flags(i)
        got |= f[0] & live
        live &= ~f[1]
        if jumps(i) and i.operands[0].type == X.X86_OP_IMM:
            dest = i.operands[0].imm
            if base_mnem(i) == 'jmp':
                va = dest
                continue
            got |= entry_flags(dest) & live if dest > va else live
        elif jumps(i):
            break
        va += i.size
    memo[t] = got
    return got


def body(entry, stats):
    ins, succ, todo, calls = {}, {}, [entry], set()
    while todo:
        va = todo.pop()
        while va not in ins and LO <= va < HI:
            if va != entry and va in funcs:
                break
            i = next(md.disasm(im.code[va - LO:va - LO + 16], va, 1), None)
            if i is None:
                break
            ins[va] = i
            nxt, m, out = va + i.size, base_mnem(i), []
            stop = m in ('ret', 'retf', 'int3', 'hlt', 'ud2', 'jmp')
            if jumps(i):
                out = [i.operands[0].imm] if i.operands[0].type == X.X86_OP_IMM else list(tables.get(va, []))
                todo += [t for t in out if t not in funcs or t == entry]
            if not stop:
                out = out + [nxt]
            succ[va] = out
            if stop:
                break
            va = nxt
    # which flags does anything after each instruction read (calls and returns: none, by the calling convention)
    order = sorted(ins, reverse=True)
    need, fl = dict.fromkeys(ins, 0), {a: flags(ins[a]) for a in ins}
    again = True
    while again:
        again = False
        for a in order:
            o = 0
            if base_mnem(ins[a]) not in ('call', 'ret'):
                for t in succ[a]:
                    o |= need[t] if t in need else entry_flags(t)
            v = fl[a][0] | (o & ~fl[a][1])
            if v != need[a]:
                need[a], again = v, True
    labels = {t for a in ins for t in succ[a] if jumps(ins[a]) and t in ins}
    # ebp points into the stack if the function sets it up that way and never uses it for anything else
    setbp = [i.op_str for i in ins.values() if i.op_str.startswith('ebp, ') and base_mnem(i) in ('mov', 'lea')]
    frame = any(x == 'ebp, esp' for x in setbp) and all('esp' in x or x in ('ebp, dword ptr [ebx + 4]', 'ebp, dword ptr [ebp]') for x in setbp)
    code, use, chg = {}, {}, {}
    for a, i in ins.items():
        m = base_mnem(i)
        if m in ('call', 'jmp') and i.operands[0].type != X.X86_OP_IMM:
            use[a], chg[a] = regs(Lift(i).rd(i.operands[0]))
        elif m in ('jecxz', 'loop'):
            use[a], chg[a] = CX, CX if m == 'loop' else 0
        elif m not in ('call', 'ret', 'retf', 'int3', 'hlt', 'ud2', 'lcall', 'ljmp') and not jumps(i):
            o = 0
            for t in succ[a]:
                o |= need[t] if t in need else entry_flags(t)
            try:
                code[a] = Lift(i, fl[a][2] & o, frame).lift()
            except (Unsupported, IndexError) as e:
                stats[i.mnemonic if isinstance(e, IndexError) else str(e)] += 1
                code[a] = 'jc2_trap(c, 0x%xu, "unsupported: %s %s");' % (a, i.mnemonic, i.op_str)
            use[a], chg[a] = regs(code[a])
    U = SP
    for v in use.values():
        U |= v
    # what differs from the Cpu before each instruction
    diff, todo = {entry: 0}, [entry]
    while todo:
        a = todo.pop()
        o = 0 if base_mnem(ins[a]) == 'call' else diff[a] | chg.get(a, 0)
        for t in succ[a]:
            if t in ins and (t not in diff or o & ~diff[t]):
                diff[t] = diff.get(t, 0) | o
                todo.append(t)

    def save(m, sep=' '):
        return 'sv<0x%xu>(s);%s' % (m, sep) if m else ''

    def go(t, a):
        if t in ins:
            labels.add(t)
            back = 'jc2_spin(); ' if (a, t) in ends else 'AGAIN; ' if t <= a else ''
            return ('{ %sgoto L_%x; }' if back else '%sgoto L_%x;') % (back, t)
        if t in funcs:
            calls.add(t)
            return '{ %sf_%08x(c); return; }' % (save(diff[a] | chg.get(a, 0) | entry_flags(t) << 25), t)
        return '{ %sjc2_dispatch(c, 0x%xu); return; }' % (save(diff[a] | chg.get(a, 0)), t)
    ends, reads = waits(ins, succ, frame)
    L, addrs = [], sorted(ins)
    if addrs[0] != entry:
        labels.add(entry)
        L.append((None, 'goto L_%x;' % entry))
    for k, a in enumerate(addrs):
        i, m = ins[a], base_mnem(ins[a])
        if a not in diff:
            continue
        sync, back = save(diff[a] | SP), 'lv<0x%xu>(s);' % (U | need.get(a + i.size, 0) << 25)
        nxt = a + i.size
        far = m in ('call', 'jmp', 'lcall', 'ljmp') and i.operands[0].type != X.X86_OP_IMM and i.operands[0].size != 4
        if far or m in ('lcall', 'ljmp', 'retf'):
            stats['far ' + m] += 1
            c = 'jc2_trap(c, 0x%xu, "far %s"); return;' % (a, m)
        elif m == 'call':
            o = i.operands[0]
            if o.type == X.X86_OP_IMM:
                t = o.imm & 0xffffffff
                if t in SETJMP:
                    c = '%sSETJMP(c) %s' % (sync, back)
                elif t in funcs:
                    calls.add(t)
                    c = 'push(s, 0x%xu); %sf_%08x(c); %s' % (nxt, sync, t, back)
                else:
                    c = 'push(s, 0x%xu); %sjc2_dispatch(c, 0x%xu); %s' % (nxt, sync, t, back)
            else:
                c = '{ uint32_t t = %s; push(s, 0x%xu); %sjc2_dispatch(c, t); } %s' % (Lift(i).rd(o), nxt, sync, back)
        elif m == 'ret':
            c = 's.esp += %d; %sreturn;' % (4 + (i.operands[0].imm if i.operands else 0), sync)
        elif jumps(i):
            o = i.operands[0]
            if o.type == X.X86_OP_IMM:
                cond = '' if m == 'jmp' else 'if (s.ecx == 0) ' if m == 'jecxz' else 'if (--s.ecx) ' if m == 'loop' else 'if (%s) ' % CC[m[1:]][0]
                c = cond + go(o.imm & 0xffffffff, a)
            else:
                t = Lift(i).rd(o)
                if tables.get(a):
                    c = 'switch (%s) { %s default: %sjc2_trap(c, 0x%xu, "jump table"); return; }' % (
                        t, ' '.join('case 0x%xu: %s' % (x, go(x, a)) for x in sorted(set(tables[a]))), sync, a)
                else:
                    c = '{ uint32_t t = %s; %sjc2_dispatch(c, t); return; }' % (t, save(diff[a]))
        elif m in ('int3', 'hlt', 'ud2'):
            c = '%sjc2_trap(c, 0x%xu, "%s"); return;' % (sync, a, m)
        else:
            c = code[a] + (' SEEN;' if a in reads else '')
        L.append((a, c))
        if m not in ('ret', 'retf', 'int3', 'hlt', 'ud2', 'jmp') and (k + 1 == len(addrs) or addrs[k + 1] != nxt):
            L.append((None, go(nxt, a)))
    src = ['void f_%08x(Cpu& c) { Loc s; s.c = &c; lv<0x%xu>(s);' % (entry, U | need[entry] << 25)]
    for a, c in L:
        if a in labels:
            src.append('L_%x:;' % a)
        if c:
            src.append(' ' + c)
    src.append('}')
    return '\n'.join(src), calls, len(ins)


def waits(ins, succ, frame):
    """Loops that wait for another thread: they read memory, write none but with locked instructions, call nothing, and look at the same place each time.
    frame: ebp points into the stack, which other threads do not write. Returns the jumps back and the instructions that read."""
    pred, ends, reads = collections.defaultdict(list), set(), set()
    for a in ins:
        for t in succ[a]:
            pred[t].append(a)
    for a in ins:
        for t in succ[a]:
            if t > a or t not in ins:
                continue
            loop, todo = {t}, [a]
            while todo and len(loop) < 24:
                x = todo.pop()
                if x not in loop:
                    loop.add(x)
                    todo += pred[x]
            round_, more = {t}, [t]                    # of these only what the jump's target leads to: a jump back need not close a loop
            while more:
                for x in succ[more.pop()]:
                    if x in loop and x not in round_:
                        round_.add(x)
                        more.append(x)
            if todo or a not in round_:
                continue
            loop = round_
            at, changed, look, ok = set(), set(), set(), True
            for x in loop:
                i = ins[x]
                ok &= not i.group(X.X86_GRP_CALL) and base_mnem(i) not in ('push', 'pop')
                locked = i.prefix[0] == 0xf0 or base_mnem(i) == 'xchg'
                for o in i.operands:
                    if o.type == X.X86_OP_MEM and base_mnem(i) != 'lea':
                        ok &= locked or not (o.access & 2 or base_mnem(i).startswith(('fst', 'fist')))      # capstone does not tell that these write
                        look.add(x)
                        at |= {i.reg_name(q) for q in (o.mem.base, o.mem.index) if q}
                changed |= {i.reg_name(q) for q in i.regs_access()[1]}
            if ok and look and not at & changed and 'esp' not in at and not (frame and 'ebp' in at):
                ends.add((a, t))
                reads |= look
    flag = {(o.size, i.op_str[i.op_str.index('['):].split(']')[0]) for i in map(ins.get, reads) for o in i.operands if o.type == X.X86_OP_MEM}
    for a, i in ins.items():                           # who finds the flag set already, before the loop, must see what came before it too
        if any(o.type == X.X86_OP_MEM and o.access & 1 and (o.size, i.op_str[i.op_str.index('['):].split(']')[0]) in flag for o in i.operands):
            reads.add(a)
    return ends, reads


def shard(job):
    n, entries = job
    stats, out, calls, count = collections.Counter(), [], set(), 0
    for e in entries:
        t, c, k = body(e, stats)
        out.append(t)
        calls |= c
        count += k
    head = '#include "cpu.h"\n' + ('#include "guest_jump.h"\n' if any('SETJMP(c)' in t for t in out) else '') + ''.join('void f_%08x(Cpu&);\n' % c for c in sorted(calls | set(entries)))
    tail = '\nstatic const uint32_t A[] = {%s};\nstatic const Fn F[] = {%s};\n__attribute__((constructor)) static void reg() { jc2_register(A, F, %d); }\n' % (
        ','.join('0x%xu' % e for e in entries), ','.join('f_%08x' % e for e in entries), len(entries))
    p, text = OUT / ('r_%s%03d.cpp' % (PRE, n)), head + '\n'.join(out) + tail
    if not p.exists() or p.read_text() != text:       # unchanged shards keep their timestamp: no recompile
        p.write_text(text, newline='\n')
    return stats, count, len(text)


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('exe')
    ap.add_argument('--dll', default='', help='short name: a DLL, with its functions in out/functions_<name>.json')
    ap.add_argument('--shards', type=int, default=192)
    a = ap.parse_args()
    t0, out = time.time(), ROOT / 'out/recomp'
    out.mkdir(parents=True, exist_ok=True)
    fns = ROOT / ('out/functions_%s.json' % a.dll if a.dll else 'out/functions.json')
    j = json.load(open(fns))
    fs = sorted(int(k, 16) for k in j['functions'])
    lo, hi = fs[0], fs[-1] + 1
    jobs = [[] for _ in range(a.shards)]
    for f in fs:                                       # equal address ranges: similar amounts of code per shard
        jobs[(f - lo) * a.shards // (hi - lo)].append(f)
    stats, n, size = collections.Counter(), 0, 0
    with mp.Pool(12, init, (a.exe, str(out), str(fns), a.dll and a.dll + '_')) as pool:
        for s, c, z in pool.imap_unordered(shard, list(enumerate(jobs))):
            stats += s
            n += c
            size += z
    crc = zlib.crc32(open(a.exe, 'rb').read())
    p, text = out / 'r_exe.cpp', '#include <stdint.h>\nextern const uint32_t jc2_exe_crc = 0x%08xu;\n' % crc
    if a.dll:                                          # the runtime loads these with the program: see load() in main.cpp
        p, text = out / ('r_%s.cpp' % a.dll), '''#include <stdint.h>
void rt_module(const char* file, uint32_t base, uint32_t crc);
__attribute__((constructor)) static void reg() { rt_module("%s", 0x%xu, 0x%08xu); }
''' % (Path(a.exe).name, j['base'], crc)
    if not p.exists() or p.read_text() != text:
        p.write_text(text, newline='\n')
    print('%d functions, %d instructions, %.0f MB of C++, %.1fs' % (len(fs), n, size / 1e6, time.time() - t0))
    print('unsupported %d:' % sum(stats.values()), dict(stats.most_common(40)))
