#!/bin/sh
# Host check of the permanent install (perm/*.sh, D-099) on a fake unit. Nothing here touches the car or a card.
#   test/check_perm.sh [shell]
# PATH holds only commands known to exist on the unit (no tr, cksum, cmp, awk, tee, printf, find).
set -u
here=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd); root="$here/.."; SH="${1:-/bin/sh}"
b=$(mktemp -d "${TMPDIR:-/tmp}/wperm.XXXXXX"); fails=0
check() { if eval "$2"; then echo "  ok   $1"; else echo "  FAIL $1"; fails=$((fails+1)); fi; }
U="$b/unit"; W="$b/sd/wcar"; L="$U/app/eso/hmi/lsd/lsd.sh"; J="$U/app/eso/hmi/lsd/jars"
mkdir -p "$b/bin" "$J" "$U/ram" "$U/ota" "$U/shm" "$W/perm/w2/PhoneCustomer" "$W/stageh" "$W/w2" "$b/sd0"
for c in cat ls mkdir mv cp rm sleep sync sed head grep wc chmod; do ln -s "$(command -v $c)" "$b/bin/$c"; done
ln -s "$SH" "$b/bin/sh"
echo '#!/bin/sh
echo "$*" >> '"$U"'/mounts' > "$b/bin/mount"
echo '#!/bin/sh
echo " 1 /ifs/jre/bin/j9 x"; [ -f '"$U"'/nobt ] || echo " 2 /eso/bin/apps/btstack btstack 7"' > "$b/bin/pidin"
echo '#!/bin/sh
exit 0' > "$b/bin/ifconfig"; chmod 755 "$b/bin/mount" "$b/bin/pidin" "$b/bin/ifconfig"
cp "$root/unit-files/mnt/app/eso/hmi/lsd/lsd.sh" "$L"
grep -q ClusterText.jar "$L" || { echo "need the lsd.sh dump with stage G"; exit 1; }
chmod 755 "$L"; cp -p "$L" "$b/lsd.orig"
# payload: the real perm scripts around a stand-in install.sh/uninstall.sh
cp "$here"/perm/*.sh "$here/perm/perm.env" "$W/perm/"
echo '#!/bin/sh
echo run >> '"$U"'/runs; . "$1/trial.env"; echo "$W2_PERM $W2_5GHZ $W2_FOREGROUND" > '"$U"'/env
[ -f '"$U"'/crash ] && exit 1
exec sleep 1000' > "$W/perm/w2/install.sh"
echo '#!/bin/sh
echo stop >> '"$U"'/runs' > "$W/perm/w2/uninstall.sh"
for f in wcard_v2 iap2btd pmlink iap2.cfg libwirednav.so mm-ipod.sh PhoneCustomer/btstack PhoneCustomer/libbtiap.so; do echo "payload $f" > "$W/perm/w2/$f"; done
echo '#!/bin/sh
echo "$*" >> '"$U"'/pmlink; [ ! -f '"$U"'/nolink ]' > "$W/perm/w2/pmlink"; chmod 755 "$W/perm/w2/pmlink"
sizes() { : > "$W/perm/SIZES"; for f in wcard_v2 iap2btd pmlink install.sh uninstall.sh iap2.cfg libwirednav.so mm-ipod.sh PhoneCustomer/btstack PhoneCustomer/libbtiap.so; do echo "$f $(wc -c < "$W/perm/w2/$f" | tr -d ' ')" >> "$W/perm/SIZES"; done; }
sizes
echo '#!/bin/sh
echo ARM_SELFTEST ALL PASS' > "$W/perm/wcar_selftest"; chmod 755 "$W/perm/wcar_selftest"
echo '#!/bin/sh
echo jar >> '"$U"'/runs; exit ${JARRC:-0}' > "$W/stageh.sh"
echo "phone-one" > "$W/w2/wcar_v2.id"
e() { env -i PATH="$b/bin" HOME=/ WCAR_APP="$U/app" WCAR_ROOT="$U/app/wcar" WCAR_RUNDIR="$U/ram/wcar" WCAR_COUNT="$U/ota/starts" WCAR_SDS="$b/sd0" \
      WCAR_SHMEM="$U/shm" WCAR_ESOBIN="$U/esobin" WCAR_LOGEVERY=2 WCAR_TICK=1 WCAR_HMI_OK=2 WCAR_SETTLE=0 WCAR_WAIT=5 WCAR_STOPWAIT=20 "$@"; }
# the fake unit's PATH must win over the PATH line at the top of the scripts
for f in "$W"/perm/perm_install.sh "$W"/perm/perm_uninstall.sh "$W"/perm/boot.sh; do sed 's/^export PATH=.*/export PATH='"$(echo "$b/bin" | sed 's,/,\\/,g')"'/' "$f" > "$f.t" && cat "$f.t" > "$f" && rm -f "$f.t"; done
until_() { n=0; while ! eval "$1"; do sleep 1; n=$((n+1)); [ $n -ge "${2:-20}" ] && return 1; done; return 0; }
hmi() {   # what lsd.sh does: evaluate our line, then report the class path J9 would get
  echo 'BOOTCLASSPATH="-Xbootclasspath/a:/ifs/lsd.jxe -Xbootclasspath/p:/x/ClusterText.jar"
'"$(grep '# wcar-gate$' "$L" | sed "s,/mnt/app/wcar,$U/app/wcar,g; s,/bin/sh,$SH,")"'
echo "$BOOTCLASSPATH"' > "$b/hmi.sh"; e RUN_MODE="${1:-}" "$SH" "$b/hmi.sh"; }

echo "-- refusals change nothing"
echo x >> "$W/perm/w2/iap2btd"; e "$SH" "$W/perm/perm_install.sh" "$W" > "$b/o" 2>&1
check "damaged card refused" "grep -q 'REFUSED: iap2btd' '$b/o' && cmp -s '$L' '$b/lsd.orig' && [ ! -d '$U/app/wcar' ]"
sizes
e JARRC=1 "$SH" "$W/perm/perm_install.sh" "$W" > "$b/o" 2>&1
check "refused jar: lsd.sh untouched, nothing active" "grep -q 'FAILED: the HMI jar' '$b/o' && cmp -s '$L' '$b/lsd.orig' && [ ! -d '$U/app/wcar' ]"
echo "-- install"
e "$SH" "$W/perm/perm_install.sh" "$W" > "$b/o" 2>&1
check "installed" "grep -q '== INSTALLED' '$b/o'"
check "one line added before the Java start, rest identical" "[ \$(grep -c '# wcar-gate\$' '$L') = 1 ] && grep -v '# wcar-gate\$' '$L' | cmp -s - '$b/lsd.orig' && grep -A1 '# wcar-gate\$' '$L' | tail -1 | grep -q '^\$J9 '"
check "lsd.sh keeps its mode" "[ -x '$L' ]"
check "storage read-only again" "tail -1 '$U/mounts' | grep -q '^-ur '"
check "HMI markers on the unit" "[ -f '$J/clustertext.on' ] && [ -f '$J/wcarhmi.on' ] && [ -f '$J/wcarhmi.canvas' ] && [ -f '$J/wcarhmi.btfull' ]"
check "paired phone taken over" "grep -q phone-one '$U/app/wcar/state/wcar_v2.id'"
echo "-- boot"
check "HMI starts with our jar" "hmi | grep -q ClusterText.jar"
until_ "[ -f '$U/env' ]"; check "stack runs from RAM with the permanent settings" "[ \"\$(cat '$U/env')\" = '1 0 1' ] && [ -f '$U/ram/wcar/w2/PhoneCustomer/libbtiap.so' ]"
until_ "[ \"\$(cat '$U/ota/starts')\" = 0 ]"; check "good HMI start clears the count" "[ \"\$(cat '$U/ota/starts')\" = 0 ]"
r=$(grep -c run "$U/runs"); hmi > /dev/null; sleep 2; check "HMI restart does not start a second stack" "[ \$(grep -c run '$U/runs') = $r ]"
sleep 1; echo "phone-two!" > "$U/ram/wcar/w2/wcar_v2.id"
until_ "grep -q phone-two '$U/app/wcar/state/wcar_v2.id'"; check "a newly paired phone is saved" "grep -q phone-two '$U/app/wcar/state/wcar_v2.id' && tail -1 '$U/mounts' | grep -q '^-ur '"
check "Bluetooth already up at our start: no early module" "[ ! -f '$U/shm/btiap.early' ] && [ ! -f '$U/pmlink' ]"
echo "-- logs on a card"
mkdir -p "$b/sd0/wcar"; echo hello > "$U/shm/wcarhmi.log"
until_ "[ -f '$b/sd0/wcar/drivelogs1/wcarhmi.log' ]"; check "a card with a wcar folder gets the logs of the drive" "grep -q hello '$b/sd0/wcar/drivelogs1/wcarhmi.log' && [ -f '$b/sd0/wcar/drivelogs1/boot.log' ]"
sleep 3; check "one folder per drive, no settings or keys in it" "[ ! -d '$b/sd0/wcar/drivelogs2' ] && ! ls '$b/sd0/wcar/drivelogs1' | grep -qE 'cfg|\.id|phones'"
echo "-- off switch, crash loops"
: > "$b/sd0/wcarperm.off"; until_ "[ ! -s '$U/ram/wcar/boot.pid' ]"; check "wcarperm.off on a card stops the stack" "[ ! -s '$U/ram/wcar/boot.pid' ] && tail -1 '$U/runs' | grep -q stop"
rm -f "$b/sd0/wcarperm.off"; : > "$U/crash"; : > "$U/runs"; hmi > /dev/null
until_ "[ -s '$U/ram/wcar/boot.pid' ]"; until_ "[ ! -s '$U/ram/wcar/boot.pid' ]" 40
check "a stack that keeps dying: four starts, then stock" "[ \$(grep -c run '$U/runs') = 4 ] && tail -1 '$U/runs' | grep -q stop"
rm -f "$U/crash"; : > "$b/sd0/wcarperm.off"; echo 4 > "$U/ota/starts"
check "four short HMI starts: once without the jar"  "[ \"\$(hmi)\" = '-Xbootclasspath/a:/ifs/lsd.jxe' ]"
check "and with it again next time" "hmi | grep -q ClusterText.jar"
rm -f "$U/ota/starts"; check "firmware update mode leaves everything stock" "hmi swdl | grep -q ClusterText.jar && [ ! -f '$U/ota/starts' ]"
mv "$U/ota" "$U/ota.gone"; check "no counter file system: the HMI still starts normally" "hmi 2>/dev/null | grep -q ClusterText.jar"; mv "$U/ota.gone" "$U/ota"
rm -f "$b/sd0/wcarperm.off"; sleep 3
echo "-- Bluetooth module in place before Bluetooth starts (D-125)"
rm -f "$U/pmlink"; : > "$U/runs"; : > "$U/nobt"; hmi > /dev/null; until_ "[ -f '$U/shm/btiap.early' ]"
check "overlay and markers set while Bluetooth is not up yet" "grep -q 'add .*PhoneCustomer' '$U/pmlink' && [ -f '$U/shm/btiap.active' ] && [ -f '$U/shm/btiap.discoverable' ] && [ -f '$U/shm/btiap.connect' ] && ! grep -q run '$U/runs'"
rm -f "$U/nobt"; until_ "grep -q run '$U/runs'"; check "then the stack starts once Bluetooth is up" "grep -q run '$U/runs'"
: > "$b/sd0/wcarperm.off"; until_ "[ ! -s '$U/ram/wcar/boot.pid' ]"; rm -f "$U/shm"/btiap.*
rm -f "$b/sd0/wcarperm.off"; : > "$U/nobt"; : > "$U/runs"; hmi > /dev/null; until_ "[ -f '$U/shm/btiap.early' ]"
: > "$b/sd0/wcarperm.off"; rm -f "$U/nobt"; until_ "[ ! -s '$U/ram/wcar/boot.pid' ]"
check "an off card seen only after the early start: all of it undone, nothing started" "grep -q stop '$U/runs' && ! grep -q run '$U/runs'"
rm -f "$b/sd0/wcarperm.off" "$U/shm"/btiap.*; : > "$U/nobt"; hmi > /dev/null; until_ "grep -q 'never started' '$U/ram/wcar/boot.log'"
check "Bluetooth never comes up: the module is taken out again" "[ ! -f '$U/shm/btiap.early' ] && [ ! -f '$U/shm/btiap.active' ] && grep -q '^del ' '$U/pmlink'"
: > "$b/sd0/wcarperm.off"; until_ "[ ! -s '$U/ram/wcar/boot.pid' ]"; rm -f "$b/sd0/wcarperm.off"
: > "$U/nolink"; hmi > /dev/null; until_ "grep -q 'overlay refused' '$U/ram/wcar/boot.log'"
check "overlay refused: markers gone, the old way remains" "[ ! -f '$U/shm/btiap.early' ] && [ ! -f '$U/shm/btiap.active' ]"
rm -f "$U/nobt" "$U/nolink"; : > "$b/sd0/wcarperm.off"; until_ "[ ! -s '$U/ram/wcar/boot.pid' ]"; rm -f "$b/sd0/wcarperm.off"; sleep 2
echo "-- upgrade, removal"
echo "new daemon" > "$W/perm/w2/wcard_v2"; sizes; e "$SH" "$W/perm/perm_install.sh" "$W" > "$b/o" 2>&1
check "upgrade: new payload, one line, phone kept" "grep -q 'new daemon' '$U/app/wcar/w2/wcard_v2' && [ \$(grep -c '# wcar-gate\$' '$L') = 1 ] && grep -q phone-two '$U/app/wcar/state/wcar_v2.id'"
hmi > /dev/null; until_ "[ -s '$U/ram/wcar/boot.pid' ]"; sleep 3
check "after an upgrade the new payload runs" "grep -q 'new daemon' '$U/ram/wcar/w2/wcard_v2'"
e "$SH" "$W/perm/perm_uninstall.sh" "$W" > "$b/o" 2>&1
check "removal: lsd.sh byte-identical to before" "cmp -s '$L' '$b/lsd.orig' && [ -x '$L' ]"
check "removal: nothing of ours left, stack stopped" "[ ! -d '$U/app/wcar' ] && [ ! -f '$J/wcarhmi.on' ] && [ ! -f '$L.wcar.backup' ] && ! kill -0 \$(cat '$U/ram/wcar/boot.pid') 2>/dev/null"
grep -E "not found|No such|syntax" "$b/o" && fails=$((fails+1))
pkill -f "$b/" 2>/dev/null
echo "== $SH: $fails failure(s)"; [ $fails = 0 ] && rm -rf "${b:?}"; exit $fails
