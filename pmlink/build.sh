#!/bin/sh
# wcar trial helpers (route C: clang + arm-none-eabi-ld, strict-link vs unit libc)
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
W0="$here/../cross"
CC="clang --target=armv7-unknown-none-eabi -mfloat-abi=soft -march=armv7-a -marm -O1 -fno-builtin -mno-unaligned-access"
LD=arm-none-eabi-ld
LIBC="$W0/out-cross/libc-realstub.so"
out="$here/out"; rm -rf "$out"; mkdir -p "$out"
$CC -c "$here/crt0.S" -o "$out/crt0.o"
for p in pmlink; do
  $CC -I"$here/src" -c "$here/src/$p.c" -o "$out/$p.o"
  $LD -o "$out/$p" --dynamic-linker /usr/lib/ldqnx.so.2 -e _start "$out/crt0.o" "$out/$p.o" "$LIBC"
done
arm-none-eabi-readelf -d "$out/pmlink" | grep NEEDED
( cd "$out" && shasum -a 256 pmlink )
