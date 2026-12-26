#!/bin/sh
# Undo install.sh. Everything it did was RAM-only, so this is also what an ignition cycle does.
# Order (trial-5 O1 fix): daemon off -> hotspot back FIRST (IEs deleted by content, channel/rates
# restored) -> config overlay off -> BT overlays off + btstack restarted stock LAST. The stock
# reset_bt.sh that the btstack restart triggers rebuilds uap0 from the stock flow; our hotspot
# revert has already happened by then and the end state is stock either way (reverting AFTER the
# slay would be wiped by the same reset -- the old race).
export PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/sbin:/mnt/app/armle/usr/bin:/mnt/app/armle/usr/sbin:$PATH
W2="${1:-$(dirname "$0")}"
SHMEM="${W2_SHMEM:-/dev/shmem}"
ESOBIN="${W2_ESOBIN:-/eso/bin}"
STOCK="${W2_STOCK:-/etc/mm/iap2.cfg}"
STATUS="${W2_STATUS:-/dev/shmem/wcar_status.txt}"
W2_ARMFILE="${WCAR_ARMFILE:-/dev/shmem/wcar_arm.txt}"
UAPUTL="${W2_UAPUTL:-uaputl}"
HS="$W2/hotspot.state"
LOG="$W2/install.log"
log() { echo "$*"; echo "$*" >> "$LOG" 2>/dev/null; }
uap() { "$UAPUTL" -i uap0 "$@"; }
log "== wcard v2.6 uninstall"
# stage-H HMI popup log (only present when the stage-H jar is installed): keep this session's popup decisions
[ -f "$SHMEM/wcarhmi.log" ] && cp "$SHMEM/wcarhmi.log" "$W2/wcarhmi.log" 2>/dev/null
[ -f "$W2/wcard_v2.pid" ] && slay -f "$(cat "$W2/wcard_v2.pid")" 2>/dev/null
[ -f "$W2/wcard_v2.pid" ] && kill "$(cat "$W2/wcard_v2.pid")" 2>/dev/null
slay wcard_v2 2>/dev/null
# iAP2-over-BT engine (only ever present when the trial enabled it)
[ -f "$W2/iap2btd.pid" ] && slay -f "$(cat "$W2/iap2btd.pid")" 2>/dev/null
[ -f "$W2/iap2btd_tun.pid" ] && slay -f "$(cat "$W2/iap2btd_tun.pid")" 2>/dev/null   # D-071 tunnel instance
slay iap2btd 2>/dev/null
rm -f "$W2/iap2btd.pid" "$W2/iap2btd_tun.pid"

# D-092: stop the 5 GHz lab ladder first, so it cannot change the AP while it is being reverted
[ -f "$W2/lab5g.pid" ] && kill "$(cat "$W2/lab5g.pid")" 2>/dev/null
rm -f "$W2/lab5g.pid"
if [ -f "$HS" ]; then
  HS_CH0=""; HS_RATES0=""; HS_BSS0=""; HS_CHSET=""; HS_IE_apple=""; HS_IE_i107=""; HS_BSSUP=""; HS_11D_LAB=""; HS_TXP0=""; HS_TXPSET=""
  . "$HS"
  for ie in "$HS_IE_apple" "$HS_IE_i107"; do
    [ -n "$ie" ] || continue
    uap sys_cfg_custom_ie -1 0 "$ie" > "$W2/uap_ie_del.txt" 2>&1   # auto-delete: removes exactly this buffer
    log "hotspot: IE ${ie%"${ie#??????}"}.. delete: $(head -2 "$W2/uap_ie_del.txt")"
  done
  if [ -n "$HS_CHSET" ] && [ -n "$HS_CH0" ]; then
    log "hotspot: restoring channel $HS_CH0 (rates: ${HS_RATES0:-unchanged})"
    uap bss_stop >> "$LOG" 2>&1
    uap sys_cfg_channel_ext "$HS_CH0" >> "$LOG" 2>&1
    [ -n "$HS_RATES0" ] && uap sys_cfg_rates $HS_RATES0 >> "$LOG" 2>&1
    if [ "$HS_11D_LAB" = 1 ]; then   # D-092: the lab switched 802.11d / its country table and maybe the power
      uap sys_cfg_80211d state 1 >> "$LOG" 2>&1
      [ -n "$HS_TXP0" ] && uap sys_cfg_tx_power "$HS_TXP0" >> "$LOG" 2>&1
      log "hotspot: 802.11d re-enabled${HS_TXP0:+, tx power $HS_TXP0 dBm} (5 GHz lab)"
    fi
    [ "$HS_TXPSET" = 1 ] && [ -n "$HS_TXP0" ] && { uap sys_cfg_tx_power "$HS_TXP0" >> "$LOG" 2>&1; log "hotspot: tx power $HS_TXP0 dBm again"; }
    [ "$HS_BSS0" = stopped ] || uap bss_start >> "$LOG" 2>&1
    sleep 2
  elif [ "$HS_BSSUP" = 1 ]; then          # W2_5GHZ=0 started a stopped stock BSS: stop it again
    log "hotspot: stopping the BSS install started (it was stopped before)"
    uap bss_stop >> "$LOG" 2>&1
    sleep 1
  fi
  { echo "== after uninstall"; uap sys_cfg_bss_status; uap sys_cfg_channel_ext; uap sys_cfg_rates; uap sys_cfg_custom_ie; } > "$W2/hotspot_reverted.txt" 2>&1
  log "hotspot: $(grep -E '^Channel' "$W2/hotspot_reverted.txt" | head -1) / $(grep -i 'BSS status' "$W2/hotspot_reverted.txt" | head -1) (full readback: hotspot_reverted.txt)"
  mv "$HS" "$W2/hotspot.state.done" 2>/dev/null
else
  log "hotspot: no hotspot.state - nothing to revert"
fi

# pf: back to the stock filter rules (install loaded a RAM copy with the session ports; filter rules only)
if [ -f "$W2/pf.state" ]; then
  PFCTL="${W2_PFCTL:-}"
  if [ -z "$PFCTL" ]; then for c in /armle/sbin/pfctl /mnt/app/armle/sbin/pfctl; do [ -x "$c" ] && { PFCTL="$c"; break; }; done; fi
  [ -n "$PFCTL" ] || PFCTL=pfctl
  if "$PFCTL" -R -f "${W2_PFCONF:-/etc/pf.conf}" > "$W2/pf_revert.txt" 2>&1; then
    log "pf: stock filter rules reloaded from ${W2_PFCONF:-/etc/pf.conf}"
  else
    log "pf: WARNING stock reload failed ($(head -1 "$W2/pf_revert.txt")) - an ignition cycle reloads it at boot"
  fi
  "$PFCTL" -sr > "$W2/pf_rules_reverted.txt" 2>&1
  mv "$W2/pf.state" "$W2/pf.state.done" 2>/dev/null
fi

# D-098: the TCP settings as they were
if [ -f "$W2/tcp.state" ]; then
  SYSCTL="${W2_SYSCTL:-}"
  [ -z "$SYSCTL" ] && for c in /bin/sysctl /sbin/sysctl /usr/sbin/sysctl /mnt/app/armle/sbin/sysctl /mnt/app/armle/usr/sbin/sysctl /mnt/app/armle/bin/sysctl; do [ -x "$c" ] && { SYSCTL="$c"; break; }; done
  [ -n "$SYSCTL" ] && while read kv; do "$SYSCTL" -w "$kv" > /dev/null 2>&1; log "tcp: $kv again"; done < "$W2/tcp.state"
  mv "$W2/tcp.state" "$W2/tcp.state.done" 2>/dev/null
fi

[ -x "$W2/pmlink" ] && "$W2/pmlink" del "$STOCK" >> "$LOG" 2>&1
# a dead overlay would show up here as a differing file; the stock file itself was never modified
[ -f "$STOCK" ] && { grep -q '^\[WiFi\]' "$STOCK" 2>/dev/null && log "WARNING: $STOCK still shows [WiFi] (overlay not removed?)" || log "stock $STOCK back ($(wc -c < "$STOCK" 2>/dev/null) bytes, no [WiFi])"; }

# D-101: directions over the cable: the stock mm-ipod is found again (from the next plug-in)
[ -f "$SHMEM/wcar_rgw.log" ] && cp "$SHMEM/wcar_rgw.log" "$W2/wcar_rgw.log" 2>/dev/null
if grep -q libwirednav "$ESOBIN/apps/mm-ipod" 2>/dev/null; then
  "$W2/pmlink" del "$ESOBIN/apps/mm-ipod" >> "$LOG" 2>&1
  if grep -q libwirednav "$ESOBIN/apps/mm-ipod" 2>/dev/null; then
    : > "$SHMEM/wcar_rgw.off"; log "wirednav: link still visible - switched off by its marker instead"
  else log "wirednav: link removed, the next plug-in is stock"; fi
fi
rm -f "$SHMEM/wcar_rgw.txt" "$SHMEM/wcar_rgw.txt.tmp"

BTIAP_RESTART=0
if [ -f "$SHMEM/btiap.active" ] || [ -d "$ESOBIN/PhoneCustomer" ] || [ -e "$ESOBIN/PhoneCustomer/btstack" ]; then
  [ -f "$SHMEM/btiap.log" ] && cp "$SHMEM/btiap.log" "$W2/btiap.log" 2>/dev/null
  rm -f "$SHMEM/btiap.early" "$SHMEM/btiap.active" "$SHMEM/btiap.discoverable" "$SHMEM/btiap.connect" "$SHMEM/wcar_btconnect.req" "$SHMEM/wcar_mmipod" "$SHMEM/wcar_guard.tmp"
  # remove the directory overlay (v2.4) and, defensively, the file-level overlays (v2.3 form)
  [ -x "$W2/pmlink" ] && "$W2/pmlink" del "$ESOBIN/PhoneCustomer" >> "$LOG" 2>&1
  [ -x "$W2/pmlink" ] && "$W2/pmlink" del "$ESOBIN/PhoneCustomer/btstack" >> "$LOG" 2>&1
  [ -x "$W2/pmlink" ] && "$W2/pmlink" del "$ESOBIN/PhoneCustomer/libbtiap.so" >> "$LOG" 2>&1
  if head -1 "$ESOBIN/PhoneCustomer/btstack" 2>/dev/null | grep -q '^#!'; then
    log "btiap: WARNING wrapper still visible after pmlink del - next btstack start would still preload (ignition clears it)"
  else
    log "btiap: overlays removed"
  fi
  # restart btstack so the stock binary runs again (BT calls/audio drop for a few seconds).
  # This runs its reset_bt.sh, which rebuilds uap0 stock; our hotspot revert above is already done.
  slay -f btstack 2>/dev/null; BTIAP_RESTART=1
fi

# D-078 privacy: the stock driver log carries the car's position in wired sessions - never copied in clear
[ -f /dev/shmem/iap2.log ] && sed -e 's/NMEASentence.*/NMEASentence: <position redacted>/' \
  -e 's/[$]G[A-Z][A-Z][A-Z][A-Z],.*/<NMEA redacted>/' -e 's/[$]PA[A-Z][A-Z][A-Z],.*/<NMEA redacted>/' \
  -e 's/^ *[0-9A-F][0-9A-F]\( [0-9A-F][0-9A-F]\)*)* *$/<bytes redacted>/' \
  /dev/shmem/iap2.log > "$W2/iap2.log" 2>/dev/null
if [ "$BTIAP_RESTART" = 1 ]; then
  sleep 10
  pidin arg 2>/dev/null | grep '[b]tstack' > "$W2/btstack_stock.pidin" 2>&1
  [ -s "$W2/btstack_stock.pidin" ] && log "btiap: btstack restarted stock ($(head -1 "$W2/btstack_stock.pidin"))" \
    || log "btiap: NOTE btstack not (yet) running 10s after revert - the launcher brings it back; ignition off/on certainly does"
  # the reset that the restart triggered rebuilds uap0 from the stock flow: record the end state
  uap sys_cfg_channel_ext > "$W2/uap_chan_after_btreset.txt" 2>&1
  log "hotspot: post-BT-reset channel: $(grep -E '^Channel' "$W2/uap_chan_after_btreset.txt" 2>/dev/null | head -1) (stock flow owns it now)"
fi
# status v2 (stage-H design 3.2/6): complete stage=0 snapshots for the arm and air
# producers (version= last, atomic tmp+mv), and the bt producer file is removed. The
# legacy air keys stay so the shipped stage-H jar keeps reading the file too.
w_snapshot() {   # $1 path, $2 src
  { echo "proto=2"; echo "src=$2"; echo "run=${WCAR_RUN:-}"; echo "seq=1"; echo "hb=1"; echo "stage=0"; echo "err=";
    echo "hmi=OFF"; echo "state=STOPPED"; echo "detail=uninstall"; echo "peer="; echo "t=0"; echo "version=wcard-uninstall-2.7"; \
  } > "$1.tmp" 2>/dev/null && mv "$1.tmp" "$1" 2>/dev/null
}
w_snapshot "$STATUS" air
[ -n "${W2_ARMFILE:-}" ] && w_snapshot "$W2_ARMFILE" arm
rm -f "$SHMEM/wcar_bt.txt" "$SHMEM/wcar_bt.txt.tmp"
rm -f "$SHMEM/wcar_tun.txt" "$SHMEM/wcar_tun.txt.tmp" "$SHMEM/wcar_mfi.lock"   # D-071 tunnel instance
rm -f "$SHMEM/wcar_start.txt" "$SHMEM/wcar_start.txt.tmp"
rm -f "$SHMEM/wcar_apch.txt" "$SHMEM/wcar_apch.txt.tmp"   # D-092 the AP's live channel for 0x5703
rm -f "$SHMEM/wcar_bt_stage.txt" "$SHMEM/wcar_bt_stage.txt.tmp"
rm -f "$SHMEM/wcar_phones.txt" "$SHMEM/wcar_phones.txt.tmp" "$SHMEM/wcar_connect.req"   # D-062: App-Connect row goes with the stack
rm -f "$SHMEM/wcar_btclose.req" "$SHMEM/wcar_btclose.req.tmp"   # D-078: libbtiap keeps the phone's iAP2 link again
rm -f "$SHMEM/wcar_night.txt" "$SHMEM/wcar_night.txt.tmp" "$SHMEM/wcar_nav.req" "$SHMEM/wcar_nav.req.tmp"   # D-079
rm -f "$SHMEM/wcar_audio.req" "$SHMEM/wcar_audio.req.tmp"   # D-089
rm -f "$SHMEM/wcar_comm.txt" "$SHMEM/wcar_comm.txt.tmp"   # D-090
rm -f "$SHMEM/wcar_tel.txt" "$SHMEM/wcar_tel.txt.tmp" "$SHMEM/wcar_tel.req" "$SHMEM/wcar_tel.req.tmp"   # D-097
rm -f "$SHMEM/wcar_gps.txt" "$SHMEM/wcar_gps.txt.tmp" "$SHMEM/wcar_rg.txt" "$SHMEM/wcar_rg.txt.tmp"   # D-079: positions / route guidance
cp "$STATUS" "$W2/status.txt" 2>/dev/null
[ -f "$W2_ARMFILE" ] && cp "$W2_ARMFILE" "$W2/wcar_arm.txt" 2>/dev/null
rm -f "$W2/wcard_v2.pid"
log "done. mdnsd (factory-started, harmless) is left running; its _airplay._tcp record died with the daemon; ignition off/on restores everything else."
sync
