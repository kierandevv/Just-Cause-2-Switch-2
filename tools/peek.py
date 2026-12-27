#!/usr/bin/env python3
"""Look at guest memory saved by a run with JC2_DUMP=1. usage: python -i tools/peek.py [build/user/memory.bin]"""
import mmap, struct, sys
_f = open(sys.argv[1] if len(sys.argv) > 1 else 'build/user/memory.bin', 'rb')
mem = mmap.mmap(_f.fileno(), 0, access=mmap.ACCESS_READ)
u8 = lambda a: mem[a]
u16 = lambda a: struct.unpack_from('<H', mem, a)[0]
u32 = lambda a: struct.unpack_from('<I', mem, a)[0]
f32 = lambda a: struct.unpack_from('<f', mem, a)[0]
cstr = lambda a: mem[a:mem.find(b'\0', a)].decode('latin1')


def sstr(a):
    """std::string"""
    n, c = u32(a + 20), u32(a + 24)
    p = u32(a + 4) if c >= 16 else a + 4
    return mem[p:p + n].decode('latin1')


def words(a, n=16):
    for k in range(a, a + 4 * n, 16):
        print('%08x: %s  %s' % (k, ' '.join('%08x' % u32(k + j) for j in range(0, 16, 4)), ''.join(chr(c) if 32 <= c < 127 else '.' for c in mem[k:k + 16])))
