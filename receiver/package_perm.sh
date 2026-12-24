#!/bin/sh
# Stage the SD-free permanent install into dist/perm (gitignored: iap2.cfg carries the owner's hotspot settings).
# Uses dist/w2 as package_w2.sh left it. SIZES = "file bytes" lines: the unit has no cksum, so sizes are its check
# (the Mac verifies the card copy by SHA-256 in tools/prepare_oncar_sd.sh).
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
src="${W2_DIST:-$here/dist/w2}"; dist="${PERM_DIST:-$here/dist/perm}"
[ -f "$src/wcard_v2" ] && [ -f "$src/iap2.cfg" ] || { echo "run package_w2.sh first"; exit 1; }
rm -rf "${dist:?}"; mkdir -p "$dist/w2/PhoneCustomer"
: > "$dist/SIZES"
for f in wcard_v2 iap2btd pmlink install.sh uninstall.sh iap2.cfg libwirednav.so mm-ipod.sh PhoneCustomer/btstack PhoneCustomer/libbtiap.so; do
  cp "$src/$f" "$dist/w2/$f"; echo "$f $(wc -c < "$src/$f" | tr -d ' ')" >> "$dist/SIZES"
done
cp "$src/wcar_selftest" "$dist/"
for f in gate.sh boot.sh perm.env perm_install.sh perm_uninstall.sh; do cp "$here/perm/$f" "$dist/"; done
chmod 755 "$dist"/*.sh "$dist/wcar_selftest"
( cd "$dist" && find . -type f ! -name SHA256SUMS.txt | sort | while read -r f; do shasum -a 256 "$f"; done > SHA256SUMS.txt )
echo "staged $dist"
