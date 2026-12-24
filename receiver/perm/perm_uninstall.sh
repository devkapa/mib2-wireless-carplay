#!/bin/sh
# perm_uninstall.sh -- removes the permanent install (D-099). $1 = the wcar directory on the SD card.
# Takes the line out of lsd.sh FIRST, then stops the stack, then deletes only what perm_install.sh created.
# With $2 = all the HMI jar goes back to stage G as well (stageh_rollback.sh).
export PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/sbin:/mnt/app/armle/usr/bin:/mnt/app/armle/usr/sbin:$PATH
W="${1:?the wcar directory on the card}"
APP="${WCAR_APP:-/mnt/app}"; [ -d "$APP/eso/hmi/lsd" ] || APP=/net/mmx/mnt/app
LSD="$APP/eso/hmi/lsd/lsd.sh"; JARS="$APP/eso/hmi/lsd/jars"; RUN="${WCAR_RUNDIR:-/ramdisk/wcar}"
size() { set -- $(wc -c < "$1" 2>/dev/null); echo "${1:-0}"; }
echo "== removing the permanent wireless CarPlay install"
mount -uw "$APP" || { echo "REFUSED: the unit's storage cannot be made writable. Nothing was changed."; exit 1; }
if grep -q '# wcar-gate$' "$LSD"; then
  L=$(grep '# wcar-gate$' "$LSD"); O=$(size "$LSD")
  cp -p "$LSD" "$LSD.wcar.new"; grep -v '# wcar-gate$' "$LSD" > "$LSD.wcar.new"
  if [ "$(size "$LSD.wcar.new")" = $((O-${#L}-1)) ] && /bin/sh -n "$LSD.wcar.new"; then mv "$LSD.wcar.new" "$LSD"; echo "lsd.sh: start line removed"
  else mount -ur "$APP"; echo "FAILED: could not write lsd.sh. Nothing was changed."; exit 1; fi
fi
sync
mkdir -p "$APP/wcar"; : > "$APP/wcar/off"         # a running supervisor stops the stack and exits
if [ -s "$RUN/boot.pid" ]; then
  read p < "$RUN/boot.pid"; w=0
  while kill -0 "$p" 2>/dev/null && [ "$w" -lt "${WCAR_STOPWAIT:-90}" ]; do sleep 3; w=$((w+3)); done
fi
for f in wcar_v2.id wcar_phones.txt; do [ -f "$APP/wcar/state/$f" ] && [ -d "$W/w2" ] && [ ! -f "$W/w2/$f" ] && cp "$APP/wcar/state/$f" "$W/w2/$f"; done
rm -rf "${APP:?}/wcar" "${APP:?}/wcar.new" "${APP:?}/wcar.old"
rm -f "${JARS:?}/wcarhmi.on" "${JARS:?}/wcarhmi.canvas" "${JARS:?}/wcarhmi.cptile" "${JARS:?}/wcarhmi.fps60" "${JARS:?}/wcarhmi.btfull"
rm -f "${LSD:?}.wcar.backup" "${LSD:?}.wcar.new"
C="${WCAR_COUNT:-/mnt/ota/wcar_starts}"; echo 0 > "$C"
rm -f "${C%/*}/wcar_nonotice"   # the safety message at start is back, as delivered
sync; mount -ur "$APP"
[ "${2:-}" = all ] && sh "$W/stageh_rollback.sh"
echo "== removed (the cluster song text stays on). Restart the unit (hold the power button ~10 s)."
