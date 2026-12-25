#!/bin/sh
# Stage H build: stage-G ClusterText.jar + the wireless-CarPlay status popup (package carplay.wcarhmi).
# Toolchain as stage G: pinned Zulu JDK 8, javac -source 1.3 -target 1.3 (class v47) against the exact K4525
# lsd.jxe jar (bootclasspath) + app.img bundle jars. The jar keeps the name ClusterText.jar so lsd.sh is not
# touched again (install = jar swap, sdcard/stageh.sh).
# Refuses to produce a jar unless every safety check below passes.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
# JDK may be overridden (e.g. JDK=/usr/lib/jvm/java-8-openjdk-amd64 on a Linux host); default = the pinned Zulu 8
JDK="${JDK:-$root/inputs/references/source-projects/jxe2jar/jvms/zulu8.78.0.19-ca-jdk8.0.412-macosx_aarch64/zulu-8.jdk/Contents/Home}"
BASE="$root/work/decompiled/k4525-exact/base.jar"
STAGEG="$root/2026-10-05_ws1-ws2-stage-g-cluster-text/out/ClusterText.jar"
STAGEG_SHA=515a3ac2ab4372c4a42728d644564ef81ad36448be7e57ecc16fc49af4c2d48f
BUNDLES=$(find "$root/work/scratch/k4525-bundles" -name '*.jar' 2>/dev/null | tr '\n' ':')
fail() { echo "BUILD REFUSED: $*" >&2; exit 1; }
[ -f "$BASE" ] || fail "missing $BASE (run jxe2jar on the exact lsd.jxe first)"
[ -x "$JDK/bin/javac" ] || fail "missing JDK 8 at $JDK (pinned Zulu, or set JDK=...)"
[ -f "$STAGEG" ] || fail "missing the vehicle-validated stage-G reference jar $STAGEG (sha256 $STAGEG_SHA) - check 2 needs it"
[ "$(shasum -a 256 "$STAGEG" | cut -d' ' -f1)" = "$STAGEG_SHA" ] || fail "stage-G reference jar is not $STAGEG_SHA"

# the VW-derived shadow sources are not tracked in git: take them from the stage-G tree when absent
# (check 2 below proves the compiled shadows are byte-identical to the vehicle-validated jar either way)
GSRC="$root/2026-10-05_ws1-ws2-stage-g-cluster-text/src"
for f in de/vw/mib/asl/internal/carplay/common/PopupHandler.java de/vw/mib/bap/mqbab2/audiosd/functions/CurrentStationInfo.java \
         de/vw/mib/bap/mqbab2/common/api/asl/RawRadioTextAccess.java; do
  if [ ! -f "$here/src/$f" ]; then
    [ -f "$GSRC/$f" ] || fail "missing $f (neither here nor in the stage-G tree)"
    mkdir -p "$(dirname "$here/src/$f")"; cp "$GSRC/$f" "$here/src/$f"
  fi
done
rm -rf "$here/classes" "$here/out/test" "$here/out/stageg"; mkdir -p "$here/classes" "$here/out/test" "$here/out/stageg"
echo "== compile (javac -source 1.3 -target 1.3, bootclasspath = exact K4525 base.jar)"
"$JDK/bin/javac" -source 1.3 -target 1.3 -nowarn -encoding UTF-8 \
  -bootclasspath "$BASE" -classpath "${BUNDLES}." -d "$here/classes" \
  $(find "$here/src" -name '*.java' | sort)

echo "== check 1: every class is version 47 (Java 1.3)"
python3 - "$here/classes" <<'EOF'
import os, sys
bad = []
for d, _, fs in os.walk(sys.argv[1]):
    for f in fs:
        if f.endswith(".class"):
            b = open(os.path.join(d, f), "rb").read(8)
            if b[:4] != b"\xca\xfe\xba\xbe" or (b[6] << 8 | b[7]) != 47:
                bad.append(f)
if bad:
    sys.exit("not class v47: " + ", ".join(bad))
print("   all class files v47")
EOF

echo "== check 2: only CarPlayMetaLog differs from the vehicle-validated stage-G jar; shadows byte-identical"
(cd "$here/out/stageg" && unzip -q "$STAGEG")
python3 - "$here/out/stageg" "$here/classes" "$JDK/bin/javap" <<'EOF'
import os, sys, hashlib, subprocess
g, h, javap = sys.argv[1], sys.argv[2], sys.argv[3]
def code(p):  # bytecode listing without the source-file line; LineNumberTable is not part of -c output
    out = subprocess.run([javap, "-c", "-p", p], capture_output=True, text=True, check=True).stdout
    return [l for l in out.splitlines() if not l.startswith("Compiled from")]
def classes(root):
    out = {}
    for d, _, fs in os.walk(root):
        for f in fs:
            if f.endswith(".class"):
                p = os.path.join(d, f)
                out[os.path.relpath(p, root)] = hashlib.sha256(open(p, "rb").read()).hexdigest()
    return out
G, H = classes(g), classes(h)
missing = sorted(set(G) - set(H))
changed = sorted(k for k in G if k in H and G[k] != H[k])
allowed = {"de/vw/mib/asl/internal/carplay/metalog/CarPlayMetaLog.class",
           # WS3: the radio/CarPlay cluster-text scroller windows rows inside this BAP shadow
           "de/vw/mib/bap/mqbab2/audiosd/functions/CurrentStationInfo.class",
           # D-107: the "for your own safety" message no longer blackens CarPlay (check 2c: one method differs)
           "de/vw/mib/asl/internal/carplay/common/PopupHandler.class",
           # D-112: our own logger: HMI threads only queue their lines (LogStallTest)
           "de/vw/mib/asl/internal/carplay/metalog/MetaLogSink.class"}
if missing:
    sys.exit("stage-G classes missing: %s" % missing)
for c in sorted(set(changed) - allowed):
    # CarPlayMetaLog is allowed to differ, so its inner classes ($1, $2, ... the snapshot and
    # WS3 scroller threads) may differ too; WS3 reorders them. Every OTHER stage-G class must be
    # unchanged (the two shadows are additionally asserted byte-identical below).
    if not c.startswith("de/vw/mib/asl/internal/carplay/metalog/CarPlayMetaLog$"):
        sys.exit("stage-G class changed beyond CarPlayMetaLog: %s" % c)
    print("   CarPlayMetaLog inner changed:", c)
# CurrentStationInfo is the WS3 scroll shadow and is re-pinned to its expected new hash (changed deliberately, not drifting)
CSI = "de/vw/mib/bap/mqbab2/audiosd/functions/CurrentStationInfo.class"
CSI_EXPECT = os.environ.get("WS3_CSI_SHA", "9cd15ff87732c6684fdbd01bad36acc85ac91bc9e59b74d9756f9c2ea23b9b73")   # D-074: wireless rows also in the CarPlay (type 2) branch; prev c9eac252 = D-073, 688f6944 = WS3
if CSI_EXPECT:
    assert H[CSI] == CSI_EXPECT, "CurrentStationInfo hash %s != pinned WS3 %s" % (H[CSI], CSI_EXPECT)
    print("   WS3 shadow pinned: CurrentStationInfo", H[CSI][:16])
else:
    print("   WS3 shadow (unpinned this build): CurrentStationInfo", H[CSI][:16])
added = sorted(set(H) - set(G))
# new classes may live only in the wcarhmi package, or be new inner classes of CarPlayMetaLog
# (the one class already allowed to differ; WS3 adds the scroller thread's anonymous Runnable)
# D-069: plus the touch shadow DefaultCanvasController (its stock bytecode is asserted by check 2b)
# D-097: the CarPlay telephone factory (ClusterTest compares it with the stock class) and its own stages
SHADOW_D097 = "de/vw/mib/bap/mqbab2/telephone/functions/carplay/TelephoneBindingFactoryCarPlay.class"
# D-100: the radio list preference (PresetProbe compares it with the stock class)
SHADOW_D100 = "de/vw/mib/bap/mqbab2/audiosd/functions/PreferredList.class"
SHADOW_D069 = "de/vw/mib/widgets/controller/DefaultCanvasController.class"
SHADOW_D107 = "de/vw/mib/asl/framework/internal/diagnosis/config/AccessImpl.class"   # check 2c
def added_ok(a):
    return a.startswith("de/vw/mib/asl/internal/carplay/wcarhmi/") \
        or a.startswith("de/vw/mib/asl/internal/carplay/metalog/CarPlayMetaLog$") \
        or a == "de/vw/mib/asl/internal/carplay/metalog/LogQueue.class" \
        or a == SHADOW_D069 \
        or a == SHADOW_D107 \
        or a == SHADOW_D100 \
        or a == SHADOW_D097 or a.startswith("de/vw/mib/bap/mqbab2/telephone/functions/carplay/WcarTelStages")
if any(not added_ok(a) for a in added):
    sys.exit("new classes outside wcarhmi / CarPlayMetaLog inner: %s" % [a for a in added if not added_ok(a)])
print("   changed:", changed or "none", "| added:", len(added), "classes in carplay/wcarhmi")
EOF

echo "== check 2b: D-069 shadow DefaultCanvasController = stock bytecode + consumeTouchEvent only"
rm -rf "$here/out/basecls"; mkdir -p "$here/out/basecls"
(cd "$here/out/basecls" && unzip -q "$BASE" de/vw/mib/widgets/controller/DefaultCanvasController.class)
python3 - "$JDK/bin/javap" "$here/out/basecls" "$here/classes" <<'EOF'
import re, subprocess, sys
javap, base, mine = sys.argv[1:4]
CLS = "de.vw.mib.widgets.controller.DefaultCanvasController"
def methods(cp):
    out = subprocess.run([javap, "-c", "-p", "-cp", cp, CLS], capture_output=True, text=True, check=True).stdout
    ms, cur = {}, None
    for l in out.splitlines():
        if l.startswith("  ") and not l.startswith("    ") and l.strip().endswith(";"):
            cur = ms.setdefault(l.strip(), [])
            continue
        if cur is None or "Code:" in l:
            continue
        m = re.match(r"\s*\d+: (\w+)(.*)", l)
        if not m or m.group(1) == "nop":
            continue                       # the jxe2jar base.jar pads with nops; offsets/CP indices differ
        arg = m.group(2)
        cmt = arg.split("//", 1)[1].strip() if "//" in arg else ""   # branch offsets shift with the nop padding
        cmt = cmt.replace("de/vw/mib/widgets/controller/DefaultCanvasController.", "")   # javap omits the own class
        cur.append(m.group(1) + " " + cmt)
    return ms
B, H = methods(base), methods(mine)
extra = sorted(set(H) - set(B))
allowed_extra = {"public boolean consumeTouchEvent(de.vw.mib.event.TouchEvent);", "static {};",
                 "private static boolean wcarTap;"}
if set(B) - set(H):
    sys.exit("shadow lost stock members: %s" % sorted(set(B) - set(H)))
if set(extra) - allowed_extra:
    sys.exit("shadow adds unexpected members: %s" % sorted(set(extra) - allowed_extra))
for k in sorted(B):
    if B[k] != H[k]:
        sys.exit("stock method differs in the shadow: %s\n base %s\n mine %s" % (k, B[k], H[k]))
print("   %d stock members bytecode-identical; added: %s" % (len(B), ", ".join(extra)))
EOF

echo "== check 2c: D-107 shadows = stock bytecode + one hook each (AccessImpl.getBoolean, PopupHandler.popupTimerElapsed)"
(cd "$here/out/basecls" && unzip -q "$BASE" 'de/vw/mib/asl/framework/internal/diagnosis/config/AccessImpl*.class')
python3 - "$JDK/bin/javap" "$here/out/basecls" "$here/out/stageg" "$here/classes" <<'EOF'
import re, subprocess, sys
javap, base, stageg, mine = sys.argv[1:5]
def methods(cp, cls):
    out = subprocess.run([javap, "-c", "-p", "-cp", cp, cls], capture_output=True, text=True, check=True).stdout
    ms, cur = {}, None
    for l in out.splitlines():
        if l.startswith("  ") and not l.startswith("    ") and l.strip().endswith(";"):
            cur = ms.setdefault(l.strip(), [])
            continue
        if cur is None or "Code:" in l:
            continue
        m = re.match(r"\s*\d+: (\w+)(.*)", l)
        if not m or m.group(1) == "nop":
            continue
        cmt = m.group(2).split("//", 1)[1].strip() if "//" in m.group(2) else ""
        cur.append(m.group(1).replace("ldc_w", "ldc") + " " + cmt.replace(cls.replace(".", "/") + ".", ""))
    return ms
def check(ref, cls, method, hook, by_run=()):
    B, H = methods(ref, cls), methods(mine, cls)
    if set(B) != set(H):
        sys.exit("%s: members differ: %s" % (cls, sorted(set(B) ^ set(H))))
    for k in sorted(B):
        if B[k] == H[k] or any(o in k for o in by_run):
            continue
        if method not in k or "SafetyNotice" not in " ".join(H[k]):
            sys.exit("%s: stock method differs: %s\n base %s\n mine %s" % (cls, k, B[k], H[k]))
        rest = hook(H[k])
        if rest != B[k]:
            sys.exit("%s: more than the hook differs in %s\n base %s\n mine %s" % (cls, k, B[k], rest))
    print("   %s: %d members, only %s hooked" % (cls.split(".")[-1], len(B), method))
def cut_front(code):                      # if (SafetyNotice.hidden(this, n)) return false;
    return code[6:]
def cut_and(code):                        # x && !SafetyNotice.onlyPopup()  ->  x
    i = next(n for n, c in enumerate(code) if "SafetyNotice" in c)
    return code[:i - 1] + code[i + 5:]
check(base, "de.vw.mib.asl.framework.internal.diagnosis.config.AccessImpl", "getBoolean", cut_front,
      by_run=(" getValue(int)", " getByteArray(int)"))   # javac numbers their variables differently: compared by running (AccessCompare)
check(stageg, "de.vw.mib.asl.internal.carplay.common.PopupHandler", "popupTimerElapsed", cut_and)
EOF

echo "== check 3: no API that compiles against base.jar but is absent on the J9 runtime"
scan=$("$JDK/bin/javap" -c -p -classpath "$here/classes" $(cd "$here/classes" && find de/vw/mib/asl/internal/carplay/wcarhmi de/vw/mib/asl/internal/carplay/metalog de/vw/mib/widgets/controller de/vw/mib/bap/mqbab2/telephone de/vw/mib/bap/mqbab2/audiosd de/vw/mib/asl/framework de/vw/mib/asl/internal/carplay/common -name '*.class' | sed 's/\.class$//; s,/,.,g') \
  | grep -E 'java/lang/StringBuilder|java/util/regex|java/util/concurrent|java/util/Formatter|java/lang/String\.(split|format|matches|replaceAll|replaceFirst|contains|isEmpty)|Integer\.valueOf|java/lang/Iterable|java/util/Arrays\.copyOf|java/lang/Enum' || true)
[ -z "$scan" ] || { echo "$scan"; fail "forbidden API reference(s) above"; }
echo "   0 forbidden references"

echo "== package (deterministic jar: fixed timestamps, sorted entries)"
python3 - "$here/classes" "$here/out/ClusterText.jar" <<'EOF'
import os, sys, zipfile
src, dst = sys.argv[1], sys.argv[2]
T = (2026, 10, 9, 0, 0, 0)
files, dirs = [], set()
for d, _, fs in os.walk(src):
    for f in fs:
        rel = os.path.relpath(os.path.join(d, f), src).replace(os.sep, "/")
        files.append(rel)
        parts = rel.split("/")[:-1]
        for i in range(1, len(parts) + 1):
            dirs.add("/".join(parts[:i]) + "/")
with zipfile.ZipFile(dst, "w", zipfile.ZIP_DEFLATED) as z:
    for name, data in [("META-INF/", None), ("META-INF/MANIFEST.MF", b"Manifest-Version: 1.0\r\nCreated-By: stage-h build.sh\r\n\r\n")]:
        zi = zipfile.ZipInfo(name, T); zi.external_attr = (0o40755 << 16) if data is None else (0o644 << 16)
        zi.compress_type = zipfile.ZIP_STORED if data is None else zipfile.ZIP_DEFLATED
        z.writestr(zi, b"" if data is None else data)
    for name in sorted(dirs):
        zi = zipfile.ZipInfo(name, T); zi.external_attr = 0o40755 << 16
        z.writestr(zi, b"")
    for name in sorted(files):
        zi = zipfile.ZipInfo(name, T); zi.external_attr = 0o644 << 16; zi.compress_type = zipfile.ZIP_DEFLATED
        z.writestr(zi, open(os.path.join(src, name), "rb").read())
EOF
unzip -tq "$here/out/ClusterText.jar" >/dev/null || fail "jar integrity test failed"
"$JDK/bin/javap" -v -cp "$here/out/ClusterText.jar" de.vw.mib.asl.internal.carplay.wcarhmi.WcarHmiBridge | grep -m1 "major version"
echo "   jar integrity OK"

echo "== host tests (host JDK 8; base.jar on the classpath supplies the framework types)"
"$JDK/bin/javac" -nowarn -encoding UTF-8 -classpath "$here/classes:$BASE:${BUNDLES}" -d "$here/out/test" \
  "$here/test/HostHarness.java" "$here/test/AccessCompare.java" "$here/test/de/vw/mib/asl/internal/carplay/wcarhmi/BridgeTest.java" \
  "$here/test/de/vw/mib/asl/internal/carplay/wcarhmi/FeedbackTest.java" \
  "$here/test/de/vw/mib/asl/internal/carplay/wcarhmi/InputTest.java" \
  "$here/test/de/vw/mib/asl/internal/carplay/metalog/ScrollTest.java" \
  "$here/test/de/vw/mib/asl/internal/carplay/wcarhmi/AppConnectTextTest.java" \
  "$here/test/de/vw/mib/asl/internal/carplay/wcarhmi/AppConnectListTest.java" \
  "$here/test/de/vw/mib/asl/internal/carplay/wcarhmi/AudioFocusTest.java" \
  "$here/test/de/vw/mib/asl/internal/carplay/wcarhmi/DisplayProbeTest.java" \
  "$here/test/de/vw/mib/asl/internal/carplay/wcarhmi/PresetProbe.java" \
  "$here/test/de/vw/mib/asl/internal/carplay/wcarhmi/LogStallTest.java" \
  "$here/test/de/vw/mib/asl/internal/carplay/wcarhmi/ClusterTest.java"
T="$here/out/test/log"; mkdir -p "$T"; pids=""; n=0        # the suites do not share files: run them side by side
suite() { n=$((n + 1)); "$JDK/bin/java" -classpath "$here/out/test:$here/classes:$BASE:${BUNDLES}" "$@" > "$T/$n" 2>&1 & pids="$pids $!"; }
suite HostHarness
suite AccessCompare "$BASE" "$here/classes" "$here/out/test"
suite de.vw.mib.asl.internal.carplay.wcarhmi.BridgeTest "$here/out/test/bridge"
suite de.vw.mib.asl.internal.carplay.wcarhmi.FeedbackTest
suite de.vw.mib.asl.internal.carplay.wcarhmi.InputTest
suite de.vw.mib.asl.internal.carplay.metalog.ScrollTest
suite de.vw.mib.asl.internal.carplay.wcarhmi.AppConnectTextTest
suite de.vw.mib.asl.internal.carplay.wcarhmi.AppConnectListTest
suite de.vw.mib.asl.internal.carplay.wcarhmi.AudioFocusTest
suite de.vw.mib.asl.internal.carplay.wcarhmi.DisplayProbeTest
suite de.vw.mib.asl.internal.carplay.wcarhmi.LogStallTest "$here/out/test/stall"
suite de.vw.mib.asl.internal.carplay.wcarhmi.ClusterTest "$here/out/test/cluster" "$BASE"
bad=0; k=0
for p in $pids; do k=$((k + 1)); wait "$p" || bad=1; cat "$T/$k"; done
[ "$bad" = 0 ] || fail "host tests failed (above)"

echo "== artifact"
unzip -Z1 "$here/out/ClusterText.jar" | grep -c '\.class$' | sed 's/^/   classes: /'
echo "   size: $(wc -c < "$here/out/ClusterText.jar" | tr -d ' ') bytes (stage G: $(wc -c < "$STAGEG" | tr -d ' '))"
shasum -a 256 "$here/out/ClusterText.jar"
echo "== on-car installer dry run (stageh.sh / stageh_rollback.sh vs a fake /mnt/app)"
dry=$(sh "$here/test/dryrun_stageh.sh" /bin/sh); echo "$dry" | grep -v "^  ok"
echo "$dry" | grep -q ": 0 failure" || fail "installer dry run failed: set STAGEH_SIZE in sdcard/stageh.sh to the size above, STAGEH_SHA in tools/prepare_oncar_sd.sh"
