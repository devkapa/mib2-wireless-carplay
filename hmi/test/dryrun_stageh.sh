#!/bin/sh
# Host dry run of sdcard/stageh.sh + stageh_rollback.sh against a fake /mnt/app tree.
# The scripts under test are copied with exactly two substitutions (APP root -> temp dir, mount -> true);
# everything else runs verbatim. Usage: sh test/dryrun_stageh.sh [shell]
set -u
SH="${1:-/bin/sh}"
here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
WSRC="$root/sdcard"
G="${STAGEG_JAR:-$root/unit-files/ClusterText.stageG.jar}"
H="$here/out/ClusterText.jar"
base=$(mktemp -d "${TMPDIR:-/tmp}/stagehdry.XXXXXX")
fails=0
check() { if eval "$2"; then echo "  ok   $1"; else echo "  FAIL $1"; fails=$((fails + 1)); fi; }
prep() {   # $1 = scenario dir; fake unit with stage G installed
  d="$1"; mkdir -p "$d/app/eso/hmi/lsd/jars" "$d/sd"
  printf 'BOOTCLASSPATH="$BOOTCLASSPATH -Xbootclasspath/p:$BASE_DIR/lsd/jars/ClusterText.jar"\n$J9 x\n' > "$d/app/eso/hmi/lsd/lsd.sh"
  cp "$G" "$d/app/eso/hmi/lsd/jars/ClusterText.jar"
  cp "$H" "$d/sd/ClusterText.jar"
  for s in stageh.sh stageh_rollback.sh; do
    sed -e "s#^APP=/mnt/app\$#APP=$d/app#" -e 's#^mount -u[wr] .*#true#' -e 's#; mount -ur \$APP;#; true;#g' \
        -e 's#^\( *\)mount -ur \$APP#\1true#' "$WSRC/$s" > "$d/$s"
  done
}
size() { wc -c < "$1" | tr -d ' '; }
GS=$(size "$G"); HS=$(size "$H")
echo "== stage-H installer dry run with $SH (stage G $GS B, stage H $HS B)"
grep -q "^STAGEH_SIZE=$HS\$" "$WSRC/stageh.sh" || { echo "  FAIL stageh.sh STAGEH_SIZE does not match the built jar ($HS)"; fails=$((fails + 1)); }
grep -q "^STAGEG_SIZE=$GS\$" "$WSRC/stageh.sh" || { echo "  FAIL stageh.sh STAGEG_SIZE does not match the stage-G jar ($GS)"; fails=$((fails + 1)); }

echo "-- A: install over stage G, re-run, rollback, rollback again"
A="$base/A"; prep "$A"; J="$A/app/eso/hmi/lsd/jars"
$SH "$A/stageh.sh" "$A/sd/ClusterText.jar" > "$A/out1.txt" 2>&1; rc=$?
check "install exits 0"                       "[ $rc = 0 ] && grep -q 'installed OK' '$A/out1.txt'"
check "live jar is the stage-H build"         "cmp -s '$J/ClusterText.jar' '$H'"
check "stage-G jar kept as .stageG"           "cmp -s '$J/ClusterText.jar.stageG' '$G'"
check "no .new left behind"                   "[ ! -f '$J/ClusterText.jar.new' ]"
check "lsd.sh untouched"                      "grep -c . '$A/app/eso/hmi/lsd/lsd.sh' | grep -q '^2\$'"
$SH "$A/stageh.sh" "$A/sd/ClusterText.jar" > "$A/out2.txt" 2>&1; rc=$?
check "second install: already installed"    "[ $rc = 0 ] && grep -q 'already installed' '$A/out2.txt'"
$SH "$A/stageh_rollback.sh" > "$A/out3.txt" 2>&1; rc=$?
check "rollback exits 0, live jar = stage G"  "[ $rc = 0 ] && cmp -s '$J/ClusterText.jar' '$G'"
$SH "$A/stageh_rollback.sh" > "$A/out4.txt" 2>&1; rc=$?
check "second rollback: nothing to do"        "[ $rc = 0 ] && grep -q 'Nothing to do' '$A/out4.txt'"
$SH "$A/stageh.sh" "$A/sd/ClusterText.jar" > "$A/out5.txt" 2>&1; rc=$?
check "re-install after rollback"             "[ $rc = 0 ] && cmp -s '$J/ClusterText.jar' '$H'"

echo "-- B: refusals (nothing changed)"
B="$base/B"; prep "$B"; J="$B/app/eso/hmi/lsd/jars"
printf '$J9 x\n' > "$B/app/eso/hmi/lsd/lsd.sh"
$SH "$B/stageh.sh" "$B/sd/ClusterText.jar" > "$B/o1.txt" 2>&1; rc=$?
check "stage G not installed -> refused"      "[ $rc = 1 ] && grep -q 'stage G is not installed' '$B/o1.txt' && cmp -s '$J/ClusterText.jar' '$G'"
prep "$B"; head -c 20000 "$H" > "$B/sd/ClusterText.jar"
$SH "$B/stageh.sh" "$B/sd/ClusterText.jar" > "$B/o2.txt" 2>&1; rc=$?
check "truncated SD jar -> refused"           "[ $rc = 1 ] && grep -q 're-prepare the card' '$B/o2.txt' && cmp -s '$J/ClusterText.jar' '$G' && [ ! -f '$J/ClusterText.jar.stageG' ]"
prep "$B"; printf 'something else' > "$J/ClusterText.jar"
$SH "$B/stageh.sh" "$B/sd/ClusterText.jar" > "$B/o3.txt" 2>&1; rc=$?
check "unknown live jar -> refused"           "[ $rc = 1 ] && grep -q 'not the known stage-G' '$B/o3.txt' && [ \"\$(cat '$J/ClusterText.jar')\" = 'something else' ]"
prep "$B"; rm -f "$B/sd/ClusterText.jar"
$SH "$B/stageh.sh" "$B/sd/ClusterText.jar" > "$B/o4.txt" 2>&1; rc=$?
check "missing SD jar -> refused"             "[ $rc = 1 ] && grep -q 'missing on the SD card' '$B/o4.txt'"
prep "$B"
$SH "$B/stageh_rollback.sh" > "$B/o5.txt" 2>&1; rc=$?
check "rollback without backup -> refused"    "[ $rc = 1 ] && grep -q 'no ClusterText.jar.stageG backup' '$B/o5.txt'"

echo "-- U: stage H2 upgrade over the previous stage H (57734 B), stage-G backup present / missing"
H1S=$(sed -n 's/^STAGEH_PREV_SIZES="//p' "$WSRC/stageh.sh" | sed 's/ .*//')
U="$base/U"; prep "$U"; J="$U/app/eso/hmi/lsd/jars"
cp "$G" "$J/ClusterText.jar.stageG"; head -c "$H1S" /dev/zero > "$J/ClusterText.jar"   # the live previous stage H (size-identified)
$SH "$U/stageh.sh" "$U/sd/ClusterText.jar" > "$U/u1.txt" 2>&1; rc=$?
check "upgrade H1 -> H2 exits 0"              "[ $rc = 0 ] && grep -q 'upgrading the earlier stage-H jar' '$U/u1.txt' && grep -q 'installed OK' '$U/u1.txt'"
check "live jar is the H2 build"              "cmp -s '$J/ClusterText.jar' '$H'"
check "stage-G backup untouched by the upgrade" "cmp -s '$J/ClusterText.jar.stageG' '$G'"
$SH "$U/stageh_rollback.sh" > "$U/u2.txt" 2>&1; rc=$?
check "rollback from H2 -> stage G"           "[ $rc = 0 ] && cmp -s '$J/ClusterText.jar' '$G'"
U2="$base/U2"; prep "$U2"; J="$U2/app/eso/hmi/lsd/jars"
head -c "$H1S" /dev/zero > "$J/ClusterText.jar"
$SH "$U2/stageh.sh" "$U2/sd/ClusterText.jar" > "$U2/u3.txt" 2>&1; rc=$?
check "H1 without stage-G backup -> refused, nothing changed" "[ $rc = 1 ] && grep -q 'needs the stage-G backup' '$U2/u3.txt' && [ \"\$(wc -c < '$J/ClusterText.jar' | tr -d ' ')\" = '$H1S' ] && [ ! -f '$J/ClusterText.jar.stageG' ]"
echo "-- UL: upgrade from the last earlier stage H (the build on the car)"
HLS=$(sed -n 's/^STAGEH_PREV_SIZES="\(.*\)"$/\1/p' "$WSRC/stageh.sh" | awk '{print $NF}')
UL="$base/UL"; prep "$UL"; J="$UL/app/eso/hmi/lsd/jars"
cp "$G" "$J/ClusterText.jar.stageG"; head -c "$HLS" /dev/zero > "$J/ClusterText.jar"   # the last build (the one on the car)
$SH "$UL/stageh.sh" "$UL/sd/ClusterText.jar" > "$UL/u4.txt" 2>&1; rc=$?
check "upgrade from the last stage H ($HLS B) -> this build" "[ $rc = 0 ] && grep -q 'upgrading the earlier stage-H jar ($HLS bytes)' '$UL/u4.txt' && cmp -s '$J/ClusterText.jar' '$H'"

echo "== $SH: $fails failure(s)"
[ "$fails" = 0 ] && rm -rf "$base"
exit "$fails"
