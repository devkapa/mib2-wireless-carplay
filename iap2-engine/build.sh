#!/bin/sh
# iap2btd ARM cross build, route C (clang armv7 soft-float + arm-none-eabi-ld, no QNX SDK).
# Produces the on-car daemon (PIECE 2): iAP2 engine + AF_LOCAL bridge client + the real
# I2C ACP MFi backend. Strict-linked against real-name stubs of the unit's libc.so.3 and
# libsocket.so.3 (the same recipe as wcard_v2, which is proven on the unit).
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
root="$here/.."
W0="$here/../cross"
V2="$here/../receiver"
LIBSOCKET_SRC="$root/work/derived/k4525-syslibs/lib/libsocket.so.3"
CC="clang --target=armv7-unknown-none-eabi -mfloat-abi=soft -march=armv7-a -marm -O2 -fno-builtin -mno-unaligned-access -std=gnu11 -Wall -Wextra -Werror"
LD=arm-none-eabi-ld
LIBC="$W0/out-cross/libc-realstub.so"
[ -f "$LIBC" ] || { echo "missing $LIBC (build cross first)"; exit 1; }
[ -f "$LIBSOCKET_SRC" ] || { echo "missing $LIBSOCKET_SRC"; exit 1; }

out="$here/out-cross"; rm -rf "$out"; mkdir -p "$out" "$here/bin"
python3 "$root/tools/gen_link_stub.py" "$LIBSOCKET_SRC" "$out/libsocket_realstub.c"
$CC -fPIC -w -c "$out/libsocket_realstub.c" -o "$out/libsocket_realstub.o"
$LD -shared -soname libsocket.so.3 -o "$out/libsocket-realstub.so" "$out/libsocket_realstub.o"

$CC -c "$V2/src/crt0.S" -o "$out/crt0.o"
$CC -c "$V2/src/aeabi.c" -o "$out/aeabi.o"
$CC -c "$V2/src/plat.c" -o "$out/plat.o"
for f in iap2_link iap2_csm iap2_acc; do
  $CC -DIAP2_FREESTANDING -I"$here/src" -c "$here/src/$f.c" -o "$out/$f.o"
done
$CC -DIAP2_FREESTANDING -I"$here/src" -I"$V2/src" -c "$here/src/iap2btd.c" -o "$out/iap2btd.o"

$LD --dynamic-linker /usr/lib/ldqnx.so.2 -e _start -o "$here/bin/iap2btd" \
    "$out/crt0.o" "$out/iap2btd.o" "$out/iap2_link.o" "$out/iap2_csm.o" "$out/iap2_acc.o" \
    "$out/plat.o" "$out/aeabi.o" "$LIBC" "$out/libsocket-realstub.so"

echo "== built bin/iap2btd"
arm-none-eabi-readelf -h "$here/bin/iap2btd" | grep -E "Machine|Type"
arm-none-eabi-readelf -d "$here/bin/iap2btd" | grep NEEDED
echo "== imports (all must exist in the unit's libc.so.3/libsocket.so.3):"
arm-none-eabi-readelf --dyn-syms "$here/bin/iap2btd" | awk '$7=="UND" && $8!=""{print "   UND:", $8}' | sort -u
echo "== alignment audit (ldrd/strd must be 0):"
c=$(arm-none-eabi-objdump -d "$here/bin/iap2btd" | grep -cE "\bldrd|\bstrd" || true); echo "   ldrd/strd: $c"
shasum -a 256 "$here/bin/iap2btd"
