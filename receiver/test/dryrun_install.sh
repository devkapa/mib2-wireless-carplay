#!/bin/sh
# Host dry run of install.sh + uninstall.sh (trial-4 hotspot/BT/ident changes) with stubbed unit commands.
# Nothing here touches the car, the SD card or inputs/ (the stock iap2.cfg backup is only read).
#   test/dryrun_install.sh [shell]      e.g. test/dryrun_install.sh /bin/ksh   (default /bin/sh)
# Scenarios:
#   A  defaults; uaputl refuses 5 GHz bss_start while CCK rates are set; od absent -> /var/bdaddr decoded via `sed -n l`
#      (file bytes include NUL, LF and '$'); phone sends 0x5702 + 0x4E0D, one station joins, AP drifts back to 11
#   B  5 GHz bss_start always fails -> fallback to the original channel; od path; W2_BTORDER=fwd
#   C  every new toggle off and no /var/bdaddr -> hotspot and config exactly as in v2.1
#   D  W2_BTMAC from trial.env, /var/bdaddr absent, stale hotspot.state of an interrupted session reverted first
#   E-J  libbtiap/iap2btd arming paths (see each block); K  /var/bdaddr absent -> address from libbtiap's btstack readback
#   P  D-092 5 GHz lab: no station on step 1 (802.11d off), the phone joins on step 2 (802.11d + our AU table)
#   Q  D-092 5 GHz lab: no station on any step -> back to the stock 2.4 GHz channel, Apple IE flags 22 again
#   R  D-093 lab: step 1's 802.11d-off command wedges the radio (trial-42 symptoms) -> wait, chip reset, retry, joined
#   T  D-093 lab: a chip reset mid-step puts the AP back on 2.4 GHz (the phone rejoins there) -> step re-applied, that
#      join not counted, fallback in the end
#   U  D-093 lab with the stock AP already on 5 GHz (as after the coding change): dumps + step=stock, nothing moved
#   V  D-093 lab in car mode (W2_FOREGROUND=0): the green-menu script stays on screen with each step until "5 GHz LAB
#      FINISHED", and only then says the menu can be left
#   Y  D-101: directions over the cable (launcher link + library)
#   X  D-098/D-099: 2.4 GHz tuning, TCP settings, the permanent mode
set -u
export LC_ALL=C    # deterministic sed -n l escaping (POSIX \NNN for high bytes), as on the unit
here=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
root="$here/.."
SHELL_UNDER_TEST="${1:-/bin/sh}"
SECRET="DRYRUN-NOT-A-SECRET-77"
base=$(mktemp -d "${TMPDIR:-/tmp}/w2dry.XXXXXX")
fails=0
ok()   { echo "  ok   $*"; }
bad()  { echo "  FAIL $*"; fails=$((fails+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

# --- package once, with a throw-away credentials file, into a private dist dir --------------------------------
cred="$base/cred.cfg.local"
{ echo "[WiFi]"; echo "enable=yes"; echo "id=6"; echo "name=WiFi"; echo "carplay=yes"
  echo "ssid=VW_WLAN_00b301"; echo "passphrase=$SECRET"; echo "securitytype=WPA2"; echo "channel=11"; } > "$cred"
WCAR_CRED="$cred" W2_DIST="$base/dist" sh "$here/package_w2.sh" > "$base/package.out" 2>&1 \
  || { cat "$base/package.out"; echo "package_w2.sh failed"; exit 1; }

setup() {   # $1 = scenario dir
  D="$1"; mkdir -p "$D/bin" "$D/etc" "$D/w2"
  cp "$base/dist/iap2.cfg" "$base/dist/install.sh" "$base/dist/uninstall.sh" "$base/dist/pmlink" "$D/w2/"
  cp -R "$base/dist/lab5g" "$D/w2/"
  cp "$root/unit-files/etc/mm/iap2.cfg" "$D/etc/iap2.cfg"
  cp "$D/etc/iap2.cfg" "$D/stock.orig"
  # unit commands
  cat > "$D/bin/uaputl" <<EOF
#!/bin/sh
UAP_STATE="$D/uap.json" exec python3 "$here/test/stub_uaputl.py" "\$@"
EOF
  cat > "$D/bin/pidin" <<EOF
#!/bin/sh
[ "\$1" = -p ] && { echo "  \$2 mm-ipod IAP2_BT_STATUS_MAC_ADDR= WIFI_PASSPHRASE=$SECRET PATH=/bin"; exit 0; }
cat "$D/procs" 2>/dev/null; exit 0
EOF
  cat > "$D/bin/slay" <<'EOF'
#!/bin/sh
[ "$1" = -f ] && kill "$2" 2>/dev/null; exit 0
EOF
  # uap0 prints the live SSID exactly as on the car ("\tssid VW_WLAN_0000", trial-16 diag.txt), from the stub's state
  cat > "$D/bin/ifconfig" <<EOF
#!/bin/sh
[ "\$1" = mlan0 ] && echo "mlan0: flags=8843<UP> address: 02:00:5e:00:b3:00"
[ "\$1" = uap0 ] && { printf 'uap0: flags=8843<UP,BROADCAST,RUNNING>\\n\\tssid '; python3 -c 'import json,os,sys; p=sys.argv[1]; print(json.load(open(p)).get("ssid", os.environ.get("UAP_SSID","VW_WLAN_00b301")) if os.path.exists(p) else os.environ.get("UAP_SSID","VW_WLAN_00b301"))' "$D/uap.json"; printf '\\tinet 10.173.189.1 netmask 0xffffff00 broadcast 10.173.189.255\\n\\tinet6 fe80::0:5eff:fe00:b301%%uap0 prefixlen 64 scopeid 0x5\\n'; }
exit 0
EOF
  printf '#!/bin/sh\nexit 0\n' > "$D/bin/netstat"
  printf '#!/bin/sh\necho "ARM_SELFTEST ALL PASS"\necho "TIMING stub 0ms"\n' > "$D/w2/wcar_selftest"
  # the real daemon logs its identity ~2.6 s after start; start_publish (D-058) reads deviceid/pk/srcvers from it
  cat > "$D/w2/wcard_v2" <<WEOF
#!/bin/sh
[ "\$1" = -t ] && exit 0
echo "\$@" > "$D/wcard_args.txt"
lg=""; pv=""; for a in "\$@"; do [ "\$pv" = -l ] && lg="\$a"; pv="\$a"; done
[ -n "\$lg" ] && echo '[2.632] receiver identity: name="MIB2 K4525" deviceid=02:00:5E:00:B3:01 (2200600359681) pi=b516ce19-46e3-4177-a358-8e439e46febc features=0x4040280,0x61 model=AirPlayGeneric1,1 srcvers=320.17.3 display=800x480 pk=00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff' >> "\$lg"
exec sleep 1000
WEOF
  # pf: a stock-shaped /etc/pf.conf excerpt (the hotspot block line is what install.sh anchors on) and a pfctl stand-in
  cat > "$D/etc/pf.conf" <<'PFEOF'
wlan_if    = "uap0"
block in quick on $wlan_if from <blacklist>
pass in  quick on $wlan_if proto tcp from any to ($wlan_if) port 7500:7501 allow-opts
block in quick proto tcp from any to any port { 1500:1501, 1504:1505, 31337 }
block in quick on $wlan_if from any to ($wlan_if)
pass  in quick on $wlan_if from ($wlan_if:network) to ($wlan_if:network) keep state allow-opts queue(default_out, default_ack)
PFEOF
  grep -E '^(pass|block)' "$D/etc/pf.conf" > "$D/pf.live"
  cat > "$D/bin/pfctl" <<PFCEOF
#!/bin/sh
echo "\$*" >> "$D/pfctl.calls"
case "\$1" in
  -sr) cat "$D/pf.live"; exit 0;;
  -R) [ "\$2" = -f ] || exit 1; [ -f "$D/pf.fail" ] && { echo "pfctl: syntax error"; exit 1; }; grep -E '^(pass|block)' "\$3" > "$D/pf.live"; exit 0;;
esac
exit 0
PFCEOF
  # pmlink stand-in: overlay = copy over the "stock" path, keep the original aside.
  # Directory targets (the PhoneCustomer overlay) copy the whole directory tree.
  cat > "$D/w2/pmlink" <<'EOF'
#!/bin/sh
case "$1" in
  add) if [ -d "$2" ]; then rm -rf "$3"; mkdir -p "$3"; cp "$2"/* "$3"/; echo "pmlink: $3 -> $2 (dir)";
       else [ -f "$3.pmlink-orig" ] || cp "$3" "$3.pmlink-orig"; cp "$2" "$3"; echo "pmlink: $3 -> $2"; fi;;
  del) if [ -f "$2.pmlink-orig" ]; then mv "$2.pmlink-orig" "$2"; else rm -rf "$2"; fi; echo "pmlink: removed $2";;
esac
EOF
  chmod 755 "$D"/bin/* "$D"/w2/*
  echo "  100 /mnt/app/armle/usr/sbin/mdnsd" > "$D/procs"
}

timeline() {   # phone/plug-in events once the session has started; runs in the background
  D="$1"; w=0
  while ! grep -q 'session start' "$D/w2/events.txt" 2>/dev/null; do sleep 1; w=$((w+1)); [ $w -gt 120 ] && return; done
  cp "$D/etc/iap2.cfg" "$D/overlay_seen.cfg"
  sleep 2
  { echo "  100 /mnt/app/armle/usr/sbin/mdnsd"; echo "  2001 io-media mm-ipod -c iap2"; echo "  2900 /mnt/app/eso/bin/apps/dio_manager"; } > "$D/procs"

  { echo "    (n= 422)[1D01] IdentificationInformation:"; echo "    (n=   6)[1D02] IdentificationAccepted"
    echo "    (n=   6)[5702] RequestAccessoryWiFiConfigurationInformation"
    echo "    (n= 104)[5703] AccessoryWiFiConfigurationInformation:"; echo "        (n=  40)[    2] Passphrase: $SECRET"; } > "$D/iap2.log"
  sleep 4
  cp "$D/shmem/wcar_mmipod" "$D/w2/mmipod_guard_seen.txt" 2>/dev/null
  { echo "TID04 RECV(     0): PKT(n=23   HDR[FF 5A 00 17 40 7E F0 01 E1] CTRL"; echo "Invalid packet"
    echo "    (n=  11)[4E0D] WirelessCarPlayUpdate:"; echo "        (n=   5)[    0] Status: 01"
    echo "    (n=  80)[FFFB] LocationInformation:"   # D-078: a wired session's position must never reach the card
    echo "        (n=  75)[    0] NMEASentence: \$GPGGA,123519.00,4807.038000,N,01131.000000,E,6,08,0.9,545.4,M,,M,,*47"
    echo "        (n=  70)[    0] NMEASentence: \$GPRMC,123519.00,A,4807.038000,N,01131.000000,E,0.0,0.0,211026,,,E*6A"
    # D-101: a route message as the stock driver prints it (exact form from the emulated driver); "Hidden Road" in hex
    echo "    (n=  52)[5201] RouteGuidanceUpdate"; echo "00 06 00 00 52 00 00 10 00 03 48 69 64 64 65 6E 20 52 6F 61 64 00 00 05 00 0F 01)"; } >> "$D/iap2.log"
  sleep 4
  python3 - "$D/uap.json" <<'EOF'
import json,sys; p=sys.argv[1]; s=json.load(open(p)); s["sta"]=["aa:bb:cc:00:11:22"]; json.dump(s,open(p,"w"))
EOF
  sleep 4
  echo "  100 /mnt/app/armle/usr/sbin/mdnsd" > "$D/procs"
  sleep 3
  python3 - "$D/uap.json" <<'EOF'
import json,sys; p=sys.argv[1]; s=json.load(open(p)); s["ch"]=11; json.dump(s,open(p,"w"))
EOF
}

run() {   # $1 = dir, rest = extra env assignments
  D="$1"; shift
  ( cd "$D" && env PATH="$D/bin:$PATH" W2_STOCK="$D/etc/iap2.cfg" W2_STATUS="$D/status" W2_IAP2LOG="$D/iap2.log" \
      W2_PTMP="$D/ptmp" W2_MDNSD_RUN="$D/mdnsd" W2_BDADDR="$D/bdaddr" W2_FOREGROUND=1 W2_WINDOW=54 W2_POLL=1 \
      W2_PFCONF="$D/etc/pf.conf" W2_PFCTL="$D/bin/pfctl" W2_IFCONFIG="$D/bin/ifconfig" \
      "$@" "$SHELL_UNDER_TEST" "$D/w2/install.sh" "$D/w2" > "$D/console.txt" 2>&1 )
}

nosecret() {   # $1 = dir: the passphrase must not leave iap2.cfg / iap2*.log
  hits=$(grep -l "$SECRET" "$1"/w2/* 2>/dev/null | grep -vE '/(iap2\.cfg|iap2_run\.cfg|iap2\.log|iap2_[0-9]+_[0-9]+\.log)$')
  check "passphrase only in iap2 config/log copies" '[ -z "$hits" ]'
  pos=$(grep -l '4807\.038' "$1"/w2/* 2>/dev/null)
  check "D-078: no NMEA position in any copy on the card" '[ -z "$pos" ]'
  road=$(grep -l '48 69 64 64 65 6E' "$1"/w2/* 2>/dev/null)
  check "D-101: no road name in any copy on the card" '[ -z "$road" ]'
}

echo "== dry run with $SHELL_UNDER_TEST  (work dir $base)"

echo "-- A: defaults, strict rates, sed path"
A="$base/A"; setup "$A"
printf '#!/bin/sh\nexit 1\n' > "$A/bin/od"; chmod 755 "$A/bin/od"           # od absent on the unit (unproven): force sed
printf '\012\044\000\376\101\304' > "$A/bdaddr"                                # LF, '$', NUL, 0xFE, 'A', 0xC4
# (no backslash byte: macOS sed prints it unescaped, unlike POSIX "\\\\"; sedl_hex then fails its 6-byte check, safely)
timeline "$A" & TL=$!
run "$A" UAP_STRICT_RATES=1 W2_OD="$A/bin/od"
wait $TL 2>/dev/null
L="$A/w2/install.log"; E="$A/w2/events.txt"; O="$A/overlay_seen.cfg"
check "BT address decoded via sed (reversed)"   "grep -q 'bt: file bytes 0a:24:00:fe:41:c4 -> using c4:41:fe:00:24:0a (order rev; source .* via sed -n l)' '$L'"
check "5 GHz applied and read back"             "grep -q 'hotspot: 5 GHz OK - readback channel=36 band=5GHz' '$L'"
check "Apple IE set with TLV 6"                 "grep -q 'Apple IE carries TLV 6 = c4:41:fe:00:24:0a' '$L' && grep -q 'IE apple set' '$L'"
check "IE 107 set"                              "grep -q 'IE i107 set' '$L'"
ie=$(grep '^HS_IE_apple=' "$A/w2/hotspot.state.done" | cut -d= -f2)
check "Apple IE bytes (len 0x41, flags 21, TLV 1/2/3, TLV 6)" "[ '$ie' = '0xdd4100a0400000020021010a564f4c4b53574147454e02064841524d414e031b434c55385f4d4d58325f56575f45525f4731335f31323950524f440606c441fe00240a' ]"
check "overlay: Channel=36 inside [WiFi]"       "grep -q '^Channel=36\$' '$O' && ! grep -q '^Channel=11' '$O'"
check "overlay: [bluetooth] with mac"           "grep -q '^\[bluetooth\]' '$O' && grep -q '^mac=c4:41:fe:00:24:0a\$' '$O' && grep -q '^id=2\$' '$O'"
check "overlay: no [ident] section by default"  "! grep -q '^\[ident\]' '$O'"
check "overlay: credentials carried verbatim"   "grep -q '^Passphrase=$SECRET\$' '$O' && grep -q '^SSID=VW_WLAN_00b301\$' '$O'"
check "event: 0x5702"                           "grep -q 'phone sent RequestAccessoryWiFi' '$E'"
check "event: [4E0D]"                           "grep -q 'iAP2 \[4E0D\] seen' '$E'"
check "event: Invalid packet text"              "grep -q 'Invalid-packet text seen' '$E'"
check "event: station joined + its line"        "grep -q 'hotspot: Number of STA = 1' '$E' && grep -q 'STA aa:bb:cc:00:11:22' '$E'"
check "event: channel drift"                    "grep -q 'hotspot channel drift: AP now on 11' '$E'"
check "revert: IEs deleted, channel/rates back" "python3 -c \"import json;s=json.load(open('$A/uap.json'));assert s['ies']==[] and s['ch']==11 and s['bss']=='started' and s['rates'][0]=='0x82',s\""
check "revert: stock iap2.cfg byte-identical"   "cmp -s '$A/etc/iap2.cfg' '$A/stock.orig'"
check "revert logged"                           "grep -q 'hotspot: restoring channel 11' '$L' && grep -q 'Channel = 11' '$A/w2/hotspot_reverted.txt'"
nosecret "$A"

echo "-- B: 5 GHz refused -> fallback, od path, fwd order"
B="$base/B"; setup "$B"
printf '\001\002\003\004\005\006' > "$B/bdaddr"
grep -v 'from any to (\$wlan_if)$' "$B/etc/pf.conf" > "$B/pf.tmp" && mv "$B/pf.tmp" "$B/etc/pf.conf"   # anchor line absent
run "$B" UAP_FAIL_5G=1 W2_BTORDER=fwd
L="$B/w2/install.log"
check "fallback logged and channel restored"   "grep -q '5 GHz FAILED' '$L' && grep -q 'restored channel=11 band=2.4GHz bss started' '$L'"
check "BT via od, forward order"               "grep -q 'using 01:02:03:04:05:06 (order fwd; source .* via od)' '$L'"
check "pf: no anchor line -> left alone, no -P"  "grep -q 'pf: anchor line found 0 times' '$L' && ! grep -q -- '-R -f' '$B/pfctl.calls' 2>/dev/null && ! grep -q -- '-P ' '$B/wcard_args.txt'"
check "run cfg Channel=11, IE flags 22"        "grep -q '^Channel=11\$' '$B/w2/iap2_run.cfg' && grep -q '^HS_IE_apple=0xdd4100a0400000020022' '$B/w2/hotspot.state.done'"
check "final state stock"                      "python3 -c \"import json;s=json.load(open('$B/uap.json'));assert s['ies']==[] and s['ch']==11 and s['bss']=='started',s\""
check "stock iap2.cfg byte-identical"          "cmp -s '$B/etc/iap2.cfg' '$B/stock.orig'"
nosecret "$B"

echo "-- C: all new toggles off, no /var/bdaddr"
C="$base/C"; setup "$C"
run "$C" W2_5GHZ=0 W2_APPLEIE=0 W2_IE107=0 W2_IDENT=1
L="$C/w2/install.log"
check "no hotspot command that changes state"  "! grep -qE 'bss_stop|bss_start|sys_cfg_custom_ie -1|sys_cfg_channel_ext [0-9]|sys_cfg_rates 0' '$C/uap.json.calls'"
check "no [bluetooth]; [ident] on request; Channel=11" "grep -q '^recvmsgs=0x4E0D,0x4E0E\$' '$C/w2/iap2_run.cfg' && ! grep -qE '^\[bluetooth\]' '$C/w2/iap2_run.cfg' && grep -q '^Channel=11\$' '$C/w2/iap2_run.cfg'"
check "BT undetermined logged"                 "grep -q 'not present - car BT address undetermined' '$L' && grep -q 'hint only (not used)' '$L'"
check "stock iap2.cfg byte-identical"          "cmp -s '$C/etc/iap2.cfg' '$C/stock.orig'"
nosecret "$C"

echo "-- D: W2_BTMAC override"
D2="$base/D"; setup "$D2"
# plus a stale hotspot.state from an interrupted earlier session: AP left on 36 with an old IE
echo '{"ch": 36, "rates": ["0x8c","0x12","0x98","0x24","0xb0","0x48","0x60","0x6c"], "bss": "started", "ies": [["0x12a","0x6b03000a01"]], "sta": []}' > "$D2/uap.json"
{ echo "HS_CH0=11"; echo "HS_RATES0='0x82 0x84 0x8b 0x96 0xc 0x12 0x18 0x24 0x30 0x48 0x60 0x6c'"; echo "HS_BSS0=started"
  echo "HS_CHSET=36"; echo "HS_IE_i107=0x6b03000a01"; } > "$D2/w2/hotspot.state"
run "$D2" W2_BTMAC=AA:BB:CC:DD:EE:F0 W2_WINDOW=6
check "stale state reverted before applying"   "grep -q 'stale hotspot.state' '$D2/w2/install.log' && grep -q 'hotspot: uap0 now channel=11' '$D2/w2/install.log'"
check "override used for IE and cfg"           "grep -q 'Apple IE carries TLV 6 = AA:BB:CC:DD:EE:F0' '$D2/w2/install.log' && grep -q '^mac=AA:BB:CC:DD:EE:F0\$' '$D2/w2/iap2_run.cfg'"
check "final state stock"                      "python3 -c \"import json;s=json.load(open('$D2/uap.json'));assert s['ies']==[] and s['ch']==11,s\""

echo "-- E: W2_BTIAP=1 + W2_IAP2BTD=1 (libbtiap preload + iap2btd, BT arm FIRST then hotspot)"
E="$base/E"; setup "$E"
mkdir -p "$E/eso/apps" "$E/shmem"     # NOTE: no PhoneCustomer dir on the unit (trial-5 O3)
printf 'fake-arm-binary\n' > "$E/eso/apps/btstack"
mkdir -p "$E/w2/PhoneCustomer"
printf 'stub-module\n' > "$E/w2/PhoneCustomer/libbtiap.so"
printf '#!/bin/sh\n# stub wrapper\nexec /eso/bin/apps/btstack "$@"\n' > "$E/w2/PhoneCustomer/btstack"
printf '#!/bin/sh\nexec sleep 300\n' > "$E/w2/iap2btd"
chmod 755 "$E/w2/iap2btd" "$E/w2/PhoneCustomer/btstack"
cat > "$E/bin/slay" <<SLAYEOF
#!/bin/sh
[ "\$1" = -f ] || exit 0
case "\$2" in
  btstack) { echo "[btiap] preload loaded into btstack"; echo "[btiap] hash gate passed"; echo "[btiap] threads started (worker + rx pump)"; } >> "$E/shmem/btiap.log";;
  *) kill "\$2" 2>/dev/null;;
esac
exit 0
SLAYEOF
chmod 755 "$E/bin/slay"
printf '  100 /mnt/app/armle/usr/sbin/mdnsd\n  300 /eso/bin/apps/btstack\n' > "$E/procs"
timeline "$E" & TL=$!
echo AABBCCDDEEFF > "$E/shmem/wcar_btconnect.req"   # a stale connect_out request from before the restart
run "$E" W2_SHMEM="$E/shmem" W2_ESOBIN="$E/eso" W2_BTIAP=1 W2_IAP2BTD=1 W2_BTDISC=1 W2_BTOUT=1 W2_BTMAC=AA:BB:CC:DD:EE:F1
wait $TL 2>/dev/null
L="$E/w2/install.log"; S="$E/shmem"
check "btiap: directory overlay visible"        "grep -q 'overlay kind: dir' "$L""
check "btiap: preload ACTIVE logged"            "grep -q 'btiap: preload ACTIVE' "$L""
check "btiap: btstack restarted logged"         "grep -q 'btiap: btstack restarted' "$L""
check "btiap armed BEFORE any hotspot command"  "python3 -c \"import sys;l=open('$L').read(); sys.exit(0 if l.index('btiap: restarting btstack') < l.index('hotspot: 5 GHz:') else 1)\""
check "iap2btd started logged"                  "grep -q 'iap2btd started (pid' "$L""
check "mm-ipod guard file written"              "grep -q '^1$' "$E/w2/mmipod_guard_seen.txt" 2>/dev/null"
check "btiap.log copied to SD"                  "grep -q 'preload loaded' "$E/w2/btiap.log""
check "uninstall: overlays removed"             "[ ! -e "$E/eso/PhoneCustomer/btstack" ] && grep -q 'btiap: overlays removed' "$L""
check "uninstall: marker gone, log saved"       "[ ! -f "$S/btiap.active" ] && grep -q 'preload loaded' "$E/w2/btiap.log""
check "D-041: discoverable armed by W2_BTDISC=1"  "grep -q 'btiap: discoverable ARMED' "$L""
check "D-041: discoverable marker removed"      "[ ! -f "$S/btiap.discoverable" ]"
check "D-088: connect_out armed by W2_BTOUT=1"  "grep -q 'btiap: connect_out ARMED (W2_BTOUT=1)' "$L""
check "D-088: connect marker + request removed" "[ ! -f "$S/btiap.connect" ] && [ ! -f "$S/wcar_btconnect.req" ]"
check "uninstall: btstack restart path ran"     "grep -qE 'btiap: (btstack restarted stock|NOTE btstack not)' "$L""
check "iap2btd no longer running"               "! kill -0 \$(cat "$E/w2/iap2btd.pid" 2>/dev/null) 2>/dev/null"
nosecret "$E"

echo "-- E2: the module is in place since Bluetooth's first start (D-125, boot.sh): no restart"
E2="$base/E2"; setup "$E2"
mkdir -p "$E2/eso/apps" "$E2/eso/PhoneCustomer" "$E2/shmem" "$E2/w2/PhoneCustomer"
printf 'fake-arm-binary\n' > "$E2/eso/apps/btstack"
printf 'stub-module\n' > "$E2/w2/PhoneCustomer/libbtiap.so"
printf '#!/bin/sh\nexec /eso/bin/apps/btstack "$@"\n' > "$E2/w2/PhoneCustomer/btstack"
cp "$E2"/w2/PhoneCustomer/* "$E2/eso/PhoneCustomer/"
printf '#!/bin/sh\nexec sleep 300\n' > "$E2/w2/iap2btd"; chmod 755 "$E2/w2/iap2btd"
printf '#!/bin/sh\necho "$*" >> "%s/slay.calls"; [ "$2" = btstack ] || kill "$2" 2>/dev/null; exit 0\n' "$E2" > "$E2/bin/slay"; chmod 755 "$E2/bin/slay"
echo dir > "$E2/shmem/btiap.early"; echo 1 > "$E2/shmem/btiap.active"
{ echo "[btiap] preload loaded into btstack"; echo "[btiap] hash gate passed"; echo "[btiap] threads started (worker + rx pump)"; } > "$E2/shmem/btiap.log"
printf '  100 /mnt/app/armle/usr/sbin/mdnsd\n  300 /eso/bin/apps/btstack\n' > "$E2/procs"
timeline "$E2" & TL=$!
run "$E2" W2_SHMEM="$E2/shmem" W2_ESOBIN="$E2/eso" W2_BTIAP=1 W2_IAP2BTD=1 W2_BTDISC=1 W2_BTOUT=1 W2_BTMAC=AA:BB:CC:DD:EE:F1
wait $TL 2>/dev/null
L="$E2/w2/install.log"
check "early: used as it is, Bluetooth not restarted" "grep -q 'since Bluetooth.s first start' '$L' && ! grep -q 'restarting btstack' '$L'"
check "early: iap2btd started"                  "grep -q 'iap2btd started (pid' '$L'"
check "early: Bluetooth stopped once only, by the uninstall" "[ \$(grep -c btstack '$E2/slay.calls') = 1 ]"
check "early: uninstall leaves nothing"         "[ ! -e '$E2/eso/PhoneCustomer/btstack' ] && [ ! -f '$E2/shmem/btiap.early' ] && [ ! -f '$E2/shmem/btiap.active' ]"
nosecret "$E2"

echo "-- F: W2_BTIAP=1 but the path manager refuses the PhoneCustomer overlays"
F="$base/F"; setup "$F"
mkdir -p "$F/eso/apps" "$F/shmem"     # no PhoneCustomer on the unit AND pmlink refuses to create it
printf 'fake-arm-binary\n' > "$F/eso/apps/btstack"
mkdir -p "$F/w2/PhoneCustomer"
printf 'stub-module\n' > "$F/w2/PhoneCustomer/libbtiap.so"
printf '#!/bin/sh\n' > "$F/w2/PhoneCustomer/btstack"; chmod 755 "$F/w2/PhoneCustomer/btstack"
cat > "$F/w2/pmlink" <<'PEOF'
#!/bin/sh
case "$*" in *PhoneCustomer*) echo "pmlink: refused (errno 89)"; exit 1;; esac
exit 0
PEOF
chmod 755 "$F/w2/pmlink"
run "$F" W2_SHMEM="$F/shmem" W2_ESOBIN="$F/eso" W2_BTIAP=1 W2_IAP2BTD=1 W2_WINDOW=6
L="$F/w2/install.log"
check "clean abort when the overlay is refused" "grep -q 'ABORT overlay not visible at .*PhoneCustomer/btstack' "$L""
check "no marker"                               "[ ! -f "$F/shmem/btiap.active" ]"
check "btstack was never restarted"             "! grep -q 'btiap: restarting btstack' "$L""
check "iap2btd skipped"                         "grep -q 'iap2btd: skipped (bridge not armed' "$L""
nosecret "$F"

# G/H: the module loads but is not armed (hash gate closed), and an armed module without a car BT address
for sc in G H; do
  X="$base/$sc"; setup "$X"
  mkdir -p "$X/eso/apps" "$X/shmem"
  printf 'fake-arm-binary\n' > "$X/eso/apps/btstack"
  mkdir -p "$X/w2/PhoneCustomer"
  printf 'stub-module\n' > "$X/w2/PhoneCustomer/libbtiap.so"
  printf '#!/bin/sh\n# stub wrapper\nexec /eso/bin/apps/btstack "$@"\n' > "$X/w2/PhoneCustomer/btstack"
  printf '#!/bin/sh\nexec sleep 300\n' > "$X/w2/iap2btd"
  chmod 755 "$X/w2/iap2btd" "$X/w2/PhoneCustomer/btstack"
  if [ "$sc" = G ]; then
    LINES='echo "[btiap] preload loaded into btstack"; echo "[btiap] HASH GATE CLOSED: btstack is not the pinned build; staying inert"'
  else
    LINES='echo "[btiap] preload loaded into btstack"; echo "[btiap] hash gate passed"; echo "[btiap] threads started (worker + rx pump)"'
  fi
  cat > "$X/bin/slay" <<SLAYEOF
#!/bin/sh
[ "\$1" = -f ] || exit 0
case "\$2" in
  btstack) { $LINES; } >> "$X/shmem/btiap.log";;
  *) kill "\$2" 2>/dev/null;;
esac
exit 0
SLAYEOF
  chmod 755 "$X/bin/slay"
  printf '  100 /mnt/app/armle/usr/sbin/mdnsd\n  300 /eso/bin/apps/btstack\n' > "$X/procs"
  run "$X" W2_SHMEM="$X/shmem" W2_ESOBIN="$X/eso" W2_BTIAP=1 W2_IAP2BTD=1 W2_WINDOW=6 W2_BDADDR_WAIT=4
  L="$X/w2/install.log"
  if [ "$sc" = G ]; then
    echo "-- G: preload loads but the hash gate is closed"
    check "G: not reported ACTIVE"                "! grep -q 'btiap: preload ACTIVE' '$L' && grep -q 'preload loaded but NOT armed' '$L'"
    check "G: iap2btd not started"                "! grep -q 'iap2btd started' '$L'"
  else
    echo "-- H: module armed but no car BT address"
    check "H: preload ACTIVE"                     "grep -q 'btiap: preload ACTIVE' '$L'"
    check "H: iap2btd skipped for unknown BT MAC" "grep -q 'iap2btd: skipped - car BT address unknown' '$L' && ! grep -q 'iap2btd started' '$L'"
    check "H: btstack address wait gave up cleanly" "grep -q 'bt: btstack did not report its address' '$L'"
  fi
  nosecret "$X"
done

echo "-- K: /var/bdaddr absent (trial-4 fact), no W2_BTMAC: the address comes from btstack via libbtiap's log line"
K="$base/K"; setup "$K"
mkdir -p "$K/eso/apps" "$K/shmem"
printf 'fake-arm-binary\n' > "$K/eso/apps/btstack"
mkdir -p "$K/w2/PhoneCustomer"
printf 'stub-module\n' > "$K/w2/PhoneCustomer/libbtiap.so"
printf '#!/bin/sh\n# stub wrapper\nexec /eso/bin/apps/btstack "$@"\n' > "$K/w2/PhoneCustomer/btstack"
# iap2btd stand-in: records its args and snapshots the start file the way iap2btd reads it at 0x4300
cat > "$K/w2/iap2btd" <<IEOF
#!/bin/sh
echo "\$@" > "$K/w2/iap2btd.args"
cat "$K/shmem/wcar_apch.txt" > "$K/apch_seen.txt" 2>/dev/null
i=0; while [ \$i -lt 60 ]; do [ -s "$K/shmem/wcar_start.txt" ] && { cp "$K/shmem/wcar_start.txt" "$K/start_seen.txt"; break; }; sleep 1; i=\$((i+1)); done
exec sleep 300
IEOF
chmod 755 "$K/w2/iap2btd" "$K/w2/PhoneCustomer/btstack"
cat > "$K/bin/slay" <<SLAYEOF
#!/bin/sh
[ "\$1" = -f ] || exit 0
case "\$2" in
  btstack) { echo "[btiap] preload loaded into btstack"; echo "[btiap] hash gate passed"; echo "[btiap] threads started (worker + rx pump)"; } >> "$K/shmem/btiap.log"
           ( sleep 5; echo "[+5.012] [btiap] local BD_ADDR 02:00:5E:00:B3:02 (bt+0x1b4c, HCI order reversed)" >> "$K/shmem/btiap.log"
             echo "[btiap] stack ready; registering iAP2 service" >> "$K/shmem/btiap.log"
             sleep 2; echo "[btiap] SDP record added (iAP2 UUID128, RFCOMM scn patched)" >> "$K/shmem/btiap.log"
             echo "[+7.040] [btiap] local name: VW BT 1234" >> "$K/shmem/btiap.log"
             while ! grep -q 'session start' "$K/w2/events.txt" 2>/dev/null; do sleep 1; done
             sleep 2; echo "[btiap] ev OPEN_IND -> accepted" >> "$K/shmem/btiap.log" ) &;;
  *) kill "\$2" 2>/dev/null;;
esac
exit 0
SLAYEOF
chmod 755 "$K/bin/slay"
printf '  100 /mnt/app/armle/usr/sbin/mdnsd\n  300 /eso/bin/apps/btstack\n' > "$K/procs"
run "$K" W2_SHMEM="$K/shmem" W2_ESOBIN="$K/eso" W2_BTIAP=1 W2_IAP2BTD=1 W2_WINDOW=6 W2_MEDIA=1
L="$K/w2/install.log"
check "K: /var/bdaddr absent logged"             "grep -q 'not present - car BT address undetermined' '$L'"
check "K: address taken from btstack after wait" "grep -q 'bt: using 02:00:5E:00:B3:02 (source btstack bt+0x1b4c (libbtiap), ~[0-9]*s after the arm)' '$L'"
check "K: Apple IE TLV 6 lower-case on air"      "grep -q '^HS_IE_apple=0xdd41.*0606' '$K/w2/hotspot.state.done' && grep -q '060602005e00b302\$' '$K/w2/hotspot.state.done'"
check "K: [bluetooth] mac in the armed cfg"      "grep -q '^mac=02:00:5E:00:B3:02\$' '$K/w2/iap2_run.cfg'"
check "K: iap2btd started with --btmac"          "grep -q -- '--btmac 02:00:5E:00:B3:02' '$K/w2/iap2btd.args'"
check "K: D-092 iap2btd gets --apch = the AP channel" "grep -q -- '--apch $K/shmem/wcar_apch.txt' '$K/w2/iap2btd.args' && grep -qx 36 '$K/apch_seen.txt' && [ ! -f '$K/shmem/wcar_apch.txt' ]"
check "K: iap2btd started with --start (D-058)"  "grep -q -- '--start $K/shmem/wcar_start.txt' '$K/w2/iap2btd.args'"
check "K: start file published"                  "grep -qx 'ip=fe80::0:5eff:fe00:b301' '$K/start_seen.txt' && grep -qx 'port=5100' '$K/start_seen.txt' && grep -qx 'deviceid=02:00:5E:00:B3:01' '$K/start_seen.txt' && grep -qx 'publickey=00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff' '$K/start_seen.txt' && grep -qx 'srcvers=320.17.3' '$K/start_seen.txt'"
check "K: uninstall removed the start file"      "[ ! -e '$K/shmem/wcar_start.txt' ]"
check "K: start data logged"                     "grep -q 'start: CarPlayStartSession data ready (ip=fe80::0:5eff:fe00:b301 port=5100 deviceid=02:00:5E:00:B3:01 pk 64 hex srcvers=320.17.3)' '$L'"
check "K: address resolved BEFORE the hotspot"   "python3 -c \"import sys;l=open('$L').read(); sys.exit(0 if l.index('bt: using 48:A9') < l.index('hotspot: uap0 now') else 1)\""
check "K: car BT name from btstack -> iap2btd"   "grep -q \"bt: car Bluetooth name from btstack: 'VW BT 1234'\" '$L' && grep -q -- '--name VW BT 1234' '$K/w2/iap2btd.args'"
check "K: pf rules inserted before the block"    "python3 -c \"import sys;l=open('$K/w2/pf_wcar.conf').read(); i=l.index('port { 5100, 47000:47031 }'); j=l.index('block in quick on '+chr(36)+'wlan_if from any to ('); sys.exit(0 if i < j and l.count('47000:47031')==2 else 1)\""
check "K: pf loaded filter-only (-R) and logged" "grep -q -- '^-R -f .*pf_wcar.conf' '$K/pfctl.calls' && grep -q 'pf: hotspot rules loaded' '$L'"
check "K: wcard_v2 got the -P port range"        "grep -q -- '-P 47000,47031' '$K/wcard_args.txt'"
check "K: BT stage file for the HMI popup"       "grep -q -- '-B .*wcar_bt_stage.txt' '$K/wcard_args.txt' && grep -q 'HMI stage: BT_LINK' '$K/w2/events.txt'"
check "K: media mode + decoder window passed"    "grep -q -- ' -X' '$K/wcard_args.txt' && grep -q -- '-G 800,480,8,0' '$K/wcard_args.txt' && grep -q 'hmi geometry: no ' '$L'"
check "K: D-089 main-audio take file passed"     "grep -q -- '-j .*wcar_audio.req' '$K/wcard_args.txt'"
check "K: not discoverable unless W2_BTDISC=1"    "! grep -q 'discoverable ARMED' '$L' && [ ! -f '$K/shmem/btiap.discoverable' ]"
check "K: connect_out off unless W2_BTOUT=1"     "! grep -q 'connect_out ARMED' '$L' && [ ! -f '$K/shmem/btiap.connect' ]"
check "K: uninstall reloaded the stock pf rules" "grep -q -- \"^-R -f $K/etc/pf.conf\" '$K/pfctl.calls' && grep -q 'pf: stock filter rules reloaded' '$L' && ! grep -q 47000 '$K/pf.live'"
nosecret "$K"

echo "-- I: uap0 comes back LATE after the btstack restart (reset_bt.sh in flight)"
I="$base/I"; setup "$I"
mkdir -p "$I/eso/apps" "$I/shmem"
printf 'fake-arm-binary\n' > "$I/eso/apps/btstack"
mkdir -p "$I/w2/PhoneCustomer"
printf 'stub-module\n' > "$I/w2/PhoneCustomer/libbtiap.so"
printf '#!/bin/sh\n# stub wrapper\nexec /eso/bin/apps/btstack "$@"\n' > "$I/w2/PhoneCustomer/btstack"
printf '#!/bin/sh\nexec sleep 300\n' > "$I/w2/iap2btd"
chmod 755 "$I/w2/iap2btd" "$I/w2/PhoneCustomer/btstack"
cat > "$I/bin/slay" <<SLAYEOF
#!/bin/sh
[ "\$1" = -f ] || exit 0
case "\$2" in
  btstack) { echo "[btiap] preload loaded into btstack"; echo "[btiap] hash gate passed"; echo "[btiap] threads started (worker + rx pump)"; } >> "$I/shmem/btiap.log"; ( sleep 15; : > "$I/uap0_up" ) &;;
  *) kill "\$2" 2>/dev/null;;
esac
exit 0
SLAYEOF
chmod 755 "$I/bin/slay"
printf '  100 /mnt/app/armle/usr/sbin/mdnsd\n  300 /eso/bin/apps/btstack\n' > "$I/procs"
rm -f "$I/uap0_up"
run "$I" UAP_DOWN_UNTIL="$I/uap0_up" W2_SHMEM="$I/shmem" W2_ESOBIN="$I/eso" W2_BTIAP=1 W2_IAP2BTD=1 W2_BTRESET_WAIT=30 W2_WINDOW=6 W2_BTMAC=AA:BB:CC:DD:EE:F2
L="$I/w2/install.log"
check "uap0 wait ran and recovered"             "grep -q 'uap0 back after' "$L""
check "5 GHz applied AFTER uap0 returned"       "python3 -c \"import sys;l=open('$L').read(); sys.exit(0 if l.index('uap0 back after') < l.index('hotspot: 5 GHz:') else 1)\""
check "preload ACTIVE despite the slow reset"   "grep -q 'btiap: preload ACTIVE' "$L""
nosecret "$I"

echo "-- I2: uap0 never returns -> clean abort, nothing left armed"
I2="$base/I2"; setup "$I2"
mkdir -p "$I2/eso/apps" "$I2/shmem"
printf 'fake-arm-binary\n' > "$I2/eso/apps/btstack"
mkdir -p "$I2/w2/PhoneCustomer"
printf 'stub-module\n' > "$I2/w2/PhoneCustomer/libbtiap.so"
printf '#!/bin/sh\n' > "$I2/w2/PhoneCustomer/btstack"; chmod 755 "$I2/w2/PhoneCustomer/btstack"
printf '  100 /mnt/app/armle/usr/sbin/mdnsd\n  300 /eso/bin/apps/btstack\n' > "$I2/procs"
run "$I2" UAP_DOWN_UNTIL="$I2/never" W2_SHMEM="$I2/shmem" W2_ESOBIN="$I2/eso" W2_BTIAP=1 W2_IAP2BTD=1 W2_BTRESET_WAIT=6 W2_WINDOW=6 W2_BTMAC=AA:BB:CC:DD:EE:F3
L="$I2/w2/install.log"
check "abort when uap0 stays dead"              "grep -q 'ABORT: uap0 never came back' "$L""
check "overlay + marker cleaned by the abort"   "[ ! -f "$I2/shmem/btiap.active" ] && [ ! -e "$I2/eso/PhoneCustomer/btstack" ]"
check "no hotspot.state left behind"            "[ ! -f "$I2/w2/hotspot.state" ]"
nosecret "$I2"

echo "-- J: mid-session hotspot wipe is RE-ASSERTED (O2)"
J="$base/J"; setup "$J"
mkdir -p "$J/eso/apps" "$J/shmem"
printf 'fake-arm-binary\n' > "$J/eso/apps/btstack"
mkdir -p "$J/w2/PhoneCustomer"
printf 'stub-module\n' > "$J/w2/PhoneCustomer/libbtiap.so"
printf '#!/bin/sh\n' > "$J/w2/PhoneCustomer/btstack"; chmod 755 "$J/w2/PhoneCustomer/btstack"
printf '#!/bin/sh\nexec sleep 300\n' > "$J/w2/iap2btd"; chmod 755 "$J/w2/iap2btd"
cat > "$J/bin/slay" <<SLAYEOF
#!/bin/sh
[ "\$1" = -f ] || exit 0
case "\$2" in
  btstack) { echo "[btiap] preload loaded into btstack"; echo "[btiap] hash gate passed"; echo "[btiap] threads started (worker + rx pump)"; } >> "$J/shmem/btiap.log";;
  *) kill "\$2" 2>/dev/null;;
esac
exit 0
SLAYEOF
chmod 755 "$J/bin/slay"
printf '  100 /mnt/app/armle/usr/sbin/mdnsd\n  300 /eso/bin/apps/btstack\n' > "$J/procs"
# mid-session: the AP is wiped back to stock channel 11 with no IEs (a reset_bt.sh effect)
( while ! grep -q 'session start' "$J/w2/events.txt" 2>/dev/null; do sleep 1; done
  sleep 3
  python3 - "$J/uap.json" <<'PEOF'
import json,sys; p=sys.argv[1]; s=json.load(open(p)); s["ch"]=11; s["ies"]=[]; json.dump(s,open(p,"w"))
PEOF
) &
JTL=$!
run "$J" W2_SHMEM="$J/shmem" W2_ESOBIN="$J/eso" W2_BTIAP=1 W2_IAP2BTD=1 W2_BTMAC=AA:BB:CC:DD:EE:F4 W2_WINDOW=100 W2_HSASSERT_MIN=0
wait $JTL 2>/dev/null
L="$J/w2/install.log"; E="$J/w2/events.txt"
check "drift detected"                          "grep -q 'hotspot channel drift: AP now on 11' "$E""
check "re-assert attempted"                     "grep -q 're-asserting armed config' "$E""
check "re-assert readback is the armed channel"  "grep -q 're-assert readback channel=36' "$E""
check "5 GHz re-applied during re-assert"       "grep -q '(re-)applying 5 GHz' "$L""
nosecret "$J"

echo "-- L: trial 11 diagnostics + engine breaker (btstack restarts twice while iap2btd runs)"
L="$base/L"; setup "$L"
mkdir -p "$L/eso/apps" "$L/shmem" "$L/dumps" "$L/w2/PhoneCustomer"
printf 'fake-arm-binary\n' > "$L/eso/apps/btstack"
printf 'stub-module\n' > "$L/w2/PhoneCustomer/libbtiap.so"
printf '#!/bin/sh\n' > "$L/w2/PhoneCustomer/btstack"; chmod 755 "$L/w2/PhoneCustomer/btstack"
printf '#!/bin/sh\nexec sleep 300\n' > "$L/w2/iap2btd"; chmod 755 "$L/w2/iap2btd"
printf '#!/bin/sh\necho "Jan 01 00:01:00 2 19 0 fake slog line"\n' > "$L/bin/sloginfo"; chmod 755 "$L/bin/sloginfo"
cat > "$L/bin/slay" <<SLAYEOF
#!/bin/sh
[ "\$1" = -f ] || exit 0
case "\$2" in
  btstack) { echo "[+0.001] [btiap] preload loaded into btstack"; echo "[+0.120] [btiap] hash gate passed"; echo "[+0.121] [btiap] threads started (worker + rx pump)"; } >> "$L/shmem/btiap.log";;
  *) kill "\$2" 2>/dev/null;;
esac
exit 0
SLAYEOF
chmod 755 "$L/bin/slay"
printf '  100 /mnt/app/armle/usr/sbin/mdnsd\n  300 /eso/bin/apps/btstack\n' > "$L/procs"
( while ! grep -q 'session start' "$L/w2/events.txt" 2>/dev/null; do sleep 1; done
  sleep 3; printf '  100 /mnt/app/armle/usr/sbin/mdnsd\n  301 /eso/bin/apps/btstack\n' > "$L/procs"
  printf 'core-bytes\n' > "$L/dumps/btstack.core"; printf 'other\n' > "$L/dumps/io-pkt.core"
  sleep 4; printf '  100 /mnt/app/armle/usr/sbin/mdnsd\n  302 /eso/bin/apps/btstack\n' > "$L/procs"
) &
LTL=$!
run "$L" W2_SHMEM="$L/shmem" W2_ESOBIN="$L/eso" W2_BTIAP=1 W2_IAP2BTD=1 W2_BTMAC=AA:BB:CC:DD:EE:F5 W2_BTNAME="VW BT 1" \
    W2_WINDOW=40 W2_HSASSERT_MIN=1000 W2_DUMPDIRS="$L/dumps"
wait $LTL 2>/dev/null
LL="$L/w2/install.log"; LE="$L/w2/events.txt"; LD="$L/w2/diag"
check "L: system log at start"                  "[ -s '$LD/slog_start.txt' ] && grep -q 'fake slog line' '$LD/slog_start.txt'"
check "L: system log at the first restart"      "[ -s '$LD/slog_restart1.txt' ] && grep -q '== restart 1' '$LD/restarts.txt'"
check "L: system log at the end"                "[ -s '$LD/slog_end.txt' ]"
check "L: btstack core copied (ours only)"      "ls '$LD'/dumps/btstack.core.* >/dev/null 2>&1 && ! ls '$LD'/dumps/io-pkt* >/dev/null 2>&1 && grep -q 'crash dump copied: btstack.core' '$LE'"
check "L: breaker fired after 2 restarts"       "grep -q 'breaker: btstack restarted 2 times while iap2btd ran' '$LE' && grep -q 'breaker: iap2btd stopped' '$LL'"
check "L: iap2btd no longer running"            "! kill -0 \$(cat '$L/w2/iap2btd.pid' 2>/dev/null) 2>/dev/null"
nosecret "$L"

echo "-- M: live AP runs the OTHER hotspot profile (trial 16) -> 0x5703 config carries the live SSID + passphrase"
LIVESECRET="LIVE-NOT-A-SECRET-88"
M="$base/M"; setup "$M"
run "$M" UAP_SSID=VW_WLAN_0000 UAP_PASS="$LIVESECRET" W2_WINDOW=6
ML="$M/w2/install.log"; MR="$M/w2/iap2_run.cfg"
check "M: run config names the live SSID"           "grep -qx 'SSID=VW_WLAN_0000' '$MR' && ! grep -q '^SSID=VW_WLAN_00b301' '$MR'"
check "M: run config carries the live passphrase"   "grep -qx 'Passphrase=$LIVESECRET' '$MR' && ! grep -q 'Passphrase=$SECRET' '$MR'"
check "M: exactly one SSID/Passphrase line, in [WiFi]" "[ \$(grep -c '^SSID=' '$MR') = 1 ] && [ \$(grep -c '^Passphrase=' '$MR') = 1 ] && awk '/^\\[/{s=\$0} /^SSID=/{print s}' '$MR' | grep -qx '\\[WiFi\\]'"
check "M: log says the SSID differs"                "grep -q 'ap: live SSID VW_WLAN_0000 differs from the packaged VW_WLAN_00b301' '$ML'"
check "M: log says the passphrase differs (no value)" "grep -q 'live passphrase read from the AP (DIFFERS' '$ML'"
check "M: live passphrase only in the run config"   "[ -z \"\$(grep -l '$LIVESECRET' '$M'/w2/* '$M/console.txt' 2>/dev/null | grep -v '/iap2_run\\.cfg\$')\" ]"
nosecret "$M"

echo "-- N: W2_5GHZ=0 with the stock hotspot STOPPED (every trial so far) -> started on the stock channel, stopped again"
N="$base/N"; setup "$N"
python3 - "$N/uap.json" <<'PYEOF'
import json,sys; json.dump({"ch": 11, "rates": ["0x82","0x84","0x8b","0x96","0xc","0x12","0x18","0x24","0x30","0x48","0x60","0x6c"],
  "bss": "stopped", "ies": [], "sta": [], "ssid": "VW_WLAN_0000", "pass": "DRYRUN-NOT-A-SECRET-77", "proto": "WPA2"}, open(sys.argv[1], "w"))
PYEOF
run "$N" W2_5GHZ=0 UAP_SSID=VW_WLAN_0000 W2_WINDOW=6
NL="$N/w2/install.log"; NR="$N/w2/iap2_run.cfg"
check "N: 5 GHz off, stock channel kept"          "grep -q 'hotspot: 5 GHz disabled (W2_5GHZ=0) - the AP stays on the stock channel 11' '$NL'"
check "N: stopped BSS started on the stock config" "grep -q 'hotspot: BSS was stopped - started it on the stock config: channel=11 band=2.4GHz bss started' '$NL'"
check "N: 0x5703 channel = 11, live SSID"          "grep -qx 'Channel=11' '$NR' && grep -qx 'SSID=VW_WLAN_0000' '$NR'"
check "N: Apple IE flags 22 (2.4 GHz)"             "grep -q '^HS_IE_apple=0xdd..00a0400000020022' '$N/w2/hotspot.state.done'"
check "N: protocol parsed from 'PROTOCOL = WPA2 '" "grep -q \"ap: live protocol 'WPA2'\" '$NL'"
check "N: uninstall stopped the BSS again"         "grep -q 'hotspot: stopping the BSS install started' '$NL' && python3 -c \"import json,sys; sys.exit(0 if json.load(open('$N/uap.json'))['bss']=='stopped' else 1)\""
check "N: diagnostics captured"                    "grep -q '== sys_cfg_bcast_ssid_ctl' '$N/w2/uap_security.txt'"
nosecret "$N"

labsetup() {   # $1 = dir: the stock read-only persistence reader stand-in
  printf '#!/bin/sh\necho "dumb_persistence_reader $1 $2: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 20"\n' > "$1/bin/preader"
  chmod 755 "$1/bin/preader"; mkdir -p "$1/shmem"
}

echo "-- P: D-092 5 GHz lab, the phone joins on step 2 (802.11d with our AU table)"
P="$base/P"; setup "$P"; labsetup "$P"
run "$P" W2_5GLAB=1 W2_5GLAB_STEP=3 UAP_JOIN=cc W2_PREADER="$P/bin/preader" W2_SHMEM="$P/shmem" W2_WINDOW=30
PL="$P/w2/install.log"; PE="$P/w2/events.txt"
check "P: radio dumps before (802.11d, tx power, BSS)" "grep -q 'State = enabled' '$P/w2/radio_before.txt' && grep -q 'Tx power = 9 dBm' '$P/w2/radio_before.txt' && grep -q 'BSS status = started' '$P/w2/radio_before.txt'"
check "P: D-093 no scan-channel/profile reads"   "! grep -qE '^(sys_cfg_scan_channels|sys_config|sys_cfg_2040_coex|sys_cfg_antenna_ctl)' '$P/uap.json.calls' && grep -q '^sys_info' '$P/uap.json.calls'"
check "P: each IE line once in install.log"       "[ \$(grep -c 'hotspot: IE apple set' '$PL') = \$(grep -c '^HS_IE_apple=' '$P/w2/hotspot.state.done') ]"
check "P: every lab command named in the log"    "grep -q 'lab: uaputl sys_cfg_80211d state 0' '$PL' && grep -q 'lab: uaputl sys_cfg_80211d state 1 country AU (in lab5g/)' '$PL'"
check "P: coding read via the read-only reader"  "grep -q 'dumb_persistence_reader 0 3221356628' '$P/w2/radio_coding.txt' && grep -q 'dumb_persistence_reader 0 1343753471' '$P/w2/radio_coding.txt'"
check "P: step 1 = 802.11d off on channel 36"    "grep -q 'hotspot: 5 GHz lab step 1 readback channel=36' '$PL' && grep -q 'State = disabled' '$P/w2/radio_lab1.txt'"
check "P: step 2 loaded our AU table"            "grep -q 'Country string = AU' '$P/w2/radio_lab2.txt' && grep -q 'lab step 2 readback: channel=36 band=5GHz bss started' '$PE'"
check "P: the join on step 2 is recorded"        "grep -q '5 GHz lab step 2: a station JOINED on channel 36 (STA 1)' '$PE' && grep -qx 'step=2' '$P/w2/lab5g_result.txt' && grep -q 'STA d6:28:44:01:ba:ee' '$P/w2/lab5g_sta_2.txt'"
check "P: screen lines: step 1, step 2, the join"  "grep -q '^STEP 1 of 5 now (3 s): country rules off, channel 36' '$P/w2/lab5g_screen.txt' && grep -q '^STEP 2 of 5 now (3 s): our country table, channel 36' '$P/w2/lab5g_screen.txt' && grep -q 'a phone JOINED the car.s Wi-Fi on step 2 (channel 36)' '$P/w2/lab5g_screen.txt'"
check "P: no further step after the join"        "! grep -q 'lab step 3' '$PL'"
check "P: no re-assert while the lab owns the AP" "! grep -q 're-asserting armed config' '$PE'"
check "P: uninstall: channel 11, 802.11d on, 9 dBm" "grep -q '802.11d re-enabled, tx power 9 dBm (5 GHz lab)' '$PL' && python3 -c \"import json;s=json.load(open('$P/uap.json'));assert s['ch']==11 and s['d11']==1 and s['txp']==9 and s['bss']=='started' and s['ies']==[],s\""
check "P: live channel file removed"             "[ ! -f '$P/shmem/wcar_apch.txt' ]"
nosecret "$P"

echo "-- Q: D-092 5 GHz lab, no station on any step -> stock 2.4 GHz again"
Q="$base/Q"; setup "$Q"; labsetup "$Q"
( while [ ! -f "$Q/w2/lab5g_result.txt" ]; do sleep 1; done; cp "$Q/shmem/wcar_apch.txt" "$Q/apch_fallback.txt" 2>/dev/null
  cp "$Q/uap.json" "$Q/uap_fallback.json" ) &
QTL=$!
run "$Q" W2_5GLAB=1 W2_5GLAB_STEP=3 UAP_JOIN=never W2_PREADER="$Q/bin/preader" W2_SHMEM="$Q/shmem" W2_WINDOW=70
kill $QTL 2>/dev/null
QL="$Q/w2/install.log"; QE="$Q/w2/events.txt"
check "Q: steps 2-5 ran"                         "grep -q 'lab step 2 readback: channel=36' '$QE' && grep -q 'lab step 3 readback: channel=36' '$QE' && grep -q 'lab step 4 readback: channel=149' '$QE' && grep -q 'lab step 5 readback: channel=36' '$QE'"
check "Q: step 3 = 20 MHz, step 5 = 14 dBm"      "grep -q 'lab step 3: 802.11d cc, channel 36 (20 MHz)' '$QE' && grep -q 'Tx power = 14 dBm' '$Q/w2/radio_lab5.txt'"
check "Q: screen lines: steps 1-5, then no step worked" "[ \$(grep -c '^STEP [1-5] of 5 now' '$Q/w2/lab5g_screen.txt') = 5 ] && tail -1 '$Q/w2/lab5g_screen.txt' | grep -q '^no step worked - back to 2.4 GHz (channel 11)'"
check "Q: fallback to the stock channel"         "grep -q 'no station on any step - back to the stock 2.4 GHz channel 11' '$QE' && grep -q 'fallback readback: channel=11 band=2.4GHz' '$QE' && grep -qx 'step=fallback' '$Q/w2/lab5g_result.txt'"
check "Q: 0x5703 channel file follows the fallback" "grep -qx 11 '$Q/apch_fallback.txt'"
check "Q: on air at the fallback: Apple IE 22 + IE 107 only" "python3 -c \"import json;s=json.load(open('$Q/uap_fallback.json'));b=sorted(x[1] for x in s['ies']);assert len(b)==2 and b[0]=='0x6b03000a01' and b[1][:4]=='0xdd' and b[1][6:22]=='00a0400000020022',b\""
check "Q: last Apple IE noted for uninstall = flags 22" "grep '^HS_IE_apple=' '$Q/w2/hotspot.state.done' | tail -1 | grep -q '^HS_IE_apple=0xdd..00a0400000020022'"
check "Q: uninstall left the stock state"        "python3 -c \"import json;s=json.load(open('$Q/uap.json'));assert s['ch']==11 and s['d11']==1 and s['txp']==9 and s['ies']==[],s\""
nosecret "$Q"

echo "-- R: D-093 lab, step 1's 802.11d-off command wedges the radio -> chip reset, retry, joined on step 1"
R="$base/R"; setup "$R"; labsetup "$R"
run "$R" W2_5GLAB=1 W2_5GLAB_STEP=3 W2_5GLAB_RADIOWAIT=30 UAP_WEDGE_ON="sys_cfg_80211d state 0" UAP_WEDGE_ONCE=1 UAP_RESET_S=6 \
    UAP_JOIN=off W2_PREADER="$R/bin/preader" W2_SHMEM="$R/shmem" W2_WINDOW=40
RL="$R/w2/install.log"; RE="$R/w2/events.txt"
check "R: the wedging command is named"          "grep -q \"5 GHz lab step 1: the radio stopped answering at 'sys_cfg_80211d state 0' - waiting for it\" '$RL'"
check "R: waited for the radio, then retried"    "grep -q '5 GHz lab: the radio answers again after ~[0-9]*s (step 1)' '$RL' && grep -q '5 GHz lab step 1: applied on the retry' '$RL'"
check "R: step 1 held on channel 36"             "grep -q 'hotspot: 5 GHz lab step 1 readback channel=36 band=5GHz, BSS started' '$RL' && grep -q 'AP channel for 0x5703 = 36' '$RL'"
check "R: the join on step 1 is recorded"        "grep -q '5 GHz lab step 1: a station JOINED on channel 36' '$RE' && grep -qx 'step=1' '$R/w2/lab5g_result.txt'"
check "R: Apple IE on air with flags 21"         "grep -q '^HS_IE_apple=0xdd..00a0400000020021' '$R/w2/hotspot.state.done'"
check "R: uninstall back to stock"               "python3 -c \"import json;s=json.load(open('$R/uap.json'));assert s['ch']==11 and s['d11']==1 and s['bss']=='started' and s['ies']==[],s\""
nosecret "$R"

echo "-- T: D-093 lab, a chip reset mid-step 2 (AP back on 2.4 GHz, the phone rejoins there) -> step re-applied, fallback"
T="$base/T"; setup "$T"; labsetup "$T"
( while ! grep -q 'lab step 2 readback: channel=36' "$T/w2/events.txt" 2>/dev/null; do sleep 1; done; sleep 2
  python3 - "$T/uap.json" <<'PYEOF2'
import json,sys; p=sys.argv[1]; s=json.load(open(p))
s.update({"ch": 11, "chmode": 4, "d11": 1, "cc": "", "txp": 9, "bss": "started", "ies": [], "sta": ["d6:28:44:01:ba:ee"],
          "rates": ["0x82","0x84","0x8b","0x96","0xc","0x12","0x18","0x24","0x30","0x48","0x60","0x6c"]})
json.dump(s, open(p, "w"))
PYEOF2
) &
TTL=$!
run "$T" W2_5GLAB=1 W2_5GLAB_STEP=10 UAP_JOIN=never UAP_STOP_CLEARS=1 W2_PREADER="$T/bin/preader" W2_SHMEM="$T/shmem" W2_WINDOW=120
kill $TTL 2>/dev/null
TL="$T/w2/install.log"; TE="$T/w2/events.txt"
check "T: the fall-back to 2.4 GHz was seen"     "grep -q '5 GHz lab step 2: the AP is back on channel 11 (chip reset?) - applying the step again' '$TE'"
check "T: step 2 applied again on 5 GHz"         "[ \$(grep -c 'lab step 2 readback: channel=36 band=5GHz bss started' '$TE') = 2 ]"
check "T: the 2.4 GHz station was not counted"   "! grep -q 'JOINED' '$TE' && grep -qx 'step=fallback' '$T/w2/lab5g_result.txt'"
check "T: steps 3-5 still ran, then the fallback" "grep -q 'lab step 5 readback: channel=36' '$TE' && grep -q 'fallback readback: channel=11 band=2.4GHz' '$TE'"
check "T: uninstall back to stock"               "python3 -c \"import json;s=json.load(open('$T/uap.json'));assert s['ch']==11 and s['d11']==1 and s['ies']==[],s\""
nosecret "$T"

echo "-- U: D-093 lab, the stock AP already runs on 5 GHz (after the coding change) -> dumps, step=stock, nothing moved"
U="$base/U"; setup "$U"; labsetup "$U"
python3 - "$U/uap.json" <<'PYEOF2'
import json,sys; json.dump({"ch": 36, "rates": ["0x8c","0x12","0x98","0x24","0xb0","0x48","0x60","0x6c"], "bss": "started",
  "ies": [], "sta": [], "ssid": "VW_WLAN_00b301", "pass": "DRYRUN-NOT-A-SECRET-77", "proto": "WPA2",
  "d11": 1, "cc": "", "txp": 8, "chmode": 2}, open(sys.argv[1], "w"))
PYEOF2
( while [ ! -f "$U/w2/events.txt" ]; do sleep 1; done; cp "$U/shmem/wcar_apch.txt" "$U/apch_seen.txt" 2>/dev/null ) &
UTL=$!
run "$U" W2_5GLAB=1 W2_PREADER="$U/bin/preader" W2_SHMEM="$U/shmem" W2_WINDOW=6
kill $UTL 2>/dev/null
UL="$U/w2/install.log"
check "U: says the stock AP is already on 5 GHz"  "grep -q 'hotspot: 5 GHz lab: the stock AP already runs on channel 36 (5GHz) - nothing to try' '$UL'"
check "U: dumps written, result step=stock"      "grep -q 'Channel = 36' '$U/w2/radio_before.txt' && grep -q 'dumb_persistence_reader 0 3221356628' '$U/w2/radio_coding.txt' && grep -q '^step=stock' '$U/w2/lab5g_result.txt'"
check "U: no lab step, no ladder, no move"       "! grep -q 'lab step' '$UL' && [ ! -f '$U/w2/lab5g.pid' ] && ! grep -qE '^(bss_stop|sys_cfg_channel_ext [0-9]|sys_cfg_80211d state)' '$U/uap.json.calls'"
check "U: 0x5703 + run config name channel 36"   "grep -qx 'Channel=36' '$U/w2/iap2_run.cfg' && grep -qx 36 '$U/apch_seen.txt'"
check "U: Apple IE flags 21, AP still on 36"     "grep -q '^HS_IE_apple=0xdd..00a0400000020021' '$U/w2/hotspot.state.done' && python3 -c \"import json;s=json.load(open('$U/uap.json'));assert s['ch']==36 and s['ies']==[],s\""
nosecret "$U"

echo "-- V: D-093 lab in car mode: the green menu stays on screen until the lab is over"
V="$base/V"; setup "$V"; labsetup "$V"
run "$V" W2_FOREGROUND=0 W2_5GLAB=1 W2_5GLAB_STEP=3 UAP_JOIN=never W2_PREADER="$V/bin/preader" W2_SHMEM="$V/shmem" W2_WINDOW=90
VC="$V/console.txt"
check "V: says the lab runs, how long, what ends it" "grep -q '>>> 5 GHz LAB RUNNING - stay in the car' '$VC' && grep -q \"over only when this screen says '5 GHz LAB FINISHED'\" '$VC'"
check "V: every step shown on screen"            "[ \$(grep -c '^STEP [1-5] of 5 now' '$VC') = 5 ] && grep -q '^no step worked - back to 2.4 GHz' '$VC'"
check "V: FINISHED before 'can be left'"         "python3 -c \"import sys;c=open('$VC').read();a=c.find('>>> 5 GHz LAB FINISHED: no step worked');b=c.find('The green menu can be left');sys.exit(0 if 0<=a<b else 1)\""
check "V: the ladder had ended when it returned"  "grep -qx 'step=fallback' '$V/w2/lab5g_result.txt' && ! kill -0 \$(cat '$V/w2/lab5g.pid' 2>/dev/null) 2>/dev/null"
w=0; while [ ! -f "$V/w2/hotspot.state.done" ] && [ "$w" -lt 200 ]; do sleep 2; w=$((w+2)); done
check "V: the background session ended, stock state" "[ -f '$V/w2/hotspot.state.done' ] && python3 -c \"import json;s=json.load(open('$V/uap.json'));assert s['ch']==11 and s['d11']==1 and s['ies']==[],s\""
nosecret "$V"

echo "-- X: D-098 2.4 GHz tuning + TCP settings, D-099 permanent mode (daemon death ends the script)"
X="$base/X"; setup "$X"
cat > "$X/bin/sysctl" <<XEOF
#!/bin/sh
f="$X/sysctl.db"; [ -f "\$f" ] || printf 'kern.sbmax=262144\nnet.inet.tcp.ack_on_push=0\nnet.inet.tcp.delack_ticks=23\n' > "\$f"
case "\$1" in -n) sed -n "s/^\$2=//p" "\$f";; -w) k="\${2%%=*}"; grep -v "^\$k=" "\$f" > "\$f.t"; echo "\$2" >> "\$f.t"; mv "\$f.t" "\$f";; esac
XEOF
chmod 755 "$X/bin/sysctl"
sed -i.bak 's/^exec sleep 1000/sleep 4; exit 3/' "$X/w2/wcard_v2"; rm -f "$X/w2/wcar_selftest"
( w=0; while [ ! -f "$X/wcard_args.txt" ] && [ $w -lt 60 ]; do sleep 1; w=$((w+1)); done; cp "$X/uap.json" "$X/uap_seen.json"; cp "$X/sysctl.db" "$X/sysctl_seen.db" ) &
run "$X" W2_5GHZ=0 W2_24TUNE=1 W2_PERM=1 W2_WINDOW=600 W2_SYSCTL="$X/bin/sysctl"
XL="$X/w2/install.log"
check "X: 20 MHz at 15 dBm on the stock channel"  "python3 -c \"import json;s=json.load(open('$X/uap_seen.json'));assert s['ch']==11 and s['txp']==15 and s['chmode']==0 and s['bss']=='started',s\""
check "X: acknowledgements at once while it runs" "grep -qx 'net.inet.tcp.delack_ticks=1' '$X/sysctl_seen.db' && grep -qx 'net.inet.tcp.ack_on_push=1' '$X/sysctl_seen.db' && grep -qx 'kern.sbmax=1048576' '$X/sysctl_seen.db'"
check "X: the daemon's death ended the session"   "grep -q 'daemon exited after' '$XL' && grep -q 'window over; cleaning up' '$XL'"
check "X: power and TCP settings stock again"     "python3 -c \"import json;s=json.load(open('$X/uap.json'));assert s['ch']==11 and s['txp']==9 and s['ies']==[],s\" && grep -qx 'net.inet.tcp.delack_ticks=23' '$X/sysctl.db' && grep -qx 'kern.sbmax=262144' '$X/sysctl.db'"
check "X: no self-test, no evidence copies"       "grep -q 'at install time' '$X/w2/selftest.out' && [ ! -f '$X/w2/diag.txt' ]"
nosecret "$X"

echo "-- Y: D-101 directions over the cable: linked, idempotent, a foreign launcher left alone, removed, off"
Y="$base/Y"; setup "$Y"; mkdir -p "$Y/eso/apps" "$Y/shmem"
WN="$here/../wired-cluster-nav"; cp "$WN/mm-ipod.sh" "$WN/bin/libwirednav.so" "$Y/w2/"
printf '#!/bin/sh\necho "stock pre=$LD_PRELOAD args=$*"\n' > "$Y/stock"; chmod 755 "$Y/stock"
timeline "$Y" & TL=$!
run "$Y" W2_ESOBIN="$Y/eso" W2_RGWDIR="$Y/ram/rgw" W2_SHMEM="$Y/shmem" W2_WINDOW=30
wait $TL 2>/dev/null
L="$Y/w2/install.log"
check "armed" "grep -q 'wirednav: armed for the next plug-in' '$L' && [ -f '$Y/ram/rgw/libwirednav.so' ]"
check "a log copy with the route message redacted" "grep -q '<bytes redacted>' '$Y'/w2/iap2*.log && grep -q '5201. RouteGuidanceUpdate' '$Y'/w2/iap2*.log"
check "uninstall removed the link" "[ ! -e '$Y/eso/apps/mm-ipod' ] && grep -q 'wirednav: link removed' '$L' && [ ! -e '$Y/shmem/wcar_rgw.off' ]"
sed 's/^exec /echo "pre=$LD_PRELOAD"; unset LD_PRELOAD; exec /' "$WN/mm-ipod.sh" > "$Y/show.sh"
show() { WN_LIB="$1" WN_SHMEM="$Y/shmem" WN_STOCK="$Y/stock" "$SHELL_UNDER_TEST" "$Y/show.sh" -d "iap2,a=1" "x y"; }
check "launcher: library loaded, arguments unchanged" "show '$Y/ram/rgw/libwirednav.so' | grep -q '^pre=$Y/ram/rgw/libwirednav.so\$' && show '$Y/ram/rgw/libwirednav.so' | grep -q 'args=-d iap2,a=1 x y\$'"
check "launcher: library gone = stock" "show '$Y/none.so' | grep -q '^pre=\$'"
: > "$Y/shmem/wcar_rgw.off"
check "launcher: refused earlier = stock" "show '$Y/ram/rgw/libwirednav.so' | grep -q '^pre=\$'"
printf '#!/bin/sh\n# somebody else\n' > "$Y/eso/apps/mm-ipod"
run "$Y" W2_ESOBIN="$Y/eso" W2_RGWDIR="$Y/ram/rgw" W2_SHMEM="$Y/shmem" W2_WINDOW=3
check "a foreign launcher is left alone" "grep -q 'is not ours - left alone' '$L' && grep -q 'somebody else' '$Y/eso/apps/mm-ipod'"
rm -f "$Y/eso/apps/mm-ipod"
run "$Y" W2_ESOBIN="$Y/eso" W2_RGWDIR="$Y/ram/rgw" W2_SHMEM="$Y/shmem" W2_WINDOW=3 W2_WIREDNAV=0
check "W2_WIREDNAV=0: nothing linked" "grep -q 'wirednav: off' '$L' && [ ! -e '$Y/eso/apps/mm-ipod' ]"
nosecret "$Y"

echo "== $SHELL_UNDER_TEST: $fails failure(s)"
[ "$fails" = 0 ] && rm -rf "$base"
exit "$fails"
