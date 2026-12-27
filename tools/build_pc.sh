#!/bin/sh
# Build the PC version. usage: sh tools/build_pc.sh [make arguments]
# Windows (Git Bash or MSYS2, with MSYS2's ucrt64 g++ and make): build/win/jc2.exe. Linux/WSL: ~/jc2/build/jc2.
cd "$(dirname "$0")/.." || exit
case "$(uname -s)" in
MINGW*|MSYS*) PATH="${MSYS2:-/c/msys64}/ucrt64/bin:$PATH"; MAKE=mingw32-make; : "${B:=build/win}" ;;
*) MAKE=make; : "${B:=$HOME/jc2/build}" ;;
esac
mkdir -p "$B" && exec $MAKE -f port/Makefile B="$B" -j"${JOBS:-10}" "$@"
