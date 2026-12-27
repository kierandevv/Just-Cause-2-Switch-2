"""Disassembles the game's shaders that a run with JC2_STATES=1 saved in build/user (Windows; needs D3DCompiler_47). Usage: shaders.py [text to look for]"""
import ctypes, glob, os, sys
d = ctypes.WinDLL('D3DCompiler_47.dll')
os.makedirs('out/shaders', exist_ok=True)
n, found = 0, []
for f in glob.glob(os.environ.get('SHADERS', 'build/user') + '/shader_*.dxbc'):
    b, blob = open(f, 'rb').read(), ctypes.c_void_p()
    if d.D3DDisassemble(b, ctypes.c_size_t(len(b)), 0, None, ctypes.byref(blob)): print('cannot read', f); continue
    v = ctypes.cast(ctypes.cast(blob, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    p = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(v[3])(blob); s = ctypes.string_at(p).decode('latin1')
    o = 'out/shaders/' + os.path.basename(f)[:-5] + '.txt'; open(o, 'w').write(s); n += 1
    if len(sys.argv) > 1 and sys.argv[1] in s: found.append(o)
print(n, 'shaders in out/shaders', '; with the text: %d' % len(found) if len(sys.argv) > 1 else ''); print('\n'.join(found[:40]))
