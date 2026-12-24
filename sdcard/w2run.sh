#!/bin/sh
# w2run.sh -- the wcar/on/w2 mode of custom.sh (D-093). $1 = the wcar directory on the SD card.
#  - Refuses while a w2 session of this boot still runs (wcard_v2 alive): restart the head unit first.
#  - A second session on the same card first moves the previous session's files to wcar/w2/run<N>/ (the payload,
#    trial.env and the identity files stay). Nothing of the first run is overwritten, and install.sh does not "revert"
#    the previous boot's hotspot.state (that would force the new stock AP back onto the old channel).
#  - wcar/on/w2.again (tools/prepare_oncar_sd.sh --w2-twice) keeps the w2 marker armed for exactly one more run.
W="$1"
if pidin arg 2>/dev/null | grep -q '[w]card_v2'; then
  echo "a w2 session is still running: restart the head unit (hold the power button ~10 s), then run this again"
  exit 1
fi
if [ -f "$W/w2/install.log" ]; then
  n=1; while [ -e "$W/w2/run$n" ]; do n=$((n+1)); done
  mkdir -p "$W/w2/run$n"
  for f in "$W"/w2/*; do
    case "${f##*/}" in
      wcard_v2|wcar_selftest|pmlink|install.sh|uninstall.sh|iap2.cfg|iap2btd|libwirednav.so|mm-ipod.sh|SHA256SUMS.txt|trial.env) ;;
      PhoneCustomer|lab5g|wcar_v2.id|wcar_phones.txt|run[0-9]*) ;;
      *) mv "$f" "$W/w2/run$n/" 2>/dev/null;;
    esac
  done
  sync
  echo "the previous w2 session's files are in wcar/w2/run$n/"
fi
if [ -f "$W/on/w2.again" ]; then
  mv "$W/on/w2.again" "$W/on/w2.again.done" 2>/dev/null
  echo "w2 stays ARMED for one more green-menu run (restart the head unit before it)"
else
  mv "$W/on/w2" "$W/on/w2.done" 2>/dev/null
fi
sh "$W/w2/install.sh" "$W/w2"
