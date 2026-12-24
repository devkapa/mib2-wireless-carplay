#!/bin/sh
# oncar v4 -- copied to /mod/custom.sh on the M.I.B. SD by tools/prepare_oncar_sd.sh --mib.
# Run from the green menu: >>m.i.b<< -> Advanced Settings -> Run Custom Script.
# READ-ONLY on the head unit except the explicitly selected mode:
#   default (no marker) : D0 backup + D1 recon (read-only)
#   wcar/on/stageg      : install stage-G ClusterText.jar (guarded, reversible)
#   wcar/on/stageh      : swap in the stage-H jar (stage G + wireless status popup; guarded, keeps .stageG)
#   wcar/on/stageh_rollback : put the kept stage-G jar back
#   wcar/on/perm        : D-099 the permanent install to /mnt/app/wcar + one line in lsd.sh (guarded, reversible)
#   wcar/on/perm_undo   : removes it again
#   wcar/on/d2diag      : armed-[WiFi] iAP2 diagnostic (RAM-only) + 5 GHz probes
#   wcar/on/w2          : wcard v2.1 session (self-test gate, RAM-only config overlay, Bonjour + daemon,
#                         runs ~20-30 min in the background; wcar/w2/trial.env tunes it); wcar/on/w2.again =
#                         one more w2 run after a head-unit restart (wcar/w2run.sh)
#   wcar/on/code5g      : D-095 sets ONE coding bit, vehicle configuration byte 17 bit 5 "WLAN 5GHz Switch" (wcar/code5g.sh:
#                         first reading kept in wcar/code5g/before.hex, readback-checked; restart the head unit after it)
#   wcar/on/code5g_undo : clears that bit again. Both run before w2, so the next run after the restart is the w2 lab
# Markers self-disarm (renamed to *.done) so a mode never runs twice by accident.
echo "oncar v6: SD remount + W0/W4 probes + mode dispatch"
echo "node: $(pidin info 2>/dev/null | head -1)"
echo "--- SD candidates (mount -uw attempted before each write test) ---"
SD=""
for base in /fs/sda0 /fs/sdb0 /fs/sda1 /net/mmx/fs/sda0 /net/mmx/fs/sdb0; do
  if [ -d "$base/oncar" ] || [ -d "$base/mod" ]; then
    mount -uw "$base" 2>/dev/null
    mount -uw "$base/" 2>/dev/null
    if mkdir -p "$base/oncar/.probe_$$" 2>/dev/null; then
      rmdir "$base/oncar/.probe_$$" 2>/dev/null
      echo "WRITABLE  $base"
      SD="$base"
      break
    else
      echo "READ-ONLY $base"
    fi
  else
    echo "missing   $base"
  fi
done
if [ -z "$SD" ]; then
  echo "--- NO WRITABLE SD FOUND ---"
  echo "Photograph this screen, then:"
  echo "1. Try again with the card inserted BEFORE ignition-on"
  echo "2. microSD adapter? LOCK tab firmly up (Macs ignore it)"
  echo "3. Reformat via tools/format_sd_card.sh, re-run prepare, retry"
  echo "Nothing on the head unit was changed."
  return 0 2>/dev/null
fi
W=$SD/wcar
if [ -f /dev/shmem/wcarhmi.log ]; then
  cp /dev/shmem/wcarhmi.log "$W/wcarhmi.log" 2>/dev/null && echo "stage-H log copied to wcar/wcarhmi.log"
fi
if [ -x "$W/w0/hello" ]; then
  echo "--- W0 gate binaries (from SD, read-only) ---"
  "$W/w0/hello" > "$W/w0/hello.out" 2>&1
  "$W/w0/featprobe" > "$W/w0/featprobe.out" 2>&1
  cat "$W/w0/hello.out"
  cat "$W/w0/featprobe.out"
  sync
fi
if [ -x "$W/w4/w4probe" ]; then
  echo "--- W4 receiver probe (about 3 min; observation run) ---"
  netstat -an > "$W/w4/netstat_before.txt" 2>&1
  if [ -x "$W/w4/w3probe" ]; then
    echo "--- W3 SDIO coexistence probe ---"
    "$W/w4/w3probe" > "$W/w4/w3probe.out" 2>&1
    cat "$W/w4/w3probe.out"
  fi
  if [ -x "$W/w4/wcard" ]; then
    echo "--- session daemon bind test (30 s) ---"
    "$W/w4/wcard" -p 5100 > "$W/w4/wcard.out" 2>&1 &
    WPID=$!
    sleep 30
    slay $WPID 2>/dev/null
    cat "$W/w4/wcard.out"
  fi
  "$W/w4/w4probe" > "$W/w4/w4probe.out" 2>&1
  netstat -an > "$W/w4/netstat_after.txt" 2>&1
  cat "$W/w4/w4probe.out"
  echo "--- W2 5 GHz radio test: set ch36, read back, revert to 11 ---"
  uaputl -i uap0 sys_cfg_channel_ext 36 > "$W/w4/uap_set36.txt" 2>&1
  uaputl -i uap0 sys_cfg_channel_ext > "$W/w4/uap_get36.txt" 2>&1
  uaputl -i uap0 sys_cfg_channel_ext 11 > "$W/w4/uap_revert11.txt" 2>&1
  uaputl -i uap0 sys_cfg_channel_ext > "$W/w4/uap_getfinal.txt" 2>&1
  cat "$W/w4/uap_set36.txt" "$W/w4/uap_get36.txt" "$W/w4/uap_getfinal.txt"
  sync
fi
if [ -f "$W/on/stageg" ]; then
  echo "--- MODE: stage-G install ---"
  sh "$W/stageg.sh" "$W/ClusterText.jar"
  mv "$W/on/stageg" "$W/on/stageg.done" 2>/dev/null
elif [ -f "$W/on/stageh" ]; then
  echo "--- MODE: stage-H install (jar swap) ---"
  sh "$W/stageh.sh" "$W/stageh/ClusterText.jar"
  mv "$W/on/stageh" "$W/on/stageh.done" 2>/dev/null
elif [ -f "$W/on/stageh_rollback" ]; then
  echo "--- MODE: stage-H rollback ---"
  sh "$W/stageh_rollback.sh"
  mv "$W/on/stageh_rollback" "$W/on/stageh_rollback.done" 2>/dev/null
elif [ -f "$W/on/perm" ]; then
  echo "--- MODE: permanent install (no SD card needed afterwards) ---"
  sh "$W/perm/perm_install.sh" "$W" > "$W/perm/perm_install.log" 2>&1; cat "$W/perm/perm_install.log"
  mv "$W/on/perm" "$W/on/perm.done" 2>/dev/null
elif [ -f "$W/on/perm_undo" ]; then
  echo "--- MODE: remove the permanent install ---"
  sh "$W/perm/perm_uninstall.sh" "$W" > "$W/perm/perm_uninstall.log" 2>&1; cat "$W/perm/perm_uninstall.log"
  mv "$W/on/perm_undo" "$W/on/perm_undo.done" 2>/dev/null
elif [ -f "$W/on/code5g" ]; then
  echo "--- MODE: 5 GHz coding switch ON ---"
  sh "$W/code5g.sh" "$W" set      # D-095: one bit, readback-checked; the script handles its marker
elif [ -f "$W/on/code5g_undo" ]; then
  echo "--- MODE: 5 GHz coding switch OFF (undo) ---"
  sh "$W/code5g.sh" "$W" undo
elif [ -f "$W/on/w2" ]; then
  echo "--- MODE: wcard v2 session ---"
  sh "$W/w2run.sh" "$W"     # D-093: marker (+ w2.again), keeps an earlier session's files, then w2/install.sh
elif [ -f "$W/on/d2diag" ]; then
  echo "--- MODE: D2 wireless-handoff diagnostic ---"
  sh "$W/d2diag.sh" "$W"
  mv "$W/on/d2diag" "$W/on/d2diag.done" 2>/dev/null
else
  echo "--- MODE: probes first, backup/recon last (skippable) ---"
  { echo "oncar diag $(date 2>/dev/null)"; mount 2>/dev/null | grep -i "sd"; df 2>/dev/null; } > "$SD/oncar/wcar_diag.txt" 2>/dev/null
  echo "using $SD (remounted read-write; reverts at reboot)"
  if [ -x "$W/w4/w3probe" ]; then
    echo "--- W3 SDIO coexistence probe ---"
    "$W/w4/w3probe" > "$W/w4/w3probe.out" 2>&1
    cat "$W/w4/w3probe.out"
  fi
  if [ -x "$W/w4/wcard" ]; then
    echo "--- session daemon bind test (30 s) ---"
    "$W/w4/wcard" -p 5100 > "$W/w4/wcard.out" 2>&1 &
    WPID=$!
    sleep 30
    slay $WPID 2>/dev/null
    cat "$W/w4/wcard.out"
  fi
  netstat -an > "$W/w4/netstat_before.txt" 2>&1
  echo "--- W4 receiver probe (pump run, ~3 min) ---"
  "$W/w4/w4probe" > "$W/w4/w4probe.out" 2>&1
  netstat -an > "$W/w4/netstat_after.txt" 2>&1
  cat "$W/w4/w4probe.out"
  echo "--- W2 5 GHz test ---"
  uaputl -i uap0 sys_cfg_channel_ext 36 > "$W/w4/uap_set36.txt" 2>&1
  uaputl -i uap0 sys_cfg_channel_ext > "$W/w4/uap_get36.txt" 2>&1
  uaputl -i uap0 sys_cfg_channel_ext 11 > "$W/w4/uap_revert11.txt" 2>&1
  uaputl -i uap0 sys_cfg_channel_ext > "$W/w4/uap_getfinal.txt" 2>&1
  cat "$W/w4/uap_getfinal.txt"
  sync
  if [ ! -f "$SD/oncar/skip_backup" ]; then
    echo "--- D0 backup (read-only; touch oncar/skip_backup to skip) ---"
    WCARSD="$SD" sh "$SD/oncar/D0_backup.sh"
  fi
  if [ ! -f "$SD/oncar/skip_d1" ]; then
    echo "--- D1 recon (touch oncar/skip_d1 to skip; hung 2026-10-10) ---"
    WCARSD="$SD" sh "$SD/oncar/D1_recon.sh"
  fi
  sync
  echo "oncar: ALL DONE - SD is mounted READ-WRITE; play music for the logger" 
fi
