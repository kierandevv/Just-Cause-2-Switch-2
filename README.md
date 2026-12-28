# Just Cause 2 for Switch 2

Turns **your own** PC copy of Just Cause 2 into a program that runs natively on the Nintendo Switch 2, and on Windows. The game's code is
translated ahead of time (a static recompilation) and its Direct3D 10 graphics are carried out with Vulkan: no emulator, no streaming.

> **There is no game here, and no ready-made program to download.** What you build contains the game's own code and files, so it can only be
> made from a copy you own, on your own computer. Please do not share the result, and do not ask for it in the issues.

## What works

- Docked and handheld at 60 frames per second on average, with a resolution that follows the graphics chip: up to 2560x1440 docked and 1920x1080 handheld
- Sound, saves, and docking or undocking while you play. All DLC is included and listed by the game
- Buttons that match the letters on the screen
- Motion control of the camera, and the Joy-Con 2 as a mouse
- Graphics options for docked and handheld in a text file, `jc2.ini`

It was played for about an hour in all on one Switch 2, in the open world and the first mission. Later missions, long sessions, rumble and sleep mode are
not tested. See [known limits](#known-limits).

## What you need

- **The game:** *Just Cause 2 - Complete Edition* from **GOG**. Other versions do not work, see [Which version of the game](#which-version-of-the-game).
- **For the console:** a Switch 2 that can already run homebrew, and about 6 GB free on its SD card. How to get there is not covered here.
- **A computer to build it on**, with Windows or Linux and about 9 GB free. The version for playing on a PC is for Windows only.

### On Windows

A graphics card for Vulkan 1.3, and:

1. [Git for Windows](https://git-scm.com/) and [Python](https://www.python.org/) 3.9 or newer, then:

       python -m pip install capstone pillow unicorn

2. [MSYS2](https://www.msys2.org/) in its usual place, `C:\msys64`. In its *UCRT64* window:

       pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,make,pkgconf,sdl3,vulkan-headers,vulkan-memory-allocator,spirv-headers}

3. Only for the console: [devkitPro](https://devkitpro.org/wiki/Getting_Started) in `C:\devkitPro` with *Switch development*, and then the packages for
   the Switch 2 (libounce and OunceVK) from [ounce-devkit](https://github.com/ouncebrew/ounce-devkit): download it, open devkitPro's MSYS2 window
   (`C:\devkitPro\msys2\msys2_shell.bat`), go to its folder and enter `sh install.sh`.

### On Linux

This builds the folder for the Switch 2's SD card. It needs no graphics card. On Ubuntu or Debian (other systems have the same under similar names):

1. Python with its packages in a folder of their own, make, and two libraries:

       sudo apt install git make python3-venv libvulkan-memory-allocator-dev spirv-headers
       python3 -m venv ~/jc2-python
       . ~/jc2-python/bin/activate
       pip install capstone pillow unicorn

2. [devkitPro pacman](https://devkitpro.org/wiki/devkitPro_pacman), with it `sudo dkp-pacman -S switch-dev`, and then the packages for the Switch 2 from
   [ounce-devkit](https://github.com/ouncebrew/ounce-devkit): download it, and enter `sh install.sh` in its folder.
3. The game's folder as GOG's installer leaves it on Windows, copied over or installed with Wine.

## Which version of the game

Only the GOG version works. That a copy has no DRM is not enough: the translation and several fixes count on code and data being at exact places in GOG's
program, and in another build they can be elsewhere.

| Version | Works? |
|---|---|
| GOG, *Complete Edition* | Yes |
| Steam | No: its program is a different one and tied to Steam |
| Any other copy | Only if the four files below are identical to GOG's; a modified or cracked program is not |

`build.py` compares `JustCause2.exe`, `fmodex.dll`, `fmod_event.dll` and `PathEngine.dll` with GOG's and stops if one differs. With `--check` it only looks and
builds nothing.

## Build

Clone this repository, or choose *Code* and *Download ZIP* above, into a folder without spaces in its path. That is newer than the release
[v1](https://github.com/kierandevv/Just-Cause-2-Switch-2/releases/tag/v1): see [Changes since v1](#changes-since-v1). In that folder:

    python tools/build.py "C:/GOG Games/Just Cause 2 - Complete Edition" --check
    python tools/build.py "C:/GOG Games/Just Cause 2 - Complete Edition"

On Linux it is the same with `python` from the folder made above (`. ~/jc2-python/bin/activate`) and your own path to the game.

The first line only looks whether everything is there and says what is missing. The second does all the work; it took about 7 minutes on a fast PC with 16 threads and can take much longer on others. If it stops,
mend what it names and run it again: it goes on from there. For the Windows version alone add `--pc`; then devkitPro is not needed.
Your game folder is only read.

## Play

**Switch 2:** copy the folder `build/sd/switch` to the root of the SD card. Start any installed game while holding **R** to open the homebrew menu with a
full game's memory, and choose *Just Cause 2*. Controls, motion, mouse, settings and what to do after a crash are in
[README.txt](port/switch/README.txt), which is also on the card.

**Windows:**

    build\win\jc2.exe "C:/GOG Games/Just Cause 2 - Complete Edition" build/user

**Fewer hitches:** the first visit to a place may stutter while graphics programs are prepared; they are kept for the next time. If you play on Windows
for a while first and then run `build.py` again, the console gets what was met there in advance. On Linux there is no such shortcut: expect more hitches in
the first hours.

**Updating:** build again and replace `jc2.nro`, `jc2.ini`, `known.bin` and `foreseen.bin` on the card. Leave the folder `user` alone: it has your saves.

## Changes since v1

Tested on Windows, not yet on the console:

- All graphics options (shadows, ambient occlusion, edge smoothing and the rest) change when you dock or undock, not with the next start.
- Bought DLC parachutes and thrusters are kept after a restart. Ones lost before have to be bought again.
- A fault that could freeze the game is fixed.
- The Switch 2 version can be built on Linux. What was built there has not been run on a console yet.
- Python's package `unicorn` is needed as well; the guide of v1 did not say so.
- `/aniso` in `jc2.ini` goes to 6; the 7 of v1 was refused by the game. Take the new `jc2.ini` along when you update.

## Known limits

- Later missions, gunfights, vehicles and the DLC items were gone through by script on Windows, not by hand and not on the console. Most races were only started.
- That shadows and the other options change on docking was tested on Windows only.
- One of about 35 runs on Windows froze after six minutes. A fault that causes such a freeze was found, reproduced and fixed; that it was the cause of that run is likely, not proven.
- DLC items unlock in the black market with the first chaos you cause, as in the original game.

More is in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md), with how it all works. If something goes wrong, open an issue with `jc2.log`, and for a crash also
`user/trace.log`. Do not attach the program or any file of the game.

## Credits

The idea of a static recompilation for the Switch 2 follows [fnvOunce](https://github.com/Bugel/fnvOunce); no code is taken from it. The console version
stands on libounce and OunceVK (Mesa's NVK), the Windows version on SDL3, and both on the Vulkan Memory Allocator.

## License

MIT, see [LICENSE](LICENSE); [THIRD-PARTY.md](THIRD-PARTY.md) lists what comes from others. Neither gives any rights to the game. Just Cause 2 belongs to its owners.
This project has no connection to them, to Nintendo or to GOG.
