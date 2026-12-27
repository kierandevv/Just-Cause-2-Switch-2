#!/bin/sh
# Build the Switch 2 version -> build/switch/jc2.nro. Needs devkitPro with devkitA64 and the ouncebrew packages libounce and
# ouncevk, and for make and two header-only libraries (Vulkan Memory Allocator, SPIR-V headers) the MSYS2 of the PC build.
cd "$(dirname "$0")/.." || exit
[ -d "$DEVKITPRO/devkitA64" ] || DEVKITPRO=/c/devkitPro              # the installer sets it to /opt/devkitpro, which only its own shell knows
: "${MSYS2:=/c/msys64}" "${B:=build/switch}"
export DEVKITPRO
PATH="$MSYS2/ucrt64/bin:$PATH"
mkdir -p "$B" build/include || exit
cp -ru "$MSYS2/ucrt64/include/vma" "$MSYS2/ucrt64/include/spirv" build/include/ || exit
mingw32-make -f port/Makefile SWITCH=1 DKP="$(cygpath -m "$DEVKITPRO")" B="$B" -j"${JOBS:-10}" "$@" || exit
[ $# -gt 0 ] && exit
T="$DEVKITPRO/tools/bin"
"$T/nacptool" --create "Just Cause 2" "kierandev" "1.0" "$B/jc2.nacp" && "$T/elf2nro" "$B/jc2.elf" "$B/jc2.nro" --icon="$DEVKITPRO/libounce/default_icon.jpg" --nacp="$B/jc2.nacp" && ls -l "$B/jc2.nro"
