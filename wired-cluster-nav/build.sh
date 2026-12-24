#!/bin/sh
# libwirednav.so, route C (clang armv7 soft-float + arm-none-eabi-ld, no QNX SDK), then the tests.
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd); cd "$here"
root="$here/.."
E="$here/../iap2-engine/src"; V2="$here/../receiver/src"
LIBC="$here/../cross/out-cross/libc-realstub.so"
DLL="$root/unit-files/armle/lib/dll"
CC="clang --target=armv7-unknown-none-eabi -mfloat-abi=soft -march=armv7-a -marm -O2 -fno-builtin -fno-optimize-sibling-calls -mno-unaligned-access -std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -Wno-macro-redefined -Wno-builtin-requires-header -fPIC -fvisibility=hidden -ffunction-sections -fdata-sections -DIAP2_FREESTANDING"
LD=arm-none-eabi-ld
rm -rf "$here/out"; mkdir -p out bin
sha() { python3 -c 'import sys,hashlib
d=open(sys.argv[1],"rb").read(); o=int(sys.argv[2],0); print(",".join("0x%02x"%b for b in hashlib.sha256(d[o:o+int(sys.argv[3],0)]).digest()))' "$@"; }
{ echo "#define WN_DRV_SHA $(sha "$DLL/ipod-drvr-iap2.so" 0x4d54 0x1d210)"
  echo "#define WN_TSP_SHA $(sha "$DLL/ipod-transport-usbdevice.so" 0x116c 0x1838)"; } > out/stock_sha.h
$CC -include out/stock_sha.h -I"$E" -I"$V2" -c src/wirednav.c -o out/wirednav.o
$CC -I"$E" -c "$E/iap2_csm.c" -o out/csm.o
$CC -I"$E" -c "$E/iap2_link.c" -o out/link.o
$CC -c "$V2/aeabi.c" -o out/aeabi.o
$LD -shared --gc-sections -soname libwirednav.so -o bin/libwirednav.so out/wirednav.o out/csm.o out/link.o out/aeabi.o
$LD -shared -z defs -soname libwirednav.so -o out/strict.so out/wirednav.o out/csm.o out/link.o out/aeabi.o "$LIBC"
echo "imports: $(arm-none-eabi-readelf -W --dyn-syms bin/libwirednav.so | awk '$7=="UND"&&$8!=""{print $8}' | sort -u | tr '\n' ' ')"
c=$(arm-none-eabi-objdump -d bin/libwirednav.so | grep -cE '\b(ldrd|strd)' || true); [ "$c" = 0 ] || { echo "ABORT: $c ldrd/strd"; exit 1; }
cc -std=gnu11 -DWCAR_HOST -Wall -Wextra -Werror -Wno-unused-function -O1 -g -fsanitize=address,undefined -include out/stock_sha.h -I"$E" -I"$V2" \
  test/test_wirednav.c "$E/iap2_csm.c" "$E/iap2_link.c" -o out/test_wirednav
out/test_wirednav
if [ -n "${WN_PY:-}" ]; then "$WN_PY" test/emu_driver.py bin/libwirednav.so "$DLL"
else echo "emulated driver test skipped (WN_PY = a python with unicorn + pyelftools)"; fi
shasum -a 256 bin/libwirednav.so
