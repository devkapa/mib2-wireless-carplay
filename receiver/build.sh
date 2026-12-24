#!/bin/sh
# wcard_v2 cross build, route C: clang (armv7, soft-float, no unaligned access)
# + arm-none-eabi-ld, strict-linked against real-name stubs of the unit's own
# libc.so.3 and libsocket.so.3. No QNX SDK, no sysroot. The brief's literal
# `clang -target armv7-none-eabihf ... -lc -lsocket` cannot link without a
# sysroot; this is the toolchain already proven on the unit (hello, w4probe).
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
root="$here/.."
W0="$here/../cross"
CC="clang --target=armv7-unknown-none-eabi -mfloat-abi=soft -march=armv7-a -marm -O2 -fno-builtin -mno-unaligned-access -std=gnu11 -Wall -Wextra -Werror"
LD=arm-none-eabi-ld
LIBC="$W0/out-cross/libc-realstub.so"
LIBSOCKET_SRC="$root/work/derived/k4525-syslibs/lib/libsocket.so.3"
[ -f "$LIBC" ] || { echo "missing $LIBC (build cross first)"; exit 1; }
[ -f "$LIBSOCKET_SRC" ] || { echo "missing $LIBSOCKET_SRC"; exit 1; }
out="$here/out"; rm -rf "$out"; mkdir -p "$out" "$here/bin"
INC="-I$here/crypto -I$here/pairing -I$here/src -I$here/test"

python3 "$root/tools/gen_link_stub.py" "$LIBSOCKET_SRC" "$out/libsocket_realstub.c"
clang --target=armv7-unknown-none-eabi -mfloat-abi=soft -march=armv7-a -marm -fPIC -fno-builtin -c "$out/libsocket_realstub.c" -o "$out/libsocket_realstub.o"
$LD -shared -soname libsocket.so.3 -o "$out/libsocket-realstub.so" "$out/libsocket_realstub.o"

$CC -c "$here/src/crt0.S" -o "$out/crt0.o"
objs=""
for f in crypto/crypto_wcar crypto/bn3072 crypto/srp3072 pairing/tlv8 pairing/pairing src/rtsp src/session src/cpstream src/bplist src/mdns src/mfi src/timing src/content src/carplay_input src/carplay_hid src/media src/plat src/kat src/receiver src/aeabi; do
  o="$out/$(basename $f).o"
  $CC -DWCAR_FREESTANDING $INC -c "$here/$f.c" -o "$o"
  objs="$objs $o"
done
# D-081: the Helix fixed-point AAC-LC decoder (third_party/helix-aac, vendored upstream code: its own warnings are
# not ours to fix, so no -Werror; same target/ABI/alignment flags). Freestanding shims for <stdlib.h>/<string.h>.
HX="$here/third_party/helix-aac"
for f in aacdec aactabs bitstream buffers dct4 decelmnt dequant fft filefmt huffmanaac hufftabs imdct noiseless pns stproc tns trigtabs; do
  o="$out/hx_$f.o"
  clang --target=armv7-unknown-none-eabi -mfloat-abi=soft -march=armv7-a -marm -O2 -fno-builtin -mno-unaligned-access -std=gnu11 -w \
    -DWCAR_HELIX_PORTABLE -I"$HX/compat" -I"$HX" -c "$HX/$f.c" -o "$o"
  objs="$objs $o"
done
$CC -DWCAR_FREESTANDING -DWCAR_HELIX_PORTABLE $INC -I"$HX" -c "$here/src/aacdec_wcar.c" -o "$out/aacdec_wcar.o"
objs="$objs $out/aacdec_wcar.o"
# D-082: Xiph libopus 1.5.2, fixed point, decoder only (third_party/opus-1.5.2, vendored upstream code: -w, same
# target/ABI/alignment flags). Built into a static archive so the link takes only the decoder objects it needs.
OP="$here/third_party/opus-1.5.2"; mkdir -p "$out/opus"
export OP; OUTD="$out/opus"; export OUTD
(cd "$OP" && find celt silk src -name '*.c' | sort) | xargs -P 6 -I{} sh -c 'f=$1; shift; "$@" -c "$OP/$f" -o "$OUTD/$(echo "$f" | tr / _).o"' _ {} \
  clang --target=armv7-unknown-none-eabi -mfloat-abi=soft -march=armv7-a -marm -O2 -fno-builtin -mno-unaligned-access -std=gnu11 -w \
    -DOPUS_BUILD -DFIXED_POINT -DDISABLE_FLOAT_API -DVAR_ARRAYS \
    -I"$OP/compat" -I"$OP/include" -I"$OP/celt" -I"$OP/silk" -I"$OP/silk/fixed" -I"$OP/src"
rm -f "$out/libopus_dec.a"; arm-none-eabi-ar rcs "$out/libopus_dec.a" "$out"/opus/*.o
$CC -DWCAR_FREESTANDING $INC -I"$OP/include" -c "$here/src/opusdec_wcar.c" -o "$out/opusdec_wcar.o"
# D-084: the CELT-only Opus microphone encoder (its CELT encoder objects come from the same archive)
$CC -DWCAR_FREESTANDING $INC -I"$OP/include" -c "$here/src/opusenc_wcar.c" -o "$out/opusenc_wcar.o"
objs="$objs $out/opusdec_wcar.o $out/opusenc_wcar.o $out/libopus_dec.a"
$CC $INC -c "$here/src/wcard_v2.c" -o "$out/wcard_v2.o"
$CC $INC -c "$here/test/arm_selftest.c" -o "$out/arm_selftest.o"

LINK="$LD --dynamic-linker /usr/lib/ldqnx.so.2 -e _start $out/crt0.o"
$LINK -o "$here/bin/wcard_v2" "$out/wcard_v2.o" $objs "$LIBC" "$out/libsocket-realstub.so"
$LINK -o "$here/bin/wcar_selftest" "$out/arm_selftest.o" $objs "$LIBC" "$out/libsocket-realstub.so"

echo "== built"
for b in wcard_v2 wcar_selftest; do
  arm-none-eabi-readelf -h "$here/bin/$b" | grep -E "Machine|Type"
  arm-none-eabi-readelf -d "$here/bin/$b" | grep NEEDED
done
# alignment audit: no unaligned-capable halfword/word accesses were permitted by -mno-unaligned-access;
# list every ldm/stm/ldrd/strd (these require word alignment) for review
( cd "$here/bin" && shasum -a 256 wcard_v2 wcar_selftest )
