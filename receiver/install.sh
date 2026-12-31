#!/bin/sh
# wcard v2.2 on-car session. RAM-ONLY: nothing persistent is written to the unit.
#   - /etc/mm/iap2.cfg is shadowed by a procnto path overlay (pmlink) that vanishes at reboot
#   - the hotspot changes (channel, rates, custom IEs) live in the Wi-Fi firmware's RAM; the stock
#     start-ap.sh flow re-creates the AP from its own config at the next boot, and uninstall.sh reverts them
#   - the daemon runs from the SD card; logs, status and the identity file are on the SD
# Invoked by custom.sh when wcar/on/w2 exists:   sh install.sh <sd>/wcar/w2
# Tunables (defaults below; tools/prepare_oncar_sd.sh --w2-trial writes wcar/w2/trial.env, add lines there to change):
#   W2_WINDOW=s           how long the session stays up (default 1200)
#   W2_ADVERTISE=1        register _airplay._tcp on uap0 (the phone finds the daemon by it)
#   W2_CTRLINT=1          browse the phone's _carplay-ctrl._tcp and send /ctrl-int/1/connect
#   W2_MFI=1              answer /auth-setup through the unit's own MFi-SAP (stock libairplay)
#   W2_RECEIVER=0         also start the stock receiver on :5000
#   W2_VERBOSE=0          hex-dump request bodies
#   W2_NAME="MIB2 K4525"  Bonjour instance name;  W2_DISPLAY="800 480" /info display size
#   W2_SELFTEST_MAX=300   seconds before the self-test gate is declared hung
#   W2_FOREGROUND=0       1 = keep the green-menu script busy for the whole window
# Hotspot / identification (v2.2, trial 4):
#   W2_5GHZ=1             move uap0 to W2_CHANNEL (36) with A-band rates: bss_stop -> channel/rates -> bss_start;
#                         falls back to the original channel if the BSS does not come back on 5 GHz
#   W2_CHANNEL=36         target 5 GHz channel (non-DFS: 36/40/44/48/149..161)
#   W2_5GLAB=0            D-092 5 GHz lab (needs W2_5GHZ=1): read-only radio + coding dumps (radio_*.txt), then a
#                         ladder of 5 GHz configurations, W2_5GLAB_STEP s each (default 90): 1 = 802.11d off, ch 36
#                         40 MHz; 2 = 802.11d with our own W2_5GLAB_CC (AU) table incl. 36-48/149-165 (lab5g/config/
#                         80211d_domain.conf), ch 36 40 MHz; 3 = the same at 20 MHz; 4 = 802.11d off, ch 149 20 MHz;
#                         5 = 802.11d off, ch 36 20 MHz, tx power W2_5GLAB_TXP (14 dBm). A station joining (the phone
#                         auto-joins the known network) stops the ladder on that step; none = back to the stock
#                         2.4 GHz channel. Hotspot re-assert is off while the lab owns the AP. RAM-only, as everything.
#                         D-093 (trial 42): only reads proven harmless here; a step the radio stops taking (a chip
#                         reset) is retried once after the radio answers again (W2_5GLAB_RADIOWAIT s, default 120), a
#                         step the AP falls back from is applied again once; a join counts only on 5 GHz.
#                         W2_5GLAB_WATCH=1: the green-menu script stays on screen until the lab ends (each step, then
#                         "5 GHz LAB FINISHED: ..."; W2_5GLAB_WATCHMAX s at most, default 900); 0 = return at once.
#   W2_APPLEIE=1          Apple device IE (221, 00:A0:40 type 0) on beacon + probe resp + (re)assoc resp
#   W2_IE107=1            Interworking IE 107, venue Vehicular/Automobile (0x0A/0x01)
#   W2_IE_MASK=0x12a      management subtype mask (bit 8 beacon, 5 probe resp, 3 reassoc resp, 1 assoc resp)
#   W2_IE_FLAGS=          Apple IE flags byte; empty = LIVI rule: 21 on 5 GHz, 22 on 2.4 GHz
#   W2_IE_TLVS=<hex>      Apple IE TLVs 1/2/3 (name/manufacturer/model); default = the iAP2 identification values
#   W2_BT=1               car Bluetooth address -> Apple IE TLV 6 and an iap2.cfg [bluetooth] section
#   W2_BTMAC=             set it (AA:BB:CC:DD:EE:FF) to skip detection; detection reads /var/bdaddr (read-only), and,
#                         when that file is absent (trial 4: it does not exist on this unit) and W2_BTIAP=1 armed the
#                         module, the controller's own address that libbtiap logs from btstack (bt+0x1b4c)
#   W2_BTORDER=rev        /var/bdaddr byte order: rev = file holds the address LSB first (HCI order, INFERENCE), fwd = as is
#   W2_BDADDR_WAIT=60     max seconds to wait for libbtiap's "local BD_ADDR" line after the btstack restart
#   W2_BTCFG=1            write the [bluetooth] section into the armed iap2.cfg (needs a determined address)
#   W2_IDENT=0            1 = [ident] recvmsgs=0x4E0D,0x4E0E in the stock driver's config (trial 4 only: watch the phone's
#                         wireless offer over the cable). D-101: the stock driver knows neither message and loses one of
#                         its 3 receive buffers for each, so never leave it on.
#   W2_WIREDNAV=1         D-101: CarPlay directions on the cluster over the cable: RAM link /eso/bin/apps/mm-ipod -> a wrapper
#                         that starts the stock mm-ipod with libwirednav.so. Works from the next plug-in. 0 = off
# iAP2 over Bluetooth (handoff PIECEs 1+2, DEFAULT OFF - enable deliberately):
#   W2_BTIAP=0            1 = preload libbtiap.so into btstack (RAM overlay + marker + btstack restart; BT calls/audio
#                         drop for a few seconds). Adds the iAP2 SDP record + RFCOMM server channel via the stock Blue SDK
#                         and bridges the payload to /dev/shmem/wcar_iap2_bt. The module hash-gates itself (dd80ce8f...).
#                         ARMED FIRST: the btstack restart runs the stock /eso/bin/reset_bt.sh which destroys and rebuilds
#                         uap0, so this must happen BEFORE the hotspot configuration below (trial-5 blocker O1).
#   W2_BTDISC=0           1 = libbtiap makes the car discoverable (HCI scan 0x03, re-asserted ~5 s until a phone opens
#                         the iAP2 link; the stock unit only ever asserts page scan). Needs W2_BTIAP=1. D-041.
#   W2_IAP2BTD=0          1 = start iap2btd (needs W2_BTIAP=1 and a determined car BT address): the iAP2 engine over
#                         that bridge, MFi via the unit's genuine auth chip on /dev/i2c8 (guarded: never while stock
#                         mm-ipod runs).
#   W2_IAP2AIR=0          D-071: 1 = start a SECOND iap2btd with --tunnel: the iAP2 engine behind wcard_v2's iAP relay
#                         socket $SHMEM/wcar_iap2_air (wcard_v2 -Y; the phone moves iAP2 into the CarPlay session with
#                         disableBluetooth). Per relay connection a fresh LIVI-profile session (identification + MFi auth
#                         again). Needs a determined car BT address (the identification carries it, as LIVI's does). Both
#                         instances then share the auth chip through --mfi-lock $SHMEM/wcar_mfi.lock. Log
#                         wcar/w2/iap2btd_tun.log ("[tun] " lines), status $SHMEM/wcar_tun.txt (src=tun).
#                         W2_IAP2AIR_START=1 also lets it answer a 0x4300 over the tunnel (LIVI does; 0 = never declares 4300/4301).
#   W2_PACE=1             D-073: screen frames handed to the decoder at the phone's frame time (header NTP mapped to our
#                         clock, as stock does; smooths Wi-Fi jitter); 0 = each frame at once (2.16 behaviour)
#   W2_AUDIOINFO=livi     D-080: /info audioLatencies/audioFormats as LIVI (8 latencies, PCM 0xC3FC/0x4154); stock = pre-2.21
#   W2_KEEPALIVE=livi     D-081: /info keepAliveLowPower/keepAliveSendStatsAsBody false/false as LIVI; mib3 = true/true (2.11-2.21);
#                         stats = false/true: the phone reports its own link estimate once a second ("phone link:", D-098)
#   W2_OPUS=1             D-082: /info offers Opus on the voice/alert outputs as MIB3/LIVI/DiPlay (libopus-decoded on the
#                         unit); 0 = the 2.22 PCM-only entries
#   W2_OPUSIN=1           D-084: /info offers Opus on the default/telephony/speechRecognition microphone INPUTS as LIVI,
#                         DiPlay and MIB3 (CELT-only encoder on the unit; DiPlay PR 468: PCM-only inputs = no audio stream
#                         over Wi-Fi); 0 = the 2.24 PCM-only inputs
#   W2_AUDIO102=1         D-081: /info offers stream 102 media AAC-LC 48 kHz (wireless CarPlay music; Helix-decoded on the
#                         unit into the stock main output); 0 = the 2.21 entries (no 102)
#   W2_WIRE=parity        D-083: one receiver version everywhere (RTSP Server = srcvers), plain RECORD reply, LIVI's /info key
#                         set and latencies (all 0, 102 default); legacy = the 2.23 details (Server 320.17.3, Audio-Latency,
#                         macAddress/pi/pk/firmwareRevision/hardwareRevision/nightMode/limitedUI/txtAirPlay, our latencies)
#   W2_FPS=30             D-075: /info maxFPS the phone may send at: 30 (stock wired value) or 60 (experiment)
#   W2_GPS=1              D-079: the tunnel iap2btd sends the car's position (FFFB NMEA) when the phone asks (0 = off)
#   W2_RG=1               D-079: the tunnel iap2btd subscribes to route guidance (5200) -> $SHMEM/wcar_rg.txt (0 = off)
#   W2_COMM=1             D-090: the tunnel iap2btd subscribes the phone's communications updates (4157) -> carrier
#                         name + signal in $SHMEM/wcar_comm.txt; stage H shows them on the cluster's phone screen (0 = off)
#   W2_24TUNE=0           D-098: 1 = with W2_5GHZ=0: AP 20 MHz wide at W2_24TXP (15) dBm instead of 40 MHz at 8 dBm
#   W2_TCP=1              D-098: immediate TCP acknowledgements when the unit has sysctl (stock: up to ~190 ms late, INFERENCE
#                         from sibling units); the old values are saved and put back by uninstall.sh (0 = leave them)
#   W2_PERM=0             D-099: 1 = the permanent install (perm/boot.sh): payload verified at install time, so no 55 s
#                         self-test; no evidence copies; the script returns when the daemon dies (the supervisor restarts it)
#   W2_TEL=1              D-097: calls + recents from the phone, dial/answer/hang-up from the cluster (0 = off)
#   W2_NIGHT=1            D-079: day/night from stage H ($SHMEM/wcar_night.txt) -> /info nightMode + setNightMode (0 = off)
#   W2_NAV=1              D-079: car-navigation turn-by-turn requests from stage H ($SHMEM/wcar_nav.req) -> changeModes
#   W2_AUDTAKE=1          D-089: stage H's main-audio take ($SHMEM/wcar_audio.req) -> changeModes: when the user picks
#                         another car source while CarPlay music plays, the phone is told the car took the main audio (it
#                         pauses; a play in CarPlay takes it back), as stock takeMainAudio (0 = off)
#   W2_BTCLOSE=0          D-078: 1 = on disableBluetooth wcard_v2 writes $SHMEM/wcar_btclose.req and libbtiap closes its
#                         iAP2 RFCOMM link to the phone (RF_CloseChannel 0x277410) until the session ends
#   W2_BTOUT=0            OI-1 (D-088): 1 = arm the accessory-initiated iAP2 connect (writes $SHMEM/btiap.connect, the
#                         wrapper then sets BTIAP_CONNECT=1). libbtiap pages the paired phone, SDP-queries its …cafe
#                         record and opens the RFCOMM client channel when stage H writes
#                         $SHMEM/wcar_btconnect.req (one line, 12 hex digits, phone BD_ADDR display order).
#                         Needs W2_BTIAP=1. Rollback: 0 here, or delete the marker + restart btstack.
#   W2_OEM=1              D-073: the CarPlay OEM app tile: W2_OEM_LABEL (Volkswagen, no spaces) + W2_OEM_ICON
#                         (/etc/eso/media/carplay_oemicon.png = stock dio_manager.json oem.iconPath); 0 = no OEM keys.
#                         W2_OEM_FORM=stock (legacy oemIcon, as the stock receiver) | livi (oemIcons array, trial 28).
#                         D-073 W2_NOWPLAYING=1 (default): the tunnel instance declares + subscribes Now Playing (5000/5001,
#                         LIVI bringup) and writes the phone's title/artist to $SHMEM/wcar_np.txt for stage H (cluster).
#                         The Bluetooth instance's identification stays exactly as in trial 27.
#   W2_BTNAME=            the car's Bluetooth name exactly as the iPhone lists it; used as the iAP2 identification Name
#                         (should equal the name in the car's EIR). Empty = read from btstack by libbtiap (2026-10-13,
#                         waits up to W2_BTNAME_WAIT=30 s); if that fails, iap2btd's default "Volkswagen"
#   W2_BTRESET_WAIT=75    max seconds to wait for uap0 to answer uaputl again after the btstack restart (reset_bt.sh)
#   W2_SCREEN_WIN=        "w h x y": the decoder window (media mode; default "800 480 8 0" = the stage-H1 canvas; a stage-H2
#                         /dev/shmem/wcar_hmi.txt overrides it inside wcard_v2) -> -G
#   W2_BREAKER=2          trial 11: stop iap2btd after this many btstack restarts while it runs (0 = never); the module,
#                         discoverability and the rest of the session stay up (engine-off mode)
#   W2_DIAG=1             trial 11: the unit's own system log (sloginfo) at start / every 60 s / each btstack restart /
#                         end, and any btstack/iap2btd/wcard core dumps the unit's dumper wrote, copied into wcar/w2/diag
#   W2_HSASSERT=1         1 = re-assert the armed hotspot config when a mid-session BT CHIP ERROR reset or the stock
#                         Wi-Fi manager wipes it (channel drift >= 2 checks, or a btstack restart; at most once per
#                         W2_HSASSERT_MIN seconds). 0 = only log the drift, as before (trial 4 behaviour).
export PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/sbin:/mnt/app/armle/usr/bin:/mnt/app/armle/usr/sbin:/armle/usr/sbin:/eso/bin:$PATH
export LD_LIBRARY_PATH=/lib:/mnt/app/root/lib-target:/eso/lib:/mnt/app/usr/lib:/mnt/app/armle/lib:/mnt/app/armle/lib/dll:/mnt/app/armle/usr/lib
W2="${1:-$(dirname "$0")}"
[ -f "$W2/trial.env" ] && . "$W2/trial.env"
STOCK="${W2_STOCK:-/etc/mm/iap2.cfg}"     # override only for the host dry run
LOG="$W2/install.log"
WINDOW="${W2_WINDOW:-1200}"
SELFTEST_MAX="${W2_SELFTEST_MAX:-300}"
STATUS="${W2_STATUS:-/dev/shmem/wcar_status.txt}"   # RAM file a later HMI reader polls
IAP2LOG="${W2_IAP2LOG:-/dev/shmem/iap2.log}"    # stock driver log (override only for the host dry run)
# the N of uaputl's "Number of STA = N" (D-098: this unit has no tr, so the old `tr -dc` always gave 0)
sta_count() {
  _n=$(echo "$1" | sed -n 's/.*[Ss][Tt][Aa] *= *\([0-9][0-9]*\).*/\1/p')
  echo "${_n:-0}"
}
# D-078 privacy: in wired sessions the stock driver log carries the car's position (LocationInformation
# "NMEASentence: $GPGGA,..."). Every copy to the card goes through this filter; nothing else in the log changes.
log_redacted() {
  sed -e 's/NMEASentence.*/NMEASentence: <position redacted>/' -e 's/[$]G[A-Z][A-Z][A-Z][A-Z],.*/<NMEA redacted>/' \
      -e 's/[$]PA[A-Z][A-Z][A-Z],.*/<NMEA redacted>/' \
      -e 's/^ *[0-9A-F][0-9A-F]\( [0-9A-F][0-9A-F]\)*)* *$/<bytes redacted>/' "$1" > "$2" 2>/dev/null   # D-101: road names, in hex
}
MDNSD_RUN="${W2_MDNSD_RUN:-/var/run/mdnsd}"     # factory mdnsd socket dir (override only for the host dry run)
MDNSD_BIN="${W2_MDNSD_BIN:-/mnt/app/armle/usr/sbin/mdnsd}"
BDADDR="${W2_BDADDR:-/var/bdaddr}"              # btstack's persisted BT address, 6 raw bytes (only ever read)
UAPUTL="${W2_UAPUTL:-uaputl}"
IFCONFIG="${W2_IFCONFIG:-ifconfig}"            # overridable like uaputl (the host dry run's PATH has a real ifconfig)
OD="${W2_OD:-od}"                                # override only for the host dry run
RUNCFG="$W2/iap2_run.cfg"                       # what the overlay serves: iap2.cfg + actual channel (+ [bluetooth])
HS="$W2/hotspot.state"                          # what uninstall.sh must revert (written before each change)
log() { echo "$*"; echo "$*" >> "$LOG"; }

log "== wcard v2.6 install $(date 2>/dev/null)"
[ -f "$W2/trial.env" ] && log "trial.env loaded"
for f in wcard_v2 wcar_selftest pmlink iap2.cfg uninstall.sh; do
  [ "$f" = wcar_selftest ] && [ "${W2_PERM:-0}" = 1 ] && continue
  [ -f "$W2/$f" ] || { log "ABORT: $W2/$f missing (nothing changed)"; exit 1; }
done
chmod 755 "$W2/wcard_v2" "$W2/wcar_selftest" "$W2/cablequiet" "$W2/pmlink" 2>/dev/null

# the staged config must carry the owner's real values; never echo them
if grep -q 'PASTE_' "$W2/iap2.cfg"; then log "ABORT: iap2.cfg still has PASTE_ placeholders (nothing changed)"; exit 1; fi
grep -q '^SSID=.' "$W2/iap2.cfg" && grep -q '^Passphrase=.' "$W2/iap2.cfg" \
  || { log "ABORT: iap2.cfg lacks SSID=/Passphrase= (nothing changed)"; exit 1; }
log "config check ok (credentials present, not printed)"

# gate 1: crypto + pairing + session self-tests on THIS unit, bounded and watched
log "self-test gate (max ${SELFTEST_MAX}s) ..."
SP=""; t=0
if [ "${W2_PERM:-0}" = 1 ]; then echo 'ARM_SELFTEST ALL PASS (at install time)' > "$W2/selftest.out"
else "$W2/wcar_selftest" > "$W2/selftest.out" 2>&1 & SP=$!; fi
while [ -n "$SP" ] && kill -0 "$SP" 2>/dev/null; do
  sleep 5; t=$((t+5))
  if [ "$t" -ge "$SELFTEST_MAX" ]; then
    slay -f "$SP" 2>/dev/null; kill -9 "$SP" 2>/dev/null
    log "ABORT: self-test still running after ${SELFTEST_MAX}s - see selftest.out (nothing changed)"; exit 1
  fi
done
if ! grep -q 'ARM_SELFTEST ALL PASS' "$W2/selftest.out"; then
  log "ABORT: on-unit self-test did not pass - see selftest.out (nothing changed)"; exit 1
fi
log "on-unit self-test: ALL PASS in ~${t}s"
grep '^TIMING' "$W2/selftest.out" >> "$LOG" 2>/dev/null
"$W2/wcard_v2" -t -l "$W2/kat.log" || { log "ABORT: known-answer check failed (nothing changed)"; exit 1; }
log "known-answer check: pass"

# gate 2: stock config must exist so the overlay replaces something real
[ -f "$STOCK" ] || { log "ABORT: $STOCK not found (nothing changed)"; exit 1; }

# ---------------------------------------------------------------------------------------------------------------
# helpers: shell builtins + grep/sed/cp/ls only (no printf/od/awk on the unit)
uap() { "$UAPUTL" -i uap0 "$@"; }
hexdig() { case "$1" in 10) echo a;; 11) echo b;; 12) echo c;; 13) echo d;; 14) echo e;; 15) echo f;; *) echo "$1";; esac; }
hexbyte() { echo "$(hexdig $(($1 / 16)))$(hexdig $(($1 % 16)))"; }
ASCII=' !"#$%&'"'"'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\]^_`abcdefghijklmnopqrstuvwxyz{|}~'
chhex() {   # one printable character -> 2 hex digits
  case "$ASCII" in *"$1"*) ;; *) return 1;; esac
  p="${ASCII%%"$1"*}"; hexbyte $((32 + ${#p}))
}
sedl_hex() {   # `sed -n l` rendering of a binary file ($1) -> hex string of its bytes; fails on anything odd
  hx=""; first=1
  while IFS= read -r line; do
    [ "$first" = 1 ] || hx="${hx}0a"; first=0
    line="${line%\$}"
    while [ -n "$line" ]; do
      c="${line%"${line#?}"}"; line="${line#?}"
      if [ "$c" = '\' ]; then
        c="${line%"${line#?}"}"
        case "$c" in
          [0-3]) o="${line%"${line#???}"}"; line="${line#???}"
                 case "$o" in [0-3][0-7][0-7]) ;; *) return 1;; esac
                 d1="${o%??}"; d3="${o#??}"; d2="${o#?}"; d2="${d2%?}"
                 hx="$hx$(hexbyte $((d1 * 64 + d2 * 8 + d3)))";;
          '\') hx="${hx}5c"; line="${line#?}";;
          a) hx="${hx}07"; line="${line#?}";;  b) hx="${hx}08"; line="${line#?}";;
          f) hx="${hx}0c"; line="${line#?}";;  n) hx="${hx}0a"; line="${line#?}";;
          r) hx="${hx}0d"; line="${line#?}";;  t) hx="${hx}09"; line="${line#?}";;
          v) hx="${hx}0b"; line="${line#?}";;
          *) return 1;;
        esac
      else
        h=$(chhex "$c") || return 1; hx="$hx$h"
      fi
    done
  done < "$1"
  echo "$hx"
}
mac_hex() {   # AA:BB:CC:DD:EE:FF -> aabbccddeeff (validated; all-zero / all-FF rejected)
  OIFS="$IFS"; IFS=:; set -- $1; IFS="$OIFS"
  [ $# = 6 ] || return 1
  o=""; for x in "$@"; do case "$x" in [0-9a-fA-F][0-9a-fA-F]) o="$o$x";; *) return 1;; esac; done
  case "$o" in 000000000000|ffffffffffff|FFFFFFFFFFFF) return 1;; esac
  echo "$o"
}
lc_hex() {   # upper-case hex digits -> lower case (shell builtins only; the unit has no tr guarantee)
  s="$1"; r=""
  while [ -n "$s" ]; do c="${s%"${s#?}"}"; s="${s#?}"
    case "$c" in A) c=a;; B) c=b;; C) c=c;; D) c=d;; E) c=e;; F) c=f;; esac; r="$r$c"; done
  echo "$r"
}
hex_mac() {   # 12 hex digits ($1) -> AA:BB:..., reversed byte order when $2 = rev
  h="$1"; r=""
  while [ -n "$h" ]; do b="${h%"${h#??}"}"; h="${h#??}"
    if [ "$2" = rev ]; then r="$b${r:+:}$r"; else r="$r${r:+:}$b"; fi; done
  echo "$r"
}
uap_chan() {   # current channel readback -> CH BAND CMODE (+ $W2/uap_chan_$1.txt)
  CH=""; BAND=""; CMODE=""
  uap sys_cfg_channel_ext > "$W2/uap_chan_$1.txt" 2>&1
  while read a b c rest; do
    case "$a" in Channel) CH="$c";; Band) BAND="$c";; Mode) CMODE="$c";; esac
  done < "$W2/uap_chan_$1.txt"
  case "$CH" in ''|*[!0-9]*) CH=""; return 1;; esac
}
uap_rates() {   # current operational rates -> RATES (basic ones carry 0x80, as the set command wants them)
  RATES=""
  uap sys_cfg_rates > "$W2/uap_rates_$1.txt" 2>&1
  while read a b c rest; do
    case "$a $b" in "Basic Rates"|"Non-Basic Rates") [ "$c" = "=" ] && RATES="$RATES $rest";; esac
  done < "$W2/uap_rates_$1.txt"
  RATES="${RATES# }"
  [ -n "$RATES" ]
}
bss_started() { uap sys_cfg_bss_status 2>/dev/null | grep -q 'started'; }
hs_note() { echo "$*" >> "$HS"; }

# ---------------------------------------------------------------------------------------------------------------
# Bluetooth address of the car (Apple IE TLV 6, iAP2 BluetoothTransportComponent). btstack keeps it in /var/bdaddr
# (6 raw bytes; read at chip init and sent with Marvell 0xFC22, FACT-ARTIFACT btstack 0x2341e4..0x2343c8). We only read it.
BTMAC=""; BTSRC=""
bt_detect() {
  if [ -n "$W2_BTMAC" ]; then
    h=$(mac_hex "$W2_BTMAC") && { BTMAC=$(hex_mac "$h" fwd); BTSRC="trial.env W2_BTMAC"; return 0; }
    log "bt: W2_BTMAC='$W2_BTMAC' is not AA:BB:CC:DD:EE:FF - ignored"
  fi
  ls -l "$BDADDR" > "$W2/bdaddr_ls.txt" 2>&1
  [ -f "$BDADDR" ] || { log "bt: $BDADDR not present - car BT address undetermined"; return 1; }
  cp "$BDADDR" "$W2/bdaddr.bin" 2>/dev/null     # raw copy for host-side decoding
  raw=""
  if "$OD" -t x1 "$BDADDR" > "$W2/bdaddr_od.txt" 2>/dev/null; then   # od is not proven on the unit; try it, validate it
    read off b1 b2 b3 b4 b5 b6 rest < "$W2/bdaddr_od.txt"
    for x in $b1 $b2 $b3 $b4 $b5 $b6; do case "$x" in [0-9a-f][0-9a-f]) raw="$raw$x";; *) raw=""; break;; esac; done
    [ ${#raw} = 12 ] && BTSRC="$BDADDR via od" || raw=""
  fi
  if [ -z "$raw" ] && sed -n l "$BDADDR" > "$W2/bdaddr_sedl.txt" 2>/dev/null; then
    raw=$(sedl_hex "$W2/bdaddr_sedl.txt") || raw=""
    [ ${#raw} = 12 ] && BTSRC="$BDADDR via sed -n l" || raw=""
  fi
  [ -n "$raw" ] || { log "bt: could not decode $BDADDR on the unit (copied to bdaddr.bin for the Mac)"; return 1; }
  BTMAC=$(hex_mac "$raw" "${W2_BTORDER:-rev}")
  mac_hex "$BTMAC" > /dev/null || { log "bt: $BDADDR decodes to an invalid address - ignored"; BTMAC=""; return 1; }
  log "bt: file bytes $(hex_mac "$raw" fwd) -> using $BTMAC (order ${W2_BTORDER:-rev}; source $BTSRC)"
}
bt_wlan_hint() {   # NEVER used: only logged so a later run can compare (Marvell combos often use WLAN MAC +1/+2)
  m=$("$IFCONFIG" mlan0 2>/dev/null | grep -i 'address' | head -1)
  log "bt: hint only (not used): mlan0 '$m'; a WLAN-derived BT address is an INFERENCE, set W2_BTMAC to use one"
}
if [ "${W2_BT:-1}" = 1 ]; then bt_detect || bt_wlan_hint; else log "bt: disabled (W2_BT=0)"; fi

# ---------------------------------------------------------------------------------------------------------------
# iAP2 over Bluetooth, PIECE 1 -- ARMED FIRST (O1 fix): restarting btstack runs the stock
# /eso/bin/reset_bt.sh (the launcher's onFailure), which destroys uap0/mlan0, restarts the
# SDIO driver and rebuilds uap0 with stock settings. The hotspot configuration therefore
# happens AFTER this block, once uap0 is back (btiap_wait_uap0 below). RAM-only: pmlink
# overlays + a marker; the module itself refuses a btstack whose SHA-256 is not the pinned
# one. Restarting btstack drops BT calls/audio for a few seconds (parked trial only).
# /eso/bin/PhoneCustomer does not exist on this unit (FACT-ARTIFACT: absent from the stock
# app.img; reset_bt.sh's own `mvload -a /eso/bin/PhoneCustomer` tolerates that). The
# connectivity_launcher re-checks customer.exec (stat + executable bit) on EVERY job
# creation incl. the recovery respawn (FACT-ARTIFACT: createProcessObject 0x10db80 in
# connectivity_launcher ca174793; recovery path 0x111a50 -> createAndScheduleJob).
# We therefore overlay the whole DIRECTORY onto an SD folder (parent /eso/bin exists);
# file-level overlays are the fallback if the path manager refuses a dir link.
SHMEM="${W2_SHMEM:-/dev/shmem}"          # override only for the host dry run
BTIAP_LOG="$SHMEM/btiap.log"
# wcar-status/2 producer "arm" (stage-H design 3.2/3.3): one run id for all producers,
# complete atomic snapshots (version= last) from the monitor loop every poll (~3 s heartbeat)
RUN="${WCAR_RUN:-$(date +%s)}"
export WCAR_RUN
ARMF="$SHMEM/wcar_arm.txt"
BTFILE="$SHMEM/wcar_bt.txt"
ASEQ=0; AHB=0
arm_write() {   # $1 stage, $2 err (optional)
  ASEQ=$((ASEQ+1)); AHB=$((AHB+1))
  if [ -n "$IPOD" ]; then wr=1; else wr=0; fi
  { echo "proto=2"; echo "src=arm"; echo "run=$RUN"; echo "seq=$ASEQ"; echo "hb=$AHB"; echo "stage=$1"; echo "err=${2:-}";
    echo "wired=$wr"; echo "ap=${APUP:-0}"; echo "ch=${CH:-0}"; echo "band=${BAND:-0}"; echo "sta=${STA_N:-0}";
    echo "bt=${BTSTATE:-off}"; echo "version=install-2.7"; } > "$ARMF.tmp" 2>/dev/null && mv "$ARMF.tmp" "$ARMF" 2>/dev/null
}
ESOBIN="${W2_ESOBIN:-/eso/bin}"                # override only for the host dry run
BTIAP_DIR_LINK="$ESOBIN/PhoneCustomer"         # the directory the launcher's customer.exec points into
BTIAP_SD_DIR="$W2/PhoneCustomer"               # our wrapper + module live here on the SD
BTIAP_SO="$BTIAP_DIR_LINK/libbtiap.so"
BTIAP_WRAP="$BTIAP_DIR_LINK/btstack"
BTIAP_ARMED=0
BTIAP_OVERLAY=""

btiap_wait_uap0() {   # wait for reset_bt.sh to finish rebuilding the driver + uap0 (O1/O2)
  w="${W2_BTRESET_WAIT:-75}"; t=0
  while [ "$t" -lt "$w" ]; do
    if uap_chan "wait$t" 2>/dev/null; then
      [ "$t" -gt 0 ] && log "btiap: uap0 back after ~${t}s (channel=${CH:-?} band=${BAND:-?})"
      return 0
    fi
    sleep 5; t=$((t+5))
  done
  return 1
}

# The car's BT address from the running btstack (trial-4 finding: /var/bdaddr does not exist on this unit, so
# bt_detect above finds nothing). libbtiap logs "[btiap] local BD_ADDR AA:BB:CC:DD:EE:FF" from bt+0x1b4c once the
# stack is ready (FACT-ARTIFACT btstack dd80ce8f: Read_BD_ADDR result copied there at 0x1d3e60, the same field is
# handed to DDB_Open as the local address when bt[0x271] becomes 1 at 0x1d37d8). Read-only; never written back.
# not anchored: since trial 11 every module line starts with a "[+s.mmm] " timestamp
BTLINE_RE='\[btiap\] local BD_ADDR [0-9A-F][0-9A-F]:'
bt_from_btstack() {
  w="${W2_BDADDR_WAIT:-60}"; t=0
  while [ "$t" -lt "$w" ]; do
    line=$(grep "$BTLINE_RE" "$BTIAP_LOG" 2>/dev/null | head -1)
    if [ -n "$line" ]; then
      set -- ${line#*local BD_ADDR }                       # $1 = the address, prefix-agnostic
      h=$(mac_hex "$1") || { log "bt: btstack reported an unusable address '$1' - car BT address undetermined"; return 1; }
      BTMAC=$(hex_mac "$h" fwd); BTSRC="btstack bt+0x1b4c (libbtiap)"
      case "$line" in *WARNING*) log "bt: WARNING the controller still has the Marvell default address (btstack randomises it at its next start)";; esac
      log "bt: using $BTMAC (source $BTSRC, ~${t}s after the arm)"
      return 0
    fi
    grep -qE 'local BD_ADDR unavailable|never became ready' "$BTIAP_LOG" 2>/dev/null && break
    sleep 2; t=$((t+2))
  done
  log "bt: btstack did not report its address (waited ~${t}s) - car BT address undetermined"
  return 1
}
bt_crosscheck() {   # an explicit W2_BTMAC wins, but say so when the controller disagrees
  line=$(grep "$BTLINE_RE" "$BTIAP_LOG" 2>/dev/null | head -1)
  [ -n "$line" ] || return 0
  set -- ${line#*local BD_ADDR }
  a=$(mac_hex "$1") || return 0; b=$(mac_hex "$BTMAC") || return 0
  [ "$(lc_hex "$a")" = "$(lc_hex "$b")" ] && log "bt: controller address matches $BTMAC" \
    || log "bt: WARNING the controller reports $1 but $BTSRC says $BTMAC - keeping $BTMAC"
}

if [ "${W2_BTIAP:-0}" = 1 ]; then
  if [ -f "$BTIAP_SD_DIR/btstack" ] && [ -f "$BTIAP_SD_DIR/libbtiap.so" ]; then
    ls -l "$ESOBIN/apps/btstack" > "$W2/btstack_size.txt" 2>&1   # for the record (no cksum on the unit; the module SHA-gates itself)
    BTIAP_EARLY=0
    if [ -f "$SHMEM/btiap.early" ]; then     # D-125: boot.sh put the module in place before Bluetooth's first start
      t=0
      while [ "$t" -lt 20 ]; do
        grep -q 'threads started' "$BTIAP_LOG" 2>/dev/null && break
        sleep 1; t=$((t+1))
      done
      if head -1 "$BTIAP_WRAP" 2>/dev/null | grep -q '^#!' && grep -q 'hash gate passed' "$BTIAP_LOG" 2>/dev/null \
         && grep -q 'threads started' "$BTIAP_LOG" 2>/dev/null && ! grep -q 'DRY-RUN' "$BTIAP_LOG" 2>/dev/null; then BTIAP_EARLY=1
      else log "btiap: the early start did not take - restarting Bluetooth as before"; rm -f "$SHMEM/btiap.early"; fi
    fi
    [ "$BTIAP_EARLY" = 1 ] || : > "$BTIAP_LOG" 2>/dev/null
    if [ "$BTIAP_EARLY" = 1 ]; then
      BTIAP_OVERLAY=dir; BTIAP_ARMED=1
      log "+$((${WCAR_T0:-0} + ${SECONDS:-0})) btiap: preload ACTIVE since Bluetooth's first start - no restart needed"
      if [ -z "$BTMAC" ] && [ "${W2_BT:-1}" = 1 ]; then bt_from_btstack
      elif [ -n "$BTMAC" ]; then bt_crosscheck; fi
    elif [ -d "$BTIAP_DIR_LINK" ]; then
      log "btiap: WARNING $BTIAP_DIR_LINK already exists on the unit - NOT overlaying (unexpected); using it as-is"
      BTIAP_OVERLAY=stockdir
    elif "$W2/pmlink" add "$BTIAP_SD_DIR" "$BTIAP_DIR_LINK" >> "$LOG" 2>&1; then
      BTIAP_OVERLAY=dir
    else
      log "btiap: directory overlay failed - trying file-level overlays under $BTIAP_DIR_LINK"
      "$W2/pmlink" add "$BTIAP_SD_DIR/libbtiap.so" "$BTIAP_SO" >> "$LOG" 2>&1
      "$W2/pmlink" add "$BTIAP_SD_DIR/btstack" "$BTIAP_WRAP" >> "$LOG" 2>&1
      BTIAP_OVERLAY=file
    fi
    if [ "$BTIAP_EARLY" = 1 ]; then :
    elif head -1 "$BTIAP_WRAP" 2>/dev/null | grep -q '^#!' && [ -s "$BTIAP_SO" ]; then
      log "btiap: overlay visible at $BTIAP_WRAP (overlay kind: $BTIAP_OVERLAY)"
      echo 1 > "$SHMEM/btiap.active"
      # D-041: discoverable (inquiry+page scan) only when explicitly armed; the module reads the marker at bring-up
      if [ "${W2_BTDISC:-0}" = 1 ]; then
        echo 1 > "$SHMEM/btiap.discoverable"
        log "btiap: discoverable ARMED (W2_BTDISC=1): the module asserts inquiry+page scan until a phone opens the iAP2 link"
      else
        rm -f "$SHMEM/btiap.discoverable"
      fi
      # OI-1: the accessory-initiated iAP2 connect (car pages the phone's …cafe). Marker ->
      # wrapper BTIAP_CONNECT=1 -> libbtiap connect_out ARMED; the trigger itself is stage H's
      # $SHMEM/wcar_btconnect.req (one line, 12 hex digits, phone BD_ADDR display order).
      rm -f "$SHMEM/wcar_btconnect.req"            # never start with a stale request (the restart drops BT anyway)
      if [ "${W2_BTOUT:-0}" = 1 ]; then
        echo 1 > "$SHMEM/btiap.connect"
        log "btiap: connect_out ARMED (W2_BTOUT=1): the car can open iAP2 to the phone itself"
      else
        rm -f "$SHMEM/btiap.connect"
      fi
      log "btiap: restarting btstack (BT calls/audio drop for seconds; its onFailure reset_bt.sh rebuilds uap0)"
      slay -f btstack 2>/dev/null
      sleep 12
      pidin arg 2>/dev/null | grep '[b]tstack' > "$W2/btstack_after.pidin" 2>&1
      [ -s "$W2/btstack_after.pidin" ] && log "btiap: btstack restarted ($(head -1 "$W2/btstack_after.pidin"))" \
        || log "btiap: WARNING btstack not running 12s after slay - check btstack_after.pidin"
      # O1: wait for the stock reset flow to finish before ANY hotspot change
      if btiap_wait_uap0; then :; else
        log "btiap: WARNING uap0 still not answering uaputl after ${W2_BTRESET_WAIT:-75}s - the hotspot step will retry"
      fi
      # "preload loaded" is logged before the DRY-RUN / hash-gate / address checks: only a module that
      # passed the gate and started its threads counts as armed
      if grep -q 'hash gate passed' "$BTIAP_LOG" 2>/dev/null && grep -q 'threads started' "$BTIAP_LOG" 2>/dev/null \
         && ! grep -q 'DRY-RUN' "$BTIAP_LOG" 2>/dev/null; then
        BTIAP_ARMED=1
        log "btiap: preload ACTIVE (hash gate passed, threads started; see $BTIAP_LOG, copied to $W2/btiap.log)"
        if [ -z "$BTMAC" ] && [ "${W2_BT:-1}" = 1 ]; then bt_from_btstack
        elif [ -n "$BTMAC" ]; then bt_crosscheck; fi
      elif grep -q 'preload loaded' "$BTIAP_LOG" 2>/dev/null; then
        log "btiap: WARNING preload loaded but NOT armed ($(grep -E 'DRY-RUN|HASH GATE|inert|failed' "$BTIAP_LOG" 2>/dev/null | head -1))"
        log "btiap:          iap2btd will not start; the overlay + marker are removed again at uninstall"
      else
        log "btiap: WARNING preload did not load (no btiap.log lines) - launcher may not honour the customer exec;"
        log "btiap:          the overlay + marker are removed again at uninstall; nothing else changes"
      fi
    else
      log "btiap: ABORT overlay not visible at $BTIAP_WRAP (path manager refused it?) - not restarting btstack"
    fi
  else
    log "btiap: W2_BTIAP=1 but PhoneCustomer/btstack or PhoneCustomer/libbtiap.so not staged - skipped (nothing changed)"
  fi
else
  log "btiap: disabled (W2_BTIAP not 1)"
fi

# ---------------------------------------------------------------------------------------------------------------
# Hotspot: 5 GHz + Apple IE + IE 107 (reverted by uninstall.sh from hotspot.state; also gone at the next boot).
# This runs AFTER the BT restart above, so the stock reset_bt.sh has already rebuilt uap0 with stock settings
# and our changes are the last word (O1). hs_apply() is idempotent: the session monitor re-runs it whenever a
# mid-session BT CHIP ERROR reset (O2) or the stock Wi-Fi manager wipes the AP again.
if [ -f "$HS" ]; then   # an earlier session ended without uninstall (ignition off mid-window): undo what it may have left
  log "hotspot: stale hotspot.state from an earlier run - running its revert first (errors are expected after a reboot)"
  sh "$W2/uninstall.sh" "$W2" > /dev/null 2>&1
  [ -f "$HS" ] && mv "$HS" "$W2/hotspot.state.stale" 2>/dev/null
fi
if uap_chan t0 2>/dev/null; then :; else
  log "hotspot: uap0 not answering yet (BT reset still in progress?) - waiting up to ${W2_BTRESET_WAIT:-75}s"
  btiap_wait_uap0 || {
    if [ "${W2_5GHZ:-1}" = 1 ] || [ "${W2_APPLEIE:-1}" = 1 ]; then
      log "ABORT: uap0 never came back after the BT restart - the credential handoff would name a dead AP (nothing left armed)"
      sh "$W2/uninstall.sh" "$W2"
      exit 1
    fi
    log "hotspot: uap0 absent but hotspot toggles are off - continuing (BT-side evidence only)"
  }
fi
echo "# written by install.sh $(date 2>/dev/null); read by uninstall.sh" > "$HS"
[ "${W2_PERM:-0}" = 1 ] || { echo "== before (t=0)"; uap sys_cfg_bss_status; uap sys_cfg_channel_ext; uap sys_cfg_rates; uap sys_cfg_custom_ie; } > "$W2/hotspot_before.txt" 2>&1
uap_chan before || log "hotspot: WARNING channel readback failed (see uap_chan_before.txt)"
CH0="$CH"; BAND0="$BAND"; APCH="$CH"
log "hotspot: uap0 now channel=${CH0:-?} band=${BAND0:-?} mode=${CMODE:-?}"
LASTCH="$APCH"

# ---- D-098: the 2.4 GHz link (W2_24TUNE=1). The stock AP runs 40 MHz wide at 8-9 dBm in the crowded 2.4 GHz band
# (uap_security.txt, trials 40-44). 20 MHz halves the interference it collects and doubles the power per MHz; the
# power goes to W2_24TXP dBm. Each value is read back; anything not taken leaves the stock setting. RAM only.
tx_power() { uap sys_cfg_tx_power 2>/dev/null | sed -n 's/.*[Tt]x power = *\([0-9][0-9]*\).*/\1/p' | head -1; }
tune24() {   # $1 = the 2.4 GHz channel; leaves the BSS started
  uap bss_stop >> "$LOG" 2>&1
  uap sys_cfg_channel_ext "$1" 0 0 >> "$LOG" 2>&1 || uap sys_cfg_channel_ext "$1" >> "$LOG" 2>&1
  uap sys_cfg_tx_power "${W2_24TXP:-15}" >> "$LOG" 2>&1
  uap bss_start >> "$LOG" 2>&1
  # D-133: it is usually up after a second; "did not hold" only after three
  for n in 1 2 3; do sleep 1; uap_chan tune24; [ "$CH" = "$1" ] && bss_started && break; done
  if [ "$CH" != "$1" ] || ! bss_started; then
    log "hotspot: 2.4 GHz tuning did not hold (channel=${CH:-?}) - stock channel form back"
    uap bss_stop >> "$LOG" 2>&1; uap sys_cfg_channel_ext "$1" >> "$LOG" 2>&1; uap bss_start >> "$LOG" 2>&1
    sleep 2; uap_chan tune24
  fi
  log "hotspot: 2.4 GHz tuned: channel=${CH:-?}, 20 MHz asked, tx power $(tx_power) dBm (asked ${W2_24TXP:-15})"
}

hs_apply() {   # idempotent: 5 GHz move (only if needed) + Apple IE + IE 107; used at install and on drift re-assert
  uap_chan apply || { log "hotspot: re-assert readback failed (uap0 gone again?)"; return 1; }
  if [ "${W2_5GHZ:-1}" = 1 ] && [ -n "$CH" ] && [ "$CH" != "$APCH" ] && [ "$CH" -lt 36 ]; then
    log "hotspot: (re-)applying 5 GHz: bss_stop -> channel ${W2_CHANNEL:-36} + A-band rates -> bss_start"
    uap bss_stop >> "$LOG" 2>&1
    uap sys_cfg_channel_ext "${W2_CHANNEL:-36}" >> "$LOG" 2>&1
    uap sys_cfg_rates 0x8c 0x12 0x98 0x24 0xb0 0x48 0x60 0x6c >> "$LOG" 2>&1
    uap bss_start >> "$LOG" 2>&1
    sleep 2
    uap_chan applied || return 1
    if [ "$CH" = "${W2_CHANNEL:-36}" ]; then APCH="$CH"; log "hotspot: 5 GHz (re-)applied - readback channel=$CH band=$BAND"
    else log "hotspot: WARNING 5 GHz re-apply readback=${CH:-?} band=${BAND:-?}"; fi
  fi
  [ "${W2_5GHZ:-1}" = 0 ] && [ "${W2_24TUNE:-0}" = 1 ] && [ -n "$CH" ] && [ "$CH" -lt 36 ] && tune24 "$CH"
  [ "${W2_APPLEIE:-1}" = 1 ] && ie_add apple "$(hs_apple_ie_body)"
  [ "${W2_IE107:-1}" = 1 ] && ie_add i107 "0x6b03000a01"
  return 0
}
hs_apple_ie_body() {   # the Apple IE body (flags + TLVs + optional TLV 6 = car BT MAC)
  if [ -n "$W2_IE_FLAGS" ]; then FL="$W2_IE_FLAGS"; elif [ -n "$APCH" ] && [ "$APCH" -ge 36 ]; then FL=21; else FL=22; fi
  TLVS="${W2_IE_TLVS:-010a564f4c4b53574147454e02064841524d414e031b434c55385f4d4d58325f56575f45525f4731335f31323950524f44}"
  BODY="00a04000000200$FL$TLVS"
  if [ -n "$BTMAC" ]; then BODY="${BODY}0606$(lc_hex "$(mac_hex "$BTMAC")")"; fi
  echo "0xdd$(hexbyte $((${#BODY} / 2)))$BODY"
}

# ---- D-092 5 GHz lab (W2_5GLAB=1). Trials 5-18 and 41: the AP on channel 36 read back fine but no device ever saw
# it, while the stock AP runs 802.11d (country rules) with a table the stock software set (research/notes/
# 2026-10-27_WCAR_5GHZ_RESEARCH.md). uaputl 4.10 facts (K4525 app.img): sys_cfg_80211d state 0|1 [country CC] only
# while the BSS is stopped; a country is read from config/80211d_domain.conf relative to the CURRENT DIRECTORY, using
# its second "DOMAIN: <name>" block (5 GHz subbands) when the AP's channel is above 14 (apcmd_cfg_80211d 0x118aac);
# sys_cfg_channel_ext CH BAND MODE, MODE bit 1 = secondary above (40 MHz), 0 = 20 MHz.
LAB5G=0
[ "${W2_5GLAB:-0}" = 1 ] && [ "${W2_5GHZ:-1}" = 1 ] && LAB5G=1
LABDIR="$W2/lab5g"
radio_dump() {   # $1 = tag: read-only radio state -> radio_$1.txt. D-093: only reads proven harmless on this unit;
                 # trial 42: `sys_cfg_scan_channels` (get) wedged the chip twice (-14, then -6 on every command, a BT
                 # CHIP ERROR and a stock chip reset); sys_config/2040_coex/antenna_ctl were never answered here
                 # (sys_cfg_11n answers in uap_security.txt below, trials 38-42)
  { echo "== radio $1"
    for c in sys_info sys_cfg_80211d sys_cfg_channel_ext sys_cfg_tx_power sys_cfg_rates sys_cfg_bss_status sta_list; do
      echo "-- $c"; uap $c 2>&1
    done
  } > "$W2/radio_$1.txt" 2>&1
}
coding_dump() {   # read-only: the vehicle configuration (0xC0020054, byte 17 bit 5 = "WLAN 5GHz Switch" per the
                  # mib2-toolbox GEM screen, 0-based; trial 42: 0) and the unit's country (0x5017f7ff) via the stock reader
  PR="${W2_PREADER:-/eso/bin/dumb_persistence_reader}"
  { echo "== vehicle configuration 0:3221356628 (0xC0020054)"; "$PR" 0 3221356628 2>&1
    echo "== country 0:1343753471"; "$PR" 0 1343753471 2>&1; } > "$W2/radio_coding.txt" 2>&1
}
LABSAY=log                                   # the background ladder says it with lab_ev (events.txt + install.log)
LABSCREEN="$W2/lab5g_screen.txt"            # D-093: plain lines for the green menu (lab_watch prints them)
lab_say() { echo "$*" >> "$LABSCREEN"; }
lab_desc() {   # $1 = step: what the owner is told the car is trying
  case "$1" in
    1) echo "country rules off, channel 36";;          2) echo "our country table, channel 36";;
    3) echo "our country table, channel 36, 20 MHz";;  4) echo "country rules off, channel 149";;
    5) echo "country rules off, channel 36, ${W2_5GLAB_TXP:-14} dBm";;
  esac
}
lab_now() { lab_say "STEP $1 of 5 now (${W2_5GLAB_STEP:-90} s): $(lab_desc "$1"). Phone: Settings > Wi-Fi - is VW_WLAN_0000 there?"; }
radio_ok() { uap sys_cfg_bss_status 2>/dev/null | grep -q 'BSS status'; }
lab_down() {   # $1 = uaputl output: the radio did not take the command (trial 42: "MsgSendv_r() failed return -6")
  case "$1" in *"Command sending failed"*|*"MsgSendv_r() failed"*) return 0;; esac; return 1
}
lab_cmd() {   # one uaputl call of a lab step, named in install.log (a command that wedges the chip is a result too)
  echo "lab: uaputl $*"; o=$(uap "$@" 2>&1); echo "$o"
  if lab_down "$o"; then LABFAIL="$*"; return 1; fi
}
lab_11d() {   # $1 = off | cc
  if [ "$1" = off ]; then lab_cmd sys_cfg_80211d state 0; return; fi
  echo "lab: uaputl sys_cfg_80211d state 1 country ${W2_5GLAB_CC:-AU} (in lab5g/)"
  o=$( cd "$LABDIR" && "$UAPUTL" -i uap0 sys_cfg_80211d state 1 country "${W2_5GLAB_CC:-AU}" 2>&1 ); echo "$o"
  if lab_down "$o"; then LABFAIL="sys_cfg_80211d state 1 country ${W2_5GLAB_CC:-AU}"; return 1; fi
}
lab_apply() {   # $1 step, $2 11d off|cc, $3 channel, $4 channel mode, $5 tx power dBm ("" = unchanged)
                # 1 = the radio stopped answering; LABFAIL = the command it did not take
  LABFAIL=""
  lab_cmd bss_stop || return 1
  lab_cmd sys_cfg_channel_ext "$3" 1 "$4" || return 1
  lab_cmd sys_cfg_rates 0x8c 0x12 0x98 0x24 0xb0 0x48 0x60 0x6c || return 1
  lab_11d "$2" || return 1                   # after the channel: uaputl picks the table block from the channel's band
  if [ -n "$5" ]; then lab_cmd sys_cfg_tx_power "$5" || return 1; fi
  lab_cmd bss_start || return 1
  sleep 2
  radio_ok || { LABFAIL="(no answer after bss_start)"; return 1; }
}
lab_wait_radio() {   # $1 = what for: a stock chip reset (BT CHIP ERROR -> btstack exit -> reset_bt.sh) takes ~35 s
                     # and rebuilds uap0 with the stock 2.4 GHz settings; 0 = the radio answers again
  rw=0                                       # not w: lab_wait_sta's step clock (sh has no local variables)
  while [ "$rw" -lt "${W2_5GLAB_RADIOWAIT:-120}" ]; do
    radio_ok && { $LABSAY "5 GHz lab: the radio answers again after ~${rw}s ($1)"; return 0; }
    sleep 5; rw=$((rw+5))
  done
  $LABSAY "5 GHz lab: the radio still does not answer after ${W2_5GLAB_RADIOWAIT:-120}s ($1)"
  return 1
}
lab_step() {   # $1..$5 as lab_apply, once more after the radio comes back; 0 = applied, 1 = not (AP as the radio left it)
  lab_apply "$@" >> "$LOG" 2>&1 && return 0
  $LABSAY "5 GHz lab step $1: the radio stopped answering at '$LABFAIL' - waiting for it"
  lab_wait_radio "step $1" || return 1
  lab_apply "$@" >> "$LOG" 2>&1 && { $LABSAY "5 GHz lab step $1: applied on the retry"; return 0; }
  $LABSAY "5 GHz lab step $1: the radio stopped answering again at '$LABFAIL' - step skipped"
  lab_wait_radio "after step $1"
  return 1
}
lab_stock() {   # the stock 2.4 GHz configuration back (channel, rates, 802.11d on, tx power), the BSS started
  uap bss_stop; uap sys_cfg_channel_ext "$CH0"
  [ -n "$RATES0" ] && uap sys_cfg_rates $RATES0
  uap sys_cfg_80211d state 1
  [ -n "$TXP0" ] && uap sys_cfg_tx_power "$TXP0"
  uap bss_start; sleep 2
}
LABFIRST=1
if [ "$LAB5G" = 1 ] && [ -n "$CH0" ] && [ "$CH0" -ge 36 ]; then   # e.g. after the "WLAN 5GHz Switch" coding change
  radio_dump before; coding_dump
  echo "step=stock (the stock AP already ran on channel $CH0)" > "$W2/lab5g_result.txt"
  log "hotspot: 5 GHz lab: the stock AP already runs on channel $CH0 ($BAND0) - nothing to try; radio_before.txt + radio_coding.txt written"
  LAB5G=0
fi
if [ "$LAB5G" = 1 ] && [ -n "$CH0" ] && [ "$CH0" -lt 36 ]; then
  uap_rates before || log "hotspot: WARNING rates readback failed"
  RATES0="$RATES"
  TXP0=$(uap sys_cfg_tx_power 2>/dev/null | sed -n 's/.*[Tt]x power = *\([0-9][0-9]*\).*/\1/p' | head -1)
  if bss_started; then WAS=started; else WAS=stopped; fi
  hs_note "HS_CH0=$CH0"; hs_note "HS_RATES0='$RATES0'"; hs_note "HS_BSS0=$WAS"; hs_note "HS_CHSET=36"
  hs_note "HS_11D_LAB=1"; [ -n "$TXP0" ] && hs_note "HS_TXP0=$TXP0"
  radio_dump before; coding_dump
  log "hotspot: 5 GHz LAB (W2_5GLAB=1): radio_before.txt + radio_coding.txt written; tx power was ${TXP0:-?} dBm"
  if ! radio_ok; then log "hotspot: 5 GHz lab: the radio does not answer before step 1"; lab_wait_radio "before step 1"; fi
  log "hotspot: 5 GHz lab step 1: 802.11d off, channel 36 (40 MHz)"
  rm -f "$LABSCREEN"
  if lab_step 1 off 36 2 ""; then
    uap_chan lab1; radio_dump lab1
    if [ "$CH" = 36 ] && bss_started; then
      APCH=36; log "hotspot: 5 GHz lab step 1 readback channel=$CH band=$BAND, BSS started"; lab_now 1
    else
      log "hotspot: 5 GHz lab step 1 readback channel=${CH:-?}, bss $(bss_started && echo started || echo NOT started) - stock channel $CH0 back, the ladder goes on with step 2"
      lab_stock >> "$LOG" 2>&1; uap_chan restored; APCH="${CH:-$CH0}"; LABFIRST=2; lab_say "step 1 did not hold - going on with step 2"
    fi
  elif radio_ok; then
    log "hotspot: 5 GHz lab step 1 not applied - stock channel $CH0 back, the ladder goes on with step 2"
    lab_stock >> "$LOG" 2>&1; uap_chan restored; APCH="${CH:-$CH0}"; LABFIRST=2; lab_say "step 1 could not be applied - going on with step 2"
  else
    log "hotspot: 5 GHz lab step 1 FAILED and the radio does not answer - lab off (an ignition cycle restores stock)"
    APCH="$CH0"; LAB5G=0
  fi
elif [ "${W2_5GHZ:-1}" = 1 ] && [ -n "$CH0" ] && [ "$CH0" -lt 36 ]; then
  TGT="${W2_CHANNEL:-36}"
  uap_rates before || log "hotspot: WARNING rates readback failed"
  RATES0="$RATES"
  if bss_started; then WAS=started; else WAS=stopped; fi
  hs_note "HS_CH0=$CH0"; hs_note "HS_RATES0='$RATES0'"; hs_note "HS_BSS0=$WAS"; hs_note "HS_CHSET=$TGT"
  log "hotspot: 5 GHz: bss_stop -> channel $TGT + A-band rates -> bss_start (was $WAS; original rates: $RATES0)"
  uap bss_stop >> "$LOG" 2>&1
  uap sys_cfg_channel_ext "$TGT" >> "$LOG" 2>&1   # proven form (BUNDLE ROUND 1: readback Channel=36 Band=5GHz)
  # CCK rates (1/2/5.5/11) are invalid on 5 GHz ("Invalid rate for A band channel"): basic 6/12/24, all OFDM
  uap sys_cfg_rates 0x8c 0x12 0x98 0x24 0xb0 0x48 0x60 0x6c >> "$LOG" 2>&1 || log "hotspot: A-band rate set refused (firmware keeps its own)"
  uap bss_start >> "$LOG" 2>&1
  sleep 2
  uap_chan after5g
  if [ "$CH" = "$TGT" ] && bss_started; then
    APCH="$CH"; log "hotspot: 5 GHz OK - readback channel=$CH band=$BAND, BSS started"
  else
    log "hotspot: 5 GHz FAILED (readback channel=${CH:-?} band=${BAND:-?}, bss $(bss_started && echo started || echo NOT started)) - restoring channel $CH0"
    uap bss_stop >> "$LOG" 2>&1
    uap sys_cfg_channel_ext "$CH0" >> "$LOG" 2>&1
    [ -n "$RATES0" ] && uap sys_cfg_rates $RATES0 >> "$LOG" 2>&1
    uap bss_start >> "$LOG" 2>&1
    sleep 2; uap_chan restored; APCH="$CH"
    log "hotspot: restored channel=${CH:-?} band=${BAND:-?} bss $(bss_started && echo started || echo NOT started)"
    hs_note "HS_CHSET="
  fi
elif [ "${W2_5GHZ:-1}" = 1 ]; then
  log "hotspot: 5 GHz move skipped (channel '${CH0:-?}' unknown or already 5 GHz)"
else
  log "hotspot: 5 GHz disabled (W2_5GHZ=0) - the AP stays on the stock channel ${CH0:-?}"
  # trial 18: the hotspot was STOPPED at session start in every trial (the car's own hotspot is off), and it
  # was only ever brought up by the 5 GHz move above. On the stock channel nothing would start it, so start it
  # as configured (stock SSID/security/channel) and remember to stop it again on uninstall.
  if [ "${W2_24TUNE:-0}" = 1 ] && [ -n "$CH0" ] && [ "$CH0" -lt 36 ]; then
    if bss_started; then WAS=started; else WAS=stopped; fi
    TXP0=$(tx_power)
    hs_note "HS_CH0=$CH0"; hs_note "HS_BSS0=$WAS"; hs_note "HS_CHSET=$CH0"
    [ -n "$TXP0" ] && hs_note "HS_TXP0=$TXP0" && hs_note "HS_TXPSET=1"
    log "hotspot: 2.4 GHz tuning (W2_24TUNE=1): tx power was ${TXP0:-?} dBm, BSS $WAS"
    tune24 "$CH0"; [ -n "$CH" ] && APCH="$CH"
  elif bss_started; then hs_note "HS_BSS0=started"
  else
    hs_note "HS_BSS0=stopped"; hs_note "HS_BSSUP=1"
    uap bss_start >> "$LOG" 2>&1; sleep 2; uap_chan started24
    log "hotspot: BSS was stopped - started it on the stock config: channel=${CH:-?} band=${BAND:-?} bss $(bss_started && echo started || echo NOT started)"
    [ -n "$CH" ] && APCH="$CH"
  fi
fi

IEMASK="${W2_IE_MASK:-0x12a}"
ie_add() {   # $1 = tag, $2 = 0x<hex IE>; auto index (-1) so the driver picks a free slot, revert deletes by content
  hs_note "HS_IE_$1=$2"
  uap sys_cfg_custom_ie -1 "$IEMASK" "$2" > "$W2/uap_ie_$1.txt" 2>&1
  if grep -q 'successful' "$W2/uap_ie_$1.txt"; then log "hotspot: IE $1 set (mask $IEMASK, ${#2} chars)"
  else log "hotspot: IE $1 NOT set: $(head -3 "$W2/uap_ie_$1.txt")"; fi
}
if [ "${W2_APPLEIE:-1}" = 1 ]; then
  IE_BODY="$(hs_apple_ie_body)"
  [ -n "$BTMAC" ] && log "hotspot: Apple IE carries TLV 6 = $BTMAC" \
                 || log "hotspot: Apple IE without TLV 6 (car BT address undetermined)"
  ie_add apple "$IE_BODY"
else log "hotspot: Apple IE disabled (W2_APPLEIE=0)"; fi
if [ "${W2_IE107:-1}" = 1 ]; then ie_add i107 "0x6b03000a01"   # ANO 0x00, venue group 0x0A (vehicular), type 0x01 (automobile)
else log "hotspot: IE 107 disabled (W2_IE107=0)"; fi
[ "${W2_PERM:-0}" = 1 ] || { echo "== after apply"; uap sys_cfg_bss_status; uap sys_cfg_channel_ext; uap sys_cfg_rates; uap sys_cfg_custom_ie; } > "$W2/hotspot_after.txt" 2>&1
log "+$((${WCAR_T0:-0} + ${SECONDS:-0})) hotspot: readback in hotspot_after.txt (before: hotspot_before.txt); AP channel for 0x5703 = ${APCH:-?}"
sync

# D-092: the channel 0x5703 announces follows the AP (iap2btd --apch re-reads this file at every 5702; the lab moves
# the AP after iap2btd has loaded the run config, whose Channel= is only the start value)
apch_note() { [ -n "$1" ] && { echo "$1" > "$SHMEM/wcar_apch.txt.tmp" && mv -f "$SHMEM/wcar_apch.txt.tmp" "$SHMEM/wcar_apch.txt"; } 2>/dev/null; }
apch_note "$APCH"

# D-092 the rest of the 5 GHz lab, in the background: each step holds W2_5GLAB_STEP s while sta_list is polled every
# 5 s; the first station (the phone auto-joins the known network once it can see it) keeps that step's configuration
lab_ev() {   # the car's clock too, so the owner's "the network appeared at hh:mm" lines up with the step
  echo "t=lab ${LABT}s $(date +%H:%M:%S 2>/dev/null) $*" >> "$W2/events.txt"; echo "$*" >> "$LOG"; }
lab_ie_refresh() {   # $1 = the Apple IE body on air before the move: re-add it for the AP's band now (flags 21 on
                     # 5 GHz, 22 on 2.4 GHz; APCH decides) + IE 107; deletes by content, so after a chip reset (a
                     # rebuilt uap0 has no custom IE) the delete is a harmless miss
  if [ "${W2_APPLEIE:-1}" = 1 ]; then
    uap sys_cfg_custom_ie -1 0 "$1" >> "$LOG" 2>&1
    ie_add apple "$(hs_apple_ie_body)" > /dev/null 2>&1   # ie_add logs to install.log itself
  fi
  if [ "${W2_IE107:-1}" = 1 ]; then
    uap sys_cfg_custom_ie -1 0 0x6b03000a01 >> "$LOG" 2>&1
    ie_add i107 0x6b03000a01 > /dev/null 2>&1
  fi
}
lab_move() {   # $1..$5 = a step: apply it (lab_step: retried once after a chip reset), then the IEs, the 0x5703
               # channel file, readback + radio dump; 0 = the AP runs the step on 5 GHz
  OLDIE="$(hs_apple_ie_body)"
  lab_step "$@"; rs=$?
  uap_chan "lab$1"
  if [ "$rs" = 0 ] && [ "$CH" = "$3" ] && bss_started; then APCH="$3"; else APCH="${CH:-$CH0}"; fi
  lab_ie_refresh "$OLDIE"; apch_note "$APCH"; radio_dump "lab$1"
  lab_ev "5 GHz lab step $1 readback: channel=${CH:-?} band=${BAND:-?} bss $(bss_started && echo started || echo NOT started)"
  [ "$APCH" = "$3" ]
}
lab_wait_sta() {   # $1..$5 = the step: 0 = a station joined while the AP ran on 5 GHz, 1 = none within the step (or
                   # the step could not be held), 2 = the session was uninstalled
  w=0; again=0
  while [ "$w" -lt "${W2_5GLAB_STEP:-90}" ]; do
    [ -f "$HS" ] || return 2
    if uap_chan labpoll && [ "$CH" -lt 36 ]; then   # a stock chip reset rebuilt the AP on 2.4 GHz: a join now proves nothing
      [ "$again" = 1 ] && { lab_ev "5 GHz lab step $1: the AP fell back to channel $CH again - step ended"; return 1; }
      again=1
      lab_ev "5 GHz lab step $1: the AP is back on channel $CH (chip reset?) - applying the step again"
      lab_say "step $1: the car's Wi-Fi restarted - applying step $1 again"
      lab_move "$@" || { lab_say "step $1 could not be applied again - next step"; return 1; }
    fi
    n=$(uap sta_list 2>/dev/null | sed -n 's/.*[Nn]umber of STA = *\([0-9][0-9]*\).*/\1/p' | head -1)
    if [ -n "$n" ] && [ "$n" -gt 0 ] && uap_chan labjoin && [ "$CH" -ge 36 ]; then
      lab_ev "*** 5 GHz lab step $1: a station JOINED on channel $CH (STA $n) - keeping this configuration"
      lab_say "*** a phone JOINED the car's Wi-Fi on step $1 (channel $CH) - the car keeps this setting"
      uap sta_list > "$W2/lab5g_sta_$1.txt" 2>&1
      echo "step=$1" > "$W2/lab5g_result.txt"
      return 0
    fi
    sleep 5; w=$((w+5)); LABT=$((LABT+5))
  done
  return 1
}
lab_ladder() {
  LABSAY=lab_ev; LABT=0
  if [ "$LABFIRST" = 1 ]; then lab_wait_sta 1 off 36 2 ""; r=$?; [ "$r" = 1 ] || return; fi
  for st in "2 cc 36 2 -" "3 cc 36 0 -" "4 off 149 0 -" "5 off 36 0 ${W2_5GLAB_TXP:-14}"; do
    set -- $st
    [ -f "$HS" ] || return
    P="$5"; [ "$P" = - ] && P=""
    lab_ev "5 GHz lab step $1: 802.11d $2, channel $3 ($( [ "$4" = 0 ] && echo 20 || echo 40) MHz), tx power ${P:-unchanged}"
    if lab_move "$1" "$2" "$3" "$4" "$P"; then
      lab_now "$1"
      lab_wait_sta "$1" "$2" "$3" "$4" "$P"; r=$?; [ "$r" = 1 ] || return
    else
      lab_say "step $1 could not be applied - next step"
    fi
  done
  lab_ev "5 GHz lab: no station on any step - back to the stock 2.4 GHz channel $CH0"
  lab_say "no step worked - back to 2.4 GHz (channel $CH0)"
  OLDIE="$(hs_apple_ie_body)"
  radio_ok || lab_wait_radio "before the fallback"
  lab_stock >> "$LOG" 2>&1
  APCH="$CH0"; apch_note "$CH0"
  lab_ie_refresh "$OLDIE"
  uap_chan labfallback; radio_dump fallback
  echo "step=fallback" > "$W2/lab5g_result.txt"
  lab_ev "5 GHz lab fallback readback: channel=${CH:-?} band=${BAND:-?}"
}
if [ "$LAB5G" = 1 ]; then
  W2_HSASSERT=0                                    # the lab owns the AP: no re-assert of the step-1 configuration
  lab_ladder > /dev/null 2>&1 &
  echo $! > "$W2/lab5g.pid"
  log "hotspot: 5 GHz lab ladder running (pid $(cat "$W2/lab5g.pid"), from step $LABFIRST, ${W2_5GLAB_STEP:-90} s per step; result in lab5g_result.txt)"
fi

# ---------------------------------------------------------------------------------------------------------------
# armed config: the packaged iap2.cfg ([WiFi] is its last section) with SSID/Passphrase/Channel = what the AP really
# uses, plus a [bluetooth] section when the address is known. Nothing writes the passphrase anywhere but $RUNCFG.
#
# Live AP credentials (2026-10-15, trial 16): the phone authenticated the car over Bluetooth, received 0x5703, showed
# "Connect to CarPlay?" -- and never joined, because the AP was broadcasting VW_WLAN_0000 while the packaged
# credentials name the MAC-derived default. The stock app runs two hotspot profiles and the captures alternate
# between them, so 0x5703 (and iap2btd's WirelessCarPlay component name) must carry the RUNNING AP's values.
# uaputl prints "SSID = %s" / "WPA passphrase = %s" / "Protocol = %s" (strings of the unit's app.img uaputl).
PKSSID=$(sed -n 's/^SSID=//p' "$W2/iap2.cfg" | head -1)
PKPASS=$(sed -n 's/^Passphrase=//p' "$W2/iap2.cfg" | head -1)
LIVESSID=$(uap sys_cfg_ssid 2>/dev/null | sed -n 's/^SSID = //p' | head -1)
[ -n "$LIVESSID" ] || LIVESSID=$("$IFCONFIG" uap0 2>/dev/null | awk '$1=="ssid"{print $2; exit}')
LIVEPASS=$(uap sys_cfg_wpa_passphrase 2>/dev/null | sed -n 's/^WPA passphrase = //p' | head -1)
case "$LIVEPASS" in *\\*) LIVEPASS=""; log "ap: live passphrase contains a backslash - not rewritten (shell echo would alter it)";; esac
LIVEPROTO=$(uap sys_cfg_protocol 2>/dev/null | sed -n 's/^[Pp][Rr][Oo][Tt][Oo][Cc][Oo][Ll] = *//p' | sed 's/ *$//' | head -1)   # prints "PROTOCOL = WPA2 " (trial 18)
# raw readouts for the next ingest (trial 17 printed protocol '?'): no secrets in either command
# (trial 18: the owner never saw the network in the phone's Wi-Fi list -> visibility settings too)
[ "${W2_PERM:-0}" = 1 ] ||   # D-133: a dozen calls for the record only; not in every start
{ echo "== sys_cfg_protocol"; uap sys_cfg_protocol; echo "== sys_cfg_pwk_cipher"; uap sys_cfg_pwk_cipher
  echo "== sys_cfg_gwk_cipher"; uap sys_cfg_gwk_cipher; echo "== sys_cfg_auth"; uap sys_cfg_auth
  echo "== sys_cfg_80211d"; uap sys_cfg_80211d; echo "== sys_cfg_bcast_ssid_ctl"; uap sys_cfg_bcast_ssid_ctl
  echo "== sys_cfg_max_sta_num"; uap sys_cfg_max_sta_num; echo "== sys_cfg_tx_power"; uap sys_cfg_tx_power
  echo "== sys_cfg_pkt_fwd_ctl"; uap sys_cfg_pkt_fwd_ctl; echo "== sys_cfg_beacon_period"; uap sys_cfg_beacon_period
  echo "== sys_cfg_11n"; uap sys_cfg_11n; echo "== sys_cfg_bss_status"; uap sys_cfg_bss_status; } > "$W2/uap_security.txt" 2>&1
grep -v -e '^Channel=' -e '^SSID=' -e '^Passphrase=' "$W2/iap2.cfg" > "$RUNCFG"
if [ -n "$LIVESSID" ]; then
  echo "SSID=$LIVESSID" >> "$RUNCFG"
  if [ "$LIVESSID" = "$PKSSID" ]; then log "ap: live SSID $LIVESSID = the packaged one"
  else log "ap: live SSID $LIVESSID differs from the packaged $PKSSID - 0x5703 + identification carry the LIVE one"; fi
else
  grep '^SSID=' "$W2/iap2.cfg" >> "$RUNCFG"; LIVESSID="$PKSSID"
  log "WARNING: could not read the AP's SSID - keeping the packaged $PKSSID"
fi
if [ -n "$LIVEPASS" ]; then
  echo "Passphrase=$LIVEPASS" >> "$RUNCFG"     # echo is a shell builtin: the value never reaches a process list
  if [ "$LIVEPASS" = "$PKPASS" ]; then log "ap: live passphrase read from the AP (same as the packaged one)"
  else log "ap: live passphrase read from the AP (DIFFERS from the packaged one - using the live one)"; fi
else
  grep '^Passphrase=' "$W2/iap2.cfg" >> "$RUNCFG"
  log "WARNING: could not read the AP's passphrase - keeping the packaged one"
  [ "$LIVESSID" != "$PKSSID" ] && log "WARNING: the live SSID differs and its passphrase is unknown - the phone will likely fail to join"
fi
log "ap: live protocol '${LIVEPROTO:-?}' (packaged SecurityType=$(sed -n 's/^SecurityType=//p' "$W2/iap2.cfg" | head -1))"
RUNSSID="$LIVESSID"
if [ -n "$APCH" ]; then echo "Channel=$APCH" >> "$RUNCFG"
else grep '^Channel=' "$W2/iap2.cfg" >> "$RUNCFG"; log "WARNING: AP channel unknown - keeping the packaged Channel= line"; fi
if [ -n "$BTMAC" ] && [ "${W2_BTCFG:-1}" = 1 ]; then
  # ident_info_tspbt @0xd490: component 17 = id, name, MAC (getenv IAP2_BT_STATUS_MAC_ADDR first, then mac=; exactly
  # 17 chars "%hhx:%hhx:..."); a bad MAC drops the component but 4E01/03/05 stay declared, hence only with a valid one
  { echo ""; echo "[bluetooth]"; echo "enable=yes"; echo "id=${W2_BTID:-2}"; echo "name=${W2_BTNAME:-Bluetooth}"
    echo "connectstatus=${W2_BTSTATUS:-enable}"; echo "mac=$BTMAC"; } >> "$RUNCFG"
  log "iap2.cfg: [bluetooth] section added (mac=$BTMAC)"
else log "iap2.cfg: no [bluetooth] section (address undetermined or W2_BTCFG=0)"; fi
if [ "${W2_IDENT:-0}" = 1 ]; then   # ident_info_recvmsgs @0xbd48 appends these after the table walk (strtoul base 0)
  { echo ""; echo "[ident]"; echo "recvmsgs=${W2_RECVMSGS:-0x4E0D,0x4E0E}"; } >> "$RUNCFG"
  log "iap2.cfg: [ident] recvmsgs=${W2_RECVMSGS:-0x4E0D,0x4E0E}"
else log "iap2.cfg: no [ident] section (W2_IDENT=0)"; fi
grep -q '^SSID=.' "$RUNCFG" && grep -q '^Passphrase=.' "$RUNCFG" \
  || { log "ABORT: assembled iap2_run.cfg lost the credentials - reverting hotspot"; sh "$W2/uninstall.sh" "$W2"; exit 1; }

log "overlay $STOCK -> $RUNCFG (RAM only)"
"$W2/pmlink" add "$RUNCFG" "$STOCK" >> "$LOG" 2>&1 || { log "ABORT: pmlink overlay failed - reverting hotspot"; sh "$W2/uninstall.sh" "$W2"; exit 1; }
if grep -q '^\[WiFi\]' "$STOCK" 2>/dev/null; then log "overlay visible: $STOCK now has a [WiFi] section"
else log "WARNING: $STOCK does not show [WiFi] after pmlink - the credential path will not arm"; fi
grep -q "^Channel=${APCH:-x}\$" "$STOCK" 2>/dev/null && log "overlay: Channel=$APCH matches the AP" \
  || log "WARNING: overlay Channel= does not match the AP channel ${APCH:-?}"
grep -q '^\[bluetooth\]' "$STOCK" 2>/dev/null && log "overlay: [bluetooth] section visible"

# D-101: directions over the cable. The copies live in RAM, so pulling the SD card cannot break wired CarPlay; they are
# never rewritten while in place (a running mm-ipod has the library mapped).
wired_nav() {
  RGWDIR="${W2_RGWDIR:-/ramdisk/wcar_rgw}"; RGWLINK="${W2_ESOBIN:-/eso/bin}/apps/mm-ipod"
  [ -f "$W2/mm-ipod.sh" ] && [ -f "$W2/libwirednav.so" ] || { log "wirednav: not packaged - wired CarPlay stays stock"; return; }
  if [ -e "$RGWLINK" ]; then
    if grep -q libwirednav "$RGWLINK" 2>/dev/null; then log "wirednav: already in place"
    else log "wirednav: $RGWLINK exists and is not ours - left alone"; fi
    return
  fi
  mkdir -p "$RGWDIR" 2>/dev/null
  for f in mm-ipod.sh libwirednav.so; do
    cp "$W2/$f" "$RGWDIR/$f" 2>/dev/null
    set -- $(wc -c < "$W2/$f") $(wc -c < "$RGWDIR/$f" 2>/dev/null)
    [ -n "$2" ] && [ "$1" = "$2" ] || { log "wirednav: copy of $f to $RGWDIR failed - wired CarPlay stays stock"; return; }
  done
  chmod 755 "$RGWDIR/mm-ipod.sh" "$RGWDIR/libwirednav.so"
  "$W2/pmlink" add "$RGWDIR/mm-ipod.sh" "$RGWLINK" >> "$LOG" 2>&1
  if grep -q libwirednav "$RGWLINK" 2>/dev/null; then log "wirednav: armed for the next plug-in ($RGWLINK, RAM only)"
  else log "wirednav: the link is not visible - wired CarPlay stays stock"; "$W2/pmlink" del "$RGWLINK" >> "$LOG" 2>&1; fi
}
if [ "${W2_WIREDNAV:-1}" = 1 ]; then wired_nav; else log "wirednav: off (W2_WIREDNAV=0)"; fi

# D-131: while the HMI holds a plugged-in phone back for wireless CarPlay ($SHMEM/wcar_cable.hold), the phone is taken out of
# the USB audio mode the unit puts it in, so its sound stays with CarPlay (src/cablequiet.c). W2_CABLEQUIET=0 = off
if [ "${W2_CABLEQUIET:-1}" = 1 ] && [ -x "$W2/cablequiet" ]; then
  "$W2/cablequiet" -f "$SHMEM/wcar_cable.hold" -l "$W2/cablequiet.log" > /dev/null 2>&1 &
  echo $! > "$W2/cablequiet.pid"; log "cable: charge-only helper started (pid $!)"
fi

# ---------------------------------------------------------------------------------------------------------------
# pf firewall (2026-10-13, trial-5 BT chain review B3). The stock /etc/pf.conf (loaded at boot with `pfctl -ef`)
# ends its hotspot section with
#     block in quick on $wlan_if from any to ($wlan_if)
# so every connection from a Wi-Fi client to the AP's own address is dropped unless an earlier rule passed it
# (FACT-ARTIFACT: on-car recon pf_rules.txt rule 41 + the stock pf.conf text; the CarPlay ports are opened only on the
# wired carplay0). The phone's AirPlay connections to wcard_v2 (control 5100 + the session sockets) would never arrive.
# The `wlan_data` anchor cannot help: it is evaluated AFTER that quick block. So: build a RAM copy of /etc/pf.conf with
# two pass rules inserted right before that line and load it with `pfctl -R` (filter rules ONLY: tables, NAT, queues,
# options and anchor contents stay exactly as they are). uninstall.sh reloads the stock file the same way; an ignition
# cycle reloads it at boot anyway. The Wi-Fi join, DHCP and mDNS multicast are not affected either way.
#   W2_PF=1             0 = leave pf alone (the join is still observable; no AirPlay session can arrive)
#   W2_AUXPORTS=47000,47031   fixed range for wcard_v2's session sockets (-P), opened for TCP and UDP
PFCONF="${W2_PFCONF:-/etc/pf.conf}"
PFW="$W2/pf_wcar.conf"
AUXPORTS="${W2_AUXPORTS:-47000,47031}"
PFCTL="${W2_PFCTL:-}"
if [ -z "$PFCTL" ]; then for c in /armle/sbin/pfctl /mnt/app/armle/sbin/pfctl; do [ -x "$c" ] && { PFCTL="$c"; break; }; done; fi
[ -n "$PFCTL" ] || PFCTL=pfctl
PF_ARMED=0
pf_open() {
  AUXLO="${AUXPORTS%,*}"; AUXHI="${AUXPORTS#*,}"
  case "$AUXLO$AUXHI" in ''|*[!0-9]*) log "pf: W2_AUXPORTS='$AUXPORTS' is not lo,hi - pf left alone"; return 1;; esac
  [ -f "$PFCONF" ] || { log "pf: $PFCONF not found - pf left alone"; return 1; }
  PFLINE='^block in quick on [$]wlan_if from any to ([$]wlan_if)'
  n=$(grep -c "$PFLINE" "$PFCONF" 2>/dev/null)
  [ "$n" = 1 ] || { log "pf: anchor line found $n times in $PFCONF (expected 1) - pf left alone"; return 1; }
  N=$(grep -n "$PFLINE" "$PFCONF" | head -1); N="${N%%:*}"
  case "$N" in ''|*[!0-9]*) log "pf: could not number the anchor line - pf left alone"; return 1;; esac
  "$PFCTL" -sr > "$W2/pf_rules_before.txt" 2>&1
  {
    sed -n "1,$((N-1))p" "$PFCONF"
    echo "# wcard_v2 wireless CarPlay session (RAM-only trial overlay; uninstall.sh reloads $PFCONF)"
    echo "pass in quick on \$wlan_if proto tcp from any to (\$wlan_if) port { ${W2_PORT:-5100}, $AUXLO:$AUXHI } keep state allow-opts"
    echo "pass in quick on \$wlan_if proto udp from any to (\$wlan_if) port { 5353, $AUXLO:$AUXHI } keep state allow-opts"
    sed -n "$N,\$p" "$PFCONF"
  } > "$PFW"
  if "$PFCTL" -R -f "$PFW" > "$W2/pf_load.txt" 2>&1; then
    "$PFCTL" -sr > "$W2/pf_rules_after.txt" 2>&1
    if grep -q "$AUXLO" "$W2/pf_rules_after.txt"; then
      echo "PF_LOADED=1" > "$W2/pf.state"; PF_ARMED=1
      log "pf: hotspot rules loaded (tcp ${W2_PORT:-5100} + $AUXLO-$AUXHI, udp 5353 + $AUXLO-$AUXHI pass to the AP before the stock block; filter rules only)"
      return 0
    fi
    echo "PF_LOADED=1" > "$W2/pf.state"   # loaded but not visible: uninstall reloads the stock file anyway
    log "pf: WARNING load reported success but the rules are not in 'pfctl -sr' (see pf_rules_after.txt)"
    return 1
  fi
  log "pf: load FAILED (ruleset unchanged - pfctl loads atomically): $(head -2 "$W2/pf_load.txt")"
  return 1
}
if [ "${W2_PF:-1}" = 1 ]; then pf_open; else log "pf: disabled (W2_PF=0) - the AirPlay session ports stay blocked on uap0"; fi

start_mdnsd() {   # factory recipe (FACT-VEHICLE, v1.0 drive)
  rm -rf "$MDNSD_RUN"; mkdir -p "$MDNSD_RUN"; chmod a+w "$MDNSD_RUN"
  MDNS_DIRECTLINK_IFACE=uap0 mDNSPlatformDefaultProbeCountForTypeUnique=0 \
    "$MDNSD_BIN" >> "$W2/mdnsd.out" 2>&1 &
  MDNS_AT=${SECONDS:-0}
}
mdnsd_settle() {   # D-133: its two seconds pass while iap2btd starts; only the receiver needs mdnsd
  [ -n "$MDNS_AT" ] || return 0
  for n in 1 2; do [ $((${SECONDS:-0} - MDNS_AT)) -lt 2 ] && sleep 1; done
  MDNS_AT=""
}
MDNS_AT=""
pidin arg 2>/dev/null | grep -q '[m]dnsd' || start_mdnsd
pidin arg 2>/dev/null | grep '[m]dnsd' > "$W2/mdnsd.pidin" 2>&1

# ---------------------------------------------------------------------------------------------------------------
# D-098: TCP acknowledgements at once. Saved in tcp.state for uninstall.sh.
if [ "${W2_TCP:-1}" = 1 ]; then
  SYSCTL="${W2_SYSCTL:-}"
  [ -z "$SYSCTL" ] && for c in /bin/sysctl /sbin/sysctl /usr/sbin/sysctl /mnt/app/armle/sbin/sysctl /mnt/app/armle/usr/sbin/sysctl /mnt/app/armle/bin/sysctl; do [ -x "$c" ] && { SYSCTL="$c"; break; }; done
  if [ -z "$SYSCTL" ]; then log "tcp: no sysctl on this unit - stock acknowledgement timing"
  else
    TCPKEEP=0; [ -f "$W2/tcp.state" ] && TCPKEEP=1
    for kv in kern.sbmax=1048576 net.inet.tcp.ack_on_push=1 net.inet.tcp.delack_ticks=1; do
      k="${kv%%=*}"; v="${kv#*=}"; o=$("$SYSCTL" -n "$k" 2>/dev/null)
      case "$o" in ''|*[!0-9]*) log "tcp: $k not available"; continue;; esac
      [ "$k" = kern.sbmax ] && [ "$o" -ge "$v" ] && continue
      [ "$TCPKEEP" = 0 ] && echo "$k=$o" >> "$W2/tcp.state"
      "$SYSCTL" -w "$k=$v" > /dev/null 2>&1; log "tcp: $k $o -> $("$SYSCTL" -n "$k" 2>/dev/null)"
    done
  fi
fi
# iAP2 over Bluetooth, PIECE 2: the engine daemon over the bridge. Runs AFTER the hotspot
# is configured (its config carries the AP channel the phone will be told to join) and
# AFTER the /etc/mm/iap2.cfg overlay exists (the same armed file is passed via --config).
# It retries its bridge connect forever, so the later start after the BT restart is safe.
bt_name_from_btstack() {   # the car's BT name exactly as btstack holds it (libbtiap "[btiap] local name: ...",
                           # copied from ME_SetLocalDeviceName's pointer, FACT-ARTIFACT 0x1dd630); the iAP2
                           # identification Name should equal the name the iPhone lists (EIR)
  w="${W2_BTNAME_WAIT:-30}"; t=0
  while [ "$t" -lt "$w" ]; do
    line=$(grep '\[btiap\] local name: ' "$BTIAP_LOG" 2>/dev/null | head -1)
    if [ -n "$line" ]; then
      W2_BTNAME="${line#*local name: }"
      log "bt: car Bluetooth name from btstack: '$W2_BTNAME' (used as the iAP2 identification Name)"
      return 0
    fi
    grep -qE 'local name not set|RF_RegisterServerChannel failed|SDP_AddRecord failed|never became ready' "$BTIAP_LOG" 2>/dev/null && break
    sleep 2; t=$((t+2))
  done
  log "bt: car Bluetooth name not reported by btstack (waited ~${t}s) - iap2btd uses its default Name"
  return 1
}
if [ "${W2_IAP2BTD:-0}" = 1 ] && [ "$BTIAP_ARMED" = 1 ] && [ -z "$W2_BTNAME" ]; then bt_name_from_btstack; fi

if [ "${W2_IAP2BTD:-0}" = 1 ]; then
  if [ "$BTIAP_ARMED" = 1 ] && [ -x "$W2/iap2btd" ] && [ -z "$BTMAC" ]; then
    log "iap2btd: skipped - car BT address unknown (identification would carry 00:00:00:00:00:00); set W2_BTMAC"
  elif [ "$BTIAP_ARMED" = 1 ] && [ -x "$W2/iap2btd" ]; then
    # Pre-seed the MFi guard CLOSED before the daemon can run: iap2btd is fail-closed and will
    # refuse to touch /dev/i2c8 until guard_check (D-111, below) affirmatively sees mm-ipod
    # absent and writes "0". This removes the old startup window (absent file used to mean "proceed").
    echo 1 > "$SHMEM/wcar_mmipod" 2>/dev/null
    # simplified flow (D-058): iap2btd declares 4300/4301 and answers the phone's CarPlayAvailability
    # with CarPlayStartSession from this file (written by start_publish once wcard_v2 is up)
    rm -f "$SHMEM/wcar_start.txt"; STARTARG=""
    [ "${W2_START:-1}" = 1 ] && STARTARG="--start $SHMEM/wcar_start.txt"
    # D-071: with the tunnel instance running too, both serialise their MFi ops on one lock file
    rm -f "$SHMEM/wcar_mfi.lock"; MFILOCK=""
    [ "${W2_IAP2AIR:-0}" = 1 ] && MFILOCK="--mfi-lock $SHMEM/wcar_mfi.lock"
    MFILOCK="$MFILOCK --apch $SHMEM/wcar_apch.txt"   # D-092: 0x5703 names the AP's live channel
    if [ -n "$W2_BTNAME" ]; then
      "$W2/iap2btd" --config "$RUNCFG" --bridge "$SHMEM/wcar_iap2_bt" --log "$W2/iap2btd.log" --btmac "$BTMAC" --name "$W2_BTNAME" --status "$BTFILE" --run "$RUN" $STARTARG $MFILOCK &
    else
      "$W2/iap2btd" --config "$RUNCFG" --bridge "$SHMEM/wcar_iap2_bt" --log "$W2/iap2btd.log" --btmac "$BTMAC" --status "$BTFILE" --run "$RUN" $STARTARG $MFILOCK &
    fi
    echo $! > "$W2/iap2btd.pid"
    log "+$((${WCAR_T0:-0} + ${SECONDS:-0})) iap2btd started (pid $(cat "$W2/iap2btd.pid"), status $BTFILE, run $RUN); mm-ipod guard pre-seeded CLOSED at $SHMEM/wcar_mmipod"
  else
    log "iap2btd: skipped (bridge not armed or binary not staged)"
  fi
else
  log "iap2btd: disabled (W2_IAP2BTD not 1)"
fi

# D-071: iAP2 inside the CarPlay session. The phone offers iAPChannel, opens the type-130 iAP DataStream and sends
# disableBluetooth; like LIVI (livi_sock.rs run_tunnel) a second engine runs a FRESH iAP2 session over that tunnel.
# wcard_v2 (-Y "$SHMEM/wcar_iap2_air") relays raw link bytes; iap2btd --tunnel connects to it and starts every
# accepted connection with detect + SYN (LIVI link profile: max_out 4, control v2, zero-ack). Same binary, same
# fail-closed mm-ipod guard; the chip is shared with the Bluetooth instance through --mfi-lock.
TUNFILE="$SHMEM/wcar_tun.txt"
if [ "${W2_IAP2AIR:-0}" = 1 ]; then
  if [ ! -x "$W2/iap2btd" ]; then
    log "iap2btd tunnel: skipped (binary not staged)"
  elif [ -z "$BTMAC" ]; then
    log "iap2btd tunnel: skipped - car BT address unknown (its identification carries it, as LIVI's tunnel ident does); set W2_BTMAC"
  else
    echo 1 > "$SHMEM/wcar_mmipod" 2>/dev/null          # guard CLOSED until the monitor has seen mm-ipod absent
    TSTARTARG=""
    [ "${W2_START:-1}" = 1 ] && [ "${W2_IAP2AIR_START:-1}" = 1 ] && TSTARTARG="--start $SHMEM/wcar_start.txt"
    rm -f "$TUNFILE" "$TUNFILE.tmp"
    NPARG=""
    [ "${W2_NOWPLAYING:-1}" = 1 ] && NPARG="--nowplaying $SHMEM/wcar_np.txt"
    # D-079: the car's GPS for the phone (stage H writes $SHMEM/wcar_gps.txt; positions never logged) and the phone's
    # route guidance for stage H (any CarPlay navigation app; $SHMEM/wcar_rg.txt) - both tunnel-only, shed first on a 1D03
    [ "${W2_GPS:-1}" = 1 ] && NPARG="$NPARG --gps $SHMEM/wcar_gps.txt"
    [ "${W2_RG:-1}" = 1 ] && NPARG="$NPARG --routeguidance $SHMEM/wcar_rg.txt"
    # D-090: the phone's carrier name + signal for the cluster's phone screen (stage H -> the stock telephony state)
    rm -f "$SHMEM/wcar_comm.txt" "$SHMEM/wcar_comm.txt.tmp"
    [ "${W2_COMM:-1}" = 1 ] && NPARG="$NPARG --comms $SHMEM/wcar_comm.txt"
    # D-097: calls + recents for the cluster's phone screen, dial/answer/hang-up requests from it (stage H; RAM only)
    rm -f "$SHMEM/wcar_tel.txt" "$SHMEM/wcar_tel.txt.tmp" "$SHMEM/wcar_tel.req" "$SHMEM/wcar_tel.req.tmp"
    [ "${W2_TEL:-1}" = 1 ] && NPARG="$NPARG --phone $SHMEM/wcar_tel.txt --phonereq $SHMEM/wcar_tel.req"
    rm -f "$SHMEM/wcar_np.txt" "$SHMEM/wcar_np.txt.tmp"
    if [ -n "$W2_BTNAME" ]; then
      "$W2/iap2btd" --tunnel --config "$RUNCFG" --bridge "$SHMEM/wcar_iap2_air" --log "$W2/iap2btd_tun.log" --btmac "$BTMAC" --name "$W2_BTNAME" --status "$TUNFILE" --run "$RUN" --mfi-lock "$SHMEM/wcar_mfi.lock" $TSTARTARG $NPARG &
    else
      "$W2/iap2btd" --tunnel --config "$RUNCFG" --bridge "$SHMEM/wcar_iap2_air" --log "$W2/iap2btd_tun.log" --btmac "$BTMAC" --status "$TUNFILE" --run "$RUN" --mfi-lock "$SHMEM/wcar_mfi.lock" $TSTARTARG $NPARG &
    fi
    echo $! > "$W2/iap2btd_tun.pid"
    log "iap2btd tunnel started (pid $(cat "$W2/iap2btd_tun.pid"), relay $SHMEM/wcar_iap2_air, status $TUNFILE, MFi lock $SHMEM/wcar_mfi.lock)"
  fi
else
  log "iap2btd tunnel: disabled (W2_IAP2AIR not 1)"
fi

snapshot() {   # $1 = tag; process table excerpt, hotspot interface + its clients, sockets
  [ "${W2_PERM:-0}" = 1 ] && return 0
  {
    echo "== snapshot $1 (t=${t:-0}s)"
    pidin arg 2>/dev/null | grep -E '[m]m-ipod|[m]dnsd|[w]card|[d]io_manager|[u]sblauncher|[i]o-pkt|[b]tstack|[i]ap2btd'
    "$IFCONFIG" uap0 2>/dev/null
    uap sta_list 2>/dev/null
    uap sys_cfg_channel_ext 2>/dev/null
    netstat -an 2>/dev/null | grep -E '5100|5000|5353|LISTEN' | head -40
  } >> "$W2/diag.txt" 2>&1
}

# Each mm-ipod instance gets its own SD copy of the stock iAP2 log, refreshed every POLL seconds while it lives;
# every process change, hotspot client change and notable iAP2 message is a timestamped line in events.txt.
POLL="${W2_POLL:-3}"
# D-111: the same mm-ipod check from the moment iap2btd runs, not only from the first poll_tick (30 s later in the emulator:
# receiver start, screens, diagnostics) - a phone that connects early waited for it. It repeats until poll_tick takes over, so
# a cable plugged in meanwhile closes the guard again. The guard opens only when the process list was really read and has no mm-ipod.
GWTMP="$SHMEM/wcar_guard.tmp"
guard_check() {
  pidin arg > "$GWTMP" 2>/dev/null; g=1
  [ -s "$GWTMP" ] && ! grep -q 'mm-ipod' "$GWTMP" && g=0
  echo "$g" > "$SHMEM/wcar_mmipod" 2>/dev/null
}
GWPID=""
for f in "$W2/iap2btd.pid" "$W2/iap2btd_tun.pid"; do
  [ -z "$GWPID" ] && [ -f "$f" ] && { [ "${W2_IAP2BTD:-0}" = 1 ] || [ "${W2_IAP2AIR:-0}" = 1 ]; } && read gp < "$f" && [ -n "$gp" ] && kill -0 "$gp" 2>/dev/null || continue
  ( while kill -0 "$gp" 2>/dev/null; do guard_check; sleep "$POLL"; done ) &
  GWPID=$!; log "mm-ipod guard: checked every ${POLL}s from now on"
done
guard_takeover() {   # poll_tick does the check from here on
  [ -n "$GWPID" ] || return 0
  kill "$GWPID" 2>/dev/null; wait "$GWPID" 2>/dev/null; GWPID=""; rm -f "$GWTMP"
}
PTMP="${W2_PTMP:-/dev/shmem/wcar_pidin.txt}"
pids_of() {   # space-separated pids of processes matching $1 (no subshell pipeline, no printf)
  pidin arg 2>/dev/null | grep "$1" > "$PTMP" 2>/dev/null
  r=""; while read p rest; do r="$r$p "; done < "$PTMP"; echo "$r"
}
ev() { echo "t=${t:-0}s $*" >> "$W2/events.txt"; }
NOSECRET='pass|psk|ssid|key|secret'   # never copy hotspot credentials out of env/PPS dumps
IPOD=""; MDNS=""; DIO=""; NINST=0; STA=""; MDNS_GONE=0; MDNS_STARTS=0; SEEN=" "

dump_dir() {   # $1 = dir; plain files one level down (no find on the unit)
  for f in "$1"/* "$1"/*/*; do
    [ -f "$f" ] || continue
    echo "-- $f"; grep -viE "$NOSECRET" "$f" 2>/dev/null | head -60
  done
}

instance_extras() {   # $1 = mm-ipod pid, $2 = file tag
  {
    echo "== mm-ipod $1 env (t=${t}s)"; pidin -p "$1" env 2>/dev/null | grep -viE "$NOSECRET"
    echo "== /ramdisk/pps/iap2 (t=${t}s)"; dump_dir /ramdisk/pps/iap2
  } > "$W2/inst_$2.txt" 2>&1
}

bt_recon() {   # one-off
  {
    echo "== bluetooth recon (t=${t}s)"
    ls -l "$BDADDR" 2>/dev/null
    ls -l /ramdisk/pps 2>/dev/null
    for d in /ramdisk/pps/*; do
      case "$d" in *[Bb][Tt]*|*[Bb]lue*) echo "== $d"; dump_dir "$d";; esac
    done
    pidin arg 2>/dev/null | grep -iE '[b]t|[b]lue' | head -20
  } > "$W2/bt_recon.txt" 2>&1
}

# iAP2 messages worth a line in events.txt (stock driver log format "[4E0D] Name"), once per instance and id
IAP2_EVENTS="${W2_IAP2_EVENTS:-1D03 5702 5703 4E0D 4E0E 4E0B 4E01 4E03 4E04 4E05 4300 4301}"
iap2_scan() {   # $1 = instance log copy
  for id in $IAP2_EVENTS; do
    case "$SEEN" in *" $INSTTAG:$id "*) continue;; esac
    if grep -q "\[$id\]" "$1" 2>/dev/null; then
      SEEN="$SEEN$INSTTAG:$id "
      ev "*** iAP2 [$id] seen (instance $INSTTAG): $(grep "\[$id\]" "$1" | head -1 | sed 's/^ *//' 2>/dev/null)"
      case "$id" in 4E0D|4E0E) grep -A6 "\[$id\]" "$1" 2>/dev/null | grep -viE "$NOSECRET" | head -14 >> "$W2/events.txt";; esac
    fi
  done
  case "$SEEN" in *" $INSTTAG:WIRELESSWORD "*) ;; *)
    grep -qE 'WirelessCarPlay|DeviceTransportIdentifier|OOBBTPairing|Invalid packet' "$1" 2>/dev/null && {
      SEEN="$SEEN$INSTTAG:WIRELESSWORD "; ev "*** iAP2 wireless/Invalid-packet text seen (instance $INSTTAG) - see iap2_$INSTTAG.log"; } ;;
  esac
}

HSCHK=0
BTSTAGE=""; BTSTAGE_FILE="$SHMEM/wcar_bt_stage.txt"
bt_stage() {   # early chain stages for the HMI popup: wcard_v2 (-B) maps them to hmi=CONNECTING
  [ "$BTIAP_ARMED" = 1 ] || return 0
  st=""
  grep -q 'ev OPEN_IND' "$BTIAP_LOG" 2>/dev/null && st="BT_LINK"
  if [ -f "$W2/iap2btd.log" ]; then
    grep -q 'ev LINK_UP' "$W2/iap2btd.log" 2>/dev/null && st="BT_LINK"
    grep -q 'ev AUTH_OK' "$W2/iap2btd.log" 2>/dev/null && st="BT_AUTH"
    grep -q 'ev WIFI_SENT' "$W2/iap2btd.log" 2>/dev/null && st="BT_WIFI"
  fi
  [ -n "$st" ] && [ "$st" != "$BTSTAGE" ] || return 0
  BTSTAGE="$st"
  echo "$st" > "$BTSTAGE_FILE.tmp" 2>/dev/null && mv "$BTSTAGE_FILE.tmp" "$BTSTAGE_FILE" 2>/dev/null
  ev "HMI stage: $st"
}
# CarPlayStartSession data (D-058, simplified flow): iap2btd answers the phone's 0x4300 with 0x4301 =
# {SSID, passphrase, channel, uap0's fe80 link-local, port, the receiver's deviceid + PUBLIC key,
# srcvers} (LIVI bringup.rs). wcard_v2 logs its identity line ~2-3 s after start; iap2btd re-reads the
# file on every 4301 attempt (500 ms retries for 30 s), so a late file only delays the answer.
start_publish() {
  [ "${W2_START:-1}" = 1 ] || return 0
  sf="$SHMEM/wcar_start.txt"; i=0; idl=""
  while [ $i -lt "${W2_START_WAIT:-10}" ]; do
    idl=$(grep 'receiver identity:' "$W2/wcard_v2.log" 2>/dev/null | tail -1)
    [ -n "$idl" ] && break
    sleep 1; i=$((i+1))
  done
  sdev=$(echo "$idl" | sed -n 's/.* deviceid=\([0-9A-Fa-f:]*\) .*/\1/p')
  spk=$(echo "$idl" | sed -n 's/.* pk=\([0-9a-f]*\)$/\1/p')
  ssv=$(echo "$idl" | sed -n 's/.* srcvers=\([^ ]*\) .*/\1/p')
  sip=$("$IFCONFIG" uap0 2>/dev/null | awk '$1=="inet6" && $2 ~ /^fe80:/ {print $2; exit}' | sed 's/%.*//')
  if [ -n "$sdev" ] && [ "${#spk}" = 64 ] && [ -n "$sip" ]; then
    { echo "ip=$sip"; echo "port=${W2_PORT:-5100}"; echo "deviceid=$sdev"; echo "publickey=$spk"
      echo "srcvers=${ssv:-320.17.3}"; } > "$sf.tmp" 2>/dev/null && mv "$sf.tmp" "$sf" 2>/dev/null
    log "start: CarPlayStartSession data ready (ip=$sip port=${W2_PORT:-5100} deviceid=$sdev pk ${#spk} hex srcvers=${ssv:-320.17.3})"
  else
    log "WARNING: CarPlayStartSession data incomplete (deviceid='$sdev' pk=${#spk} hex ip6='$sip') - iap2btd cannot answer 0x4300"
  fi
}

poll_tick() {
  bt_stage
  # the AP must keep the SSID that 0x5703 and the identification named (trial 16: they disagreed for the whole session)
  new=$("$IFCONFIG" uap0 2>/dev/null | awk '$1=="ssid"{print $2; exit}')
  [ -n "$new" ] && [ "$new" != "${APSSID_SEEN:-$RUNSSID}" ] && { ev "*** AP SSID changed mid-session: '${APSSID_SEEN:-$RUNSSID}' -> '$new' (0x5703 names '$RUNSSID')"; APSSID_SEEN="$new"; }
  new=$(pids_of '[m]m-ipod'); [ "$new" != "$IPOD" ] && { ev "mm-ipod: '$IPOD' -> '$new'"; IPOD="$new"; changed=1; }
  # mm-ipod guard for iap2btd's MFi ops (the chip belongs to the stock driver while it runs) - both instances
  if [ "${W2_IAP2BTD:-0}" = 1 ] || [ "${W2_IAP2AIR:-0}" = 1 ]; then
    guard_takeover
    if [ -n "$IPOD" ]; then echo 1 > "$SHMEM/wcar_mmipod" 2>/dev/null; else echo 0 > "$SHMEM/wcar_mmipod" 2>/dev/null; fi
  fi
  new=$(pids_of '[m]dnsd');   [ "$new" != "$MDNS" ] && { ev "mdnsd: '$MDNS' -> '$new'"; MDNS="$new"; changed=1; }
  new=$(pids_of '[d]io_manager'); [ "$new" != "$DIO" ] && { ev "dio_manager: '$DIO' -> '$new'"; DIO="$new"; changed=1; }
  if [ -z "$MDNS" ] && [ -z "$DIO" ]; then
    MDNS_GONE=$((MDNS_GONE+POLL))
    if [ "$MDNS_GONE" -ge 6 ] && [ "$MDNS_STARTS" -lt 20 ]; then
      MDNS_STARTS=$((MDNS_STARTS+1)); ev "mdnsd absent ${MDNS_GONE}s with no wired session: starting it (#$MDNS_STARTS)"
      start_mdnsd; mdnsd_settle; MDNS_GONE=0
    fi
  else MDNS_GONE=0; fi
  set -- $IPOD; last=""; for p in "$@"; do last="$p"; done   # newest instance = last listed
  if [ -n "$last" ] && [ "$last" != "$CURINST" ]; then
    NINST=$((NINST+1)); CURINST="$last"; n="$NINST"; [ "$n" -lt 10 ] && n="0$n"; INSTTAG="${n}_$last"
    ev "iap2 log instance $INSTTAG"; instance_extras "$last" "$INSTTAG"
  fi
  if [ -n "$CURINST" ] && [ -f "$IAP2LOG" ] && [ "${W2_PERM:-0}" = 0 ]; then
    log_redacted "$IAP2LOG" "$W2/iap2_$INSTTAG.log"
    grep -qE 'RequestAccessoryWiFi|5702' "$W2/iap2_$INSTTAG.log" 2>/dev/null && [ "$SAW5702" != "$INSTTAG" ] \
      && { SAW5702="$INSTTAG"; ev "*** phone sent RequestAccessoryWiFiConfigurationInformation (instance $INSTTAG)"; }
    iap2_scan "$W2/iap2_$INSTTAG.log"
  fi
  uap sta_list > "$W2/sta_now.txt" 2>&1
  new=$(grep -i 'number of sta' "$W2/sta_now.txt")
  if [ "$new" != "$STA" ]; then
    ev "hotspot: $new"; STA="$new"; changed=1
    grep -viE 'number of sta' "$W2/sta_now.txt" | grep . | head -10 >> "$W2/events.txt"   # the joined station(s)
  fi
  # wcar-status/2 "arm" heartbeat: stage 5 (JOINED) once a station is associated, else 1;
  # ap/ch/band/sta/wired/bt are diagnostics the stage-H reader logs
  STA_N=$(sta_count "$STA")
  APUP=1
  if [ "$BTIAP_ARMED" = 1 ]; then BTSTATE=active; else BTSTATE=notarmed; fi
  if [ "$STA_N" -gt "${STA0:-0}" ]; then arm_stage=5; else arm_stage=1; fi
  arm_write "$arm_stage" "$ARM_ERR"
  HSCHK=$((HSCHK+POLL))
  if [ "$HSCHK" -ge 30 ]; then   # O2: a mid-session BT CHIP ERROR reset re-runs reset_bt.sh and rebuilds uap0
    HSCHK=0                      # stock; the stock Wi-Fi manager can also re-create the AP. Log drift, and
    if uap_chan poll; then       # RE-ASSERT the armed hotspot config (W2_HSASSERT=1) rather than watch it die.
      APUP=1
      if [ -n "$APCH" ] && [ "$CH" != "$APCH" ]; then
        ev "*** hotspot channel drift: AP now on ${CH:-?} (armed for $APCH)"
        DRIFTN=$((DRIFTN+1))
        if [ "${W2_HSASSERT:-1}" = 1 ] && [ "$DRIFTN" -ge 2 ] && [ $((t - LASTASSERT)) -ge "${W2_HSASSERT_MIN:-90}" ]; then
          ev "hotspot: re-asserting armed config (drift, attempt $((LASTASSERT_N+1)))"
          LASTASSERT_N=$((LASTASSERT_N+1)); LASTASSERT="$t"; DRIFTN=0
          hs_apply >> "$LOG" 2>&1
          { echo "== after re-assert #$LASTASSERT_N"; uap sys_cfg_bss_status; uap sys_cfg_channel_ext; uap sys_cfg_custom_ie; } > "$W2/hotspot_reassert_$LASTASSERT_N.txt" 2>&1
          uap_chan ra$LASTASSERT_N
          ev "hotspot: re-assert readback channel=${CH:-?} band=${BAND:-?} (target $APCH)"
        fi
      elif [ "$CH" = "$APCH" ]; then
        DRIFTN=0
      fi
    else
      APUP=0; ARM_ERR=ap_lost
      ev "hotspot: uap0 readback failed - arm err=ap_lost"
    fi
  fi
  # a btstack restart (CHIP ERROR recovery) certainly re-ran reset_bt.sh: re-assert after uap0 returns
  if [ "$BTIAP_ARMED" = 1 ] && [ "${W2_HSASSERT:-1}" = 1 ]; then
    new=$(pids_of '[b]tstack')
    if [ -n "$BTPID" ] && [ "$new" != "$BTPID" ]; then
      ev "btstack restarted mid-session ('$BTPID' -> '$new') - its reset_bt.sh wipes the hotspot; re-assert armed"
      diag_restart
      engine_breaker
      if [ -z "$new" ]; then
        :   # btstack down: the launcher is restarting it; the next poll retries
      elif [ $((t - LASTASSERT)) -ge "${W2_HSASSERT_MIN:-90}" ]; then
        LASTASSERT_N=$((LASTASSERT_N+1)); LASTASSERT="$t"
        if btiap_wait_uap0; then
          hs_apply >> "$LOG" 2>&1
          uap_chan rbt$LASTASSERT_N
          ev "hotspot: re-asserted after BT reset (channel=${CH:-?}, target $APCH)"
        else
          ev "hotspot: WARNING uap0 did not return within ${W2_BTRESET_WAIT:-75}s of the BT reset"
        fi
      fi
    fi
    BTPID="$new"
  fi
  [ "${changed:-0}" = 1 ] && { snapshot "change"; changed=0; }
}

save_iap2_log() {   # latest copy under the old name too (uninstall.sh and the manifest read it)
  [ "${W2_PERM:-0}" = 1 ] && return 0
  [ -f "$IAP2LOG" ] && log_redacted "$IAP2LOG" "$W2/iap2.log"
  [ -f "$SHMEM/wcar_rgw.log" ] && cp "$SHMEM/wcar_rgw.log" "$W2/wcar_rgw.log" 2>/dev/null   # D-101 (no road names in it)
  [ -f "$STATUS" ] && cp "$STATUS" "$W2/status.txt" 2>/dev/null
  [ -f "$ARMF" ] && cp "$ARMF" "$W2/wcar_arm.txt" 2>/dev/null
  [ -f "$BTFILE" ] && cp "$BTFILE" "$W2/wcar_bt.txt" 2>/dev/null
  [ -f "$TUNFILE" ] && cp "$TUNFILE" "$W2/wcar_tun.txt" 2>/dev/null
  if [ -f "$W2/iap2btd_tun.log" ]; then
    grep -q 'tunnel: connected' "$W2/iap2btd_tun.log" 2>/dev/null && { case "$SEEN" in *" TUN_CONN "*) ;; *) SEEN="$SEEN TUN_CONN "; ev "*** iap2btd tunnel: relay connected (fresh iAP2 session over the iAP DataStream)";; esac; }
    grep -q 'ev LINK_UP' "$W2/iap2btd_tun.log" 2>/dev/null && { case "$SEEN" in *" TUN_LINK "*) ;; *) SEEN="$SEEN TUN_LINK "; ev "*** iap2btd tunnel: iAP2 link up over the tunnel";; esac; }
    grep -q 'ev IDENT_ACCEPTED' "$W2/iap2btd_tun.log" 2>/dev/null && { case "$SEEN" in *" TUN_IDENT "*) ;; *) SEEN="$SEEN TUN_IDENT "; ev "*** iap2btd tunnel: identification accepted";; esac; }
    grep -q 'ev AUTH_OK' "$W2/iap2btd_tun.log" 2>/dev/null && { case "$SEEN" in *" TUN_AUTH "*) ;; *) SEEN="$SEEN TUN_AUTH "; ev "*** iap2btd tunnel: MFi authentication OK over the iAP DataStream";; esac; }
    grep -q 'np: #[0-9]* update' "$W2/iap2btd_tun.log" 2>/dev/null && { case "$SEEN" in *" TUN_NP "*) ;; *) SEEN="$SEEN TUN_NP "; ev "*** iap2btd tunnel: Now Playing updates arriving (cluster title source)";; esac; }
  fi
  if [ "$BTIAP_ARMED" = 1 ]; then
    [ -f "$BTIAP_LOG" ] && cp "$BTIAP_LOG" "$W2/btiap.log" 2>/dev/null
    [ -S "$SHMEM/wcar_iap2_bt" ] && ev "btiap: bridge socket up"
    grep -q 'SDP record added' "$BTIAP_LOG" 2>/dev/null && { case "$SEEN" in *" BTIAP_SDP "*) ;; *) SEEN="$SEEN BTIAP_SDP "; ev "*** btiap: iAP2 SDP record added (RFCOMM service live)";; esac; }
    grep -q 'discoverable ARMED' "$BTIAP_LOG" 2>/dev/null && { case "$SEEN" in *" BTIAP_DISC "*) ;; *) SEEN="$SEEN BTIAP_DISC "; ev "*** btiap: car discoverable (inquiry+page scan asserted)";; esac; }
    grep -q 'iap2btd connected' "$BTIAP_LOG" 2>/dev/null && { case "$SEEN" in *" BTIAP_BRIDGE "*) ;; *) SEEN="$SEEN BTIAP_BRIDGE "; ev "*** btiap: iap2btd connected to the bridge";; esac; }
    grep -q 'ev OPEN_IND' "$BTIAP_LOG" 2>/dev/null && { case "$SEEN" in *" BTIAP_OPEN "*) ;; *) SEEN="$SEEN BTIAP_OPEN "; ev "*** btiap: INCOMING RFCOMM CONNECTION (the phone found the iAP2 service!)";; esac; }
    grep -q 'ev DATA' "$BTIAP_LOG" 2>/dev/null && { case "$SEEN" in *" BTIAP_DATA "*) ;; *) SEEN="$SEEN BTIAP_DATA "; ev "*** btiap: RFCOMM data flowing";; esac; }
    [ -f "$W2/iap2btd.log" ] && grep -q 'ev AUTH_OK' "$W2/iap2btd.log" 2>/dev/null && { case "$SEEN" in *" IAP2BTD_AUTH "*) ;; *) SEEN="$SEEN IAP2BTD_AUTH "; ev "*** iap2btd: MFi authentication OK over Bluetooth";; esac; }
  fi
}

# ---- trial 11 diagnostics: the unit's own system log + crash dumps, straight onto the SD (read-only on the unit) ----
DIAGDIR="$W2/diag"; DUMPDIRS="${W2_DUMPDIRS:-/var/dumps}"; DUMPSEEN=" "; DUMPPEND=" "; RESTARTN=0; ENG_RESTARTS=0; SLOGT=0
diag_on() { [ "${W2_DIAG:-1}" = 1 ]; }
slog_snap() {   # $1 = tag
  diag_on || return 0
  sloginfo > "$DIAGDIR/slog_$1.txt" 2>&1
}
dump_scan() {   # copy core files of our processes once their size is stable across two scans (dumper may still write)
  diag_on || return 0
  for d in $DUMPDIRS; do
    [ -d "$d" ] || continue
    ls -l "$d" > "$DIAGDIR/dumps_ls_now.txt" 2>&1
    for f in "$d"/*; do
      [ -f "$f" ] || continue
      b="${f##*/}"
      case "$b" in *btstack*|*iap2btd*|*wcard*) ;; *) continue;; esac
      set -- $(ls -l "$f" 2>/dev/null); sz="$5"; key="$b:$sz"
      case "$DUMPSEEN" in *" $key "*) continue;; esac
      case "$DUMPPEND" in
        *" $key "*) mkdir -p "$DIAGDIR/dumps"
                    cp "$f" "$DIAGDIR/dumps/$b.$sz" 2>/dev/null \
                      && { DUMPSEEN="$DUMPSEEN$key "; ev "*** diag: crash dump copied: $b ($sz bytes)"; };;
        *) DUMPPEND="$DUMPPEND$key ";;
      esac
    done
  done
}
diag_start() {
  diag_on || return 0
  mkdir -p "$DIAGDIR"
  set -- $(pidin -p dumper arg 2>/dev/null | tail -1); prev=""
  for a in "$@"; do [ "$prev" = "-d" ] && DUMPDIRS="$a $DUMPDIRS"; prev="$a"; done
  { echo "dumper: $(pidin -p dumper arg 2>/dev/null | tail -1 | grep -viE "$NOSECRET")"; echo "dump dirs: $DUMPDIRS"
    for d in $DUMPDIRS; do echo "== $d"; ls -l "$d" 2>&1; done; } > "$DIAGDIR/dumps_start.txt" 2>&1
  log "diag: system log + crash dumps -> $DIAGDIR (dump dirs: $DUMPDIRS)"
  slog_snap start
  dump_scan
}
diag_tick() {   # every 15 s from the session loop
  diag_on || return 0
  dump_scan
  [ -f "$SHMEM/wcarhmi.log" ] && cp "$SHMEM/wcarhmi.log" "$W2/wcarhmi.log" 2>/dev/null
  [ $((t - SLOGT)) -ge 60 ] && { SLOGT="$t"; slog_snap latest; }
}
diag_restart() {   # a btstack restart was just detected
  RESTARTN=$((RESTARTN+1))
  [ "$RESTARTN" -le 4 ] && slog_snap "restart$RESTARTN"
  { echo "== restart $RESTARTN at t=${t}s"; pidin arg 2>/dev/null | grep -E '[b]tstack|[i]ap2btd|[w]card'; } >> "$DIAGDIR/restarts.txt" 2>&1
}
engine_breaker() {   # a btstack crash loop while the engine runs stops the engine; everything else stays up
  [ "${W2_IAP2BTD:-0}" = 1 ] && [ "${W2_BREAKER:-2}" -gt 0 ] && [ -f "$W2/iap2btd.pid" ] || return 0
  ep=$(cat "$W2/iap2btd.pid" 2>/dev/null)
  [ -n "$ep" ] && kill -0 "$ep" 2>/dev/null || return 0
  ENG_RESTARTS=$((ENG_RESTARTS+1))
  if [ "$ENG_RESTARTS" -ge "${W2_BREAKER:-2}" ]; then
    kill "$ep" 2>/dev/null; sleep 1; kill -9 "$ep" 2>/dev/null
    log "breaker: iap2btd stopped after $ENG_RESTARTS btstack restarts while it ran"
    ev "*** breaker: btstack restarted $ENG_RESTARTS times while iap2btd ran - iap2btd STOPPED (module + discoverability stay up)"
  fi
}

session() {
  FLAGS=""
  [ "${W2_ADVERTISE:-1}" = 1 ] && FLAGS="$FLAGS -A"
  [ "${W2_CTRLINT:-1}" = 1 ] && FLAGS="$FLAGS -C"
  [ "${W2_MFI:-1}" = 1 ] && FLAGS="$FLAGS -m"
  [ "${W2_RECEIVER:-0}" = 1 ] && FLAGS="$FLAGS -r"
  [ "${W2_VERBOSE:-0}" = 1 ] && FLAGS="$FLAGS -v"
  [ "${W2_MEDIA:-0}" = 1 ] && FLAGS="$FLAGS -X"
  [ "${W2_IAP2AIR:-0}" = 1 ] && FLAGS="$FLAGS -Y $SHMEM/wcar_iap2_air"   # D-071: iAP2 relay socket for iap2btd --tunnel
  [ "${W2_PACE:-1}" = 0 ] && FLAGS="$FLAGS -D 0"   # D-073: screen frames shown at once instead of at the phone's frame time
  [ "${W2_AUDIOINFO:-livi}" = stock ] && FLAGS="$FLAGS -a stock"   # D-080: the pre-2.21 /info audio entries
  [ "${W2_KEEPALIVE:-livi}" = mib3 ] && FLAGS="$FLAGS -e mib3"   # D-081: the pre-2.22 keepalive flags (true/true)
  [ "${W2_KEEPALIVE:-livi}" = stats ] && FLAGS="$FLAGS -e stats"   # D-098: the phone's link estimate in wcard_v2.log
  [ "${W2_AUDIO102:-1}" = 0 ] && FLAGS="$FLAGS -f off"           # D-081: no stream-102 AAC-LC offer (2.21 /info)
  [ "${W2_OPUS:-1}" = 0 ] && FLAGS="$FLAGS -o off"               # D-082: no Opus outputs (2.22 /info)
  [ "${W2_OPUSIN:-1}" = 0 ] && FLAGS="$FLAGS -q off"             # D-084: PCM-only microphone inputs (2.24 /info)
  [ "${W2_WIRE:-parity}" = legacy ] && FLAGS="$FLAGS -u legacy"   # D-083: the 2.23 wire details (Server, Audio-Latency, /info keys)
  [ "${W2_FPS:-30}" = 60 ] && FLAGS="$FLAGS -V 60"  # D-075: /info maxFPS 60 (default 30 = stock dio_manager.json)
  rm -f "$SHMEM/wcar_btclose.req"                  # D-078: never start with a stale close request
  [ "${W2_NIGHT:-1}" = 1 ] && FLAGS="$FLAGS -g $SHMEM/wcar_night.txt"   # D-079: the car's day/night (stage H writes it)
  [ "${W2_NAV:-1}" = 1 ] && FLAGS="$FLAGS -k $SHMEM/wcar_nav.req"       # D-079: car navigation take/give back (stage H)
  rm -f "$SHMEM/wcar_altopen.txt"                  # D-133: the HMI writes it again within a poll
  rm -f "$SHMEM/wcar_audio.req"                    # D-089: never start with a stale take request
  [ "${W2_AUDTAKE:-1}" = 1 ] && FLAGS="$FLAGS -j $SHMEM/wcar_audio.req"  # D-089: the car took the main audio (stage H)
  [ "${W2_BTCLOSE:-0}" = 1 ] && FLAGS="$FLAGS -N $SHMEM/wcar_btclose.req"   # D-078: close our iAP2 BT link on disableBluetooth
  # D-073: the CarPlay OEM app tile (its tap = requestUI = back to the car's screens): label + the unit's own icon,
  # the file stock dio_manager.json names (oem.iconPath); without it the tile shows the label only
  if [ "${W2_OEM:-1}" = 1 ]; then
    OEMPNG="${W2_OEM_ICON:-/etc/eso/media/carplay_oemicon.png}"
    FLAGS="$FLAGS -L ${W2_OEM_LABEL:-Volkswagen}"
    [ "${W2_OEM_FORM:-stock}" = livi ] && FLAGS="$FLAGS -Z livi"   # D-074: default = the stock legacy oemIcon form
    if [ -r "$OEMPNG" ]; then FLAGS="$FLAGS -O $OEMPNG"; log "oem: CarPlay tile ${W2_OEM_LABEL:-Volkswagen} with $OEMPNG ($(wc -c < "$OEMPNG" 2>/dev/null | tr -d ' ') bytes)"
    else log "oem: $OEMPNG not readable - the CarPlay tile gets the label only"; fi
  fi
  if [ "${W2_MEDIA:-0}" = 1 ]; then
    # the stage-H(1) canvas default is 800x480 at (8,0) on this 1280x640 HMI; stage H2 publishes the real
    # canvas geometry (1264x640 at 8,0 + mm) in /dev/shmem/wcar_hmi.txt and wcard_v2 adopts it over -W/-H/-G
    set -- ${W2_SCREEN_WIN:-800 480 8 0}; [ -n "$4" ] && FLAGS="$FLAGS -G $1,$2,$3,$4"
    [ -f "$SHMEM/wcar_hmi.txt" ] && log "hmi geometry: $(tr '\n' ' ' < "$SHMEM/wcar_hmi.txt") (stage H2 - wcard_v2 adopts it)" \
      || log "hmi geometry: no $SHMEM/wcar_hmi.txt (stage H1 or older) - canvas 800x480 at 8,0"
  fi
  set -- ${W2_DISPLAY:-800 480}
  snapshot before
  [ "$PF_ARMED" = 1 ] && FLAGS="$FLAGS -P $AUXPORTS"   # session sockets inside the range pf opened
  [ "$BTIAP_ARMED" = 1 ] && { rm -f "$BTSTAGE_FILE"; FLAGS="$FLAGS -B $BTSTAGE_FILE"; }   # BT stages -> HMI popup
  # the arm baseline: a station count snapshot before the phone may join (JOINED = above it)
  STA0=$(sta_count "$STA")
  APUP=1; ARM_ERR=""
  arm_write 1 ""
  log "status v2: run=$RUN arm=$ARMF bt=$BTFILE air=$STATUS"
  mdnsd_settle
  "$W2/wcard_v2" -p "${W2_PORT:-5100}" -s "$W2" -l "$W2/wcard_v2.log" -S "$STATUS" -R "$RUN" -n "${W2_NAME:-MIB2 K4525}" -W "$1" -H "$2" $FLAGS &
  DPID=$!
  echo "$DPID" > "$W2/wcard_v2.pid"
  log "+$((${WCAR_T0:-0} + ${SECONDS:-0})) daemon started (pid $DPID, flags:$FLAGS, display $1x$2); staying up ${WINDOW}s"
  start_publish
  t=0; CURINST=""; INSTTAG=""; SAW5702=""; DDEAD=0; LASTCH="$APCH"
  DRIFTN=0; LASTASSERT=0; LASTASSERT_N=0; BTPID=$(pids_of '[b]tstack')
  ev "session start, daemon pid $DPID, AP channel ${APCH:-?}, BT ${BTMAC:-unknown}, hotspot re-assert $( [ "${W2_HSASSERT:-1}" = 1 ] && echo on || echo off )"
  bt_recon
  diag_start
  while [ "$t" -lt "$WINDOW" ]; do
    sleep "$POLL"; t=$((t+POLL))
    poll_tick
    if [ $((t % 15)) -lt "$POLL" ]; then
      save_iap2_log
      diag_tick
      [ -n "$CURINST" ] && kill -0 "$CURINST" 2>/dev/null && instance_extras "$CURINST" "$INSTTAG"
    fi
    if [ "$DDEAD" = 0 ] && ! kill -0 "$DPID" 2>/dev/null; then
      log "daemon exited after ~${t}s - see wcard_v2.log (iAP2 logging continues)"; ev "daemon exited"; DDEAD=1
      ARM_ERR=daemon_exit; arm_write 1 daemon_exit
      [ "${W2_PERM:-0}" = 1 ] && break
    fi
    sync   # ignition-off can come at any moment
  done
  snapshot after
  save_iap2_log
  grep -inE 'wifi|5702|5703|0x8000|transport|bluetooth|4E0|4E 0D|4E 0E|wireless|invalid packet|1D03|reject' "$W2"/iap2_*.log "$W2/iap2.log" 2>/dev/null \
    | grep -viE 'passphrase' | tail -160 > "$W2/iap2_wifi_lines.txt"
  log "window over; cleaning up"
  slog_snap end; dump_scan; sleep 2; dump_scan
  arm_write 0 ""
  sh "$W2/uninstall.sh" "$W2"
  sync
}

lab_watch() {   # print the lab's screen lines until the ladder ends (W2_5GLAB_WATCHMAX s at most), then the result
  LP=$(cat "$W2/lab5g.pid" 2>/dev/null); shown=0; lw=0
  echo ""
  echo ">>> 5 GHz LAB RUNNING - stay in the car and keep this screen open (about 8 minutes)."
  echo ">>> It is over only when this screen says '5 GHz LAB FINISHED'. If the screen closes before that,"
  echo ">>> the lab still runs: keep the car on for 10 more minutes."
  while :; do
    n=$(sed -n '$=' "$LABSCREEN" 2>/dev/null); n=${n:-0}
    [ "$n" -gt "$shown" ] && { sed -n "$((shown+1)),${n}p" "$LABSCREEN"; shown=$n; }
    [ -n "$LP" ] && kill -0 "$LP" 2>/dev/null || break
    if [ "$lw" -ge "${W2_5GLAB_WATCHMAX:-900}" ]; then echo ">>> (this screen stops here; the lab may still be running)"; return; fi
    sleep 2; lw=$((lw+2))
  done
  n=$(sed -n '$=' "$LABSCREEN" 2>/dev/null); n=${n:-0}
  [ "$n" -gt "$shown" ] && sed -n "$((shown+1)),${n}p" "$LABSCREEN"
  r=$(cat "$W2/lab5g_result.txt" 2>/dev/null)
  case "$r" in
    step=fallback*) echo ">>> 5 GHz LAB FINISHED: no step worked. The car is back on 2.4 GHz: turn the phone's Bluetooth off and on for CarPlay.";;
    step=[0-9]*) echo ">>> 5 GHz LAB FINISHED: a phone joined on step ${r#step=}. The car stays on that setting.";;
    *) echo ">>> 5 GHz LAB FINISHED (result: ${r:-none})";;
  esac
  echo ">>> Now you can leave this menu; the CarPlay session keeps running."
}

log "NOW: leave the iPhone UNPLUGGED (USB would start mm-ipod and close the MFi guard) and Bluetooth ON."
log "     Watch the screen lines above + the phone (Settings > General > CarPlay, Settings > Bluetooth/Wi-Fi);"
log "     see the trial runbook for the exact steps, what to photograph and the rollback."
if [ "${W2_FOREGROUND:-0}" = 1 ]; then
  session
else
  session > /dev/null 2>&1 &
  # D-093: trial 43 - the M.I.B. menu prints its closing line ("now you can go back") as soon as this script returns,
  # and the owner took that for the end of the lab, which ran on unseen. Stay here until the lab is over.
  [ "$LAB5G" = 1 ] && [ "${W2_5GLAB_WATCH:-1}" = 1 ] && lab_watch
  log "session running in the background for ${WINDOW}s (status: $STATUS, logs: $W2). The green menu can be left."
fi
sync
