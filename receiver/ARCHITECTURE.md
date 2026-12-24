# Wireless CarPlay v2.1: Architecture

**Date:** 2026-10-07 (directory label 2026-10-10). **Status:** offline-verified build, not yet run on the unit.
Hashes, test results, the trial procedure and the "not proven" list are in `BUILD_MANIFEST.md`.

## End-to-end flow and who does each step

```
 iPhone                         stock K4525 software                  wcard_v2 (this build, from the SD)
 ------                         --------------------                  ----------------------------------
 plug in USB, wired CarPlay --> usblauncher starts mm-ipod with
                                config=/etc/mm/iap2.cfg  (RAM overlay
                                adds [WiFi] enable/carplay/SSID/...)
 iAP2 identification <-------- driver advertises a Wi-Fi transport
                                component with CarPlay support          (1) stock code, armed by config only
 0x5702 RequestAccessoryWiFi --> driver replies 0x5703 with SSID /
   ConfigurationInformation      passphrase from the [WiFi] section
 joins VW_WLAN_... (uap0)
 advertises _carplay-ctrl._tcp -------------------------------------> browse (libdns_sd -> factory mdnsd) (2)
                                                                      resolve + IPv4 lookup
 /ctrl-int/1/connect  <---------------------------------------------- GET, AirPlay-Receiver-Device-ID: %llu
 looks up _airplay._tcp whose                                         registered on uap0, port 5100,
   deviceid matches  --------------------------------------------->   TXT deviceid/features/model/pi/srcvers (3)
 TCP to :5100 ------------------------------------------------------> one persistent control connection
 pair-setup (M1-M4 transient or M1-M6) + pair-verify (M1-M4) ------>  SRP-3072/SHA-512, Ed25519, X25519,
                                                                      ChaCha20-Poly1305 framing after M4 (4)
 /auth-setup (MFi) -------------------------------------------------> APSMFiSAP_* in the stock libairplay.so,
                                                                      i.e. the unit's own MFi chip (5)
 GET /info, SETUP, RECORD, ... -------------------------------------> session layer: event/timing/stream
                                                                      sockets opened and logged (6)
 RTP audio / H.264 screen -----------------------------------------> counted + headers logged, not decoded (7)
```

(1) needs no new code: `ipod-drvr-iap2.so` arms bit 0x8000 from `[WiFi] enable=yes` (`init_features` @0xe8f4), builds the transport
component (`ident_info_tspwifi` @0xabf8) and answers the credential request from the config (`wifi_acc_config_info` @0x21b80). The
key spelling it looks up is `SSID/Passphrase/SecurityType/Channel`; `package_w2.sh` canonicalises it. This is also what makes
the phone's Settings > CarPlay offer the car wirelessly; Bonjour plays no part in that step.

(2)-(3): the head unit registers `_airplay._tcp` and browses `_carplay-ctrl._tcp`; it never advertises `_carplay-ctrl._tcp`
(MIB3 320.17.3 and MH2p 320.17.1 both work this way). `src/mdns.c`.

(4): `pairing/pairing.c`, `src/rtsp.c`. Transient pairing (`Flags=0x10`, PIN 3939) derives the `Control-*` keys from SRP `K`;
normal pairing derives them from the pair-verify X25519 secret. Which one iOS uses for a 320.17-class receiver is logged on
the first contact (M1 Method/Flags, `X-Apple-HKP`).

(5): `src/mfi.c`; only on `/auth-setup` and only with `-m`.

(6)-(7): `src/session.c` + the aux-socket table in `src/wcard_v2.c`. The stream payload keys (`DataStream-*`, `ekey`) and the NTP
timing client are not implemented, so audio cannot be played yet and a phone may tear the session down after RECORD. Getting the
CarPlay picture and sound into the head unit (decode, render, audio routing, touch/HID, iAP2 inside the session) is the next layer
and is not attempted here.

## Why the stock receiver on :5000 is not used for the wireless session

K4525's `libairplay.so` is AirPlay 210.81: it has `/info`, `/auth-setup` and MFi SAP, but no `pair-setup`/`pair-verify` and no
HomeKit session keys, so it cannot accept an encrypted wireless session or take one over from us. `-r` can still start it (the
w4probe sequence) for comparison runs; the trial leaves it off because it may register its own `_airplay._tcp` record with the same
device ID.

## Process model on the unit

`custom.sh` (green menu) -> `install.sh`: gates (files, credentials present, bounded self-test under a watchdog, known-answer
check, stock config exists) -> `pmlink` RAM overlay of `/etc/mm/iap2.cfg` -> factory mdnsd recipe if mdnsd is not running ->
background session: `wcard_v2 -A -C -m -S /dev/shmem/wcar_status.txt ...` for `W2_WINDOW` seconds, copying the stock iAP2 log and
the status file to the SD every 30 s -> `uninstall.sh` (daemon killed, overlay removed, `hmi=OFF`). Ignition off undoes all of it.

The daemon is single-threaded (one `select()` loop over the control listener, up to 4 control connections, up to 24 session
sockets and the dns_sd sockets) except for the optional stock-receiver run-loop thread.

## Source layout

- `crypto/` SHA-512, HMAC/HKDF, ChaCha20-Poly1305, X25519, Ed25519 (`crypto_wcar.c`), 3072-bit bignum, SRP-6a
- `pairing/` TLV8, pair-setup (normal + transient), pair-verify, encrypted framing, diagnostic hooks
- `src/` `wcard_v2.c` (main loop, identity, aux sockets, status file), `rtsp.c` (persistent connection, request/response log),
  `session.c` (AirPlay session verbs), `bplist.c` (binary plist), `mdns.c` (Bonjour + ctrl-int), `mfi.c` (MFi SAP),
  `receiver.c` (optional stock receiver), `kat.c`, `plat.*`, `wcar_cfg.h`
- `test/` python-generated vectors, golden/mock/bplist/session suites, `arm_selftest.c` (on-unit gate), loopback client
- `install.sh`, `uninstall.sh`, `package_w2.sh`, `build.sh`, `build_host.sh`; `config/` credential template (real values only in
  `<repo>/.credentials/`, gitignored)
