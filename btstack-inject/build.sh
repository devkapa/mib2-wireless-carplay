#!/bin/sh
# libbtiap.so cross build, route C (clang armv7 soft-float + arm-none-eabi-ld, no QNX SDK).
# Produces a preloadable ARMv7 shared object whose undefined symbols resolve against the
# btstack process's global scope at load time: `bt` from the executable's own dynsym
# (group A) and the libc/libsocket functions btstack already imports.
#
# Strict check: a second link against real-name stubs of the unit's libc.so.3,
# libsocket.so.3 AND the stock btstack's own exports proves every import resolves.
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
root="$here/.."
W0="$here/../cross"
BTSTACK="$root/work/scratch/k4525-btstack/eso/bin/apps/btstack"
LIBSOCKET_SRC="$root/work/derived/k4525-syslibs/lib/libsocket.so.3"
CC="clang --target=armv7-unknown-none-eabi -mfloat-abi=soft -march=armv7-a -marm -O2 -fno-builtin -mno-unaligned-access -std=gnu11 -Wall -Wextra -Werror -fPIC -fvisibility=hidden"
LD=arm-none-eabi-ld
LIBC="$W0/out-cross/libc-realstub.so"
[ -f "$LIBC" ] || { echo "missing $LIBC (build cross first)"; exit 1; }
[ -f "$LIBSOCKET_SRC" ] || { echo "missing $LIBSOCKET_SRC"; exit 1; }
[ -f "$BTSTACK" ] || { echo "missing $BTSTACK"; exit 1; }

out="$here/out"; rm -rf "$out"; mkdir -p "$out" "$here/bin"

# host known-answer test of the hash-gate SHA-256 (src/sha256_min.h, the exact routine the module
# runs on the car). Must pass before we ship a module whose only job is to gate on that hash.
cc -std=c11 -Wall -Wextra -Werror -O2 "$here/test/sha_kat.c" -o "$out/sha_kat"
"$out/sha_kat" || { echo "ABORT: hash-gate SHA-256 KAT failed"; exit 1; }

# host unit test of the TX staging / slot-ownership / RX-drop logic (includes src/btiap.c
# with mock entry points; -Wno-cast-function-type-mismatch is host-test-only: the mock
# functions are registered through the module's fn_* pointer casts).
cc -std=c11 -Wall -Wextra -Werror -Wno-cast-function-type-mismatch -O1 -I"$here/src" \
    "$here/test/staging_test.c" -o "$out/staging_test" || { echo "ABORT: staging test build failed"; exit 1; }
"$out/staging_test" || { echo "ABORT: staging test failed"; exit 1; }

# stubs of the unit's libsocket + btstack's own exports (for the strict check link)
python3 "$root/tools/gen_link_stub.py" "$LIBSOCKET_SRC" "$out/libsocket_realstub.c"
$CC -w -c "$out/libsocket_realstub.c" -o "$out/libsocket_realstub.o"
$LD -shared -soname libsocket.so.3 -o "$out/libsocket-realstub.so" "$out/libsocket_realstub.o"
python3 "$root/tools/gen_link_stub.py" "$BTSTACK" "$out/btstack_realstub.c"
$CC -w -c "$out/btstack_realstub.c" -o "$out/btstack_realstub.o"
$LD -shared -soname btstack.so -o "$out/btstack-realstub.so" "$out/btstack_realstub.o"

# the module (constructor exported despite -fvisibility=hidden; everything else local)
$CC -DBTIAP_FREESTANDING -I"$here/src" -c "$here/src/btiap.c" -o "$out/btiap.o"
$CC -DBTIAP_FREESTANDING -I"$here/src" -c "$here/src/aeabi.c" -o "$out/aeabi.o"

# the deliverable: undefined symbols intentionally left for the btstack global scope
$LD -shared -soname libbtiap.so -o "$here/bin/libbtiap.so" "$out/btiap.o" "$out/aeabi.o"

# strict check: every import must exist in the unit's real libraries or btstack's exports
$LD -shared -soname libbtiap.so -o "$out/libbtiap-strict.so" \
    "$out/btiap.o" "$out/aeabi.o" "$LIBC" "$out/libsocket-realstub.so" "$out/btstack-realstub.so"

echo "== built libbtiap.so"
arm-none-eabi-readelf -d "$here/bin/libbtiap.so" | grep -E "SONAME|NEEDED|INIT" || true
arm-none-eabi-readelf --dyn-syms "$here/bin/libbtiap.so" | awk '$7=="UND" && $8!=""{print "   UND:", $8}' | sort -u
echo "== strict link (against unit libc/libsocket/btstack-export stubs): OK"
# regression guard (trial-12 SIGBUS): any fd_set buffer passed to select() must be >=4-byte aligned
if grep -nE "unsigned char fds_r\[32\];" "$here/src/btiap.c" >/dev/null 2>&1; then
  echo "ABORT: fds_r select buffer is declared without alignment (SIGBUS/BUS_ADRALN on QNX ARM)"; exit 1
fi
shasum -a 256 "$here/bin/libbtiap.so"
