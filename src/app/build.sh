#!/bin/sh
set -e
cd "$(dirname "$0")"
ZIG=${ZIG:-zig}
ZLIB=$($ZIG env | tr -d '\r' | sed -n 's/.*"lib_dir"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p; s/.*\.lib_dir[[:space:]]*=[[:space:]]*"\([^"]*\)".*/\1/p' | sed 's/\\\\/\//g')
OUT=${OUT:-../../out/RotWK_Turbo.exe}
ODIR=$(dirname "$OUT")
mkdir -p "$ODIR/files" "$ODIR/licenses" "$ODIR/maps/zz bench 80"
cp ../../config/dxvk.conf ../../config/rotwk_turbo.ini "$ODIR/files/"
cp ../../licenses/DXVK_LICENSE.txt ../../licenses/MinHook_LICENSE.txt "$ODIR/licenses/"
cp "../../benchmark/maps/zz bench 80/zz bench 80.map" "$ODIR/maps/zz bench 80/"
[ -f "$ODIR/dinput8.dll" ] && cp "$ODIR/dinput8.dll" "$ODIR/files/dinput8.dll" || true
$ZIG cc -target x86-windows-gnu -O2 -s -nostdlib -isystem "$ZLIB/libc/include/any-windows-any" \
    -fno-stack-protector -Wall -Wno-unused-function \
    main.c ops.c probe.c guard.c fpslog.c text.c rt.c app.rc \
    -lkernel32 -luser32 -lgdi32 -lcomctl32 -lshell32 -lole32 -ladvapi32 \
    -Wl,--subsystem,windows -o "$OUT"
