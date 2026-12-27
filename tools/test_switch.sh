#!/bin/sh
# In WSL: runs the console layer (plat_switch.cpp) as ARM64 against stand-ins for the console's system calls. Needs g++-aarch64-linux-gnu, qemu-user.
# usage: [LOG=1] sh tools/test_switch.sh [libounce's include folder [parts]]; LOG=1 shows what goes to jc2.log
cd "$(dirname "$0")/.." || exit
S=${1:-/mnt/c/devkitPro/libounce/include}; I=build/include_nx; T=${TMPDIR:-/tmp}/switch_test
rm -rf $I && mkdir -p $I/sys && cp -r "$S/switch" "$S/switch.h" $I/ && cp -r "$S/switch2" $I/ 2>/dev/null
echo '#pragma once
#include <stdint.h>
typedef int32_t _LOCK_T; typedef struct { _LOCK_T lock; uint32_t thread_tag, counter; } _LOCK_RECURSIVE_T; typedef uint32_t _COND_T;' > $I/sys/lock.h
grep -rl cntpct_el0 $I | xargs sed -i 's/^.*mrs.*cntpct_el0.*$/extern u64 test_clock(void); ret = test_clock();/'          # the test has its own clock
aarch64-linux-gnu-g++ -std=gnu++20 -O1 -w -fpermissive -fsigned-char -D__SWITCH__ -D__SWITCH2__ -D_GNU_SOURCE -Iport/runtime -I$I -Ibuild/include_linux \
  -Ibuild/include -o "$T" port/tests/switch_test.cpp -static -lpthread -Wl,--unresolved-symbols=ignore-all,--wrap=pthread_create || exit
# Every part is a program run of its own, all at the same time. The game's settings differ between them.
R=0; O=$(mktemp -d); trap 'rm -rf "$O"' EXIT; [ $# -gt 1 ] && { shift; P=$*; } || P="labels position gyro drift sources mouse aim loose nogyro failing broken system sound"
for p in $P; do { timeout 60 qemu-aarch64 -cpu max "$T" $p > "$O/$p" 2> "$O/$p.log"; echo $? > "$O/$p.exit"; } & done; wait
for p in $P; do cat "$O/$p"; [ "$(cat "$O/$p.exit")" = 0 ] || { R=1; echo "FAILED: $p"; }; [ -n "$LOG" ] && cat "$O/$p.log"; done
[ $R = 0 ] && echo "all parts passed"; exit $R
