#!/bin/sh
# Stage-H installer: swaps the installed stage-G ClusterText.jar for stage G + the wireless-CarPlay status popup
# (hmi). lsd.sh is NOT touched (same jar name, same bootclasspath line).
# Guarded like stageg.sh (no cksum/cmp on this unit -> exact byte sizes; the Mac verified the card copy's SHA-256;
# no grep on the binary jar either: QNX grep behaviour on binary files is unproven):
#   - refuses unless lsd.sh already loads ClusterText.jar (stage G installed)
#   - refuses unless the installed jar is exactly the stage-G build (23593 bytes), the previous stage-H build
#     (57734 bytes, upgraded in place: 2026-10-14 stage H2 = + CarPlay canvas size + geometry for wcard_v2),
#     or already this build
#   - keeps the stage-G jar as ClusterText.jar.stageG (rollback: stageh_rollback.sh); an upgrade from the
#     previous stage H requires that backup to exist already and never overwrites it
#   - copies to ClusterText.jar.new, verifies its size, then renames over the live jar (never half-written)
# Behaviour after the next HMI start: LOGGING ONLY until a wcarhmi.on marker is on the SD root.
export PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/sbin:/mnt/app/armle/usr/bin:/mnt/app/armle/usr/sbin:$PATH
export LD_LIBRARY_PATH=/net/mmx/mnt/app/root/lib-target:/net/mmx/eso/lib:/net/mmx/mnt/app/usr/lib:/net/mmx/mnt/app/armle/lib:/net/mmx/mnt/app/armle/lib/dll:/net/mmx/mnt/app/armle/usr/lib
APP=/mnt/app
[ -d $APP/eso/hmi/lsd ] || APP=/net/mmx/mnt/app
LSD=$APP/eso/hmi/lsd/lsd.sh
DIR=$APP/eso/hmi/lsd/jars
JAR=$DIR/ClusterText.jar
BAK=$DIR/ClusterText.jar.stageG
NEW=$DIR/ClusterText.jar.new
SRC="$1"
STAGEG_SIZE=23593
STAGEH_SIZE=235569
# every earlier stage-H build size we know how to upgrade in place from (H1 popup-only, H2 +canvas geometry)
STAGEH_PREV_SIZES="57734 60984 63670 64117 67957 70604 70667 75017 86374 101250 107597 112314 118539 130428 131155 131445 143614 146556 147337 147700 151031 151131 157490 160065 160741 163590 212382 221720 223477 226080 227293 232254 233713"
size() { s=$(wc -c < "$1" 2>/dev/null); set -- $s; echo "$1"; }
is_prev_h() { for z in $STAGEH_PREV_SIZES; do [ "$1" = "$z" ] && return 0; done; return 1; }
echo "== stage-H install (ClusterText.jar: stage G + wireless status popup)"
echo "app path: $APP"
if ! grep -q ClusterText.jar $LSD 2>/dev/null; then
  echo "REFUSED: lsd.sh does not load ClusterText.jar - stage G is not installed. Nothing changed."; exit 1
fi
if [ ! -f "$SRC" ]; then echo "REFUSED: $SRC missing on the SD card. Nothing changed."; exit 1; fi
SRCSZ=$(size "$SRC")
if [ "$SRCSZ" != "$STAGEH_SIZE" ]; then
  echo "REFUSED: SD jar is $SRCSZ bytes (expected $STAGEH_SIZE) or not the stage-H build - re-prepare the card. Nothing changed."; exit 1
fi
CURSZ=$(size $JAR)
if [ "$CURSZ" = "$STAGEH_SIZE" ]; then
  echo "already installed: the live jar is the stage-H build. Nothing to do."; exit 0
fi
if is_prev_h "$CURSZ"; then
  # upgrade from an earlier stage H: the stage-G backup from that first install must be intact (never re-taken)
  if [ "$(size $BAK)" != "$STAGEG_SIZE" ]; then
    echo "REFUSED: upgrading from an earlier stage H needs the stage-G backup $BAK ($STAGEG_SIZE bytes); found $(size $BAK). Nothing changed."; exit 1
  fi
  echo "upgrading the earlier stage-H jar ($CURSZ bytes) to this build ($STAGEH_SIZE bytes)"
elif [ "$CURSZ" != "$STAGEG_SIZE" ]; then
  echo "REFUSED: live jar is $CURSZ bytes, not the known stage-G ($STAGEG_SIZE) or an earlier stage-H build ($STAGEH_PREV_SIZES). Nothing changed."; exit 1
fi
mount -uw $APP
if [ ! -f $BAK ]; then
  cp $JAR $BAK
fi
if [ "$(size $BAK)" != "$STAGEG_SIZE" ]; then
  echo "ABORT: stage-G backup copy is $(size $BAK) bytes - removing it. Live jar untouched."
  rm -f $BAK; mount -ur $APP; exit 1
fi
rm -f $NEW
cp "$SRC" $NEW
if [ "$(size $NEW)" != "$STAGEH_SIZE" ]; then
  echo "ABORT: copied jar is $(size $NEW) bytes - removed. Live jar (stage G) untouched."
  rm -f $NEW; mount -ur $APP; exit 1
fi
mv $NEW $JAR
if [ "$(size $JAR)" != "$STAGEH_SIZE" ]; then
  echo "ABORT: live jar is $(size $JAR) bytes after the swap - restoring stage G"
  cp $BAK $NEW && mv $NEW $JAR
  echo "live jar now $(size $JAR) bytes (stage G = $STAGEG_SIZE)"
  mount -ur $APP; exit 1
fi
sync
mount -ur $APP
echo "== installed OK (stage G kept as ClusterText.jar.stageG)."
echo "   Reboot the head unit: ignition off, wait 1 min, ignition on."
echo "   Default = LOGGING ONLY (/dev/shmem/wcarhmi.log, copied to wcar/wcarhmi.log by every custom-script run)."
echo "   Popup on:  wcarhmi.on  in the SD root.  Parked popup test without the daemon: also wcarhmi.sim."
echo "   Kill switch: wcarhmi.off in the SD root, or remove the SD card (off within 5 s)."
echo "   Back to stage G: wcar/on/stageh_rollback, run the custom script, reboot."
