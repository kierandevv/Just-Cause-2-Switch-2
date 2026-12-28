#!/usr/bin/env python3
"""Build everything from your own copy of the game, in one go.

    python tools/build.py "<game folder>"          # Windows version and SD card folder for the Switch 2; on Linux only the latter
    python tools/build.py "<game folder>" --pc     # only the Windows version
    python tools/build.py "<game folder>" --check  # only look whether everything needed is there

Run it again after a change or a fault: steps whose result is there already are left out. The steps one by one are in docs/DEVELOPMENT.md.
The game folder is only read. What comes out contains the game's own code and files: keep it to yourself."""
import argparse, hashlib, importlib.util, os, shutil, subprocess, sys, time
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent
# the GOG version that all of this was made for: name, load address, number of C++ files, SHA-256
PARTS = [('JustCause2.exe', None, 192, '69e0899113fe053cf2b6b4f0bb284e3d352fdf89aa9219fb8948e29794de7c4e'),
         ('fmodex.dll', 0x40000, 24, 'a4d476b7c59ee663f555c442e1f8044345553fb9203da8b3663b95bb68f62878'),
         ('PathEngine.dll', 0x200000, 12, 'c3438d0955ee732b3a732a4f6851259b6b775e66c5a912732eee31d3a3e45fc5'),
         ('fmod_event.dll', 0x2b0000, 8, '903ec6f674bcd6ff28d5248238343cd2fc07a1b95eb6dc80d7b344014f35902f')]
WINDOWS = os.name == 'nt'
MSYS2 = Path(os.environ.get('MSYS2_ROOT', 'C:/msys64'))


def devkitpro():
    p = os.environ.get('DEVKITPRO', '')
    return Path(p) if p and (Path(p) / 'devkitA64').is_dir() else Path('C:/devkitPro' if WINDOWS else '/opt/devkitpro')


def problems(game, pc):
    """what is missing, in words"""
    bad = []
    if sys.version_info < (3, 9):
        bad.append('Python 3.9 or newer is needed')
    lacking = [m for m, find in (('capstone', 'capstone'), ('unicorn', 'unicorn'), ('pillow', 'PIL')) if not importlib.util.find_spec(find)]
    if lacking:
        bad.append('Python packages are missing: python -m pip install ' + ' '.join(lacking))
    for name, _, _, sha in PARTS:
        f = game / name
        if not f.is_file():
            bad.append('%s is not in %s' % (name, game))
        elif hashlib.sha256(f.read_bytes()).hexdigest() != sha:
            bad.append('%s is not the one of the GOG version (Just Cause 2 - Complete Edition), which is the only one that works' % name)
    for d in ('archives_win32', 'DLC', 'sound'):
        if not (game / d).is_dir():
            bad.append('folder %s is not in %s' % (d, game))
    for f in () if not WINDOWS else ('ucrt64/bin/g++.exe', 'ucrt64/bin/mingw32-make.exe', 'ucrt64/bin/pkg-config.exe', 'ucrt64/include/SDL3/SDL.h', 'ucrt64/include/vulkan/vulkan.h',
              'ucrt64/include/vma/vk_mem_alloc.h', 'ucrt64/include/spirv', 'usr/bin/sh.exe'):
        if not (MSYS2 / f).exists():
            bad.append('MSYS2: %s is missing, see "What you need" in README.md' % (MSYS2 / f))
    if not WINDOWS:
        inc = Path(os.environ.get('INC', '/usr/include'))
        if not shutil.which('make'):
            bad.append('make is missing, see "What you need" in README.md')
        if not (inc / 'vk_mem_alloc.h').exists() and not (inc / 'vma/vk_mem_alloc.h').exists():
            bad.append('the Vulkan Memory Allocator (vk_mem_alloc.h) is not in %s, see "What you need" in README.md' % inc)
        if not (inc / 'spirv/unified1/spirv.hpp').exists():
            bad.append('the SPIR-V headers (spirv/unified1) are not in %s, see "What you need" in README.md' % inc)
    if not pc:
        x = '.exe' if WINDOWS else ''
        for f in ('devkitA64/bin/aarch64-none-elf-g++' + x, 'tools/bin/elf2nro' + x, 'tools/bin/nacptool' + x, 'libounce/switch.specs', 'portlibs/switch2/lib/libvulkan.a',
                  'portlibs/switch/lib/libz.a'):
            if not (devkitpro() / f).exists():
                bad.append('Switch 2: %s is missing, see "What you need" in README.md' % (devkitpro() / f))
    at = ROOT
    if shutil.disk_usage(at).free < (3 if pc else 9) << 30:
        bad.append('less than %d GB are free on the disk of %s' % (3 if pc else 9, at))
    if ' ' in str(ROOT):
        bad.append('the path %s has a space in it, which make cannot handle: move this folder' % ROOT)
    return bad


def run(what, *cmd, **env):
    print('\n== %s' % what, flush=True)
    t = time.time()
    r = subprocess.run([str(c) for c in cmd], cwd=ROOT, env=dict(os.environ, **env)).returncode
    if r:
        sys.exit('\nThis step failed: %s\nThe reason is above. Run the same command again once it is mended; finished steps are not repeated.' % what)
    print('   %d seconds' % (time.time() - t), flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game', type=Path)
    ap.add_argument('--pc', action='store_true')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    if a.pc and not WINDOWS:
        sys.exit('The version for playing on a PC is for Windows only. Without --pc this builds the Switch 2 version.')
    game = a.game.resolve()
    bad = problems(game, a.pc)
    if bad:
        sys.exit('Not ready yet:\n - ' + '\n - '.join(bad))
    print('Everything needed is there.')
    if a.check:
        return
    py, out = sys.executable, ROOT / 'out'
    made_by = hashlib.sha256(b''.join((ROOT / 'tools' / f).read_bytes() for f in ('discover.py', 'recomp.py', 'lift.py', 'pe.py'))).hexdigest()      # a newer translator does it anew
    for name, base, shards, _ in PARTS:
        dll = '' if base is None else name[:-4].lower()                       # the runtime knows them in small letters
        found, done = out / ('functions_%s.json' % dll if dll else 'functions.json'), out / ('done_%s' % (dll or 'exe'))
        if done.exists() and found.exists() and done.read_text() == made_by:
            continue
        run('%s: finding the functions' % name, py, 'tools/discover.py', game / name, '--out', found, *(['--base', hex(base)] if dll else []))
        run('%s: translating to C++' % name, py, 'tools/recomp.py', game / name, '--shards', shards, *(['--dll', dll] if dll else []))
        done.write_text(made_by)
    sh, jobs = MSYS2 / 'usr/bin/sh.exe' if WINDOWS else 'sh', os.environ.get('JOBS', str(max(2, (os.cpu_count() or 4) * 3 // 4)))
    env = dict(JOBS=jobs) if not WINDOWS else dict(JOBS=jobs, MSYS2='/' + MSYS2.as_posix().replace(':', '', 1), MSYSTEM='UCRT64', PATH=str(MSYS2 / 'usr/bin') + os.pathsep + os.environ['PATH'])
    if WINDOWS:
        run('compiling the Windows version', sh, 'tools/build_pc.sh', **env)
        print('\nWindows version: build\\win\\jc2.exe "%s" build\\user' % game)
    if a.pc:
        return
    run('compiling the Switch 2 version', sh, 'tools/build_switch.sh', **env)
    played = ROOT / 'build/user/pipelines.bin'                                  # playing on the PC first spares the console stutter
    if played.exists():
        (ROOT / 'build/pipelines').mkdir(parents=True, exist_ok=True)
        shutil.copy2(played, ROOT / 'build/pipelines/played.bin')
    run('collecting the files for the SD card', py, 'tools/make_sd.py', game)
    print('\nDone. Copy the folder %s to the root of the SD card, then see README.txt in switch/jc2.' % (ROOT / 'build/sd/switch'))


if __name__ == '__main__':
    main()
