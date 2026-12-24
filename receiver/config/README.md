# Credentials pattern

Real hotspot values never live in the repo.

1. `cp config/iap2-wcar.cfg.template ../../../.credentials/iap2-wcar.cfg.local`
   (`/.credentials/` and `*.cfg.local` are gitignored).
2. Replace the two `PASTE_*` values. Keep the key spelling (`SSID`, `Passphrase`, ...).
3. `./package_w2.sh` validates the file (without printing it), splices its `[WiFi]` section into
   the unit's stock `iap2.cfg` from the D0 backup, and stages everything under `dist/w2/` (gitignored).
4. `tools/prepare_oncar_sd.sh --mib --w2 "/Volumes/..."` copies `dist/w2/` to the SD card.
   `install.sh` on the unit reads `wcar/w2/iap2.cfg` from the card; it never echoes the passphrase.

Treat the SD card as sensitive after this: it holds the passphrase, and `wcar_v2.id` (the accessory's
long-term private key and the paired phone's public key).
