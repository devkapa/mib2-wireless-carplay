#!/bin/sh
# D-093 host test of sdcard/w2run.sh (two w2 sessions from one card: --w2-twice).
#   test/check_w2run.sh [shell]
# A fake card: wcar/on/w2 + w2.again, a payload whose install.sh stand-in writes session files; pidin stand-in
# reports a running wcard_v2 when $PIDIN_BUSY exists. Nothing here touches the car or the SD card.
set -u
here=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
W2RUN="$here/../sdcard/w2run.sh"
SH="${1:-/bin/sh}"
base=$(mktemp -d "${TMPDIR:-/tmp}/w2run.XXXXXX")
fails=0
check() { if eval "$2"; then echo "  ok   $1"; else echo "  FAIL $1"; fails=$((fails+1)); fi; }

W="$base/wcar"; mkdir -p "$W/on" "$W/w2/PhoneCustomer" "$W/w2/lab5g/config" "$base/bin"
: > "$W/on/w2"; : > "$W/on/w2.again"
for f in wcard_v2 wcar_selftest pmlink uninstall.sh iap2.cfg iap2btd libwirednav.so mm-ipod.sh SHA256SUMS.txt trial.env wcar_v2.id wcar_phones.txt; do
  echo "payload $f" > "$W/w2/$f"; done
echo lib > "$W/w2/PhoneCustomer/libbtiap.so"; echo table > "$W/w2/lab5g/config/80211d_domain.conf"
cat > "$W/w2/install.sh" <<'EOF'
#!/bin/sh
# stand-in: one session's files (as the real install.sh leaves them when the unit powers off mid-session)
n=$(cat "$1/../sessions" 2>/dev/null || echo 0); n=$((n+1)); echo "$n" > "$1/../sessions"
echo "session $n" > "$1/install.log"; echo "t=0s session $n" > "$1/events.txt"
echo "HS_CH0=11" > "$1/hotspot.state"; echo 4242 > "$1/wcard_v2.pid"
mkdir -p "$1/diag"; echo "slog $n" > "$1/diag/slog_start.txt"; echo "radio $n" > "$1/radio_before.txt"
echo "id updated $n" > "$1/wcar_v2.id"
EOF
printf '#!/bin/sh\n[ -f "%s" ] && echo "  5783669 /fs/sda0/wcar/w2/wcard_v2 -l /fs/sda0/wcar/w2/wcard_v2.log"\nexit 0\n' "$base/busy" > "$base/bin/pidin"
chmod 755 "$base/bin/pidin" "$W/w2/install.sh"
run() { PATH="$base/bin:$PATH" "$SH" "$W2RUN" "$W" > "$base/out.txt" 2>&1; echo $? > "$base/rc"; }

echo "== w2run.sh with $SH  (work dir $base)"
echo "-- first green-menu run (fresh card)"
run
check "1: install ran (session 1)"                 "grep -qx 'session 1' '$W/w2/install.log'"
check "1: w2.again consumed, w2 still armed"       "[ -f '$W/on/w2' ] && [ ! -f '$W/on/w2.again' ] && [ -f '$W/on/w2.again.done' ]"
check "1: says one more run is armed"              "grep -q 'w2 stays ARMED for one more green-menu run' '$base/out.txt'"
check "1: nothing archived"                        "[ ! -d '$W/w2/run1' ]"

echo "-- second run while session 1 still runs (no restart)"
: > "$base/busy"; run; rm -f "$base/busy"
check "busy: refused with the restart hint"        "grep -q 'restart the head unit' '$base/out.txt' && [ \$(cat '$base/rc') = 1 ]"
check "busy: nothing moved, marker kept"           "grep -qx 'session 1' '$W/w2/install.log' && [ ! -d '$W/w2/run1' ] && [ -f '$W/on/w2' ]"

echo "-- second run after a restart"
run
R1="$W/w2/run1"
check "2: session 1's files in run1/"              "grep -qx 'session 1' '$R1/install.log' && grep -q 'session 1' '$R1/events.txt' && grep -qx 'radio 1' '$R1/radio_before.txt' && grep -qx 'slog 1' '$R1/diag/slog_start.txt'"
check "2: stale hotspot.state + pid moved too"     "[ -f '$R1/hotspot.state' ] && [ -f '$R1/wcard_v2.pid' ]"
check "2: install ran again (session 2)"           "grep -qx 'session 2' '$W/w2/install.log' && grep -qx 'radio 2' '$W/w2/radio_before.txt'"
check "2: payload and identity stayed in place"    "for f in wcard_v2 wcar_selftest pmlink uninstall.sh iap2.cfg iap2btd libwirednav.so mm-ipod.sh SHA256SUMS.txt trial.env wcar_phones.txt; do grep -q 'payload' '$W/w2/'\$f || exit 1; done; [ -f '$W/w2/PhoneCustomer/libbtiap.so' ] && [ -f '$W/w2/lab5g/config/80211d_domain.conf' ] && [ -x '$W/w2/install.sh' ] && grep -qx 'id updated 2' '$W/w2/wcar_v2.id' && [ ! -e '$R1/wcar_v2.id' ] && [ ! -e '$R1/trial.env' ]"
check "2: the w2 marker is used up"                "[ ! -f '$W/on/w2' ] && [ -f '$W/on/w2.done' ]"

echo "== $SH: $fails failure(s)"
[ "$fails" = 0 ] && rm -rf "$base"
exit "$fails"
