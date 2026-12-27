#!/usr/bin/env python3
"""Look through compiled code for loops that can never end or never look at memory again: python tools/loops.py <jc2.exe | jc2.elf> [prefix of the names, f_]

For every recompiled function in the program: a loop (a strongly connected part of its flow) that reads no memory and calls nothing can only wait for itself.
"endless": there is no way out of it, or the way out hangs on nothing that goes on changing; a few of these leave on their second pass, look at them.
"blind": it counts or computes, without a look at memory."""
import bisect, collections, multiprocessing as mp, struct, sys
import capstone
from capstone import CS_GRP_CALL, CS_GRP_JUMP, CS_GRP_RET


def program(path):
    """(machine, base address, code, {address: name}) of a PE or ELF file with symbols"""
    d = open(path, 'rb').read()
    if d[:2] == b'MZ':
        pe = struct.unpack_from('<I', d, 0x3c)[0]
        n, _, symp, symn, opt = struct.unpack_from('<HIIIH', d, pe + 6)
        base = struct.unpack_from('<Q', d, pe + 48)[0]
        secs = [struct.unpack_from('<8sIIII', d, pe + 24 + opt + 40 * k) for k in range(n)]
        s, strs, syms, k = secs[0], symp + 18 * symn, {}, 0
        while k < symn:
            nm, v, sec, ty, cl, aux = struct.unpack_from('<8sIhHBB', d, symp + 18 * k)
            if sec == 1 and cl in (2, 3):
                if nm[:4] == b'\0\0\0\0':
                    o = strs + struct.unpack_from('<I', nm, 4)[0]
                    nm = d[o:d.index(b'\0', o)]
                nm = nm.rstrip(b'\0').decode()
                if not nm.startswith('.'):
                    syms[base + s[2] + v] = nm
            k += 1 + aux
        return 'x86', base + s[2], d[s[4]:s[4] + s[1]], syms
    shoff, shn = struct.unpack_from('<Q', d, 40)[0], struct.unpack_from('<H', d, 60)[0]
    sh = [struct.unpack_from('<IIQQQQIIQQ', d, shoff + 64 * k) for k in range(shn)]
    syms, tab = {}, next(s for s in sh if s[1] == 2)
    strs = sh[tab[6]][4]
    for o in range(tab[4], tab[4] + tab[5], 24):
        nm, info, _, sec, v, _ = struct.unpack_from('<IBBHQQ', d, o)
        if info & 15 == 2 and 0 < sec < shn:
            syms[v], text = d[strs + nm:d.index(b'\0', strs + nm)].decode(), sh[sec]
    return 'x86' if struct.unpack_from('<H', d, 18)[0] == 62 else 'arm', text[3], d[text[4]:text[4] + text[5]], syms


def sccs(succ):
    """Tarjan without recursion"""
    num, low, on, st, out, c = {}, {}, set(), [], [], 0
    for r in succ:
        if r in num:
            continue
        work = [(r, iter(succ[r]))]
        num[r] = low[r] = c = c + 1
        st.append(r)
        on.add(r)
        while work:
            v, it = work[-1]
            for w in it:
                if w not in num:
                    num[w] = low[w] = c = c + 1
                    st.append(w)
                    on.add(w)
                    work.append((w, iter(succ[w])))
                    break
                if w in on:
                    low[v] = min(low[v], num[w])
            else:
                work.pop()
                if work:
                    low[work[-1][0]] = min(low[work[-1][0]], low[v])
                if low[v] == num[v]:
                    s = set()
                    while v not in s:
                        s.add(st.pop())
                    on -= s
                    if len(s) > 1 or v in succ[v]:
                        out.append(s)
    return out


def look(job):
    arch, va, code = job
    global md
    if 'md' not in globals():
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64) if arch == 'x86' else capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
        md.detail = True
    IMM = capstone.x86.X86_OP_IMM if arch == 'x86' else capstone.arm64.ARM64_OP_IMM
    ins = {i.address: i for i in md.disasm(code, va)}
    succ = {}
    for a, i in ins.items():
        nxt, m = a + i.size, i.mnemonic
        if m in ('ret', 'ud2', 'brk', 'int3'):
            succ[a] = []
        elif arch == 'x86' and i.group(CS_GRP_JUMP):
            t = [i.operands[0].imm] if i.operands[0].type == IMM else []
            succ[a] = [x for x in t + ([nxt] if m != 'jmp' else []) if x in ins]
        elif arch == 'arm' and (m in ('b', 'br') or m.startswith('b.') or m in ('cbz', 'cbnz', 'tbz', 'tbnz')):
            t = [i.operands[-1].imm] if m != 'br' else []
            succ[a] = [x for x in t + ([nxt] if m not in ('b', 'br') else []) if x in ins]
        else:
            succ[a] = [nxt] if nxt in ins else []
    if not any(t <= a for a in succ for t in succ[a]):
        return []

    def mem(i):
        if arch == 'arm':
            return i.mnemonic.startswith(('ld', 'cas', 'swp'))
        return i.mnemonic not in ('lea', 'nop') and any(o.type == capstone.x86.X86_OP_MEM and o.access & 1 for o in i.operands) or i.mnemonic.startswith(('rep', 'movs', 'cmps', 'scas'))

    def call(i):
        return i.group(CS_GRP_CALL) or i.mnemonic in ('bl', 'blr', 'call')

    def access(i):
        """registers read and written, the flags as F; for ARM capstone leaves the flags out"""
        r, w = ({'F' if md.reg_name(x) in ('flags', 'rflags', 'eflags', 'nzcv') else full(x) for x in q} for q in i.regs_access())
        if arch == 'arm':
            m = i.mnemonic
            if m in ('cmp', 'cmn', 'tst', 'ccmp', 'ccmn', 'fcmp', 'fcmpe', 'fccmp', 'fccmpe'):      # capstone takes their first register for written
                r, w = r | w - {'F'}, {'F'}
            if i.update_flags or m in ('cmp', 'cmn', 'tst', 'ccmp', 'ccmn', 'fcmp', 'fcmpe', 'fccmp', 'fccmpe', 'adds', 'subs', 'ands', 'bics', 'adcs', 'sbcs', 'negs', 'ngcs'):
                w |= {'F', full(i.operands[0].reg)} if i.operands and m not in ('nop',) else {'F'}
            if m.startswith(('b.', 'cs', 'ccm', 'fccm', 'fcsel', 'cinc', 'cinv', 'cneg', 'adc', 'sbc', 'ngc')):
                r.add('F')
        return r, w
    res = []

    def full(r):
        if arch == 'x86':
            n = md.reg_name(r)
            for x in ('ax', 'bx', 'cx', 'dx'):
                if n in ('r' + x, 'e' + x, x, x[0] + 'l', x[0] + 'h'):
                    return x
            for x in ('si', 'di', 'bp', 'sp'):
                if n in ('r' + x, 'e' + x, x, x + 'l'):
                    return x
            return n.rstrip('dwb') if n[0] == 'r' and n[1].isdigit() else n.replace('ymm', 'xmm')
        n = md.reg_name(r)
        return 'x' + n[1:] if n[0] == 'w' and n[1:].isdigit() else 'v' + n[1:] if n[0] in 'bhsdqv' and n[1:].isdigit() else n
    todo = [set(succ)]
    while todo:                                        # inner loops too: take away the loop's head and look again
        part = todo.pop()
        for s in sccs({a: [t for t in succ[a] if t in part] for a in part}):
            quiet = not any(mem(ins[a]) or call(ins[a]) for a in s)
            if not quiet:
                heads = {t for a in succ if a not in s for t in succ[a] if t in s} or {min(s)}
                if len(s) > 1:
                    todo.append(s - {min(heads)})
                continue
            outs = [a for a in s if any(t not in s for t in succ[a]) or not succ[a] or ins[a].mnemonic in ('jmp', 'br') and not succ[a]]
            wr = collections.defaultdict(set)          # register -> what it is made of inside the loop
            for a in s:
                r, w = access(ins[a])
                for x in w:
                    wr[x] |= r
            # a register varies if it depends, through registers written in the loop, on itself
            def reach(x):
                seen, t = set(), [x]
                while t:
                    for y in wr.get(t.pop(), ()):
                        if y in wr and y not in seen:
                            seen.add(y)
                            t.append(y)
                return seen
            vary = {x for x in wr if x in reach(x)}
            live = set()
            for a in outs:
                for x in access(ins[a])[0]:
                    live |= {x} | reach(x)
            kind = 'endless' if not outs or not live & vary else 'blind'
            res.append((kind, min(s), len(s), len(outs), '; '.join('%s %s' % (ins[a].mnemonic, ins[a].op_str) for a in sorted(s)[:14])))
    return res


if __name__ == '__main__':
    arch, base, code, syms = program(sys.argv[1])
    at = sorted(syms)
    jobs, names = [], []
    pre = sys.argv[2] if len(sys.argv) > 2 else 'f_'
    for k, a in enumerate(at):
        n = syms[a]
        if (n.startswith('_Z10' + pre) or pre == 'all') and a - base < len(code):
            e = at[k + 1] if k + 1 < len(at) else base + len(code)
            jobs.append((arch, a, code[a - base:e - base]))
            names.append(n)
    kinds, out = collections.Counter(), []
    with mp.Pool(4) as p:
        for n, r in zip(names, p.imap(look, jobs, 200)):
            for x in r:
                kinds[x[0]] += 1
                out.append((n, *x))
    for n, k, a, z, o, t in sorted(out, key=lambda x: (x[1] != 'endless', x[2])):
        print('%-8s %s +%x: %d instructions, %d ways out: %s' % (k, n[3:].replace('R3Cpu', '') if pre != 'all' else n, a - next(x for x in [at[bisect.bisect_right(at, a) - 1]]), z, o, t))
    print('%d functions, %s' % (len(jobs), dict(kinds)))
