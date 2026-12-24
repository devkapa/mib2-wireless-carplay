#!/bin/sh
# /eso/bin/apps/mm-ipod (RAM link made by install.sh): usblauncher finds this before the stock binary.
# Starts the stock mm-ipod unchanged, with libwirednav.so (CarPlay directions on the cluster over the cable, D-101).
# Fully stock again: create /dev/shmem/wcar_rgw.off and replug the phone, or turn the ignition off and on.
LIB="${WN_LIB:-/ramdisk/wcar_rgw/libwirednav.so}"
if [ -f "$LIB" ] && [ ! -f "${WN_SHMEM:-/dev/shmem}/wcar_rgw.off" ]; then
  export LD_PRELOAD="$LIB${LD_PRELOAD:+:$LD_PRELOAD}"
fi
exec "${WN_STOCK:-/mnt/app/armle/usr/sbin/mm-ipod}" "$@"
