"""Translate one x86 instruction (capstone, detail on) to C++ over port/runtime/cpu.h.

The code works on `Loc& s`, the registers as local variables, and `Cpu& c` for the little that stays in memory."""
import re
from capstone import x86 as X

C, Z, S_, O, P, FP = 1, 2, 4, 8, 16, 32              # FP: the x87 condition codes
ALL = 31
CC = {'e': ('s.zf', Z), 'ne': ('!s.zf', Z), 's': ('s.sf', S_), 'ns': ('!s.sf', S_), 'b': ('s.cf', C), 'ae': ('!s.cf', C),
      'be': ('(s.cf | s.zf)', C | Z), 'a': ('!(s.cf | s.zf)', C | Z), 'l': ('s.lt', S_ | O),
      'ge': ('!s.lt', S_ | O), 'le': ('(s.zf | s.lt)', Z | S_ | O),
      'g': ('!(s.zf | s.lt)', Z | S_ | O), 'o': ('s.of', O), 'no': ('!s.of', O), 'p': ('s.pf', P), 'np': ('!s.pf', P)}
W = {'b': 1, 'w': 2, 'd': 4}
FS = X.X86_REG_FS


class Unsupported(Exception):
    pass


class Types(dict):
    def __missing__(self, k):
        raise Unsupported('operand size %d' % k)


T = Types({1: 'uint8_t', 2: 'uint16_t', 4: 'uint32_t', 8: 'uint64_t'})


def base_mnem(i):
    m = i.mnemonic
    for p in ('lock ', 'notrack ', 'repz '):
        m = m.replace(p, '') if not (p == 'repz ' and 'ret' not in m) else m
    return m


def flags(i):
    """(flags read, flags certainly overwritten, flags possibly written)"""
    m = base_mnem(i)
    if m in ('fcom', 'fcomp', 'fcompp', 'fucom', 'fucomp', 'fucompp', 'ftst', 'fxam', 'ficom', 'ficomp', 'fninit', 'finit'):
        return 0, FP, FP
    if m in ('fnstsw', 'fstsw'):
        return FP, 0, 0
    if m in ('fsin', 'fcos', 'fsincos', 'fptan', 'fprem', 'fprem1'):
        return 0, 0, FP
    if m in ('add', 'sub', 'cmp', 'and', 'or', 'xor', 'test', 'neg', 'xadd', 'cmpxchg', 'comiss', 'ucomiss', 'comisd', 'ucomisd',
             'fcomi', 'fcompi', 'fucomi', 'fucompi', 'cmpsb', 'cmpsw', 'scasb', 'scasw', 'scasd', 'popfd'):
        return 0, ALL, ALL
    if m == 'cmpsd' and not i.op_str.startswith('xmm'):
        return 0, ALL, ALL
    if m.startswith(('repe ', 'repne ')):
        return 0, 0, ALL
    if m in ('adc', 'sbb'):
        return C, ALL, ALL
    if m in ('inc', 'dec'):
        return 0, ALL & ~C, ALL & ~C
    if m in ('shl', 'sal', 'shr', 'sar', 'shld', 'shrd'):
        c = i.operands[-1]
        sure = len(i.operands) == 1 or (c.type == X.X86_OP_IMM and c.imm & 31)
        return 0, ALL if sure else 0, ALL
    if m in ('rol', 'ror'):
        return 0, 0, C | O
    if m in ('rcl', 'rcr'):
        return C, 0, C | O
    if m in ('mul', 'imul'):
        return 0, C | O, C | O
    if m in ('bt', 'bts', 'btr', 'btc', 'clc', 'stc'):
        return 0, C, C
    if m == 'cmc':
        return C, C, C
    if m in ('bsf', 'bsr'):
        return 0, Z, Z
    if m == 'sahf':
        return 0, ALL & ~O, ALL & ~O
    if m in ('lahf', 'pushfd'):
        return ALL, 0, 0
    for p in ('set', 'cmov', 'j'):
        if m.startswith(p) and m[len(p):] in CC:
            return CC[m[len(p):]][1], 0, 0
    if m.startswith('fcmov'):
        return C | Z | P, 0, 0
    return 0, 0, 0


MMX = {a + b for a, b in [(x, y) for x in ('padd', 'psub', 'pcmpeq', 'pcmpgt') for y in 'bwd']} | set('''paddsb paddsw paddusb paddusw psubsb psubsw psubusb psubusw pand pandn por
pxor pmullw pmulhw pmaddwd psllw pslld psllq psrlw psrld psrlq psraw psrad packsswb packssdw packuswb punpcklbw punpcklwd punpckldq
punpckhbw punpckhwd punpckhdq'''.split())


NAMES = ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi']
PART = {n[1:]: (n, 'lo16', 'uint16_t(s.%s)' % n) for n in NAMES}
for n in NAMES[:4]:
    PART[n[1] + 'l'] = n, 'lo8', 'uint8_t(s.%s)' % n
    PART[n[1] + 'h'] = n, 'hi8', 'uint8_t(s.%s >> 8)' % n
BIT = {n: 1 << k for k, n in enumerate(NAMES)} | {'x[%d]' % k: 256 << k for k in range(8)} | {'mm[%d]' % k: 65536 << k for k in range(8)} | {'top': 1 << 24}
SP, AX, DX, SI, DI, CX = (BIT[n] for n in ('esp', 'eax', 'edx', 'esi', 'edi', 'ecx'))
HELP = {'push': (SP, SP), 'pop': (SP, SP), 'mul8': (AX, AX), 'imul8': (AX, AX), 'div8': (AX, AX), 'idiv8': (AX, AX), 'movs1': (SI | DI, SI | DI),
        'stos1': (AX | DI, DI), 'lods1': (AX | SI, AX | SI), 'cmps1': (SI | DI, SI | DI), 'scas1': (AX | DI, DI)}
HELP |= {f + n: (AX | DX, AX | DX) for f in ('mul', 'imul', 'div', 'idiv') for n in ('16', '32')}
TOP = {'fpush', 'fpop', 'fild64', 'ST', 'fsw', 'fint64'}
USE = re.compile(r's\.(e[a-ds][xipb]?[xpi]?\b|x\[\d\]|mm\[\d\]|top\b)( *(?:[-+^]?=(?!=)))?|(--)s\.ecx|\b([a-zA-Z]\w*)(?=<[\w ]+>\(|\()')


def regs(code):
    """(registers the translated code uses, registers it may change) as sets for lv<> and sv<>"""
    u = w = 0
    for m in USE.finditer(code):
        n, st, dec, fn = m.groups()
        if dec:
            u, w = u | CX, w | CX
        elif n:
            u |= BIT[n]
            w |= BIT[n] if st else 0
            assert not (st is None and code[m.end():m.end() + 2] in ('++', '--')), code
        elif fn in HELP:
            u, w = u | HELP[fn][0], w | HELP[fn][1]
        elif fn in TOP:
            u |= BIT['top']
            w |= 0 if fn in ('ST', 'fsw', 'fint64') else BIT['top']
    return u, w


class Lift:
    def __init__(self, i, live=ALL, frame=False):
        self.i, self.live, self.frame = i, live, frame         # frame: ebp points into the stack

    def ea(self, o):
        m, r = o.mem, []
        if m.segment == FS:
            r.append('c.fs_base')
        if m.base:
            r.append('s.' + self.i.reg_name(m.base))
        if m.index:
            r.append('s.%s * %d' % (self.i.reg_name(m.index), m.scale))
        if m.disp or not r:
            r.append('0x%xu' % (m.disp & 0xffffffff))
        return 'uint32_t(%s)' % ' + '.join(r)

    def rd(self, o, size=None):
        size = size or o.size
        if o.type == X.X86_OP_IMM:
            return '%s(0x%xu)' % (T[size], o.imm & ((1 << 8 * min(size, 4)) - 1))
        if o.type == X.X86_OP_MEM:
            return 'ld<%s>(%s)' % (T[o.size], self.ea(o))
        n = self.i.reg_name(o.reg)
        if n in ('cs', 'ds', 'es', 'ss', 'fs', 'gs'):
            return {'cs': '0x23u', 'fs': '0x53u'}.get(n, '0x2bu')
        return PART[n][2] if n in PART else 's.' + n

    def wr(self, o, v):
        if o.type == X.X86_OP_MEM:
            return '%s<%s>(%s, %s);' % (self.st(o), T[o.size], self.ea(o), v)
        n = self.i.reg_name(o.reg)
        if n in ('ds', 'es', 'fs', 'gs', 'ss'):
            raise Unsupported('segment write')
        if n in PART:
            return 's.{0} = {1}(s.{0}, {2});'.format(*PART[n][:2], v)
        return 's.%s = %s;' % (n, v)

    def st(self, o):
        """stores other threads may see have to stay in order on ARM; those to the stack do not"""
        b = self.i.reg_name(o.mem.base) if o.mem.base else ''
        return 'stk' if b == 'esp' or self.frame and b == 'ebp' else 'sto'

    def isx(self, o):
        return o.type == X.X86_OP_REG and self.i.reg_name(o.reg).startswith('xmm')

    def ismm(self, o):
        return o.type == X.X86_OP_REG and self.i.reg_name(o.reg).startswith('mm')

    def x(self, o):
        if o.type == X.X86_OP_MEM:
            return 'ld<f4>(%s)' % self.ea(o)
        n = self.i.reg_name(o.reg)
        if not n.startswith('xmm'):
            raise Unsupported('mmx')
        return 's.x[%s]' % n[3:]

    def lane(self, o, t, k=0):
        return 'ld<%s>(%s)' % (t, self.ea(o)) if o.type == X.X86_OP_MEM else 'lane<%s>(%s, %d)' % (t, self.x(o), k)

    def setx(self, o, e):
        return '%s = %s;' % (self.x(o), e)

    def lift(self):
        i = self.i
        m, ops, L = base_mnem(i), i.operands, self.live
        if 0xd8 <= i.opcode[0] <= 0xdf and not i.mnemonic.startswith(('rep', 'xmm')) and i.opcode[1] == 0:
            return self.x87()
        if i.opcode[0] == 0x9b or m in ('nop', 'emms', 'femms', 'wait') or m.startswith('prefetch') or m in ('sfence', 'lfence', 'mfence', 'pause'):
            return '__atomic_thread_fence(__ATOMIC_SEQ_CST);' if m.endswith('fence') else ''
        locked = i.prefix[0] == 0xf0
        d = ops[0] if ops else None
        t = T.get(d.size) if d is not None else None
        if m in ('mov', 'movabs'):
            return self.wr(d, self.rd(ops[1], d.size))
        if m == 'movzx':
            return self.wr(d, self.rd(ops[1]))
        if m == 'movsx':
            return self.wr(d, '%s(sx(%s(%s)))' % (t, T[ops[1].size], self.rd(ops[1])))
        if m == 'lea':
            return self.wr(d, '%s(%s)' % (t, self.ea(ops[1])))
        if m == 'push':
            if d.type == X.X86_OP_IMM and i.prefix[2] == 0x66:
                return 's.esp -= 2; stk<uint16_t>(s.esp, %du);' % (d.imm & 0xffff)
            v = self.rd(d, 4 if d.type == X.X86_OP_IMM else None)
            if d.type != X.X86_OP_IMM and d.size == 2 and not i.op_str in ('cs', 'ds', 'es', 'ss', 'fs', 'gs'):
                return '{ uint16_t v = %s; s.esp -= 2; stk<uint16_t>(s.esp, v); }' % self.rd(d)
            return 'push(s, %s);' % v
        if m == 'pop':
            if d.size != 4:
                raise Unsupported('pop16')
            return '{ uint32_t v = pop(s); %s }' % self.wr(d, 'v')
        if m == 'pushal':
            return '{ uint32_t e = s.esp; push(s,s.eax); push(s,s.ecx); push(s,s.edx); push(s,s.ebx); push(s,e); push(s,s.ebp); push(s,s.esi); push(s,s.edi); }'
        if m == 'popal':
            return 's.edi = pop(s); s.esi = pop(s); s.ebp = pop(s); s.esp += 4; s.ebx = pop(s); s.edx = pop(s); s.ecx = pop(s); s.eax = pop(s);'
        if m == 'leave':
            return 's.esp = s.ebp; s.ebp = pop(s);'
        if m == 'xchg':
            a, b = (ops[1], ops[0]) if ops[1].type == X.X86_OP_MEM else ops
            if a.type == X.X86_OP_MEM:
                return self.wr(b, 'axchg<%s>(%s, %s)' % (t, self.ea(a), self.rd(b)))
            return '{ %s v = %s; %s %s }' % (t, self.rd(a), self.wr(a, self.rd(b)), self.wr(b, 'v'))
        if m == 'xadd':
            r = self.rd(ops[1])
            old = 'axadd<%s>(%s, %s)' % (t, self.ea(d), r) if d.type == X.X86_OP_MEM else self.rd(d)
            fl = 'fadd<%s>(s, o, v);' % t if L else ''
            return '{ %s v = %s; %s o = %s; %s %s %s }' % (t, r, t, old, fl, self.wr(ops[1], 'o'),
                                                          '' if d.type == X.X86_OP_MEM else self.wr(d, '%s(o + v)' % t))
        if m == 'cmpxchg':
            acc = {1: 'uint8_t(s.eax)', 2: 'uint16_t(s.eax)', 4: 's.eax'}[d.size]
            back = {1: 'lo8(s.eax, o)', 2: 'lo16(s.eax, o)', 4: 'o'}[d.size]
            if d.type != X.X86_OP_MEM:
                raise Unsupported('cmpxchg reg')
            return '{ %s e = %s, o = acas<%s>(%s, e, %s); fsub<%s>(s, e, o); if (o != e) s.eax = %s; }' % (
                t, acc, t, self.ea(d), self.rd(ops[1]), t, back)
        if locked:
            if m in ('add', 'sub', 'inc', 'dec') and d.type == X.X86_OP_MEM:
                v = '1' if m in ('inc', 'dec') else self.rd(ops[1], d.size)
                neg = m in ('sub', 'dec')
                f = {'add': 'fadd<%s>(s, o, v)', 'sub': 'fsub<%s>(s, o, v)', 'inc': 'finc<%s>(s, o)', 'dec': 'fdec<%s>(s, o)'}[m] % t
                return '{ %s v = %s, o = axadd<%s>(%s, %sv); %s; }' % (t, v, t, self.ea(d), '-' if neg else '', f)
            raise Unsupported('lock ' + m)
        if m in ('add', 'sub', 'adc', 'sbb', 'cmp', 'and', 'or', 'xor', 'test'):
            a, b = self.rd(d), self.rd(ops[1], d.size)
            if m == 'xor' and a == b and d.type == X.X86_OP_REG:
                return self.wr(d, '0') + (' flog<uint32_t>(s, 0);' if L else '')
            fn = {'add': 'fadd', 'sub': 'fsub', 'cmp': 'fsub', 'adc': 'fadc', 'sbb': 'fsbb'}.get(m)
            op = {'add': '+', 'sub': '-', 'and': '&', 'or': '|', 'xor': '^', 'test': '&'}.get(m)
            if L or m in ('adc', 'sbb'):
                e = '%s<%s>(s, %s, %s)' % (fn, t, a, b) if fn else 'flog<%s>(s, %s %s %s)' % (t, a, op, b)
            elif m in ('cmp', 'test'):
                return ''
            else:
                e = '%s(%s %s %s)' % (t, a, op, b)
            return e + ';' if m in ('cmp', 'test') else self.wr(d, e)
        if m in ('inc', 'dec'):
            return self.wr(d, 'f%s<%s>(s, %s)' % (m, t, self.rd(d)) if L else '%s(%s %s 1)' % (t, self.rd(d), '+' if m == 'inc' else '-'))
        if m == 'neg':
            return self.wr(d, 'fsub<%s>(s, 0, %s)' % (t, self.rd(d)) if L else '%s(-%s)' % (t, self.rd(d)))
        if m == 'not':
            return self.wr(d, '%s(~%s)' % (t, self.rd(d)))
        if m in ('shl', 'sal', 'shr', 'sar', 'rol', 'ror', 'rcl', 'rcr'):
            m = 'shl' if m == 'sal' else m
            n = self.rd(ops[1], 1) if len(ops) > 1 else '1'
            if not L and len(ops) > 1 and ops[1].type == X.X86_OP_IMM and d.size == 4 and m in ('shl', 'shr', 'sar'):
                k = ops[1].imm & 31
                return self.wr(d, {'shl': '%s << %d', 'shr': '%s >> %d', 'sar': 'uint32_t(int32_t(%s) >> %d)'}[m] % (self.rd(d), k))
            return self.wr(d, 'f%s<%s>(s, %s, %s)' % (m, t, self.rd(d), n))
        if m in ('shld', 'shrd'):
            if d.size != 4:
                raise Unsupported(m)
            return self.wr(d, 'f%s(s, %s, %s, %s)' % (m, self.rd(d), self.rd(ops[1]), self.rd(ops[2], 1)))
        if m == 'imul' and len(ops) > 1:
            a, b = ops[-2], ops[-1]
            return self.wr(d, 'fimul<%s>(s, %s, %s)' % (t, self.rd(a, d.size), self.rd(b, d.size)))
        if m in ('mul', 'imul', 'div', 'idiv'):
            return '%s%d(s, %s);' % (m, 8 * d.size, self.rd(d))
        if m.startswith('set') and m[3:] in CC:
            return self.wr(d, 'uint8_t(%s)' % CC[m[3:]][0])
        if m.startswith('cmov') and m[4:] in CC:
            return 'if (%s) { %s }' % (CC[m[4:]][0], self.wr(d, self.rd(ops[1])))
        if m in ('bt', 'bts', 'btr', 'btc'):
            if d.type == X.X86_OP_MEM and ops[1].type != X.X86_OP_IMM:
                raise Unsupported('bt mem, reg')
            e = {'bts': 'v | n', 'btr': 'v & ~n', 'btc': 'v ^ n'}.get(m)
            return '{ %s v = %s, n = %s(1) << (%s & %d); s.cf = (v & n) != 0; %s }' % (
                t, self.rd(d), t, self.rd(ops[1], d.size), 8 * d.size - 1, self.wr(d, '%s(%s)' % (t, e)) if e else '')
        if m in ('bsf', 'bsr'):
            f = '__builtin_ctz(v)' if m == 'bsf' else '31 - __builtin_clz(v)'
            return '{ uint32_t v = %s; s.zf = !v; if (v) { %s } }' % (self.rd(ops[1]), self.wr(d, f))
        if m == 'bswap':
            return self.wr(d, '__builtin_bswap32(%s)' % self.rd(d))
        fixed = {'cdq': 's.edx = uint32_t(int32_t(s.eax) >> 31);', 'cwde': 's.eax = uint32_t(int32_t(int16_t(s.eax)));',
                 'cbw': 's.eax = lo16(s.eax, uint16_t(int16_t(int8_t(s.eax))));', 'cwd': 's.edx = lo16(s.edx, uint16_t(int16_t(s.eax) >> 15));',
                 'cld': 'c.df = 0;', 'std': 'c.df = 1;', 'clc': 's.cf = 0;', 'stc': 's.cf = 1;', 'cmc': 's.cf = !s.cf;',
                 'lahf': 's.eax = hi8(s.eax, uint8_t(getflags(s)));', 'pushfd': 'push(s, getflags(s));', 'popfd': 'setflags(s, pop(s));',
                 'sahf': '{ uint8_t h = uint8_t(s.eax >> 8); s.cf = h & 1; s.pf = h >> 2 & 1; s.zf = h >> 6 & 1; s.sf = h >> 7; s.lt = s.sf != s.of; }',
                 'cpuid': 'c.eax = s.eax; c.ecx = s.ecx; jc2_cpuid(c); s.eax = c.eax; s.ebx = c.ebx; s.ecx = c.ecx; s.edx = c.edx;',
                 'rdtsc': '{ uint64_t v = jc2_rdtsc(); s.eax = uint32_t(v); s.edx = uint32_t(v >> 32); }'}
        if m in fixed:
            return fixed[m]
        sm = m.split()
        if sm[-1][:4] in ('movs', 'stos', 'lods', 'cmps', 'scas') and sm[-1][4:] in W and not any(self.isx(o) for o in ops):
            one = '%s1<%s>(s);' % (sm[-1][:4], T[W[sm[-1][4:]]])
            if len(sm) == 1:
                return one
            stop = {'repe': ' if (!s.zf) break;', 'repne': ' if (s.zf) break;'}.get(sm[0], '') if sm[-1][:4] in ('cmps', 'scas') else ''
            return 'while (s.ecx) { s.ecx -= 1; %s%s }' % (one, stop)
        return self.sse(m, ops)

    def sse(self, m, ops):
        d, b = ops[0], ops[1] if len(ops) > 1 else None
        if m in ('stmxcsr', 'ldmxcsr'):
            return self.wr(d, 'c.mxcsr') if m[0] == 's' else 'c.mxcsr = %s;' % self.rd(d)
        if any(self.ismm(o) for o in ops) or m == 'cvtpi2ps':
            r = lambda o: 's.mm[%s]' % self.i.reg_name(o.reg)[2:] if self.ismm(o) else 'ld<uint64_t>(%s)' % self.ea(o)
            if m in ('movq', 'movd') and b is not None:
                r = lambda o: 's.mm[%s]' % self.i.reg_name(o.reg)[2:] if self.ismm(o) else \
                    self.lane(o, 'uint64_t') if self.isx(o) else self.rd(o)
                if self.ismm(d):
                    return '%s = %s;' % (r(d), r(b))
                return self.wr(d, '%s(%s)' % (T[d.size], r(b))) if not self.isx(d) else self.setx(d, 'only<uint64_t>(%s)' % r(b))
            if m in MMX and self.ismm(d):
                return '%s = mmx_%s(%s, %s);' % (r(d), m, r(d), '%du' % (b.imm & 0xff) if b.type == X.X86_OP_IMM else r(b))
            if m == 'cvtpi2ps':
                return '{ M v{%s}; f4 a = %s; a[0] = float(v.i[0]); a[1] = float(v.i[1]); %s }' % (r(b), self.x(d), self.setx(d, 'a'))
            if m in ('cvttps2pi', 'cvtps2pi'):
                f = 'cvtt(' if m[3] == 't' else 'cvtr(s, '
                return '{ M b{%s}, v; v.i[0] = %sb.f[0]); v.i[1] = %sb.f[1]); %s = v.q; }' % (self.lane(b, 'uint64_t'), f, f, r(d))
            raise Unsupported('mmx ' + m)
        if m in ('movaps', 'movups', 'movapd', 'movupd', 'movdqa', 'movdqu', 'movntps', 'movntdq', 'lddqu'):
            return '%s<f4>(%s, %s);' % (self.st(d), self.ea(d), self.x(b)) if d.type == X.X86_OP_MEM else self.setx(d, self.x(b))
        if m in ('movss', 'movsd', 'movq', 'movd'):
            t = {'movss': 'float', 'movd': 'uint32_t'}.get(m, 'double')
            if d.type == X.X86_OP_MEM:
                return '%s<%s>(%s, %s);' % (self.st(d), t, self.ea(d), self.lane(b, t))
            if not self.isx(d):
                return self.wr(d, self.lane(b, 'uint32_t'))
            if m in ('movss', 'movsd') and self.isx(b):
                return self.setx(d, 'put<%s>(%s, 0, %s)' % (t, self.x(d), self.lane(b, t)))
            return self.setx(d, 'only<%s>(%s)' % (t, self.lane(b, t) if self.isx(b) or b.type == X.X86_OP_MEM else self.rd(b)))
        if m in ('movlps', 'movhps', 'movlpd', 'movhpd'):
            k = int(m[3] == 'h')
            if d.type == X.X86_OP_MEM:
                return '%s<double>(%s, %s);' % (self.st(d), self.ea(d), self.lane(b, 'double', k))
            return self.setx(d, 'put<double>(%s, %d, ld<double>(%s))' % (self.x(d), k, self.ea(b)))
        if m in ('movhlps', 'movlhps'):
            k = int(m == 'movlhps')
            return self.setx(d, 'put<double>(%s, %d, %s)' % (self.x(d), k, self.lane(b, 'double', 1 - k)))
        two = lambda n, *a: self.setx(d, 'x_%s(%s)' % (n, ', '.join((self.x(d), self.x(b)) + a)))
        ty = lambda: 'float' if m[-1] == 's' else 'double'
        if m[:-2] in ('add', 'sub', 'mul', 'div', 'min', 'max', 'sqrt', 'rcp', 'rsqrt') and m[-2:] in ('ps', 'ss', 'pd', 'sd'):
            return two(m) if m[-2] == 'p' else self.setx(d, 'x_%s(%s, %s)' % (m, self.x(d), self.lane(b, ty())))
        for k in ('and', 'andn', 'or', 'xor'):
            if m in (k + 'ps', k + 'pd', 'p' + k):
                if k == 'xor' and self.isx(b) and b.reg == d.reg:
                    return self.setx(d, 'f4{}')
                return two(k)
        if m in ('paddb', 'paddw', 'paddd', 'paddq', 'psubb', 'psubw', 'psubd', 'psubq', 'pmullw', 'pcmpeqb', 'pcmpeqw', 'pcmpeqd', 'pcmpgtb', 'pcmpgtw',
                 'pcmpgtd', 'pmulhw', 'pmulhuw', 'pmaddwd', 'unpcklps', 'unpckhps', 'unpcklpd', 'unpckhpd', 'punpcklbw', 'punpckhbw', 'punpcklwd', 'punpckhwd',
                 'punpckldq', 'punpckhdq', 'punpcklqdq', 'punpckhqdq', 'packssdw', 'packsswb', 'packuswb'):
            return two(m)
        if m in ('psllw', 'pslld', 'psllq', 'psrlw', 'psrld', 'psrlq', 'psraw', 'psrad'):
            return self.setx(d, 'x_%s(%s, %s)' % (m, self.x(d), '%d' % (b.imm & 0xff) if b.type == X.X86_OP_IMM else self.lane(b, 'uint64_t')))
        if m in ('pslldq', 'psrldq'):
            return self.setx(d, 'x_%s<%d>(%s)' % (m, min(b.imm & 0xff, 16), self.x(d)))
        if m in ('shufps', 'shufpd', 'pshufd', 'pshuflw', 'pshufhw'):
            return two('%s<%d>' % (m, ops[2].imm & 0xff))
        PR = ['eq', 'lt', 'le', 'unord', 'neq', 'nlt', 'nle', 'ord']
        if m.startswith('cmp') and m[-2:] in ('ps', 'ss', 'pd', 'sd') and self.isx(d):
            p = PR.index(m[3:-2]) if m[3:-2] else ops[2].imm & 7
            n = 'cmp%s<%d>' % (m[-2:], p)
            return two(n) if m[-2] == 'p' else self.setx(d, 'x_%s(%s, %s)' % (n, self.x(d), self.lane(b, ty())))
        if m in ('comiss', 'ucomiss', 'comisd', 'ucomisd'):
            return 'fcomi(s, %s, %s);' % (self.lane(d, ty()), self.lane(b, ty())) if self.live else ''
        if m in ('movmskps', 'movmskpd', 'pmovmskb'):
            return self.wr(d, 'x_%s(%s)' % (m, self.x(b)))
        if m == 'pextrw':
            return self.wr(d, self.lane(b, 'uint16_t', ops[2].imm & 7))
        if m == 'pinsrw':
            return self.setx(d, 'put<uint16_t>(%s, %d, uint16_t(%s))' % (self.x(d), ops[2].imm & 7, self.rd(b)))
        put = lambda t, e: self.setx(d, 'put<%s>(%s, 0, %s)' % (t, self.x(d), e))
        cv = {'cvtsi2ss': lambda: put('float', 'float(int32_t(%s))' % self.rd(b)), 'cvtsi2sd': lambda: put('double', 'double(int32_t(%s))' % self.rd(b)),
              'cvttss2si': lambda: self.wr(d, 'cvtt(%s)' % self.lane(b, 'float')), 'cvttsd2si': lambda: self.wr(d, 'cvtt(%s)' % self.lane(b, 'double')),
              'cvtss2si': lambda: self.wr(d, 'cvtr(s, %s)' % self.lane(b, 'float')), 'cvtsd2si': lambda: self.wr(d, 'cvtr(s, %s)' % self.lane(b, 'double')),
              'cvtss2sd': lambda: put('double', self.lane(b, 'float')), 'cvtsd2ss': lambda: put('float', 'float(%s)' % self.lane(b, 'double')),
              'cvtps2dq': lambda: self.setx(d, 'x_cvtps2dq(s, %s)' % self.x(b))}
        if m in cv:
            return cv[m]()
        if m in ('cvtdq2ps', 'cvttps2dq', 'cvtps2pd', 'cvtpd2ps'):
            return self.setx(d, 'x_%s(%s)' % (m, self.x(b)))
        raise Unsupported(m)

    def x87(self):
        i, op, rm = self.i, self.i.opcode[0], self.i.modrm
        g, r = rm >> 3 & 7, rm & 7
        A = ['ST(0) + {0}', 'ST(0) * {0}', None, None, 'ST(0) - {0}', '{0} - ST(0)', 'ST(0) / {0}', '{0} / ST(0)']
        POP = ' fpop(s);'
        if rm < 0xc0:
            mo = next(o for o in i.operands if o.type == X.X86_OP_MEM)
            a, sto = self.ea(mo), self.st(mo)
            fv = {0xd8: 'double(ld<float>(%s))', 0xdc: 'ld<double>(%s)', 0xda: 'double(ld<int32_t>(%s))', 0xde: 'double(ld<int16_t>(%s))'}
            if op in fv:
                v = fv[op] % a
                if g in (2, 3):
                    return 'fcom(s, ST(0), %s);%s' % (v, POP if g == 3 else '')
                return 'ST(0) = %s;' % A[g].format(v)
            k = (op, g)
            t = {0xdb: 'uint32_t', 0xdf: 'uint16_t', 0xdd: 'uint64_t'}.get(op)
            tab = {(0xd9, 0): 'fpush(s, ld<float>({a}));', (0xd9, 2): 'sto<float>({a}, float(ST(0)));', (0xd9, 3): 'sto<float>({a}, float(ST(0)));' + POP,
                   (0xd9, 5): 'c.fcw = ld<uint16_t>({a});', (0xd9, 7): 'sto<uint16_t>({a}, c.fcw);',
                   (0xdd, 0): 'fpush(s, ld<double>({a}));', (0xdd, 2): 'sto<double>({a}, ST(0));', (0xdd, 3): 'sto<double>({a}, ST(0));' + POP,
                   (0xdd, 7): 'sto<uint16_t>({a}, fsw(s));', (0xdb, 0): 'fpush(s, ld<int32_t>({a}));', (0xdf, 0): 'fpush(s, ld<int16_t>({a}));',
                   (0xdf, 5): 'fild64(s, ld<int64_t>({a}));', (0xdf, 7): 'sto<uint64_t>({a}, fint64(s));' + POP, (0xdd, 1): 'sto<uint64_t>({a}, fint64(s, true));' + POP,
                   (0xdb, 5): 'fpush(s, jc2_ld80({a}));', (0xdb, 7): 'jc2_st80({a}, ST(0));' + POP}
            if op in (0xdb, 0xdf) and g in (1, 2, 3):
                return '%s<%s>(%s, fint<%s>(s, ST(0)%s));%s' % (sto, t, a, t, ', true' if g == 1 else '', '' if g == 2 else POP)
            if k in tab:
                return tab[k].format(a=a).replace('sto<', sto + '<')
            raise Unsupported('x87 %02x /%d' % k)
        sti = 'ST(%d)' % r
        if op == 0xd8:
            return 'fcom(s, ST(0), %s);%s' % (sti, POP if g == 3 else '') if g in (2, 3) else 'ST(0) = %s;' % A[g].format(sti)
        if op == 0xde and rm == 0xd9:
            return 'fcom(s, ST(0), ST(1));' + POP + POP
        if op in (0xdc, 0xde) and g not in (2, 3):
            return '%s = %s;%s' % (sti, A[g].format(sti), POP if op == 0xde else '')
        if op == 0xd9:
            if g == 0:
                return '{ double v = %s; fpush(s, v); }' % sti
            if g == 1:
                return '{ double v = ST(0); ST(0) = %s; %s = v; }' % (sti, sti)
            one = {0xd0: '', 0xe0: 'ST(0) = -ST(0);', 0xe1: 'ST(0) = __builtin_fabs(ST(0));', 0xe4: 'fcom(s, ST(0), 0.0);', 0xe5: 'fxam(s);',
                   0xe8: 'fpush(s, 1.0);', 0xe9: 'fpush(s, 3.321928094887362);', 0xea: 'fpush(s, 1.4426950408889634);', 0xeb: 'fpush(s, 3.141592653589793);',
                   0xec: 'fpush(s, 0.3010299956639812);', 0xed: 'fpush(s, 0.6931471805599453);', 0xee: 'fpush(s, 0.0);', 0xf0: 'ST(0) = expm1(ST(0) * 0.6931471805599453);',
                   0xf1: '{ double x = ST(0); fpop(s); ST(0) = ST(0) * log2(x); }', 0xf2: 'ST(0) = tan(ST(0)); s.c2 = 0; fpush(s, 1.0);',
                   0xf3: '{ double x = ST(0); fpop(s); ST(0) = atan2(ST(0), x); }', 0xf5: 'ST(0) = remainder(ST(0), ST(1)); s.c2 = 0;',
                   0xf6: 's.top = (s.top - 1) & 7;', 0xf7: 's.top = (s.top + 1) & 7;', 0xf8: 'ST(0) = fmod(ST(0), ST(1)); s.c2 = 0;',
                   0xf9: '{ double x = ST(0); fpop(s); ST(0) = ST(0) * log1p(x) * 1.4426950408889634; }', 0xfa: 'ST(0) = __builtin_sqrt(ST(0));',
                   0xfb: '{ double v = ST(0); ST(0) = sin(v); fpush(s, cos(v)); s.c2 = 0; }', 0xfc: 'ST(0) = fround(s, ST(0));',
                   0xfd: 'ST(0) = scalbn(ST(0), int(ST(1)));', 0xfe: 'ST(0) = sin(ST(0)); s.c2 = 0;', 0xff: 'ST(0) = cos(ST(0)); s.c2 = 0;'}
            if rm in one:
                return one[rm]
        if op in (0xda, 0xdb) and g < 4:
            return 'if (%s(%s)) ST(0) = %s;' % ('!' if op == 0xdb else '', ['s.cf', 's.zf', 's.cf | s.zf', 's.pf'][g], sti)
        if op == 0xda and rm == 0xe9:
            return 'fcom(s, ST(0), ST(1));' + POP + POP
        if op in (0xdb, 0xdf) and g in (5, 6):
            return 'fcomi(s, ST(0), %s);%s' % (sti, POP if op == 0xdf else '')
        if op == 0xdb and rm in (0xe2, 0xe3):
            return '' if rm == 0xe2 else 's.top = 0; c.fcw = 0x37f; s.c0 = s.c1 = s.c2 = s.c3 = 0;'
        if op == 0xdd:
            if g == 0:
                return ''
            if g in (2, 3):
                return '%s = ST(0);%s' % (sti, POP if g == 3 else '')
            if g in (4, 5):
                return 'fcom(s, ST(0), %s);%s' % (sti, POP if g == 5 else '')
        if op == 0xdf and rm == 0xe0:
            return 's.eax = lo16(s.eax, fsw(s));'
        raise Unsupported('x87 %02x %02x' % (op, rm))
