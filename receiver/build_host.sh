#!/bin/sh
# Host (macOS/Linux) build + run of every offline test. No network, no car.
# Linux without the clang sanitizer runtime: CC="gcc -Wno-unused-result" sh build_host.sh
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
cd "$here"
out="$here/out-host"; rm -rf "$out"; mkdir -p "$out"
CC="${CC:-clang} -std=gnu11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined -g"
INC="-Icrypto -Ipairing -Isrc -Itest"
LIB="crypto/crypto_wcar.c crypto/bn3072.c crypto/srp3072.c pairing/tlv8.c pairing/pairing.c"
python3 test/gen_vectors.py > "$out/vectors_check.h"
cmp -s "$out/vectors_check.h" test/vectors_gen.h || { echo "test/vectors_gen.h is stale; regenerate with gen_vectors.py"; exit 1; }
python3 test/gen_cpstream_vectors.py > "$out/cpstream_vectors_check.h"
cmp -s "$out/cpstream_vectors_check.h" test/cpstream_vectors.h || { echo "test/cpstream_vectors.h is stale; regenerate with gen_cpstream_vectors.py"; exit 1; }
SESS="src/rtsp.c src/session.c src/cpstream.c src/bplist.c src/timing.c src/plat.c"
# D-081: the vendored Helix AAC-LC decoder, built once (AddressSanitizer on; not UBSan/-Werror: upstream fixed-point code
# shifts negative values by design) and linked into the decoder test and the host daemon
HXD="third_party/helix-aac"; mkdir -p "$out/helix"; HELIX="src/aacdec_wcar.c"
for f in aacdec aactabs bitstream buffers dct4 decelmnt dequant fft filefmt huffmanaac hufftabs imdct noiseless pns stproc tns trigtabs; do
  ${CC%% *} -std=gnu11 -O2 -w -fsanitize=address -g -DWCAR_HELIX_PORTABLE -I"$HXD" -c "$HXD/$f.c" -o "$out/helix/$f.o"
  HELIX="$HELIX $out/helix/$f.o"
done
# D-082: the vendored libopus 1.5.2 (fixed point, decoder sources), built once the same way
OPD="third_party/opus-1.5.2"; mkdir -p "$out/opus"; export OPD; OUTD="$out/opus"; export OUTD
njobs=6
(cd "$OPD" && find celt silk src -name '*.c' | sort) | xargs -P "$njobs" -I{} sh -c 'f=$1; shift; "$@" -c "$OPD/$f" -o "$OUTD/$(echo "$f" | tr / _).o"' _ {} \
  ${CC%% *} -std=gnu11 -O2 -w -fsanitize=address -g -DOPUS_BUILD -DFIXED_POINT -DDISABLE_FLOAT_API -DVAR_ARRAYS \
    -I"$OPD/include" -I"$OPD/celt" -I"$OPD/silk" -I"$OPD/silk/fixed" -I"$OPD/src"
# D-084: + the CELT-only Opus microphone encoder (the CELT encoder objects are already in the archive)
HELIX="$HELIX src/opusdec_wcar.c src/opusenc_wcar.c $(ls "$out"/opus/*.o | tr '\n' ' ')"
INC="$INC -I$HXD -DWCAR_HELIX_PORTABLE -I$OPD/include"
MEDIA="src/media.c src/content.c"
# every test program is independent: built and run six at a time, each into its own log, shown in the fixed order
one_test() {
  t=$1
  [ -f "test/$t.c" ] || return 0
  extra=""
  case "$t" in mock_handshake|test_session) extra="$SESS";; test_bplist) extra="src/bplist.c src/session.c src/cpstream.c src/timing.c src/plat.c";; test_timing) extra="src/timing.c src/plat.c";; test_content|test_cpstream) extra="src/content.c src/cpstream.c src/timing.c src/plat.c";; test_carplay_input) extra="src/carplay_input.c src/plat.c";; test_carplay_hid) extra="src/bplist.c src/plat.c";; test_media) extra="src/media.c src/plat.c";; test_aac|test_opus|test_opusenc) extra="src/cpstream.c src/timing.c src/plat.c $HELIX -lm";; esac
  $CC -DWCAR_HOST $INC -o "$out/$t" "test/$t.c" $extra $LIB
  echo "--- $t"; "$out/$t"
}
mkdir -p "$out/logs"; n=0; pids=""
TESTS="selftest_ed25519 test_chacha20poly1305 selftest_srp test_pairing_golden mock_handshake test_bplist test_session test_timing test_content test_cpstream test_carplay_input test_carplay_hid test_aac test_opus test_opusenc test_media"
for t in $TESTS; do
  ( one_test "$t" ) > "$out/logs/$t.log" 2>&1 & pids="$pids $!"; n=$((n+1))
  [ $((n % 6)) = 0 ] && { for p in $pids; do wait "$p" || bad=1; done; pids=""; }
done
for p in $pids; do wait "$p" || bad=1; done
for t in $TESTS; do cat "$out/logs/$t.log"; done
[ "${bad:-0}" = 0 ] || { echo "a host test FAILED (see above)"; exit 1; }
# D-084: the phone decodes our microphone with Apple's Opus decoder, not libopus: on macOS, afconvert decodes the packets
if command -v afconvert >/dev/null 2>&1; then
  mkdir -p "$out/opusenc_dump"; WCAR_OPUSENC_DUMP="$out/opusenc_dump" "$out/test_opusenc" >/dev/null
  echo "--- check_opusenc_apple (macOS afconvert)"; python3 -I test/check_opusenc_apple.py "$out/opusenc_dump"
fi
# the combined on-unit selftest, host build (same translation unit as the ARM gate), gate mode
$CC -DWCAR_HOST $INC -o "$out/wcar_selftest_host" test/arm_selftest.c $SESS src/media.c $HELIX $LIB & p1=$!
$CC -DWCAR_HOST $INC -o "$out/wcard_v2_host" src/wcard_v2.c $SESS src/mdns.c src/mfi.c src/kat.c src/receiver.c src/carplay_input.c src/carplay_hid.c $MEDIA $HELIX $LIB & p2=$!
wait $p1; wait $p2
echo "--- wcar_selftest (host, gate mode)"; "$out/wcar_selftest_host" > "$out/selftest_host.out" 2>&1 || true
grep -E "^(ARM_SELFTEST|TIMING|Ed25519|ChaCha|AAC|Opus|AudioStream)" "$out/selftest_host.out"
grep -q "^ARM_SELFTEST ALL PASS" "$out/selftest_host.out" || { echo "wcar_selftest (host) did not pass"; exit 1; }
# the real daemon, host build, plus the known-answer check and a live loopback run
echo "--- wcard_v2 -t (known-answer self-check, host)"; "$out/wcard_v2_host" -t -l /dev/stdout
echo "--- live loopback: python controller <-> wcard_v2 over TCP"; sh test/run_loopback.sh
echo "ALL HOST TESTS PASSED"
