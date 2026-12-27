# JC2SW2

Runs the player's own PC copy of Just Cause 2 (the GOG version) as natively recompiled code on Windows and Switch 2.
This project contains no game files; everything derived from the game goes to `out/`, which git ignores.

**Status, Windows:** the game plays from the title screen through the intro into the first mission: the jump, the landing, the climb
into the base with the grappling hook and the first guard, with sound, gamepad, saves and all DLC listed. **Switch 2:** the game plays, docked and handheld, with sound
and saving (a 30-minute session on 27 December 2026). See "Not proven" below. The game has no video files; its scenes are drawn live.
`port/runtime/ghost.cpp` stands in for GOG's `ghost_api.dll`; achievements and cloud saves are kept in the user folder.

## Build and run (Windows)

Needs Python 3 with `capstone` (and `unicorn` for the test), Git Bash, a GPU with Vulkan 1.3, and MSYS2 in `C:\msys64` with
the ucrt64 packages for gcc, make, pkgconf, SDL3, Vulkan headers, Vulkan Memory Allocator and SPIR-V headers.

    python tools/discover.py "<game>/JustCause2.exe"     # find the functions      -> out/functions.json
    python tools/recomp.py "<game>/JustCause2.exe"       # translate them to C++   -> out/recomp/
    # the game's own DLLs go the same way: <name> <base> <shards> = fmodex 0x40000 24, PathEngine 0x200000 12, fmod_event 0x2b0000 8
    python tools/discover.py "<game>/<name>.dll" --base <base> --out out/functions_<name>.json
    python tools/recomp.py "<game>/<name>.dll" --dll <name> --shards <shards>
    sh tools/build_pc.sh                                 # compile                 -> build/win/jc2.exe
    build/win/jc2.exe "<game>" build/user                # add -trace to log every system call (slow)

The same script builds the Linux version when run in WSL. What differs between systems is in `port/runtime/os.cpp`.

Then for the Switch 2, with devkitPro's devkitA64 and the ouncebrew packages libounce and ouncevk:

    sh tools/build_switch.sh                             # -> build/switch/jc2.nro
    python tools/make_sd.py "<game>"                     # -> build/sd/switch: copy this folder to the SD card

`port/switch/README.txt` (on the card) has the steps on the console, `port/switch/jc2.ini` the graphics options for handheld and
docked. `python tools/crash.py jc2.log` names the functions in a crash report; keep the `jc2.elf` that belongs to the `jc2.nro`.

The game folder is only read. Saves and other writes go to the second folder.

Environment variables: `JC2_ARGS` holds the game's own options (`/h` lists them: `/width=1920 /height=1080 /widthFS=1920
/heightFS=1080 /msaa=2 /shadows=2 /ssao=1 ...`), `JC2_OUTPUT=WxH` sets the size of the window when it differs, `JC2_NOVSYNC=1` lets it
run freely, `JC2_PROF=<file>` records a profile for `tools/prof.py`, `JC2_SHOT=n` saves every nth frame to the user folder, `JC2_HIDDEN=1` hides the window,
`JC2_VALIDATE=1` turns on Vulkan's validation layer (2: with its information messages; needs `VK_LAYER_PATH=C:\msys64\ucrt64\bin`),
`JC2_STATES=1` logs graphics states and saves the shaders for `tools/shaders.py`, `JC2_DUMP=1` saves the game's memory for
`tools/peek.py`, `JC2_WAVE=1` records the sound to `audio_*.raw`, and `JC2_CMD=<file>` plays the commands added to a file
(`pad a 200`, `size 1920 1080`, `key return 100`, `stick l 0 1 500`, `shot name`; see `window.cpp`). For finding faults:
`JC2_GFXTHREAD=0` draws on the game's own thread, `JC2_PLAIN=1` does without optional Vulkan features, `JC2_NOHLSL=1` acts like a system
without a shader compiler, `JC2_SHOTOUT=1` takes the screenshots after scaling to the window. The picture's size is what the game's
options `/width` and `/height` say.

Loops in which the game waits for another thread (`waits` in `recomp.py`) read memory anew each time and give up the processor. If
no picture comes for 20 seconds, the log lists what each thread is in; `out/functions.json` has the addresses.

## Sound and input

`audio.cpp` plays FMOD's output (waveOut). `fmodex.dll` is UPX-packed: its own unpacker runs, recompiled, at start-up.
`window.cpp` presents keyboard and mouse as DirectInput devices and gamepads as XInput ones. What it and the renderer need from the
system is `plat.h`: `plat_sdl.cpp` for Windows (SDL3), `plat_switch.cpp` for the Switch 2 (libounce, with its own sound mixer).
`look.cpp` turns the game's camera by exact angles, next to the sticks: `plat_switch.cpp` works them out from the motion sensor and from a
Joy-Con 2 used as a mouse. The settings are in `port/switch/jc2.ini`; lines with `input:` and `look:` in the log tell what happens.
In a `JC2_CMD` file, `look 10 -5` turns the view (degrees right and up) and `view` logs its angles.

## Graphics

`d3d10.cpp` is Direct3D 10 as the game sees it, `gfx.cpp` carries it out with Vulkan, `dxbc.cpp` translates the game's
compiled shaders to SPIR-V while it runs. The game compiles five small shaders from source, depending on `/msaa`; Windows does that
itself and leaves them in the user folder as `hlsl_*.dxbc`, other systems need these files (`make_sd.py` collects them).
Pipelines and the driver's cache are kept in the user folder, so only the first visit to a place prepares graphics programs.
`pipelines.bin` is good for any GPU: `make_sd.py` merges those in `build/pipelines` to `known.bin` next to `jc2.nro` (`JC2_PIPELINES=<file>` on
the PC). What play adds is kept in the user folder. `foreseen.bin` holds those that the shaders' names and inputs let it foresee; they are
used with `JC2_FORESEEN = 1` in `jc2.ini`, as it is by default (`JC2_FORESEEN=<file>` on the PC).
For finding faults and costs: `JC2_MERGE=0` gives each clear its own pass, `JC2_EXACT=0` uses full barriers between passes, `JC2_ZCULL=0` creates
depth images as before, and `JC2_PASSES=n` lists every nth frame pass by pass with the GPU's time.
`D3DX10GetImageInfoFromMemory` gives the same answers as Microsoft's library; the game relies on 16-bit textures being called RGBA8.

## Speed

On the Switch 2 the size the game draws at follows the GPU's time (`rt_gpu_time` in `main.cpp`, options in `jc2.ini`). To try it on
the PC: `JC2_ADAPT=1 JC2_GPUSCALE=8` with a `/width` and `/height` in `JC2_ARGS` acts as if the GPU were eight times slower.
Every 300 frames the log shows the frame time (typical, 95%, 99%, longest), the renderer's CPU time, the GPU's time, and what made frames long.
Registers of the recompiled code are local variables that are written back only around calls. The city benchmark (up to 9,000 draws a
frame) takes 3.4 ms a frame on a Ryzen 7 9800X3D with an RTX 5080, without v-sync at 1280x720. While the game shows a loading
screen it is not held to the display's rate, because it loads a fixed amount per frame.

## Test

`tools/lifttest.py` runs sampled game instructions in the Unicorn CPU emulator; `port/tests/lift_test.cpp` checks that
the translations give the same results:

    python tools/lifttest.py "<game>/JustCause2.exe"
    sh tools/build_pc.sh build/win/lift_test.exe && build/win/lift_test.exe out/test/cases.bin

For a DLL add its name: `lifttest.py "<game>/fmodex.dll" fmodex` (results in `out/test_fmodex`), then build and run its
own test program: `build/win/lift_fmodex.exe out/test_fmodex/cases.bin`. `fyl2x` differs from Unicorn
for the logarithm of a negative number, which has no valid answer. `tools/mmxtest.py` does the same for the MMX instructions.

The console's code can be tested on ARM64 Linux in an emulator: `sh tools/build_pc.sh ARM=1` in WSL (with `g++-aarch64-linux-gnu`)
builds it in `~/jc2/build`, `qemu-aarch64` runs it, without a screen, on Mesa's software renderer. That covers everything but `plat_switch.cpp`.
`sh tools/test_switch.sh` in WSL tests that file's sound, buttons, motion sensor, mouse, docking, waits and file access against stand-ins for
the system. `LOG=1` shows its log, and single parts can be named.

`port/tests/dxbc_test.cpp` translates every shader in the given files, for checking with `spirv-val`.

## Not done or known to differ

- C++ exceptions stop the program (no unwinding).
- x87 math uses 64-bit doubles; MMX registers are separate from x87; `rcpps`/`rsqrtps` are more precise than on a CPU.
- 3 functions contain overlapping code that discovery could not resolve; 2 `pop es` instructions stop the program.
- Occlusion queries always answer "visible"; geometry shaders and stream output are missing.
- Docking while playing changes only the resolution; the other graphics options change with the next start.

## Not proven

On a Switch 2 the game was played for four sessions, docked and handheld, with sound and saving working (27 December 2026). In the third, of
12 minutes, the buttons by letter, the motion sensor and the Joy-Con 2 mouse worked. Its log shows 60 frames per second on average in play in both
modes, and 0.2 to 0.3% of the frames took longer than 25 ms; nearly half of those waited for a pipeline that was not in the list. Three builds before
it ended while loading or in the menu, almost certainly because the motion sensor's code used the register that holds the game's memory. The foreseen
pipelines cover the shaders of all 49 noticeable waits of that session. With them on, a fourth session of two minutes in handheld mode had no crash
and no such wait; but the third had none in its first two minutes either, so that they help is still to be shown by a longer one. A start
that fails leaves out the motion sensor, the mouse and the newer ways of drawing the next time, and then the saved graphics data too.
On the PC the camera's exact turns were measured on foot, aiming, in freefall and under the parachute, not in vehicles or at mounted guns.
Rumble, sleep and long sessions are not reported on. Ordinary scenes have a quarter to half as many draws. Missions beyond the first, gunfights, vehicles and
the DLC items in play are untested as well.

One of about 35 runs on the PC froze after six minutes. The cause is inferred, not seen: the compiler had turned the game's wait loops into
endless ones. That is mended and long runs since have not frozen, but a fault this rare may have another cause; then the log's list
of threads will tell.

## Credits

The idea of a static recompilation for the Switch 2 follows [fnvOunce](https://github.com/Bugel/fnvOunce); no code is taken from it. The console version stands on
libounce and OunceVK (Mesa's NVK), the PC version on SDL3, and both on the Vulkan Memory Allocator. Just Cause 2 belongs to its owners; a copy of your own is needed.

## License

MIT, see `LICENSE`; `THIRD-PARTY.md` lists what comes from others. Neither gives any rights to the game.
