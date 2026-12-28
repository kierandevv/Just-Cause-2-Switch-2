#!/bin/sh
# Build the Switch 2 version -> build/switch/jc2.nro. Needs devkitPro with devkitA64 and the ouncebrew packages libounce and
# ouncevk, make, and two header-only libraries (Vulkan Memory Allocator, SPIR-V headers): on Windows those of the PC build's MSYS2,
# on Linux the system's (INC, if they are not in /usr/include).
cd "$(dirname "$0")/.." || exit
: "${B:=build/switch}"
mkdir -p "$B" build/include/vma || exit
case "$(uname -s)" in
MINGW*|MSYS*)
    [ -d "$DEVKITPRO/devkitA64" ] || DEVKITPRO=/c/devkitPro      # the installer sets it to /opt/devkitpro, which only its own shell knows
    : "${MSYS2:=/c/msys64}"
    PATH="$MSYS2/ucrt64/bin:$PATH"; MAKE=mingw32-make; DKP=$(cygpath -m "$DEVKITPRO")
    cp -ru "$MSYS2/ucrt64/include/vma" "$MSYS2/ucrt64/include/spirv" build/include/ || exit ;;
*)
    [ -d "$DEVKITPRO/devkitA64" ] || DEVKITPRO=/opt/devkitpro
    : "${INC:=/usr/include}"
    MAKE=make; DKP=$DEVKITPRO; vma="$INC/vk_mem_alloc.h"
    [ -f "$vma" ] || vma="$INC/vma/vk_mem_alloc.h"
    cp -u "$vma" build/include/vma/ && cp -ru "$INC/spirv" build/include/ || exit ;;
esac
export DEVKITPRO
$MAKE -f port/Makefile SWITCH=1 DKP="$DKP" B="$B" -j"${JOBS:-10}" "$@" || exit
[ $# -gt 0 ] && exit
T="$DEVKITPRO/tools/bin"
"$T/nacptool" --create "Just Cause 2" "kierandev" "1.1" "$B/jc2.nacp" && "$T/elf2nro" "$B/jc2.elf" "$B/jc2.nro" --icon="$DEVKITPRO/libounce/default_icon.jpg" --nacp="$B/jc2.nacp" && ls -l "$B/jc2.nro"
