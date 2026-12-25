#!/bin/sh
# D-111: install.sh's early mm-ipod check, taken out of the script and run against a stub process list. Usage: check_guard.sh [shell ...]
here=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd); [ $# -gt 0 ] || set -- /bin/sh /bin/ksh /bin/dash /bin/bash
bad=0
for sh in "$@"; do
  D=$(mktemp -d "${TMPDIR:-/tmp}/guard.XXXXXX"); mkdir "$D/bin" "$D/w2"
  printf '#!/bin/sh\ncat "%s/procs"\n' "$D" > "$D/bin/pidin"; chmod 755 "$D/bin/pidin"
  { echo 'log() { echo "$*"; }'; sed -n '/^POLL="/,/^PTMP=/p' "$here/install.sh"
    cat <<'T'
n=0; ck() { if [ "$2" = "$3" ]; then echo "  ok   $1"; else echo "  FAIL $1 (is '$2')"; n=1; fi; }
guard() { cat "$SHMEM/wcar_mmipod" 2>/dev/null; }
[ -n "$GWPID" ] && s=on || s=off; ck "watcher starts with the engine" "$s" on
sleep 1; ck "no mm-ipod: opens within a second" "$(guard)" 0
echo "  7 /mnt/app/armle/usr/sbin/mm-ipod -c iap2" >> "$D/procs"; sleep 2; ck "cable plugged in: closes" "$(guard)" 1
echo "  8 /eso/bin/apps/btstack" > "$D/procs"; sleep 2; ck "cable gone: opens again" "$(guard)" 0
: > "$D/procs"; sleep 2; ck "process list empty: closed" "$(guard)" 1
echo "  8 /eso/bin/apps/btstack" > "$D/procs"; sleep 2; p=$GWPID; guard_takeover
kill -0 "$p" 2>/dev/null && s=runs || s=gone; ck "takeover ends the watcher" "$s" gone
echo mine > "$SHMEM/wcar_mmipod"; sleep 2; ck "nothing writes after the takeover" "$(guard)" mine
[ ! -e "$GWTMP" ] && s=clean || s=left; ck "no temporary file left" "$s" clean
exit $n
T
  } > "$D/t.sh"
  sleep 60 & E=$!; echo $E > "$D/w2/iap2btd.pid"; echo "  8 /eso/bin/apps/btstack" > "$D/procs"
  echo "== $sh"; env PATH="$D/bin:$PATH" D="$D" SHMEM="$D" W2="$D/w2" W2_POLL=1 W2_IAP2BTD=1 "$sh" "$D/t.sh" 2>/dev/null || bad=1
  # the engine ends: so does the watcher
  { echo 'log() { :; }'; sed -n '/^POLL="/,/^PTMP=/p' "$here/install.sh"; echo 'echo $GWPID > "$D/gw"; wait'; } > "$D/t2.sh"
  env PATH="$D/bin:$PATH" D="$D" SHMEM="$D" W2="$D/w2" W2_POLL=1 W2_IAP2BTD=1 "$sh" "$D/t2.sh" 2>/dev/null & q=$!
  sleep 1; kill $E; sleep 3; if kill -0 $q 2>/dev/null; then echo "  FAIL watcher outlives the engine"; kill $q; bad=1; else echo "  ok   watcher ends with the engine"; fi
  # without an engine there is none
  r=$(env PATH="$D/bin:$PATH" D="$D" SHMEM="$D" W2="$D/none" W2_POLL=1 "$sh" -c "$(sed 's/; wait$//' "$D/t2.sh")" 2>/dev/null; cat "$D/gw")
  [ -z "$r" ] && echo "  ok   no engine: no watcher" || { echo "  FAIL watcher without engine"; bad=1; }
  rm -rf "$D"
done
echo "check_guard: $([ $bad = 0 ] && echo ALL PASS || echo FAILURES)"; exit $bad
