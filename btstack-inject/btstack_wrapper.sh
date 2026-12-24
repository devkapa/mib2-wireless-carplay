#!/bin/sh
# customer exec override placed at /eso/bin/PhoneCustomer/btstack (RAM overlay only, reversible).
# The connectivity_launcher runs THIS instead of /eso/bin/apps/btstack. We preload our
# module and exec the stock binary. Remove this file + restart btstack (reset path below)
# to revert to fully stock behaviour; ignition cycle also clears the overlay.
#
# Activation is marker-driven: install.sh (W2_BTIAP toggle) creates /dev/shmem/btiap.active
# for full operation; without the marker the module stays in DRY-RUN (logs, touches nothing).
#
# The launcher starts btstack as `btstack <name> <launcher-id>` (FACT-VEHICLE: wcar/w4/pidin_arg.txt
# "/eso/bin/apps/btstack btstack 10"); btstack asserts argc >= 3 and reads argv[2] as its launcher
# client id, so every argument must be passed through unchanged.
BTIAP_SO="${BTIAP_SO:-/eso/bin/PhoneCustomer/libbtiap.so}"
if [ -f "$BTIAP_SO" ]; then
    # append, never truncate: btstack restarts on its own (BT CHIP ERROR) and each start re-runs this
    echo "[btiap-wrapper] start args: $*" >> /dev/shmem/btiap.log 2>/dev/null
    if [ -f /dev/shmem/btiap.active ]; then
        BTIAP_ACTIVATE=1
        export BTIAP_ACTIVATE
    fi
    # OI-1 connect-out (install.sh W2_BTOUT=1): this second marker arms the
    # accessory-initiated iAP2 connect; without it the module's connect tick never
    # calls a pin (the request file alone is then ignored).
    if [ -f /dev/shmem/btiap.connect ]; then
        BTIAP_CONNECT=1
        export BTIAP_CONNECT
    fi
    export LD_PRELOAD="${BTIAP_SO}${LD_PRELOAD:+:$LD_PRELOAD}"
fi
exec /eso/bin/apps/btstack "$@"
