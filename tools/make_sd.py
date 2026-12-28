#!/usr/bin/env python3
"""Put everything the Switch 2 needs into one folder: build/sd/switch/jc2, ready to be copied to the SD card.

    python tools/make_sd.py "<game>"

Needs build/switch/jc2.nro (tools/build_switch.sh) and, on Windows, build/win/jc2.exe (tools/build_pc.sh): the game compiles a few shaders while
it starts, one for each level of edge smoothing, and the console has no compiler for them. The PC version is started, hidden, once
for each level to collect them in build/hlsl; elsewhere tools/startshaders.py makes them. Lists of pipelines (user/pipelines.bin of PC runs) put into build/pipelines are merged
and go along, with those that the names and inputs of the game's shaders let one foresee, so that the console can prepare them in advance instead of stopping for each one when it first shows up. Everything taken from the game comes from your own copy; keep the result to yourself."""
import io, os, re, shutil, struct, subprocess, sys, time
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent
FILES = ['JustCause2.exe', 'fmodex.dll', 'fmod_event.dll', 'PathEngine.dll', 'DX10_Shaders_F.shader_bundle', 'DX10_SpecialShaders_F.shader_bundle']
DIRS = ['archives_win32', 'DLC', 'sound']


def copy(a, b):
    """only what changed; a FAT32 card takes files below 4 GB"""
    if b.exists() and b.stat().st_size == a.stat().st_size and b.stat().st_mtime >= a.stat().st_mtime:
        return
    assert a.stat().st_size < 1 << 32, '%s is too large for FAT32' % a
    b.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(a, b)


def shaders(game):
    """hlsl_*.dxbc: one that all levels share and one per level"""
    d = ROOT / 'build/hlsl'
    d.mkdir(parents=True, exist_ok=True)
    have = lambda: {p.name: p for p in d.glob('hlsl_*.dxbc')}
    if os.name != 'nt' and len(have()) < 5:
        import startshaders
        for name, code in startshaders.make(game / FILES[0]).items():
            (d / name).write_bytes(code)
    for msaa in (1, 2, 4, 8) if len(have()) < 5 else ():
        p = subprocess.Popen([ROOT / 'build/win/jc2.exe', game, d], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                             env=dict(os.environ, JC2_HIDDEN='1', JC2_ARGS='/msaa=%d' % msaa))
        time.sleep(8)
        p.terminate()
        p.wait()
    return have()


def digest(b):
    """hash() of port/runtime/gfx.cpp"""
    m = (1 << 64) - 1
    h = 0x9e3779b97f4a7c15 ^ len(b)
    for (v,) in struct.iter_unpack('<Q', b + bytes(-len(b) % 8)):
        h = (h ^ v) * 0xff51afd7ed558ccd & m
        h ^= h >> 32
    return h


def plain(d):
    """a PipeDesc without what makes no difference, as in gfx.cpp; none for the edge smoothing that jc2.ini does not use"""
    samples, colors, depth = struct.unpack_from('<I', d, 24)[0], *struct.unpack_from('<2I', d, 36)
    if samples > 2:
        return None
    word, r, z, b = lambda o: struct.unpack_from('<I', d, o)[0], 544, 584, 636
    d[r + 28:r + 40] = bytes(12)
    if not depth:
        d[52:56], d[z:z + 52], d[r + 12:r + 24] = bytes(4), bytes(52), bytes(12)
    if not word(z):
        d[z + 4:z + 12] = bytes(8)
    if not word(z + 12):
        d[z + 16:z + 52] = bytes(36)
    for k in range(colors, 8):
        d[b + 4 + 4 * k:b + 8 + 4 * k], d[b + 60 + k:b + 61 + k] = bytes(4), bytes(1)
    if not any(d[b + 4:b + 36]):
        d[b + 36:b + 60] = bytes(24)
    return bytes(d)


def bundle(file):
    """the game's shaders: {hash: (names, is a pixel shader, inputs, outputs)}; an input or output: (name, index): (register, components, type)"""
    b, at, all_ = file.read_bytes(), 0, {}
    while (d := b.find(b'DXBC', at)) >= 0:
        code = b[d:d + struct.unpack_from('<I', b, d + 24)[0]]
        name, at, part = re.findall(rb'(\w+)\0+$', b[at:d])[-1].decode(), d + len(code), {}
        for (o,) in struct.iter_unpack('<I', code[32:32 + 4 * struct.unpack_from('<I', code, 28)[0]]):
            part[code[o:o + 4]] = o + 8
        pixel, sides = struct.unpack_from('<H', code, part.get(b'SHDR', part.get(b'SHEX')) + 2)[0] == 0, []
        for tag in (b'ISGN', b'OSGN'):
            o, side = part[tag], {}
            for k in range(struct.unpack_from('<I', code, o)[0]):
                n, index, system, kind, reg, mask = struct.unpack_from('<6I', code, o + 8 + 24 * k)
                n = code[o + n:code.index(0, o + n)].decode().upper()
                if not n.startswith('SV_') and not system:
                    side[n, index] = reg, mask >> 8 & 255 if pixel and tag == b'ISGN' else mask & 255, kind
            sides.append(side)
        all_.setdefault(digest(code), ([], pixel, *sides))[0].append(name)
    return all_


def foreseen(known, shaders):
    """Pipelines no run has met yet. The Switch 2's driver spends 10 to 40 ms on each new pair of shaders, and next to nothing on another
    pipeline with the same pair, so what counts is the pair: a pixel shader goes with the vertex shaders that supply what it reads and
    whose name begins alike. (Of the pairs met on the PC that finds all but those every start has: effects over the whole screen.)
    The other fields are those of the most similar pipeline known."""
    same = lambda x, y: next((k for k, (i, j) in enumerate(zip(x, y)) if i != j), min(len(x), len(y)))
    alike = lambda a, b: max(same(x, y) for x in shaders[a][0] for y in shaders[b][0])
    skip = re.compile('stereo|_only_|debug|wireframe|^nv')                       # 3D screens, tests, water for one maker's cards
    by_vs = {}
    for d in known:
        by_vs.setdefault(struct.unpack_from('<Q', d)[0], []).append(d)
    have, out = {d[:16] for d in known}, []
    wanted = lambda h, pixel: shaders[h][1] == pixel and not all(skip.search(n) for n in shaders[h][0])
    for v in (h for h in shaders if wanted(h, False)):
        for p in (h for h in shaders if wanted(h, True)):
            gives, reads, pair = shaders[v][3], shaders[p][2], struct.pack('<2Q', v, p)
            if pair in have or alike(v, p) < 4 or any(k not in gives or gives[k][0] != r[0] or r[1] & ~gives[k][1] for k, r in reads.items()):
                continue
            base = by_vs.get(v)
            if base:
                d = bytearray(max(base, key=lambda d: (alike(p, q) if (q := struct.unpack_from('<Q', d, 8)[0]) in shaders else 0, d)))
            else:                                                               # its vertices: each value in a buffer's own place, as a vector
                near = [d for d in known if struct.unpack_from('<I', d, 36)[0] and struct.unpack_from('<Q', d)[0] in shaders]
                d = bytearray(max(near, key=lambda d: (alike(struct.unpack_from('<Q', d)[0], v), d)))
                ins = sorted(shaders[v][2].values())[:16]
                d[28:36], d[64:512] = struct.pack('<2I', len(ins), 1), bytes(448)
                for k, (reg, _, kind) in enumerate(ins):
                    struct.pack_into('<4I', d, 64 + 16 * k, reg, 0, {1: 107, 2: 108}.get(kind, 109), 16 * k)         # R32G32B32A32: UINT, SINT, SFLOAT
                struct.pack_into('<3I', d, 320, 0, 16 * len(ins), 0)
            d[:16] = pair
            out.append((len(gives) != len(reads), -alike(v, p), bytes(d)))      # the likeliest first
    return [d for *_, d in sorted(out)]


def pipelines(to, game):
    """known.bin of all in build/pipelines, and foreseen.bin, which is used with JC2_FORESEEN = 1 (jc2.ini); the layout is that of save_file in gfx.cpp"""
    size, version, all_ = 704, 2, {}
    for p in sorted((ROOT / 'build/pipelines').glob('*.bin')):
        b = p.read_bytes()
        _, n, h = struct.unpack_from('<3Q', b)
        if n != len(b) - 24 or n % size or digest(b[24:]) != h:
            print('left out, damaged or of another version:', p)
            continue
        for k in range(24, len(b), size):
            d = plain(bytearray(b[k:k + size]))
            if d:
                all_[d] = 1
    more = foreseen(all_, bundle(game / FILES[4])) if len(all_) >= 200 else []      # from fewer, met in menus and little play, it would be guesswork
    for name, list_ in ('known.bin', all_), ('foreseen.bin', more):
        d = b''.join(list_)
        (to / name).write_bytes(struct.pack('<3Q', digest(struct.pack('<4I', 0x3243504a, version * 16 + 1, 1, size)), len(d), digest(d)) + d)
    return '%d pipelines known in advance and %d foreseen' % (len(all_), len(more))


def icon(exe):
    """the largest icon in the game's program, as the 256x256 JPEG that the homebrew menu shows"""
    from PIL import Image
    b = exe.read_bytes()
    pe, = struct.unpack_from('<I', b, 60)
    n, opt = struct.unpack_from('<H', b, pe + 6)[0], struct.unpack_from('<H', b, pe + 20)[0]
    secs = [struct.unpack_from('<4I', b, pe + 24 + opt + 40 * k + 8) for k in range(n)]
    at = lambda rva: next(rva - v + raw for size, v, stored, raw in secs if v <= rva < v + max(size, stored))
    root = at(struct.unpack_from('<I', b, pe + 24 + 112)[0])                    # the resources: a tree of type, number, language
    found = []

    def walk(d, kind):
        for k in range(sum(struct.unpack_from('<2H', b, root + d + 12))):
            i, to = struct.unpack_from('<2I', b, root + d + 16 + 8 * k)
            if to >> 31:
                walk(to & 0x7fffffff, kind or i)
            elif kind == 3:
                rva, size = struct.unpack_from('<2I', b, root + to)
                found.append(b[at(rva):at(rva) + size])
    walk(0, 0)
    d = max(found, key=len)
    w, bits = (0, 32) if d[:4] == b'\x89PNG' else (struct.unpack_from('<I', d, 4)[0] & 255, struct.unpack_from('<H', d, 14)[0])
    im = Image.open(io.BytesIO(struct.pack('<3H4B2H2I', 0, 1, 1, w, w, 0, 0, 1, bits, len(d), 22) + d)).convert('RGBA').resize((256, 256), Image.LANCZOS)
    back, out = Image.new('RGBA', im.size, (0, 0, 0, 255)), io.BytesIO()
    back.alpha_composite(im)
    back.convert('RGB').save(out, 'JPEG', quality=92, subsampling=0)
    return out.getvalue()


def with_icon(nro, jpg):
    """the program with another icon: behind its code follow a header, the icon and the title data"""
    end, = struct.unpack_from('<I', nro, 0x18)
    magic, version, _, _, at, size, _, romfs = struct.unpack_from('<4sI6Q', nro, end)
    assert magic == b'ASET' and not romfs
    head = struct.pack('<4sI6Q', magic, version, 56, len(jpg), 56 + len(jpg), size, 0, 0)
    return nro[:end] + head + jpg + nro[end + at:end + at + size]


def main():
    game, out = Path(sys.argv[1]), ROOT / 'build/sd/switch/jc2'
    nro = ROOT / 'build/switch/jc2.nro'
    want = [game / f for f in FILES] + [p for d in DIRS for p in sorted((game / d).rglob('*')) if p.is_file()]
    missing = [str(p) for p in [nro] + want if not p.exists()] + [str(game / d) for d in DIRS if not (game / d).is_dir()]
    if missing:
        sys.exit('missing: ' + ', '.join(missing))
    hlsl = shaders(game)
    if len(hlsl) != 5:
        sys.exit('found %d of the 5 shaders that the game compiles: see build/hlsl' % len(hlsl))
    for p in want:
        copy(p, out / 'game' / p.relative_to(game))
    for p in hlsl.values():
        copy(p, out / 'user' / p.name)
    (out / 'user/pipelines.bin').unlink(missing_ok=True)                        # where the list used to be: user/ is the player's, and theirs is kept
    (out / 'pipelines.bin').unlink(missing_ok=True)
    print(pipelines(out, game))
    try:
        (out / 'jc2.nro').write_bytes(with_icon(nro.read_bytes(), icon(game / FILES[0])))
    except ImportError:
        print("the program keeps the standard icon: the game's needs Python's Pillow")
        copy(nro, out / 'jc2.nro')
    copy(ROOT / 'port/switch/jc2.ini', out / 'jc2.ini')
    copy(ROOT / 'port/switch/README.txt', out / 'README.txt')
    n = [p for p in out.rglob('*') if p.is_file()]
    print('%s: %d files, %.2f GB' % (out, len(n), sum(p.stat().st_size for p in n) / 1e9))


if __name__ == '__main__':
    main()
