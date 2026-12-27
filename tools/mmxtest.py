#!/usr/bin/env python3
"""MMX part of the instruction test: every operation in lift.MMX on random registers in Unicorn -> out/test/mmx.inc,
compared by port/tests/mmx_test.cpp."""
import os, random, sys
os.environ["UC_IGNORE_REG_BREAK"] = "1"
from pathlib import Path
import unicorn as U
sys.path.insert(0, str(Path(__file__).resolve().parent))
from lift import MMX
OPS = dict(paddb=0xfc, paddw=0xfd, paddd=0xfe, psubb=0xf8, psubw=0xf9, psubd=0xfa, pcmpeqb=0x74, pcmpeqw=0x75, pcmpeqd=0x76, pcmpgtb=0x64, pcmpgtw=0x65,
           pcmpgtd=0x66, paddsb=0xec, paddsw=0xed, paddusb=0xdc, paddusw=0xdd, psubsb=0xe8, psubsw=0xe9, psubusb=0xd8, psubusw=0xd9, pand=0xdb, pandn=0xdf,
           por=0xeb, pxor=0xef, pmullw=0xd5, pmulhw=0xe5, pmaddwd=0xf5, psllw=0xf1, pslld=0xf2, psllq=0xf3, psrlw=0xd1, psrld=0xd2, psrlq=0xd3, psraw=0xe1,
           psrad=0xe2, packsswb=0x63, packssdw=0x6b, packuswb=0x67, punpcklbw=0x60, punpcklwd=0x61, punpckldq=0x62, punpckhbw=0x68, punpckhwd=0x69, punpckhdq=0x6a)
assert set(OPS) == MMX, set(OPS) ^ MMX
uc = U.Uc(U.UC_ARCH_X86, U.UC_MODE_32)
uc.mem_map(0x10000, 0x1000)
rnd, out = random.Random(8190), ['struct Case { uint64_t (*fn)(uint64_t, uint64_t); const char* name; uint64_t a, b, r; };', 'static const Case CASES[] = {']
edge = [0, 0x7fff, 0x8000, 0xffff, 0x80, 0x7f, 1]
for k, (name, code) in enumerate(OPS.items()):
    uc.mem_write(0x10000 + 32 * k, bytes.fromhex('0f6f05000801000f6f0d08080100') + bytes([0x0f, code, 0xc1]) + bytes.fromhex('0f7f0510080100'))
    for n in range(200):
        a, b = (rnd.getrandbits(64) if rnd.random() < .6 else sum(rnd.choice(edge) << 16 * j for j in range(4)) for _ in range(2))
        if name[:4] in ('psll', 'psrl', 'psra') and n % 10:
            b = rnd.randrange(0, 70)
        uc.mem_write(0x10800, a.to_bytes(8, 'little') + b.to_bytes(8, 'little'))
        uc.emu_start(0x10000 + 32 * k, 0x10018 + 32 * k)
        out.append('{mmx_%s, "%s", 0x%xull, 0x%xull, 0x%xull},' % (name, name, a, b, int.from_bytes(uc.mem_read(0x10810, 8), 'little')))
T = Path(__file__).resolve().parent.parent / 'out/test'
T.mkdir(parents=True, exist_ok=True)
(T / 'mmx.inc').write_text('\n'.join(out + ['};\n']), newline='\n')
print(len(out) - 2, 'cases')
