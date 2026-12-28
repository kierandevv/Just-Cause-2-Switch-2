#!/usr/bin/env python3
"""The few shaders that the game compiles from source while it starts, made without Microsoft's compiler (which only Windows has).

    python tools/startshaders.py "<game>/JustCause2.exe" <folder>      # writes hlsl_*.dxbc

There are two: a triangle that covers the screen, and the nearest depth of a pixel's 1, 2, 4 or 8 samples. They are written anew here, in
Direct3D's byte code; from the game's program only the text of its own ones is read, as the files are named after its hash (CompileShader in
d3d10.cpp). They hold just what dxbc.cpp reads."""
import re, struct, sys
from pathlib import Path

U = lambda *v: struct.pack('<%dI' % len(v), *v)
F = lambda v: struct.unpack('<I', struct.pack('<f', v))[0]
# operands: a register file and how its parts are chosen
TEMP, IN, OUT, RES = 0, 1, 2, 7
mask = lambda file, reg, parts: (0x100002 | sum(1 << 'xyzw'.index(c) + 4 for c in parts) | file << 12, reg)
swiz = lambda file, reg, parts: (0x100006 | sum('xyzw'.index(c) << 4 + 2 * k for k, c in enumerate(parts)) | file << 12, reg)
one = lambda file, reg, c: (0x10000a | 'xyzw'.index(c) << 4 | file << 12, reg)
const = lambda v: (0x4001, v)
const4 = lambda *v: (0x4002,) + v


def op(code, *operands, extra=0):
    words = [w for o in operands for w in o]
    return [code | extra << 11 | len(words) + 1 << 24] + words


LD, LDMS, FTOI, MIN, MOV, IEQ, MOVC, RET = 45, 46, 27, 51, 54, 32, 55, 62


def container(kind, body, ins, outs):
    def side(name, semantic, reg, kind_, parts):
        text = name + b'\0'
        return U(1, 8, 32, 0, semantic, kind_, reg, parts) + text + b'\xab' * (-len(text) % 4)
    chunks = [(b'ISGN', side(*ins)), (b'OSGN', side(*outs)), (b'SHDR', U(kind << 16 | 0x40, len(body) + 2, *body))]
    at, table, data = 32 + 4 * len(chunks), [], b''
    for tag, d in chunks:
        table.append(at + len(data))
        data += tag + U(len(d)) + d
    return b'DXBC' + bytes(16) + U(1, at + len(data), len(chunks), *table) + data


def triangle():
    """corners (3, -1), (-1, -1), (-1, 3) for the vertices 0, 1, 2"""
    corner = lambda part, n: op(IEQ, mask(TEMP, 0, 'x'), one(IN, 0, 'x'), const(n)) + op(MOVC, mask(OUT, 0, part), one(TEMP, 0, 'x'), const(F(3)), const(F(-1)))
    body = op(96, mask(IN, 0, 'x'), (6,)) + op(103, mask(OUT, 0, 'xyzw'), (1,)) + op(104, (1,)) \
        + corner('x', 0) + corner('y', 2) + op(MOV, mask(OUT, 0, 'zw'), const4(0, 0, F(1), F(1))) + op(RET)
    return container(1, body, (b'SV_VertexID', 6, 0, 1, 0x101), (b'SV_Position', 1, 0, 3, 0xf))


def nearest(samples):
    texture = (0x107000, 0)
    dcl = op(88, texture, (0x5555,), extra=3 if samples == 1 else 4 | samples << 5)                     # a texture, or one with so many samples
    body = dcl + op(100, mask(IN, 0, 'xy'), (1,), extra=4) + op(101, mask(OUT, 0, 'x')) + op(104, (3,)) \
        + op(FTOI, mask(TEMP, 0, 'xy'), swiz(IN, 0, 'xyxx')) + op(MOV, mask(TEMP, 0, 'zw'), const4(0, 0, 0, 0))
    load = lambda to, n: op(LD, mask(TEMP, to, 'xyzw'), swiz(TEMP, 0, 'xyzw'), swiz(RES, 0, 'xyzw')) if samples == 1 else \
        op(LDMS, mask(TEMP, to, 'xyzw'), swiz(TEMP, 0, 'xyzw'), swiz(RES, 0, 'xyzw'), const(n))
    body += load(1, 0)
    for n in range(1, samples):
        body += load(2, n) + op(MIN, mask(TEMP, 1, 'x'), one(TEMP, 1, 'x'), one(TEMP, 2, 'x'))
    body += op(MOV, mask(OUT, 0, 'x'), one(TEMP, 1, 'x')) + op(RET)
    return container(0, body, (b'SV_Position', 1, 0, 3, 0x30f), (b'SV_Target', 0, 0, 3, 0xe01))


def name(source, profile):
    """as CompileShader in d3d10.cpp"""
    h = 0xcbf29ce484222325
    for c in source + b'main\0' + profile:
        h = (h ^ c) * 0x100000001b3 & (1 << 64) - 1
    return 'hlsl_%016x.dxbc' % h


def make(exe):
    """{file name: contents}"""
    b = Path(exe).read_bytes()
    text = lambda start: next(m.group() for m in re.finditer(rb'[^\0]+', b) if m.group().startswith(start))
    vs, ps = text(b'void main(uint VertexID'), text(b'#define SAMPLE_COUNT %d')
    return {name(vs, b'vs_4_0'): triangle(), **{name(ps.replace(b'%d', b'%d' % n, 1), b'ps_4_0'): nearest(n) for n in (1, 2, 4, 8)}}


if __name__ == '__main__':
    for n, d in make(sys.argv[1]).items():
        (Path(sys.argv[2]) / n).write_bytes(d)
        print(n, len(d))
