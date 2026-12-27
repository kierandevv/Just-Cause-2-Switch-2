"""Minimal PE32 reader shared by the tools."""
import struct


class Image:
    """A PE file as loaded at `base` (relocated), or at its own preferred address."""
    def __init__(self, path, base=None):
        self.data = d = bytearray(open(path, 'rb').read())
        pe, = struct.unpack_from('<I', d, 0x3c)
        if d[pe:pe + 4] != b'PE\0\0' or struct.unpack_from('<H', d, pe + 4)[0] != 0x14c:
            raise SystemExit('%s: not a 32-bit x86 PE file' % path)
        n, = struct.unpack_from('<H', d, pe + 6)
        osz, = struct.unpack_from('<H', d, pe + 20)
        self.opt = o = pe + 24
        self.base, = struct.unpack_from('<I', d, o + 28)
        self.entry = self.base + struct.unpack_from('<I', d, o + 16)[0]
        self.sections, self.exec = [], []
        for i in range(n):
            p = o + osz + 40 * i
            vs, va, rs, rp = struct.unpack_from('<IIII', d, p + 8)
            self.exec.append(struct.unpack_from('<I', d, p + 36)[0] >> 29 & 1)
            self.sections.append((d[p:p + 8].rstrip(b'\0').decode('latin1'), self.base + va, vs, rs, rp))
        self.relocs, self.extra = None, None
        if self.sections[0][0] == 'UPX0':
            return self.unpack(path, base or self.base)
        if base is not None and base != self.base:
            self.rebase(base)
        name, va, vs, rs, rp = self.sections[0]
        self.text = (va, va + vs)
        self.code = bytes(d[rp:rp + min(vs, rs)])
        self.pieces = 1                            # code sections, which follow each other; taken as one
        while self.exec[self.pieces]:
            _, a, vs, rs, rp = self.sections[self.pieces]
            self.code = self.code.ljust(a - va, b'\xcc') + bytes(d[rp:rp + min(vs, rs)])
            self.text = (va, a + vs)
            self.pieces += 1

    def unpack(self, path, base):
        """UPX-packed: run its own unpacker in an emulator, at two addresses so the differences show what is relocated.
        Afterwards self.text is the program's code, self.extra the unpacker (which the runtime runs too)."""
        a, entry, iat, names = self._run(base)
        b, _, _, _ = self._run(base + 0x1000000)
        size = len(a)
        self.relocs, k = set(), 0
        lo = self.sections[0][1] - self.base
        diff = [i for i in range(lo, size) if a[i] != b[i]]       # base + 0x1000000 changes only an address's top byte
        for i in diff:
            self.relocs.add(base + i - 3)
        stub = self.entry - self.base + base
        self.data, self.packed_entry = bytearray(a), stub
        d1 = self.sections[1]
        end = d1[1] - self.base + base + d1[2]
        self.sections = [('.text', base + lo, iat - base - lo, iat - base - lo, lo), ('.data', iat, base + size - iat, base + size - iat, iat - base)]
        self.base, self.entry, self.fake = base, entry, names
        self.extra, self.pieces = (stub, end), 1
        self.text, self.code = (base + lo, iat), bytes(a[lo:end - base])

    def _run(self, base):
        import unicorn as U
        from unicorn import x86_const as R
        mu = U.Uc(U.UC_ARCH_X86, U.UC_MODE_32)
        size = max(va - self.base + max(vs, rs) for _, va, vs, rs, _ in self.sections) + 0xfff & ~0xfff
        mu.mem_map(base, size)
        mu.mem_map(0x70000000, 0x100000)
        mu.mem_map(0x7f000000, 0x100000)
        mu.mem_write(base, bytes(self.data[:0x1000]))
        for _, va, _, rs, rp in self.sections:
            if rs:
                mu.mem_write(va - self.base + base, bytes(self.data[rp:rp + rs]))
        p, end = self.dir(5)[0], sum(self.dir(5))                 # the unpacker's own few relocations
        while p < end:
            page, n = self.u32(p), self.u32(p + 4)
            for k in range(8, n, 2):
                e, = struct.unpack_from('<H', self.data, self.off(p) + k)
                if e >> 12 == 3:
                    v, = struct.unpack('<I', mu.mem_read(base + page + (e & 0xfff), 4))
                    mu.mem_write(base + page + (e & 0xfff), struct.pack('<I', v + base - self.base & 0xffffffff))
            p += n
        apis, dlls, names = [], [], {}
        for slot, (dll, name) in self.imports().items():
            mu.mem_write(slot - self.base + base, struct.pack('<I', 0x7f000000 + 16 * len(apis)))
            args = {'LoadLibraryA': 1, 'GetProcAddress': 2, 'VirtualProtect': 4}.get(name, 0)
            mu.mem_write(0x7f000000 + 16 * len(apis), b'\xc2' + bytes([4 * args]) + b'\0')      # ret 4 * args
            apis.append((dll, name))
        esp = 0x700ff000
        mu.mem_write(esp, struct.pack('<IIII', 0x7f0ff000, base, 1, 0))
        mu.reg_write(R.UC_X86_REG_ESP, esp)
        first = self.sections[0][1] - self.base + base
        split = self.sections[1][1] - self.base + base
        out = []

        def text(p):
            s = bytes(mu.mem_read(p, 256))
            return s[:s.index(0)].decode('latin1')

        def block(mu, at, n, _):
            if first <= at < split:
                out.append(at)
                mu.emu_stop()
            elif at >= 0x7f000000:
                sp = mu.reg_read(R.UC_X86_REG_ESP)
                _, a, b = struct.unpack('<III', mu.mem_read(sp, 12))
                api, r = apis[(at - 0x7f000000) // 16][1], 1
                if api == 'LoadLibraryA':
                    dlls.append(text(a).lower())
                    r = 0x60000000 + len(dlls) - 1
                elif api == 'GetProcAddress':
                    names[len(names)] = (dlls[a - 0x60000000], '#%d' % b if b < 65536 else text(b))
                    r = 0x5ead0000 + len(names) - 1
                elif api != 'VirtualProtect':
                    raise SystemExit('unpacker called ' + api)
                mu.reg_write(R.UC_X86_REG_EAX, r)
        mu.hook_add(U.UC_HOOK_BLOCK, block)
        pc = self.entry - self.base + base
        mu.emu_start(pc, 0)
        mem = bytes(mu.mem_read(base, size))
        table = {}
        for k in range(0, size - 3, 4):
            v, = struct.unpack_from('<I', mem, k)
            if 0x5ead0000 <= v < 0x5ead0000 + len(names) and base + k < split:
                table[base + k] = names[v - 0x5ead0000]
        return mem, out[0], min(table), table

    def rebase(self, base):
        d, delta = self.data, base - self.base
        self.relocs = set()                        # where every absolute address is, for certain
        p, size = self.dir(5)
        end = p + size
        if not size:
            raise SystemExit('no relocations')
        while p < end:
            page, n = self.u32(p), self.u32(p + 4)
            o = self.off(p)
            for k in range(8, n, 2):
                e, = struct.unpack_from('<H', d, o + k)
                if e >> 12 == 3:
                    self.relocs.add(base + page + (e & 0xfff))
                    t = self.off(self.base + page + (e & 0xfff))
                    struct.pack_into('<I', d, t, (struct.unpack_from('<I', d, t)[0] + delta) & 0xffffffff)
            p += n
        self.sections = [(n, va + delta, vs, rs, rp) for n, va, vs, rs, rp in self.sections]
        self.entry += delta
        self.base = base

    def dir(self, i):
        rva, size = struct.unpack_from('<II', self.data, self.opt + 96 + 8 * i)
        return (self.base + rva if rva else 0), size

    def off(self, va):
        for _, a, _, rs, rp in self.sections:
            if a <= va < a + rs:
                return va - a + rp
        return None

    def u32(self, va):
        o = self.off(va)
        return None if o is None or o + 4 > len(self.data) else struct.unpack_from('<I', self.data, o)[0]

    def cstr(self, va):
        o = self.off(va)
        return self.data[o:self.data.index(b'\0', o)].decode('latin1')

    def imports(self):
        """{IAT slot address: (dll, name or '#ordinal')}"""
        if self.extra:
            return self.fake
        out, d = {}, self.dir(1)[0]
        while True:
            ilt, _, _, name, iat = (self.u32(d + 4 * i) for i in range(5))
            if not name:
                return out
            dll, k = self.cstr(self.base + name).lower(), 0
            while True:
                v = self.u32(self.base + (ilt or iat) + 4 * k)
                if not v:
                    break
                out[self.base + iat + 4 * k] = (dll, '#%d' % (v & 0xffff) if v >> 31 else self.cstr(self.base + v + 2))
                k += 1
            d += 20

    def exports(self):
        d, _ = self.dir(0)
        if not d:
            return {}
        nn, af, an, ao = (self.u32(d + o) for o in (24, 28, 32, 36))
        out = {}
        for i in range(nn):
            o = self.off(self.base + ao + 2 * i)
            k, = struct.unpack_from('<H', self.data, o)
            out[self.cstr(self.base + self.u32(self.base + an + 4 * i))] = self.base + self.u32(self.base + af + 4 * k)
        return out
