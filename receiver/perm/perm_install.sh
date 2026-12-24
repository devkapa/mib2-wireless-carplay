#!/bin/sh
# perm_install.sh -- installs the whole project on the unit so that no SD card is needed any more (D-099).
#   $1 = the wcar directory on the SD card. Run from the green menu through custom.sh (wcar/on/perm).
# Order: checks (nothing changed) -> payload to /mnt/app/wcar.new -> size checks -> rename -> jar -> HMI markers ->
# one line in lsd.sh LAST. A power cut before that line leaves the unit starting exactly as before.
export PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/sbin:/mnt/app/armle/usr/bin:/mnt/app/armle/usr/sbin:$PATH
W="${1:?the wcar directory on the card}"; SRC="$W/perm"
APP="${WCAR_APP:-/mnt/app}"; [ -d "$APP/eso/hmi/lsd" ] || APP=/net/mmx/mnt/app
LSD="$APP/eso/hmi/lsd/lsd.sh"; JARS="$APP/eso/hmi/lsd/jars"
size() { set -- $(wc -c < "$1" 2>/dev/null); echo "${1:-0}"; }
refuse() { echo "REFUSED: $* Nothing was changed."; exit 1; }
fail() { echo "FAILED: $*"; sync; mount -ur "$APP"; echo "lsd.sh was not touched: the unit starts as before."; exit 1; }
HOOK='[ "$RUN_MODE" = swdl ] || [ ! -f /mnt/app/wcar/gate.sh ] || /bin/sh /mnt/app/wcar/gate.sh || BOOTCLASSPATH="${BOOTCLASSPATH%% -Xbootclasspath/p:*}"   # wcar-gate'
echo "== permanent install of wireless CarPlay"
[ -f "$SRC/SIZES" ] && [ -d "$SRC/w2" ] || refuse "the card has no permanent payload."
J9LINE='^\$J9 \$VMOPTIONS \$BOOTCLASSPATH -jxe \$HMI_JXE &'
[ "$(grep -c "$J9LINE" "$LSD")" = 1 ] || refuse "lsd.sh is not the known one."
grep -q ClusterText.jar "$LSD" || refuse "stage G (the cluster text jar) is not installed yet."
while read f n; do [ "$(size "$SRC/w2/$f")" = "$n" ] || refuse "$f on the card is damaged."; done < "$SRC/SIZES"
echo "checking the crypto on this unit (about a minute) ..."
"$SRC/wcar_selftest" > "$SRC/selftest.out" 2>&1
grep -q 'ARM_SELFTEST ALL PASS' "$SRC/selftest.out" || refuse "the self-test did not pass (wcar/perm/selftest.out)."

mount -uw "$APP" || refuse "the unit's storage cannot be made writable."
rm -rf "${APP:?}/wcar.new"
mkdir -p "$APP/wcar.new/w2/PhoneCustomer" "$APP/wcar.new/state" || fail "cannot create $APP/wcar.new"
while read f n; do
  cp "$SRC/w2/$f" "$APP/wcar.new/w2/$f"; [ "$(size "$APP/wcar.new/w2/$f")" = "$n" ] || fail "copying $f (storage full?)"
done < "$SRC/SIZES"
chmod 755 "$APP"/wcar.new/w2/wcard_v2 "$APP"/wcar.new/w2/iap2btd "$APP"/wcar.new/w2/pmlink "$APP"/wcar.new/w2/*.sh "$APP"/wcar.new/w2/PhoneCustomer/*
for f in SIZES perm.env boot.sh gate.sh; do cp "$SRC/$f" "$APP/wcar.new/$f"; [ "$(size "$APP/wcar.new/$f")" = "$(size "$SRC/$f")" ] || fail "copying $f"; done
# the pairing: the one already on the unit, else the one from the card trials
for f in wcar_v2.id wcar_phones.txt; do
  if [ -f "$APP/wcar/state/$f" ]; then cp "$APP/wcar/state/$f" "$APP/wcar.new/state/$f"
  elif [ -f "$W/w2/$f" ]; then cp "$W/w2/$f" "$APP/wcar.new/state/$f"; fi
done
sh "$W/stageh.sh" "$W/stageh/ClusterText.jar" || fail "the HMI jar was refused (see above)"
mount -uw "$APP"                                  # stageh.sh leaves the storage read-only
rm -rf "${APP:?}/wcar.old"
[ -d "$APP/wcar" ] && mv "$APP/wcar" "$APP/wcar.old"
mv "$APP/wcar.new" "$APP/wcar" || { [ -d "$APP/wcar.old" ] && mv "$APP/wcar.old" "$APP/wcar"; fail "activating the payload"; }
rm -rf "${APP:?}/wcar.old"; sync
for m in clustertext.on wcarhmi.on wcarhmi.canvas wcarhmi.cptile wcarhmi.fps60 wcarhmi.btfull; do : > "$JARS/$m"; done
rm -f "${JARS:?}/wcarhmi.off"

if grep -q '# wcar-gate$' "$LSD"; then echo "lsd.sh already has the start line"
else
  O=$(size "$LSD"); cp -p "$LSD" "$LSD.wcar.backup"
  [ "$(size "$LSD.wcar.backup")" = "$O" ] || fail "backing up lsd.sh"
  cp -p "$LSD" "$LSD.wcar.new"                    # keeps owner and mode
  N0=$(grep -n "$J9LINE" "$LSD"); N0=${N0%%:*}
  { sed -n "1,$((N0-1))p" "$LSD"; echo "$HOOK"; sed -n "$N0,\$p" "$LSD"; } > "$LSD.wcar.new"
  [ "$(size "$LSD.wcar.new")" = $((O+${#HOOK}+1)) ] || fail "the new lsd.sh has the wrong size"
  /bin/sh -n "$LSD.wcar.new" || fail "the new lsd.sh does not parse"
  sync; mv "$LSD.wcar.new" "$LSD"
fi
sync; mount -ur "$APP"
echo "== INSTALLED. Restart the unit (hold the power button ~10 s). Afterwards the SD card can stay out."
echo "   First start: about a minute after the car's screen is up, then the phone connects by itself."
echo "   Switch off for a while: a file wcarperm.off in the root of any SD card. Remove: the undo card (wcar/on/perm_undo)."
