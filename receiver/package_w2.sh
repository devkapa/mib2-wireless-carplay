#!/bin/sh
# Stage the on-car payload into dist/w2/ (gitignored). Host side, no network.
#  - credentials: <repo>/.credentials/iap2-wcar.cfg.local  (never printed, never committed)
#  - base config: the unit's own stock iap2.cfg from the D0 backup, [WiFi] section replaced
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
root="$here/.."
cred="${WCAR_CRED:-$root/.credentials/iap2-wcar.cfg.local}"
stock="$root/unit-files/etc/mm/iap2.cfg"
pmlink="$here/../pmlink/out/pmlink"
dist="${W2_DIST:-$here/dist/w2}"   # W2_DIST only for the host dry run (test/dryrun_install.sh)

fail() { echo "package_w2: $*" >&2; exit 1; }
[ -f "$cred" ] || fail "missing $cred - copy config/iap2-wcar.cfg.template there and fill it in (see config/README.md)"
[ -f "$stock" ] || fail "stock iap2.cfg backup not found at the D0 backup path"
for b in "$here/bin/wcard_v2" "$here/bin/wcar_selftest" "$pmlink"; do [ -f "$b" ] || fail "missing $b (run build.sh / the wcar-trial build.sh)"; done
grep -q '^\[WiFi\]' "$cred" || fail "credentials file has no [WiFi] section"
# keys may be written in any case in the local file; the staged copy gets the spelling the driver looks up
grep -qi '^ssid=.' "$cred" || fail "credentials file needs an SSID= line"
grep -qi '^passphrase=.' "$cred" || fail "credentials file needs a Passphrase= line"
if grep -q 'PASTE_' "$cred"; then fail "credentials file still contains PASTE_ placeholders"; fi

rm -rf "$dist"; mkdir -p "$dist"
# stock config without its own [WiFi] section, then the owner's section
awk 'BEGIN{skip=0} /^\[/{skip=($0=="[WiFi]")} !skip{print}' "$stock" > "$dist/iap2.cfg"
printf '\n' >> "$dist/iap2.cfg"
awk 'BEGIN{p=0}
  /^\[/{p=($0=="[WiFi]")}
  p{ i=index($0,"="); if (i>0) { k=tolower(substr($0,1,i-1)); v=substr($0,i);
       if (k=="ssid") $0="SSID" v; else if (k=="passphrase") $0="Passphrase" v;
       else if (k=="securitytype") $0="SecurityType" v; else if (k=="channel") $0="Channel" v }
     print }' "$cred" >> "$dist/iap2.cfg"
# install.sh relies on [WiFi] being the LAST section (it replaces Channel= with the channel the AP really uses and
# appends [bluetooth]/[ident] after it)
last=$(grep '^\[' "$dist/iap2.cfg" | tail -1)
[ "$last" = "[WiFi]" ] || fail "staged iap2.cfg: last section is $last, expected [WiFi]"
grep -q '^Channel=[0-9]' "$dist/iap2.cfg" || fail "credentials [WiFi] needs a Channel= line (fallback when the unit cannot read the AP channel)"
cp "$here/bin/wcard_v2" "$here/bin/wcar_selftest" "$pmlink" "$here/install.sh" "$here/uninstall.sh" "$dist/"
chmod 755 "$dist/wcard_v2" "$dist/wcar_selftest" "$dist/pmlink" "$dist/install.sh" "$dist/uninstall.sh"
# iAP2-over-Bluetooth pieces (handoff PIECE 1 + 2; install.sh only touches them when W2_BTIAP/W2_IAP2BTD=1).
# The wrapper + module are staged as dist/w2/PhoneCustomer/{btstack,libbtiap.so} and the whole directory
# is pmlink'd onto /eso/bin/PhoneCustomer (which does not exist on this unit; trial-5 O3 fix).
btiap="$here/../btstack-inject"
btd="$here/../iap2-engine"
mkdir -p "$dist/PhoneCustomer"
cp "$btiap/bin/libbtiap.so" "$dist/PhoneCustomer/libbtiap.so"
cp "$btiap/btstack_wrapper.sh" "$dist/PhoneCustomer/btstack"
cp "$btd/bin/iap2btd" "$dist/iap2btd"
cp "$here/../wired-cluster-nav/bin/libwirednav.so" "$here/../wired-cluster-nav/mm-ipod.sh" "$dist/"   # D-101
mkdir -p "$dist/lab5g/config"; cp "$here/lab5g/config/80211d_domain.conf" "$dist/lab5g/config/"   # D-092 5 GHz lab
chmod 755 "$dist/PhoneCustomer/libbtiap.so" "$dist/PhoneCustomer/btstack" "$dist/iap2btd" "$dist/libwirednav.so" "$dist/mm-ipod.sh"
( cd "$dist" && for f in wcard_v2 wcar_selftest pmlink install.sh uninstall.sh iap2btd libwirednav.so mm-ipod.sh PhoneCustomer/libbtiap.so PhoneCustomer/btstack lab5g/config/80211d_domain.conf; do shasum -a 256 "$f"; done > SHA256SUMS.txt )
echo "staged $dist"
cat "$dist/SHA256SUMS.txt"
echo "iap2.cfg staged ($(wc -l < "$dist/iap2.cfg" | tr -d ' ') lines; contains credentials, not listed)"
