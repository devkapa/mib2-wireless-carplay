#!/usr/bin/env python3
"""Host stand-in for the unit's Marvell uaputl v4.10 (the subset install.sh/uninstall.sh use).

Output strings are the ones the real binary prints (K4525 app.img /armle/sbin/uaputl, sha256 5eac78c3...,
captured on the car in recon_run/ and wcar/w4/). State lives in $UAP_STATE (JSON). Behaviour knobs:
  UAP_STRICT_RATES=1   bss_start on a 5 GHz channel fails while any CCK rate (0x02/0x04/0x0b/0x16) is configured
  UAP_FAIL_5G=1        bss_start on a 5 GHz channel always fails ("ERR:Could not start BSS! Invalid BSS parameters.")
  UAP_JOIN=cc|off|never  D-092 5 GHz lab: a phone associates once the BSS runs on 5 GHz with 802.11d on and our country
                       table (cc), or with 802.11d off (off); never = no 5 GHz configuration is ever joined
  UAP_WEDGE_ON="<command line>"  D-093, the trial-42 wedge (default "sys_cfg_scan_channels", as on the car): that call
                       returns -14, then every command except the sys_info / sys_cfg_80211d / sys_cfg_channel_ext reads
                       (they still answered on the car) returns -6 until UAP_RESET_S s (default 6) later the stock chip
                       reset rebuilds uap0 with the stock 2.4 GHz settings (no custom IE, no station). A trailing "*"
                       matches a prefix. UAP_WEDGE_ONCE=1: only the first matching call wedges
  UAP_STOP_CLEARS=1    bss_stop disconnects every station (as the real AP does)
"""
import json, os, sys, time

ST = os.environ["UAP_STATE"]
DEFAULT = {"ch": 11, "rates": ["0x82", "0x84", "0x8b", "0x96", "0xc", "0x12", "0x18", "0x24", "0x30", "0x48", "0x60", "0x6c"],
           "bss": "started", "ies": [], "sta": [],
           # live hotspot profile; UAP_SSID/UAP_PASS model the stock app's second profile (trial 16)
           "ssid": os.environ.get("UAP_SSID", "VW_WLAN_00b301"),
           "pass": os.environ.get("UAP_PASS", "DRYRUN-NOT-A-SECRET-77"),
           "proto": "WPA2",
           "d11": 1, "cc": "", "txp": 9, "chmode": 4}   # D-092: 802.11d on (stock), stock 9 dBm, 40 MHz below on ch 11


def load():
    try:
        with open(ST) as f:
            return json.load(f)
    except FileNotFoundError:
        return dict(DEFAULT)


def save(s):
    with open(ST, "w") as f:
        json.dump(s, f)


def log(cmd):
    with open(ST + ".calls", "a") as f:
        f.write(" ".join(cmd) + "\n")


args = sys.argv[1:]
if args[:1] == ["-i"]:
    args = args[2:]
# UAP_DOWN_UNTIL=<path>: every command fails (exit 1, no output the scripts can parse)
# while that path does not exist -- models the SDIO driver/uap0 being gone while the
# stock reset_bt.sh rebuilds it (trial-5 O1).
down = os.environ.get("UAP_DOWN_UNTIL")
if down and not os.path.exists(down):
    sys.stderr.write("ERR: ioctl failed: No such device\n")
    sys.exit(1)
log(args)
s = load()
cmd, rest = args[0], args[1:]
out = print
before = json.dumps(s, sort_keys=True)

now = time.time()
if s.get("down_until"):
    if now >= s["down_until"]:   # the stock reset_bt.sh rebuilt uap0: stock settings, no custom IE, no station
        wedges = s.get("wedges", 0)
        s = json.loads(json.dumps(DEFAULT)); s["wedges"] = wedges; save(s)
        before = json.dumps(s, sort_keys=True)
    elif args not in (["sys_info"], ["sys_cfg_80211d"], ["sys_cfg_channel_ext"]):
        out("uap_ioctl(): MsgSendv_r() failed return -6, errno 0"); out("dev_name:uap0"); out("ERR:Command sending failed!")
        if cmd in ("bss_stop", "bss_start", "sys_cfg_bss_status"):
            out("ERR:Cannot get current bss status!")
        sys.exit(1)
wedge_on, line = os.environ.get("UAP_WEDGE_ON", "sys_cfg_scan_channels"), " ".join(args)
if wedge_on and (line == wedge_on or (wedge_on.endswith("*") and line.startswith(wedge_on[:-1]))) \
        and not (os.environ.get("UAP_WEDGE_ONCE") == "1" and s.get("wedges", 0) >= 1):
    s["wedges"] = s.get("wedges", 0) + 1
    s["down_until"] = now + float(os.environ.get("UAP_RESET_S", "6"))
    save(s)
    out("uap_ioctl(): MsgSendv_r() failed return -14, errno 0"); out("dev_name:uap0"); out("ERR:Command sending failed!")
    sys.exit(1)

if cmd == "sys_cfg_bss_status":
    out("BSS status = " + s["bss"])
elif cmd == "bss_stop":
    if s["bss"] == "stopped":
        out("ERR: Could not stop BSS! BSS already stopped!"); sys.exit(1)
    s["bss"] = "stopped"; out("BSS stopped!")
    if os.environ.get("UAP_STOP_CLEARS") == "1":
        s["sta"] = []
elif cmd == "bss_start":
    if s["bss"] == "started":
        out("ERR: Could not start BSS! BSS already started!"); sys.exit(1)
    cck = any(int(r, 16) & 0x7f in (2, 4, 11, 22) for r in s["rates"])
    if s["ch"] >= 36 and (os.environ.get("UAP_FAIL_5G") == "1" or (os.environ.get("UAP_STRICT_RATES") == "1" and cck)):
        out("ERR:Could not start BSS! Invalid BSS parameters."); sys.exit(1)
    s["bss"] = "started"; out("BSS started!")
elif cmd == "sys_cfg_channel_ext":
    out("dev_name:uap0")
    if rest:
        s["ch"] = int(rest[0]); out("Channel setting successful")
        if len(rest) > 2:
            s["chmode"] = int(rest[2])
    else:
        five = s["ch"] >= 36
        out("Mode    = Manual"); out("Channel = %d" % s["ch"]); out("Band    = " + ("5GHz" if five else "2.4GHz"))
        out("secondary channel is %s primary channel" % ("above" if five else "below"))
elif cmd == "sys_cfg_rates":
    if rest:
        if s["bss"] == "started":
            out("operational rates only allow to set before bss start."); out("ERR:Could not set operational rates!"); sys.exit(1)
        s["rates"] = rest; out("Rates setting successful")
    else:
        b = [r for r in s["rates"] if int(r, 16) & 0x80]
        n = [hex(int(r, 16)) for r in s["rates"] if not int(r, 16) & 0x80]
        out("Basic Rates = " + " ".join(b)); out("Non-Basic Rates = " + " ".join(n))
elif cmd == "sys_cfg_custom_ie":
    if not rest:
        for i, (m, b) in enumerate(s["ies"]):
            out("Index [%d]" % i); out("Management Subtype Mask = 0x%02x" % int(m, 16)); out("IE Buffer"); out(b)
        out("Querying custom IE successful")
    elif len(rest) == 3 and rest[0] == "-1":
        m, b = rest[1], rest[2].lower()
        if not b.startswith("0x") or len(b) % 2 or len(b) > 2 + 512:
            out("ERR:Incorrect IE length %d" % (len(b) // 2)); sys.exit(1)
        if int(m, 16) == 0:
            if [m2 for m2, b2 in s["ies"] if b2 == b]:
                s["ies"] = [x for x in s["ies"] if x[1] != b]; out("custom IE setting successful")
            else:
                out("ERR:Could not get custom IE list!"); sys.exit(1)
        else:
            if [x for x in s["ies"] if x[1] == b]:
                out("same customer ie already configured!"); sys.exit(1)
            s["ies"].append([m, b]); out("custom IE setting successful")
    else:
        out("Usage : sys_cfg_custom_ie [INDEX] [MASK] [IEBuffer]"); sys.exit(1)
elif cmd == "sys_cfg_ssid" and not rest:
    out("dev_name:uap0"); out("SSID = " + s.get("ssid", DEFAULT["ssid"]))
elif cmd == "sys_cfg_wpa_passphrase" and not rest:
    out("dev_name:uap0"); out("WPA passphrase = " + s.get("pass", DEFAULT["pass"]))
elif cmd == "sys_cfg_protocol" and not rest:
    out("dev_name:uap0"); out("PROTOCOL = " + s.get("proto", DEFAULT["proto"]) + " ")   # real v4.10 shape (trial 18)
    out("KeyMgmt = PSK")
elif cmd == "sys_cfg_80211d":
    out("dev_name:uap0")
    if not rest:
        out("State = " + ("enabled" if s.get("d11", 1) else "disabled"))
        if s.get("cc"):
            out("Country string = " + s["cc"])
    else:
        if s["bss"] == "started":
            out("11d info is allowed to set only before bss start."); sys.exit(1)
        kv = dict(zip(rest[0::2], rest[1::2]))
        if "country" in kv:   # the real binary reads config/80211d_domain.conf relative to the current directory
            try:
                toks = open("config/80211d_domain.conf").read().split()
            except OSError:
                out("File opening Error"); sys.exit(1)
            if "COUNTRY:" not in toks or kv["country"] not in toks:
                out("No match found for Country = %s in the 80211d_domain.conf " % kv["country"]); sys.exit(1)
            s["cc"] = kv["country"]
        if "state" in kv:
            s["d11"] = int(kv["state"])
            if not s["d11"]:
                s["cc"] = ""
        out("802.11D setting successful")
elif cmd == "sys_cfg_tx_power":
    out("dev_name:uap0")
    if rest:
        s["txp"] = int(rest[0]); out("Tx power setting successful")
    else:
        out("Tx power = %d dBm" % s.get("txp", 9))
elif cmd in ("sys_info", "sys_cfg_scan_channels", "sys_cfg_11n", "sys_cfg_antenna_ctl", "sys_cfg_2040_coex") and not rest:
    out("dev_name:uap0"); out("%s: stub readback" % cmd)
elif cmd == "sys_config" and not rest:   # the real profile dump carries the passphrase: install.sh must filter it
    out("SSID = " + s.get("ssid", DEFAULT["ssid"])); out("Channel = %d" % s["ch"])
    out("WPA passphrase = " + s.get("pass", DEFAULT["pass"])); out("Protocol = " + s.get("proto", "WPA2"))
elif cmd == "sta_list":
    join = os.environ.get("UAP_JOIN", "")
    live = s["bss"] == "started" and s["ch"] >= 36 and (
        (join == "cc" and s.get("d11", 1) == 1 and s.get("cc") == "AU") or (join == "off" and s.get("d11", 1) == 0))
    stas = list(s["sta"]) + (["02:00:5e:01:ba:ee"] if live else [])
    out("Number of STA = %d" % len(stas))
    for m in stas:
        out("STA %s information:" % m)
else:
    out("ERR: %s is not supported" % cmd); sys.exit(1)
if json.dumps(s, sort_keys=True) != before:   # read-only commands never write (the dry-run timeline edits the state too)
    save(s)
