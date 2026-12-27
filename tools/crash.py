#!/usr/bin/env python3
"""Name the addresses of a crash report of the Switch 2 version: python tools/crash.py jc2.log [build/switch/jc2.elf]"""
import re, subprocess, sys
from pathlib import Path
ELF = sys.argv[2] if len(sys.argv) > 2 else str(Path(__file__).resolve().parent.parent / 'build/switch/jc2.elf')
TOOL = '/devkitPro/devkitA64/bin/aarch64-none-elf-'
log = open(sys.argv[1], errors='replace').read()
m = re.search(r'CRASH.* at pc (\w+), lr (\w+).*handler is at (?:0x)?(\w+)\n(.*)', log)
if not m and (e := re.search(r'STOP: .* called from (?:0x)?(\w+); .*handler is at (?:0x)?(\w+)', log)):       # the program ended itself
    m = [e[0], e[1], e[1], e[2], '']
if not m:
    sys.exit('no crash in this log')
at = next(int(l.split()[0], 16) for l in subprocess.run(['C:' + TOOL + 'nm', ELF], capture_output=True, text=True).stdout.splitlines() if l.endswith(' __libnx_exception_handler'))
base = int(m[3], 16) - at
adr = [int(x, 16) - base for x in [m[1], m[2]] + m[4].split()]
print(m[0].split('\n')[0])
print(subprocess.run(['C:' + TOOL + 'addr2line', '-Cfpe', ELF] + [hex(a) for a in adr if a > 0], capture_output=True, text=True).stdout)
