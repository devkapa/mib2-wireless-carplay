#!/bin/sh
# boot.sh -- keeps the wireless CarPlay stack running from the unit itself, no SD card (D-099). Started by gate.sh.
# Runs from a RAM copy (/ramdisk/wcar): the flash is written only when the paired phone changes.
#   off switches: a file "off" in /mnt/app/wcar, or "wcarperm.off" in the root of an inserted SD card
# Only cat ls mkdir cp mv sleep grep wc + shell builtins (no tr/cksum/cmp/printf on this unit).
export PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/sbin:/mnt/app/armle/usr/bin:/mnt/app/armle/usr/sbin:/eso/bin:$PATH
unset LD_PRELOAD
R="${WCAR_ROOT:-/mnt/app/wcar}"
RUN="${WCAR_RUNDIR:-/ramdisk/wcar}"
C="${WCAR_COUNT:-/mnt/ota/wcar_starts}"
APP="${WCAR_APP:-/mnt/app}"
SDS="${WCAR_SDS:-/fs/sda0 /fs/sdb0}"
TICK="${WCAR_TICK:-20}"
HMIOK="${WCAR_HMI_OK:-120}"
LOGMAX=400000
size() { set -- $(wc -c < "$1" 2>/dev/null); echo "${1:-0}"; }
# "+N": seconds since this script started (about 11 s after the unit did); the unit has no date command
blog() { echo "+${SECONDS:-?} $*" >> "$RUN/boot.log" 2>/dev/null; }
off() { [ -f "$R/off" ] && return 0; for s in $SDS; do [ -f "$s/wcarperm.off" ] && return 0; done; return 1; }
hmi_up() { pidin arg 2>/dev/null | grep -q '[j]9'; }
leave() { : > "$RUN/boot.pid"; exit "$1"; }

mkdir -p "$RUN" 2>/dev/null
SHMEM="${WCAR_SHMEM:-/dev/shmem}"; ESOBIN="${WCAR_ESOBIN:-/eso/bin}"
bt_up() { pidin arg 2>/dev/null | grep -q '[b]tstack'; }
fits() { while read f n; do [ "$f" = "$1" ] && { [ "$(size "$RUN/w2/$1")" = "$n" ]; return; }; done < "$R/SIZES"; return 1; }
# D-125: our Bluetooth module goes in place before the unit starts Bluetooth for the first time (this script runs at
# about 11 s, the launcher of btstack at about 14 s, trial 46 system log). Bluetooth then starts once, with the module;
# before, install.sh had to restart it, and every drive began with connect - disconnect - connect.
# RAM only. If anything is missing here, install.sh does it the old way.
early_arm() {
  grep -q '^W2_BTIAP=1' "$R/perm.env" || return 1
  bt_up && { blog "early: Bluetooth runs already"; return 1; }
  mkdir -p "$RUN/w2/PhoneCustomer" || return 1
  for f in pmlink PhoneCustomer/btstack PhoneCustomer/libbtiap.so; do
    cp -p "$R/w2/$f" "$RUN/w2/$f" 2>/dev/null; fits "$f" || { blog "early: $f not copied"; return 1; }
  done
  : > "$SHMEM/btiap.log"
  echo 1 > "$SHMEM/btiap.active"
  grep -q '^W2_BTDISC=1' "$R/perm.env" && echo 1 > "$SHMEM/btiap.discoverable"
  grep -q '^W2_BTOUT=1' "$R/perm.env" && echo 1 > "$SHMEM/btiap.connect"
  if "$RUN/w2/pmlink" add "$RUN/w2/PhoneCustomer" "$ESOBIN/PhoneCustomer" > /dev/null 2>&1; then
    echo dir > "$SHMEM/btiap.early"; blog "early: Bluetooth module in place before Bluetooth starts"; return 0
  fi
  blog "early: overlay refused"; early_undo; return 1
}
early_undo() {
  [ -f "$SHMEM/btiap.early" ] && "$RUN/w2/pmlink" del "$ESOBIN/PhoneCustomer" > /dev/null 2>&1
  rm -f "$SHMEM/btiap.early" "$SHMEM/btiap.active" "$SHMEM/btiap.discoverable" "$SHMEM/btiap.connect"
}
# D-125: with an SD card in the unit that has a "wcar" folder, the logs of every drive are kept there (wcar/drivelogs<N>)
LOGDIR=""
save_logs() {
  for s in $SDS; do
    [ -d "$s/wcar" ] || continue
    if [ -z "$LOGDIR" ] || [ ! -d "$LOGDIR" ]; then
      mount -uw "$s" 2>/dev/null
      n=1; while [ -e "$s/wcar/drivelogs$n" ]; do n=$((n+1)); done
      [ "$n" -gt 40 ] && return 0
      mkdir "$s/wcar/drivelogs$n" 2>/dev/null || return 0
      LOGDIR="$s/wcar/drivelogs$n"; blog "t=${T}s logs go to drivelogs$n on the card"
    fi
    for f in "$RUN/boot.log" "$RUN"/w2/*.log "$RUN/w2/events.txt" "$SHMEM/wcarhmi.log" "$SHMEM/btiap.log"; do
      [ -f "$f" ] && cp "$f" "$LOGDIR/" 2>/dev/null
    done
    return 0
  done
}
# the HMI lasted two minutes: its start was good (also when only the HMI restarted and a supervisor already runs)
( sleep "$HMIOK"; hmi_up && echo 0 > "$C" ) &
if [ -s "$RUN/boot.pid" ]; then
  read p < "$RUN/boot.pid"
  kill -0 "$p" 2>/dev/null && exit 0
fi
echo $$ > "$RUN/boot.pid"

# the payload into RAM; every file must have its packaged size
copy_payload() {
  mkdir -p "$RUN/w2/PhoneCustomer" || return 1
  while read f n; do
    [ "$(size "$RUN/w2/$f")" = "$n" ] && continue
    cp "$R/w2/$f" "$RUN/w2/$f" 2>/dev/null
    [ "$(size "$RUN/w2/$f")" = "$n" ] || { blog "payload: $f is $(size "$RUN/w2/$f") bytes, expected $n - not starting"; return 1; }
  done < "$R/SIZES"
  cp "$R/perm.env" "$RUN/w2/trial.env" || return 1
  for f in wcar_v2.id wcar_phones.txt; do [ -f "$R/state/$f" ] && [ ! -f "$RUN/w2/$f" ] && cp "$R/state/$f" "$RUN/w2/$f"; done
  return 0
}
# a newly paired phone is remembered across restarts
save_state() {
  # by content: file times said "new" on every tick in the car, 173 writes to the flash in one drive (D-132)
  new=0
  for f in wcar_v2.id wcar_phones.txt; do [ -s "$RUN/w2/$f" ] && [ "$(cat "$RUN/w2/$f")" != "$(cat "$R/state/$f" 2>/dev/null)" ] && new=1; done
  [ "$new" = 1 ] || return 0
  sleep 2                            # let the daemon finish writing
  mount -uw "$APP" 2>/dev/null
  mkdir -p "$R/state"; ok=1
  for f in wcar_v2.id wcar_phones.txt; do
    [ -s "$RUN/w2/$f" ] || continue
    if cp "$RUN/w2/$f" "$R/state/$f.new" && [ "$(size "$R/state/$f.new")" = "$(size "$RUN/w2/$f")" ]; then mv "$R/state/$f.new" "$R/state/$f"; else ok=0; fi
  done
  sync; mount -ur "$APP" 2>/dev/null
  [ "$ok" = 1 ] && blog "the paired phone is saved"
}
trim_logs() {   # the daemons append, so emptying a log is safe
  for f in "$RUN"/w2/*.log "$RUN/w2/events.txt" "$RUN/w2/diag.txt" "$RUN/boot.log" "${WCAR_SHMEM:-/dev/shmem}/btiap.log"; do
    [ -f "$f" ] && [ "$(size "$f")" -gt "$LOGMAX" ] && : > "$f"
  done
}
stack_on() { [ -n "$IPID" ] && kill -0 "$IPID" 2>/dev/null; }
start_stack() {
  STARTS=$((STARTS+1)); T0=$T
  WCAR_T0="${SECONDS:-0}" W2_FOREGROUND=1 /bin/sh "$RUN/w2/install.sh" "$RUN/w2" > /dev/null 2>&1 &
  IPID=$!; blog "t=${T}s start $STARTS (pid $IPID)"
}
stop_stack() {
  stack_on && kill "$IPID" 2>/dev/null
  /bin/sh "$RUN/w2/uninstall.sh" "$RUN/w2" > /dev/null 2>&1
  IPID=""; blog "t=${T}s stopped"
}

IPID=""; STARTS=0; T=0; T0=0; LT=0
off && { blog "switched off"; leave 0; }
EARLY=0; early_arm && EARLY=1
copy_payload || { early_undo; leave 1; }
# Bluetooth and the hotspot interface come up a while after the HMI: starting earlier would race the stock set-up
w=0
while [ "$w" -lt "${WCAR_WAIT:-150}" ]; do
  bt_up && ifconfig uap0 > /dev/null 2>&1 && break
  sleep 1; w=$((w+1))
done
if [ "$EARLY" = 1 ]; then
  bt_up || { blog "early: Bluetooth never started - module taken out again"; early_undo; }
  sleep "${WCAR_SETTLE:-2}"               # nothing to restart: only the hotspot has to be up
else sleep "${WCAR_SETTLE:-15}"; fi
T=$w; blog "t=${T}s Bluetooth and hotspot are up"
# the card with the off file is often readable only now, after Bluetooth has started with the module: undo it all
off && { [ "$EARLY" = 1 ] && stop_stack; blog "switched off"; leave 0; }
start_stack
while :; do
  sleep "$TICK"; T=$((T+TICK)); LT=$((LT+TICK))
  [ "$LT" -ge "${WCAR_LOGEVERY:-60}" ] && { LT=0; save_logs; }
  if off; then stop_stack; leave 0; fi
  if stack_on; then
    save_state; trim_logs
    [ $((T-T0)) -ge 1800 ] && STARTS=1        # half an hour of good service: earlier failures no longer count
  elif [ "$STARTS" -lt 4 ]; then
    save_state; blog "t=${T}s the stack ended by itself"
    start_stack
  else
    blog "t=${T}s four starts failed: staying stock until the next restart"
    stop_stack; leave 1
  fi
done
