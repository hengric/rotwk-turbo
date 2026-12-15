#!/bin/sh
set -e
cd "$(dirname "$0")"
ZIG=${ZIG:-zig}
OUT=${OUT:-../../out/dinput8.dll}
MH=../minhook
mkdir -p "$(dirname "$OUT")"
$ZIG cc -target x86-windows-gnu -O2 -g0 -msse2 -shared -fno-strict-aliasing -Wall -Wno-unused-function \
    -I$MH/include -I. $CFLAGS_EXTRA \
    main.c log.c timing.c sampler.c crashlog.c exitlog.c d3dhook.c fastmutex.c crctrace.c collision.c fastmath.c fastcrt.c fixes.c \
    radar.c modules.c pathmemo.c shot.c zones.c d3dstate.c anim.c coverage.c modprof.c split5.c fxprobe.c d3dthread.c markers.c fastsort.c fastlist.c animthread.c pace.c collide.c searchmemo.c fps.c \
    $MH/src/hook.c $MH/src/buffer.c $MH/src/trampoline.c $MH/src/hde/hde32.c \
    turbo.rc dinput8.def -lwinmm -lpsapi -o "$OUT"
rm -f "${OUT%.dll}.pdb" "$(dirname "$OUT")/main.lib"
