#!/usr/bin/env python3
"""Find the functions of JustCause2.exe by recursive descent (there is no decompilation to take a list from).

Seeds: entry point, exports, TLS callbacks, and every aligned dword outside .text that points into .text and looks
like a function start. Direct calls and code-address immediates add more. Remaining unvisited, non-padding gaps are
then tried as functions. Output: out/functions.json (derived from the exe: git-ignored).
"""
import argparse, bisect, collections, json, re, struct, sys, time
from pathlib import Path
import capstone
from capstone import x86 as X
sys.path.insert(0, str(Path(__file__).resolve().parent))
from pe import Image

ap = argparse.ArgumentParser()
ap.add_argument('exe')
ap.add_argument('--base', type=lambda v: int(v, 0), help='load address, for a DLL that is moved')
ap.add_argument('--out', default=str(Path(__file__).resolve().parent.parent / 'out/functions.json'))
a = ap.parse_args()
im = Image(a.exe, a.base)
LO, HI = im.text
code = im.code
HI = LO + len(code)
TOP = im.text[1] if im.extra else HI         # where code stops, but for the unpacker of a packed DLL
EXTRA = im.extra or (0, 0)
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.detail = True
seen = bytearray(len(code))          # 1 = instruction start, 2 = instruction body, 3 = jump table / data
funcs, tables, bad, indirect = {}, {}, {}, []
imports = im.imports()
incode = lambda v: LO <= v < TOP or EXTRA[0] <= v < EXTRA[1]
JCC = set(range(0x70, 0x80))


def decode(va):
    o = va - LO
    return next(md.disasm(code[o:o + 16], va, 1), None)


def plausible(va):
    """Does va look like a compiled function start? Aligned after padding/ret, or a usual prologue."""
    o = va - LO
    if seen[o] in (2, 3):
        return False
    if seen[o] == 1:
        return True
    prev = code[o - 1] if o else 0xcc
    if prev in (0xcc, 0x90, 0xc3) or (o >= 3 and code[o - 3] == 0xc2):
        return True
    if va % 16 == 0:
        weak.add(va)            # only aligned: may be a round constant, so tried after all better evidence
    return False


# never emitted by the compiler for user-mode code: a guessed start that reaches one is data
GARBAGE = set('in out insb insw insd outsb outsw outsd hlt les lds iretd aam aad aas aaa daa das salc into enter lcall '
              'ljmp retf sti cli int1 int xlatb loop loope loopne arpl bound pushal popal'.split())
rejected, conflicts, weak, mnem = {}, [], set(), {}
ends = set()                         # addresses right after an instruction that never continues


class Reject(Exception):
    pass


def put(o, v):
    if journal is not None:
        journal.append((o, seen[o]))
    seen[o] = v


def walk(entry, source):
    """Explore one function. A guessed start (not reached by a call) is undone if it turns out not to be code."""
    global journal
    if entry in funcs:
        return []
    guess = source in ('data', 'gap', 'imm')
    journal = [] if guess else None
    marks = (len(indirect), len(tables), len(bad))
    try:
        return explore(entry, source, guess)
    except Reject as e:
        for o, v in reversed(journal):
            seen[o] = v
        del funcs[entry], indirect[marks[0]:]
        for d, n in ((tables, marks[1]), (bad, marks[2])):
            while len(d) > n:
                d.popitem()
        rejected[entry] = '%s: %s' % (source, e)
        return []


def explore(entry, source, guess):
    funcs[entry] = source
    todo, calls, local = [entry], [], set()
    while todo:
        va = todo.pop()
        hist = []
        while incode(va) and va not in local:
            o = va - LO
            if seen[o] == 1 and va != entry:
                break                       # shared tail: already explored
            if seen[o] in (2, 3):
                if guess:
                    raise Reject('overlaps at %#x' % va)
                conflicts.append((entry, va))
            i = decode(va)
            if guess and (i is None or i.mnemonic in GARBAGE):
                raise Reject('%s at %#x' % (i.mnemonic if i else 'undecodable', va))
            if i is None:
                bad[va] = entry
                break
            local.add(va)
            mnem[va] = i.mnemonic
            put(o, 1)
            for k in range(1, i.size):
                if seen[o + k] == 0:
                    put(o + k, 2)
            hist.append(i)
            m, ops = i.id, i.operands
            for p in ops:
                if p.type == X.X86_OP_IMM and m not in (X.X86_INS_CALL,) and not i.group(capstone.CS_GRP_JUMP):
                    v = p.imm & 0xffffffff
                    if incode(v) and i.size >= 5 and (any(va + k in im.relocs for k in range(1, i.size - 3)) if im.relocs is not None else plausible(v)):
                        calls.append((v, 'imm'))
            if m == X.X86_INS_CALL:
                if ops[0].type == X.X86_OP_IMM:
                    if incode(ops[0].imm):
                        calls.append((ops[0].imm, 'call'))
                elif ops[0].type == X.X86_OP_MEM and imports.get(ops[0].mem.disp & 0xffffffff, ('', ''))[1] in NORETURN:
                    break
            elif i.group(capstone.CS_GRP_JUMP):
                if ops[0].type == X.X86_OP_IMM:
                    if incode(ops[0].imm):
                        todo.append(ops[0].imm)
                else:
                    if ops[0].type == X.X86_OP_MEM and ops[0].mem.index and ops[0].mem.scale == 4:
                        todo += table(ops[0].mem.disp & 0xffffffff, hist, va)
                    else:
                        indirect.append(va)
                if m == X.X86_INS_JMP:
                    ends.add(va + i.size)
                    break
            elif m in (X.X86_INS_RET, X.X86_INS_RETF, X.X86_INS_INT3, X.X86_INS_UD2, X.X86_INS_HLT):
                ends.add(va + i.size)
                break
            va += i.size
    return calls


NORETURN = {'ExitProcess', '_CxxThrowException', 'exit', '_exit', 'abort', '?terminate@@YAXXZ', '_purecall'}


def table(t, hist, jva):
    """Targets of `jmp [reg*4 + t]`, bounded by the nearby cmp when there is one."""
    n = None
    for i in reversed(hist[-12:-1]):
        if i.id == X.X86_INS_CMP:           # a limit held in a register is not known here: read on until an entry is no code address
            n = (i.operands[1].imm & 0xffffffff) + 1 if i.operands[1].type == X.X86_OP_IMM else None
            break
        if i.id == X.X86_INS_AND and i.operands[1].type == X.X86_OP_IMM:
            n = (i.operands[1].imm & 0xffffffff) + 1
            break
    out = []
    for k in range(min(n or 1024, 1024)):
        v = im.u32(t + 4 * k)
        if v is None or not incode(v) or (im.relocs is not None and t + 4 * k not in im.relocs) or (incode(t + 4 * k) and seen[t + 4 * k - LO] in (1, 2)):
            break
        out.append(v)
    tables[jva] = (t, out)
    if incode(t):
        for k in range(4 * len(out)):
            put(t - LO + k, 3)
    # a two-level switch keeps its byte selector right after the dword table
    for i in reversed(hist[-6:-1]):
        if i.id == X.X86_INS_MOVZX and i.operands[1].type == X.X86_OP_MEM:
            b = i.operands[1].mem.disp & 0xffffffff
            if incode(b) and n:
                for k in range(min(n, 1024)):
                    if b + k < HI:
                        put(b + k - LO, 3)
            break
    return out


def drain(q):
    q = collections.deque(q)
    while q:
        va, src = q.popleft()
        if va not in funcs and va not in rejected and incode(va) and seen[va - LO] not in (2, 3):
            q.extend(walk(va, src))


t0 = time.time()
drain([(im.entry, 'entry')] + ([(im.extra[0], 'unpacker')] if im.extra else []) + [(v, 'export') for v in im.exports().values() if incode(v)])
print('from entry: %d functions, %.1fs' % (len(funcs), time.time() - t0))
ptrs = set()
for name, va, vs, rs, rp in im.sections[im.pieces:]:
    if name in ('.rdata', '.data', '.tls') or im.relocs is not None:
        for k in range(0, rs - 3, 4):
            v, = struct.unpack_from('<I', im.data, rp + k)
            if incode(v) and (im.relocs is None or va + k in im.relocs):
                ptrs.add(v)
drain([(v, 'data') for v in sorted(ptrs) if plausible(v) or im.relocs is not None])
print('with data pointers: %d functions, %.1fs' % (len(funcs), time.time() - t0))
while weak - set(funcs) - set(rejected):
    n = len(funcs) + len(rejected)
    drain([(v, 'data') for v in sorted(weak)])
    if len(funcs) + len(rejected) == n:
        break
print('with weak guesses: %d functions (%d candidates), %.1fs' % (len(funcs), len(weak), time.time() - t0))
while True:                          # functions packed without padding, and pointers into known code
    new = [v for v in sorted(ptrs) if v not in funcs and v not in rejected and (seen[v - LO] == 1 or (v in ends and not seen[v - LO]))]
    if not new:
        break
    drain([(v, 'data') for v in new])
print('with unpadded functions: %d functions, %.1fs' % (len(funcs), time.time() - t0))
skipped = [v for v in ptrs if v not in funcs and seen[v - LO] != 1]
gaps, p = 0, 0
while p < TOP - LO:                  # leftover code nobody references directly
    if seen[p]:
        p += 1
        continue
    if code[p] in (0xcc, 0x90) or code[p:p + 3] == b'\x8d\x49\x00' or code[p] == 0:
        p += 1
        continue
    va = LO + p
    if va % 16 == 0 or (p and code[p - 1] in (0xcc, 0xc3)):
        gaps += 1
        drain([(va, 'gap')])
    if not seen[p]:
        p += 1
left = sum(1 for p in range(TOP - LO) if not seen[p] and code[p] not in (0xcc, 0x90, 0))
mn = collections.Counter()
for p in range(len(code)):
    if seen[p] == 1:
        mn[mnem[LO + p]] += 1
print('final: %d functions, %.1fs' % (len(funcs), time.time() - t0))
print('sources', dict(collections.Counter(funcs.values())))
print('tables %d, empty %d; indirect jumps %d; undecodable %d; code pointers not used %d; unexplained bytes %d of %d'
      % (len(tables), sum(not t[1] for t in tables.values()), len(indirect), len(bad), len(skipped), left, len(code)))
print('rejected guesses %d, conflicts in trusted code %d' % (len(rejected), len(conflicts)))
print('instructions %d, distinct mnemonics %d' % (sum(mn.values()), len(mn)))
print('garbage left:', {k: v for k, v in mn.items() if k in GARBAGE})
Path(a.out).parent.mkdir(exist_ok=True)
json.dump({'text': [LO, HI], 'entry': im.entry, 'base': im.base, 'functions': {'%#x' % k: v for k, v in sorted(funcs.items())},
           'tables': {'%#x' % k: v for k, v in tables.items()}, 'indirect': indirect,
           'bad': {'%#x' % k: v for k, v in bad.items()}, 'skipped': sorted(skipped), 'mnemonics': mn,
           'rejected': {'%#x' % k: v for k, v in rejected.items()}, 'conflicts': conflicts}, open(a.out, 'w'))
