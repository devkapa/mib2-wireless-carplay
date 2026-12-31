#!/bin/sh
# start the host daemon on a scratch state dir and run the python controller against it;
# then check the daemon's own log for the session-layer evidence (data sockets, status file)
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
bin="$here/out-host/wcard_v2_host"
[ -x "$bin" ] || { echo "run build_host.sh first"; exit 1; }
tmp=$(mktemp -d); port=${PORT:-5299}
# D-073: a stand-in OEM icon (120x120 PNG with ~20 KB of image data: larger than one 16 KB plist pool, below 48 KB)
python3 -c "
import struct, zlib, os, sys
def ch(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
raw = b''.join(b'\\x00' + os.urandom(120 * 3)[:120 * 3] for _ in range(120))
png = b'\\x89PNG\\r\\n\\x1a\\n' + ch(b'IHDR', struct.pack('>IIBBBBB', 120, 120, 8, 2, 0, 0, 0)) + ch(b'IDAT', zlib.compress(raw, 0)[:20000]) + ch(b'IEND', b'')
open(sys.argv[1], 'wb').write(png)
" "$tmp/oem.png"
"$bin" -p $port -s "$tmp" -c 3939 -b 02:00:5e:00:b2:ff -l "$tmp/daemon.log" -S "$tmp/status.txt" -K "$tmp/phones_ram.txt" -Q "$tmp/connect.req" -U "$tmp/input.txt" -Y "$tmp/iap.sock" -J $((port + 11)) -L Volkswagen -O "$tmp/oem.png" -N "$tmp/btclose.req" -g "$tmp/night.txt" -k "$tmp/navreq.txt" -j "$tmp/audreq.txt" -B "$tmp/btstage.txt" &
pid=$!
trap 'kill $pid 2>/dev/null || true; wait $pid 2>/dev/null || true; rm -rf "$tmp"' EXIT
sleep 2
LOOPBACK_IAP="$tmp/iap.sock" LOOPBACK_INPUT="$tmp/input.txt" LOOPBACK_UDP=$((port + 11)) LOOPBACK_OEM_PNG="$tmp/oem.png" LOOPBACK_STATUS="$tmp/status.txt" LOOPBACK_BTCLOSE="$tmp/btclose.req" LOOPBACK_NIGHT="$tmp/night.txt" LOOPBACK_NAVREQ="$tmp/navreq.txt" LOOPBACK_AUDREQ="$tmp/audreq.txt" LOOPBACK_BTSTAGE="$tmp/btstage.txt" python3 "$here/test/loopback_client.py" $port 3939
# second run forces a controller value A with a zero top byte, sent as 383 bytes (the 1-in-256 case)
SHORT_A=1 LOOPBACK_IAP="$tmp/iap.sock" LOOPBACK_OEM_PNG="$tmp/oem.png" python3 "$here/test/loopback_client.py" $port 3939 | grep -E "transient pair-setup OK"
fail=0
for pat in 'transient pair-setup complete' \
           'stream screen(110) stays counted-only (no pair-verify secret: transient pairing)' \
           'stream mainAudio(100) key derived (DataStream-Salt13907095858110791681, Output key)' \
           'stream screen(110) key derived (DataStream-Salt17297704936375867000, Output key)' \
           'event: channel sealed with the Events-\* keys' \
           "event: phone sent 'POST /command RTSP/1.0' CSeq 7" \
           'aux audio-data(100) DECRYPTED pkt 1: RTP v2 pt=96 rtpseq=1000' \
           'screen: parser ready (128-byte headers, frames opened with the DataStream key)' \
           'screen: video config #1 at +[0-9]* ms: 1264x640, avcC 17 bytes' \
           'screen: frame 2 at +[0-9]* ms: 305 bytes plaintext, first NAL 301 bytes type 1' \
           'screen: stream closed - [0-9]* bytes, 1 config(s), 2 frame(s) (0 in the clear), 0 auth-failed' \
           'iap-tunnel: engine socket .*/iap.sock armed - iAPChannel offered' 'iap-tunnel: engine socket .*/iap.sock listening (session up)' \
           'SETUP: iAP DataStream (130) -> dataPort=[0-9]* seed=13222066183106247658 - iAP2 moves into the session (tunnel)' \
           'SETUP: DataStream (130) uuid=00000000-0000-0000-0000-000000000000 - not handled (not the iAP stream)' \
           'iap-tunnel: phone connected the iAP DataStream (sealed, DataStream key)' \
           'iap-tunnel: phone -> engine 6 byte(s)' \
           'iap-tunnel: 8 engine byte(s) -> phone (iAPSendMessage #1)' \
           'iap-tunnel: engine disconnected (session ended)' \
           'carplay-input: event stream listening on 127.0.0.1:[0-9]* (UDP)' \
           'oem: tile "Volkswagen" with icon .*oem.png (120 x 120, [0-9]* B)' \
           'bt: the phone asked to drop Bluetooth (disableBluetooth) - status cpbt= set' \
           'bt: session over - status cpbt cleared' \
           'GET /info: OEM app tile "Volkswagen" (icon 120 x 120, [0-9]* B PNG, stock oemIcon form)' \
           'carplay-input: event stream live on UDP (127.0.0.1)' \
           'touch: T 620 312 1 (seq 3, hmi 1016 ms) -> HID now' \
           'touch: gesture #1 down (610,310) up (625,315) d=(15,5) in 20 ms, 2 move(s), max gap 8 ms, 0 lost so far' \
           'bt stage BT_WIFI arrived late: the session is already up' \
           'auth FAILED' \
           'aux screen-data(110) port [0-9]*: phone connected' \
           'STATUS hmi=CONNECTED' 'TLV error reply state=4 error=2' 'A 383 bytes (left-padded to 384)'; do
  case "$pat" in
    'auth FAILED') grep -q "$pat" "$tmp/daemon.log" && { echo "daemon log UNEXPECTEDLY has: $pat"; fail=1; } ;;
    *) grep -q "$pat" "$tmp/daemon.log" || { echo "daemon log lacks: $pat"; fail=1; } ;;
  esac
done
echo "--- daemon log (selected)"; grep -E "STATUS|transient|DECRYPTED|key derived|counted-only|event:|screen:|Unsupported|TLV error" "$tmp/daemon.log" | head -30
[ $fail = 0 ] || { echo "LOOPBACK LOG CHECK FAILED"; exit 1; }
echo "LOOPBACK LOG CHECK PASS"

# hosts without IPv6 (some Linux containers) skip the IPv6 sections; the Mac and the unit have it
if python3 -c 'import socket; socket.socket(socket.AF_INET6).bind(("::1", 0))' 2>/dev/null; then have_v6=1; else have_v6=0; echo "IPV6 CHECKS SKIPPED (no IPv6 on this host)"; fi
if [ $have_v6 = 1 ]; then
# ---- IPv6 control listener (D-058: the simplified flow hands the phone uap0's fe80 address)
python3 - "$port" <<'PYEOF'
import socket, sys
s = socket.socket(socket.AF_INET6, socket.SOCK_STREAM)
s.settimeout(5)
s.connect(("::1", int(sys.argv[1])))
s.sendall(b"GET /info RTSP/1.0\r\nCSeq: 1\r\n\r\n")
r = s.recv(64)
s.close()
assert r.startswith(b"RTSP/1.0 200"), r
print("IPv6 GET /info -> " + r.split(b"\r\n")[0].decode())
PYEOF
sleep 1
grep -q 'listening on \[::\]:' "$tmp/daemon.log" || { echo "no IPv6 listener line"; exit 1; }
grep -q 'accepted from \[0:0:0:0:0:0:0:1\]:[0-9]* (IPv6)' "$tmp/daemon.log" || { echo "IPv6 connection not logged"; exit 1; }
grep -Eq 'receiver identity: .* pk=[0-9a-f]{64}$' "$tmp/daemon.log" || { echo "identity line lacks pk=<64 hex>"; exit 1; }
echo "IPV6 + PK CHECK PASS"

# ---- the whole session over IPv6 (D-060: trial 19's phone did pair-setup/verify/auth-setup/SETUP over fe80
# and then hit IPv4-only event/timing ports): event + stream connections must reach the IPv6 twins
LOOPBACK_HOST=::1 LOOPBACK_IAP="$tmp/iap.sock" LOOPBACK_OEM_PNG="$tmp/oem.png" python3 "$here/test/loopback_client.py" $port 3939 > "$tmp/v6client.txt" 2>&1 || { cat "$tmp/v6client.txt"; echo "IPv6 session FAILED"; exit 1; }
sleep 1
for pat in 'event(0) TCP listen port [0-9]* for conn [0-9]* (IPv6 twin)' \
           'aux event(0) port [0-9]*: phone connected (TCP, IPv6)' \
           'aux screen-data(110) port [0-9]*: phone connected (TCP, IPv6)' \
           'aux audio-data(100) port [0-9]* (IPv6) closed: [a-z ]* - [1-9][0-9]* packets'; do
  grep -q "$pat" "$tmp/daemon.log" || { echo "IPv6 session: daemon log lacks: $pat"; grep -E 'IPv6|twin' "$tmp/daemon.log" | tail -12; exit 1; }
done
echo "IPV6 SESSION CHECK PASS (twins opened, event/screen connected over ::1)"
fi
# D-064: the daemon must start the clock sync itself (the trial-20 phone never sent a timing request) and finish it
# before the SETUP reply, over IPv4 and IPv6
grep -q 'timing: phone address taken from the control connection (IPv4)' "$tmp/daemon.log" \
  && { [ $have_v6 = 0 ] || grep -q 'timing: phone address taken from the control connection (IPv6)' "$tmp/daemon.log"; } \
  || { echo "timing: address not seeded from the control connection"; grep 'timing:' "$tmp/daemon.log" | head; exit 1; }
[ "$(grep -c 'timing: negotiated with the phone before the SETUP reply' "$tmp/daemon.log")" -ge 2 ] \
  || { echo "timing: negotiation did not complete before SETUP replies"; grep 'timing:' "$tmp/daemon.log" | head -20; exit 1; }
grep -q 'timing: negotiate FAILED' "$tmp/daemon.log" && { echo "timing: a negotiation failed against the loopback responder"; exit 1; }
grep -q 'GET /info: profile livi srcvers 950.7.1 features 0x61_5653AEE2 statusFlags 4; display 800x480 px, 142x85 mm (0.177 mm/px default), features 0xA, viewAreas; modes; audioFormats 9 (LIVI PCM 0xC3FC/0x4154 + Opus 0x70000000 out, 8 latencies + 102 media AAC-LC 0x800000 and its latency; mic in Opus 0x70004154 on default/telephony/speechRecognition); bluetoothIDs \[1\]; keepAlive false/false (LIVI)' "$tmp/daemon.log" \
  || { echo "info: display/audio summary line missing or wrong"; grep 'GET /info:' "$tmp/daemon.log" | head -2; exit 1; }
grep -q 'profile: livi (srcvers 950.7.1, TXT features 0x44540380,0x61 flags 0x4, /info features 0x61_5653AEE2) - default' "$tmp/daemon.log" \
  || { echo "profile: default LIVI identity line missing"; grep 'profile:' "$tmp/daemon.log"; exit 1; }
grep -q 'SETUP: keepAliveLowPower requested -> keepAlivePort=' "$tmp/daemon.log" && grep -q 'aux keepalive(1) pkt 1: 8 bytes' "$tmp/daemon.log" \
  || { echo "keepalive: port not answered or datagram not seen"; grep -i keepalive "$tmp/daemon.log" | head -5; exit 1; }
echo "TIMING CHECK PASS ($(grep -c 'timing: negotiated' "$tmp/daemon.log") pre-reply negotiations, IPv4 + IPv6)"

# D-062: the verified (non-transient) session recorded the phone for the App-Connect list - persistent copy in
# the state dir with the controller id, RAM copy for the HMI without it; the transient run did not overwrite it
grep -qx 'name=Loopback iPhone' "$tmp/wcar_phones.txt" && grep -Eq '^id=[0-9a-f]{8,}$' "$tmp/wcar_phones.txt" \
  || { echo "phones: SD record missing/wrong"; cat "$tmp/wcar_phones.txt" 2>/dev/null; exit 1; }
grep -qx 'name=Loopback iPhone' "$tmp/phones_ram.txt" && ! grep -q '^id=' "$tmp/phones_ram.txt" \
  && [ "$(tail -1 "$tmp/phones_ram.txt" | cut -c1-8)" = "version=" ] || { echo "phones: RAM record missing/wrong"; exit 1; }
# three client runs (two without IPv6) = different controllers (random ids): each pairing forgets the previous phone and its
# first verified SETUP records it once; the second verified SETUP of each run must not rewrite the SD record
runs=$((2 + have_v6))
[ "$(grep -c 'phones: remembering' "$tmp/daemon.log")" = $runs ] && [ "$(grep -c 'phones: a different phone paired' "$tmp/daemon.log")" = $((runs - 1)) ] \
  || { echo "phones: expected $runs records + $((runs - 1)) forgets"; grep 'phones:' "$tmp/daemon.log"; exit 1; }
# a tap: the HMI drops the request file, the daemon consumes it within a tick and logs what it did
echo "tap 1" > "$tmp/connect.req"; sleep 2
[ ! -e "$tmp/connect.req" ] || { echo "tap: request file not consumed"; exit 1; }
grep -q 'tap: connect request from the App-Connect list - ' "$tmp/daemon.log" || { echo "tap: not logged"; exit 1; }
echo "PHONE RECORD + TAP CHECK PASS ($(grep 'tap: connect request' "$tmp/daemon.log" | tail -1 | sed 's/.*list - //'))"

# the same tap with the ctrl-int browser on (loopback interface only, nothing leaves the Mac): mdns_kick runs
tmp3=$(mktemp -d); port3=$((port + 2))
# D-066: the car BT MAC comes from the [bluetooth] section of iap2_run.cfg; the passphrase in the same file never reaches the log
# D-067: the stock file carries a commented "#[bluetooth]" block first (trial 24: "BT MAC unknown") - only the line-start header counts
printf '#[bluetooth]\n#enable=yes\n#mac=00:00:00:00:00:00\n\n[WiFi]\nSSID=LoopNet\nPassphrase=never-log-me-123\n\n[bluetooth]\nenable=yes\nmac=aa:bb:cc:dd:ee:0f\n' > "$tmp3/iap2_run.cfg"
"$bin" -p $port3 -s "$tmp3" -c 3939 -C -I lo0 -l "$tmp3/daemon.log" -S "$tmp3/status.txt" -K "$tmp3/ram.txt" -Q "$tmp3/connect.req" -J 0 &
pid3=$!
sleep 2; echo "tap" > "$tmp3/connect.req"; sleep 2
kill $pid3 2>/dev/null || true; wait $pid3 2>/dev/null || true
if grep -q 'mdns: dns_sd API incomplete\|mdns: unavailable' "$tmp3/daemon.log"; then
  echo "TAP+MDNS CHECK SKIPPED (no dns_sd on this host)"
else
  grep -q "tap: connect request from the App-Connect list - phone not seen on the car's Wi-Fi - browsing again" "$tmp3/daemon.log" \
    || { echo "tap with ctrl-int: kick not logged"; grep -E 'tap:|mdns' "$tmp3/daemon.log"; rm -rf "$tmp3"; exit 1; }
  grep -q 'phones: no remembered phone yet' "$tmp3/daemon.log" && [ ! -e "$tmp3/ram.txt" ] || { echo "fresh state: RAM record must be absent"; rm -rf "$tmp3"; exit 1; }
  grep -q 'bt: car Bluetooth address published in /info bluetoothIDs (AA:..:0F)' "$tmp3/daemon.log" || { echo "bt mac: not read from iap2_run.cfg"; grep '^.*bt:' "$tmp3/daemon.log"; rm -rf "$tmp3"; exit 1; }
  grep -q 'never-log-me' "$tmp3/daemon.log" && { echo "bt mac: the passphrase leaked into the log"; rm -rf "$tmp3"; exit 1; }
  # D-067: the advertised TXT carries the LIVI identity (features + flags + srcvers + protovers)
  # D-083: plus pk (64 hex digits) as LIVI publishes it
  grep -Eq 'mdns: own _airplay._tcp TXT: .*features=0x44540380,0x61 flags=0x4 .*srcvers=950.7.1 protovers=1.1 pk=[0-9a-f]{64}' "$tmp3/daemon.log" \
    || { echo "mdns TXT: LIVI identity missing"; grep 'own _airplay._tcp TXT' "$tmp3/daemon.log"; rm -rf "$tmp3"; exit 1; }
  echo "TAP+MDNS CHECK PASS (kick re-browsed; fresh state publishes no phone; BT MAC read, passphrase not logged)"
fi
rm -rf "$tmp3"

# D-067: <statedir>/wcar_profile.txt "mib3" switches the receiver identity back without a rebuild (the trial-18..24 one)
tmp4=$(mktemp -d); port4=$((port + 3))
echo mib3 > "$tmp4/wcar_profile.txt"
"$bin" -p $port4 -s "$tmp4" -c 3939 -l "$tmp4/daemon.log" -J 0 &
pid4=$!
sleep 2
python3 - "$port4" <<'PYEOF' || { kill $pid4 2>/dev/null; rm -rf "$tmp4"; exit 1; }
import socket, sys, plistlib
s = socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=5)
s.sendall(b"GET /info RTSP/1.0\r\nCSeq: 1\r\n\r\n")
b = b""
while b"\r\n\r\n" not in b: b += s.recv(4096)
head, _, rest = b.partition(b"\r\n\r\n")
cl = int([l.split(b":")[1] for l in head.split(b"\r\n") if l.lower().startswith(b"content-length")][0])
while len(rest) < cl: rest += s.recv(4096)
info = plistlib.loads(rest[:cl])
assert info["features"] == 0x6104040280 and info["sourceVersion"] == "320.17.3" and info.get("statusFlags", 0) == 0, info
PYEOF
kill $pid4 2>/dev/null || true; wait $pid4 2>/dev/null || true
grep -q 'profile: mib3 (srcvers 320.17.3, TXT features 0x4040280,0x61 flags 0x0, /info features 0x61_04040280) - from wcar_profile.txt' "$tmp4/daemon.log" \
  || { echo "profile switch: mib3 line missing"; grep 'profile:' "$tmp4/daemon.log"; rm -rf "$tmp4"; exit 1; }
rm -rf "$tmp4"
echo "PROFILE SWITCH CHECK PASS (wcar_profile.txt mib3 -> 320.17.3 / 0x61_04040280)"

# ---- status v2 (the file this daemon wrote with -S): complete snapshot, air producer keys
st="$tmp/status.txt"
grep -q '^proto=2$' "$st" && grep -q '^src=air$' "$st" && grep -q '^stage=' "$st" || { echo "status v2 keys missing"; exit 1; }
grep -q '^audio=0$' "$st" && grep -q '^atype=-$' "$st" && grep -q '^alt=0$' "$st" && grep -q '^alttype=-$' "$st" || { echo "status v2 audio=/atype= missing (D-068 contract)"; exit 1; }
grep -q '^run=' "$st" || { echo "status v2 run= missing (pass -R in install.sh)"; exit 1; }
grep -q '^cpbt=-$' "$st" || { echo "status v2: cpbt not cleared after the session (D-074)"; grep '^cpbt' "$st"; exit 1; }
[ ! -e "$tmp/btclose.req" ] || { echo "D-078: the iAP2 Bluetooth close request outlived the session"; exit 1; }
grep -q 'bt: close request removed' "$tmp/daemon.log" || { echo "D-078: close request removal not logged"; exit 1; }
echo "BT CLOSE REQUEST CHECK PASS (written on disableBluetooth, removed at session end)"
[ "$(tail -1 "$st")" != "${st##*version=}" ] || true
case "$(tail -1 "$st")" in version=*) ;; *) echo "status v2 does not end with version="; exit 1;; esac
h1=$(grep '^hb=' "$st" | cut -d= -f2); sleep 6; h2=$(grep '^hb=' "$st" | cut -d= -f2)
[ "$h2" -gt "$h1" ] || { echo "status v2 heartbeat did not advance while idle ($h1 -> $h2)"; exit 1; }
echo "STATUS V2 CHECK PASS (proto/src/run/stage, version last, hb $h1 -> $h2)"

# ---- media-mode daemon (-X): /info PCM-only, the timing exchange over real sockets,
# the content seam fed with encrypted Annex-B
tmp2=$(mktemp -d); port2=$((port + 1))
# stage H2: the HMI-published canvas geometry (K4525 skin 1264x640 at 8,0) replaces -W/-H/-G
printf 'w=1264\nh=640\nx=8\ny=0\nmmw=216\nmmh=110\nsrc=stageh2\n' > "$tmp2/wcar_hmi.txt"
WCAR_HOST_FAKE_AUDIO=1 "$bin" -p $port2 -s "$tmp2" -c 3939 -X -G 800,480,8,0 -M "$tmp2/wcar_hmi.txt" -l "$tmp2/daemon.log" -S "$tmp2/status.txt" -R LOOP2 -J 0 &
pid2=$!
trap 'kill $pid 2>/dev/null || true; kill $pid2 2>/dev/null || true; wait 2>/dev/null || true; rm -rf "$tmp" "$tmp2"' EXIT
sleep 2
WCAR_ALERT_DIR="$tmp2" WCAR_HOST_FAKE_AUDIO=1 WCAR_EXPECT_DISPLAY=1264x640x216x110 python3 "$here/test/loopback_media.py" $port2 3939 50247
for pat in 'timing: answered request from port' 'timing: offset 00000001\.[78][0-9a-f]* (phone - ours' \
           'timing: phone timingPort 50247 recorded' \
           'screen: video config #1 at +[0-9]* ms: 1264x640, avcC 26 bytes (profile 100 level 31, NAL length 4)' \
           'screen: frame 3 at' 'media: first screen frame ([0-9]* bytes, carplay-avcc) - starting the decoder (1264x640 in 1264x640, avcc 26 bytes)' \
           'aux audio-data(100) DECRYPTED pkt 1: RTP v2 pt=96 rtpseq=500' \
           'media: first PCM on audio slot 0 ([0-9]* bytes) - starting the output (stream 100, media, 48000 Hz x2)' \
           'media: first PCM on audio slot 1 ([0-9]* bytes) - starting the output (stream 101, default, 16000 Hz x1)' \
           'SETUP: stream mainAudio(100): the phone takes our microphone at its port [0-9]* (320 samples/packet, PCM)' \
           'media: audio slot 0 stopped - the stream changed (type/format/audioType)' \
           'media: host fake audio slot 0 started (input=1)' \
           'SETUP: stream mainHighAudio(102) audioType=media format=0x800000 spf=0 audioLatencyMs=300 -> dataPort=[0-9]* controlPort=[0-9]* (AAC-LC 48000 Hz x2: Helix-decoded to PCM)' \
           'aac: stream 102 packet 1: [0-9]* bytes -> 1024 frames (48000 Hz x2, 0 refused so far)' \
           'SETUP: stream altAudio(101) audioType=default format=0x20000000 spf=0 audioLatencyMs=0 -> dataPort=[0-9]* controlPort=[0-9]* (Opus 24000 Hz x1: libopus-decoded to PCM)' \
           'opus: stream 101 packet 1: [0-9]* bytes -> 480 frames (24000 Hz x1, 0 refused so far)' \
           'media: first PCM on audio slot 1 ([0-9]* bytes) - starting the output (stream 101, default, 24000 Hz x1)' \
           "alert: waiting for the car's channel" "alert: the car's channel is open after 1[0-9][0-9] ms - playing" 'alert: NO answer from the HMI after 15[0-9][0-9] ms - playing' \
           'alert: the phone closed the stream, [0-9]* bytes still to play' 'alert: played to its end$' \
           'media: first PCM on audio slot 0 ([0-9]* bytes) - starting the output (stream 102, media, 48000 Hz x2)' \
           'media: microphone uplink on slot 0 started -> the phone.s port [0-9]* (320 samples/packet, IPv4, S16BE PCM)' \
           'SETUP: stream mainAudio(100): the phone takes our microphone at its port [0-9]* (480 samples/packet, Opus)' \
           'media: microphone as Opus on stream 100: CELT-only, TOC 0xd8, 24000 Hz, 480 samples/packet, 48000 b/s CBR' \
           'media: microphone uplink on slot 0 started -> the phone.s port [0-9]* (480 samples/packet, IPv4, Opus)' \
           'mic: Opus 0x70000000 + PCM 0x4154 on the default/telephony/speechRecognition inputs (CELT-only encoder)' \
           'hmi geometry (stage H2): display 1264x640, 216x110 mm, decoder window 1264x640 at 8,0' \
           'starting the decoder (.* in 1264x640' ; do
  grep -q "$pat" "$tmp2/daemon.log" || { echo "media daemon log lacks: $pat"; exit 1; }
done
python3 - "$tmp2/screen_dump.h264" <<'PYEOF' || { echo "screen dump: missing or not Annex-B"; exit 1; }
import sys
d = open(sys.argv[1], 'rb').read()
assert d[:5] == b'\x00\x00\x00\x01\x67' and d.count(b'\x00\x00\x00\x01\x65') == 1 and d.count(b'\x00\x00\x00\x01\x41') == 2, d[:16].hex()
print('screen dump: %d bytes Annex-B (SPS first, IDR + 2 P)' % len(d))
PYEOF
echo "MEDIA LOOPBACK PASS (media=1 itself needs the unit's decoder - decode-and-log is the on-car gate)"
