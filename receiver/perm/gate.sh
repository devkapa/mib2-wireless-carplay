#!/bin/sh
# gate.sh -- called by lsd.sh right before the HMI's Java starts (one line added by perm_install.sh). D-099.
#  exit 0 = start the HMI with our jar;  exit 1 = this one time without it.
# It counts HMI starts that did not last two minutes (boot.sh clears the count). After four in a row the HMI starts
# completely stock once, so a jar that crashes the HMI can never lock the owner out of the green menu; then it counts
# afresh. Any error here means "start normally": this file must never be able to stop the HMI.
R="${WCAR_ROOT:-/mnt/app/wcar}"
C="${WCAR_COUNT:-/mnt/ota/wcar_starts}"
MAX=4
n=""
[ -f "$C" ] && read n < "$C" 2>/dev/null
case "$n" in ''|*[!0-9]*) n=0;; esac
if [ "$n" -ge "$MAX" ]; then
  echo 0 > "$C" 2>/dev/null
  exit 1
fi
echo $((n+1)) > "$C" 2>/dev/null
[ ! -f "$R/boot.sh" ] || ( /bin/sh "$R/boot.sh" < /dev/null > /dev/null 2>&1 & )
exit 0
