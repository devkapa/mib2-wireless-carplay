#!/bin/sh
# Stage-H rollback: puts the kept stage-G jar (ClusterText.jar.stageG) back as ClusterText.jar. lsd.sh untouched.
# Full removal of the cluster-text feature stays wcar/uninstall.sh (restores lsd.sh, removes the jar).
export PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/sbin:/mnt/app/armle/usr/bin:/mnt/app/armle/usr/sbin:$PATH
APP=/mnt/app
[ -d $APP/eso/hmi/lsd ] || APP=/net/mmx/mnt/app
DIR=$APP/eso/hmi/lsd/jars
JAR=$DIR/ClusterText.jar
BAK=$DIR/ClusterText.jar.stageG
NEW=$DIR/ClusterText.jar.new
STAGEG_SIZE=23593
size() { s=$(wc -c < "$1" 2>/dev/null); set -- $s; echo "$1"; }
echo "== stage-H rollback (back to stage G)"
if [ ! -f $BAK ]; then echo "REFUSED: no ClusterText.jar.stageG backup on the unit. Nothing changed."; exit 1; fi
if [ "$(size $BAK)" != "$STAGEG_SIZE" ]; then echo "REFUSED: backup is $(size $BAK) bytes, not $STAGEG_SIZE. Nothing changed."; exit 1; fi
if [ "$(size $JAR)" = "$STAGEG_SIZE" ]; then echo "live jar is already the stage-G size. Nothing to do."; exit 0; fi
mount -uw $APP
rm -f $NEW
cp $BAK $NEW
if [ "$(size $NEW)" != "$STAGEG_SIZE" ]; then
  echo "ABORT: copy is $(size $NEW) bytes - removed. Live jar untouched."; rm -f $NEW; mount -ur $APP; exit 1
fi
mv $NEW $JAR
rm -f ${WCAR_OTA:-/mnt/ota}/wcar_nonotice   # the choice "Safety message at start" (stage H)
sync
mount -ur $APP
echo "== live jar is now $(size $JAR) bytes (stage G = $STAGEG_SIZE). Reboot the head unit to complete."
