package de.vw.mib.asl.internal.carplay.wcarhmi;

import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.ArrayList;
import java.util.List;

/**
 * D-072 host test of the read-only display probe: verdict order, change-only logging, enter/leave edges, the line cap,
 * inertness, read() never throwing off the car, and every reflective member name checked against the exact base.jar
 * (classes loaded WITHOUT initialisation).
 */
public class DisplayProbeTest {
    static int checks, fails;

    static void check(boolean ok, String what) {
        checks++;
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) fails++;
    }

    static DisplayProbe.Snap snap(int ctx, int[] set, int shown, int dimmed) {
        DisplayProbe.Snap s = new DisplayProbe.Snap();
        s.ctx = ctx;
        s.ctxName = ctx == 71 ? "DC_HMI_EXTERNAL_SMARTPHONE" : "DC_HMI";
        s.set = set;
        s.shown59 = shown;
        s.dimmed = dimmed;
        s.seq = 0;
        s.ext59 = "1264x640";
        s.cpCanvas = 1;
        s.screen = 0;
        s.cpConn = 2;
        return s;
    }

    static final class Script implements DisplayProbe.Source {
        final List<DisplayProbe.Snap> q = new ArrayList<DisplayProbe.Snap>();
        DisplayProbe.Snap cur;
        int calls;
        public DisplayProbe.Snap sample() {
            calls++;
            if (!q.isEmpty()) cur = q.remove(0);
            return cur;
        }
    }

    static final class Rec implements AslHmiSink.Log {
        final List<String> lines = new ArrayList<String>();
        public void log(String s) { lines.add(s); }
        int count(String prefix) {
            int n = 0;
            for (String l : lines) if (l.startsWith(prefix)) n++;
            return n;
        }
        String last() { return lines.isEmpty() ? "" : lines.get(lines.size() - 1); }
    }

    static Field declared(String cls, String name) throws Exception {
        Class<?> c = Class.forName(cls, false, DisplayProbeTest.class.getClassLoader());
        return c.getDeclaredField(name);
    }

    static boolean hasMethod(String cls, String name, Class<?>... types) {
        try {
            Class<?> c = Class.forName(cls, false, DisplayProbeTest.class.getClassLoader());
            Method m = c.getMethod(name, types);
            return m != null;
        } catch (Throwable t) {
            return false;
        }
    }

    public static void main(String[] a) throws Exception {
        int[] ok = new int[]{16, 59};
        // ---- verdict order
        check(DisplayProbe.verdict(snap(71, ok, 1, 0), false).startsWith("canvas not entered"), "not entered -> no verdict on visibility");
        DisplayProbe.Snap u = new DisplayProbe.Snap();
        u.err = "target: x";
        check(DisplayProbe.verdict(u, true).startsWith("display state unreadable (target: x)"), "unreadable state named with the error");
        check(DisplayProbe.verdict(snap(71, ok, 1, 1), true).startsWith("Carplay_Blackscreen on"), "dimmed wins (black widget over the canvas)");
        check(DisplayProbe.verdict(snap(0, new int[]{16}, 0, 0), true).startsWith("displayable 59 not enabled"), "59 missing -> canvas not on screen");
        DisplayProbe.Snap fl = snap(0, ok, 0, 0);
        fl.pending = 71;
        check(DisplayProbe.verdict(fl, true).startsWith("context switch in flight"), "pending switch -> in flight");
        DisplayProbe.Snap sq = snap(0, ok, 0, 0);
        sq.seq = 1;
        check(DisplayProbe.verdict(sq, true).startsWith("context switch in flight"), "sequence active -> in flight");
        String ex = DisplayProbe.verdict(snap(0, new int[]{16, 19, 59}, 0, 0), true);
        check(ex.startsWith("59 enabled but active context 0") && ex.indexOf("[16,19,59]") > 0, "extra displayable -> default context, set named");
        check(DisplayProbe.verdict(snap(71, ok, 0, 0), true).startsWith("context 71 requested but"), "71 without the shown confirmation");
        check(DisplayProbe.verdict(snap(71, ok, 1, 0), true).startsWith("context 71 ACTIVE and confirmed"), "71 confirmed -> HMI side complete");
        check(DisplayProbe.verdict(snap(71, ok, -1, 0), true).startsWith("context 71 ACTIVE"), "service unreadable does not block the 71 verdict");

        // ---- format / helpers
        check(DisplayProbe.setText(null).equals("?") && DisplayProbe.setText(new int[0]).equals("[]"), "setText unknown/empty");
        int[] srt = new int[]{59, 16, 19};
        DisplayProbe.sort(srt);
        check(DisplayProbe.setText(srt).equals("[16,19,59]"), "sorted set text");
        String f = DisplayProbe.format(snap(71, ok, 1, 0));
        check(f.equals("ctx=71(DC_HMI_EXTERNAL_SMARTPHONE) pending=-1 queued=-1 seq=0 set=[16,59] shown59=1 ext59=1264x640 cpCanvas=1 dimmed=0 screen=0 cpConn=2"),
                "format line: " + f);

        // ---- tick: inert, change-only, edges
        Script sc = new Script();
        Rec r = new Rec();
        DisplayProbe p = new DisplayProbe(sc, r);
        p.tick(false, false);
        check(sc.calls == 0 && r.lines.isEmpty(), "inactive and never entered: no sample, no log (inert without a streaming wcard_v2)");
        sc.q.add(snap(0, new int[]{16}, 0, 0));
        p.tick(true, false);
        check(r.count("display: ctx=0") == 1 && r.count("display verdict: canvas not entered") == 1, "before-enter sample + verdict logged");
        p.tick(true, false);
        check(r.lines.size() == 2, "unchanged sample: nothing logged");
        sc.q.add(snap(71, ok, 1, 0));
        p.tick(true, true);
        check(r.count("display (canvas entered): ctx=71") == 1, "enter edge logged with the after sample");
        check(r.last().startsWith("display verdict: context 71 ACTIVE"), "verdict after entry");
        int n = r.lines.size();
        p.tick(true, true);
        p.tick(true, true);
        check(r.lines.size() == n, "steady 71: quiet");
        sc.q.add(snap(71, ok, 1, 1));
        p.tick(true, true);
        check(r.last().startsWith("display verdict: Carplay_Blackscreen"), "dim change re-logged");
        sc.q.add(snap(0, new int[]{16}, 0, 0));
        p.tick(false, false);
        check(r.count("display (canvas left): ctx=0") == 1, "leave edge logged once");
        int n2 = r.lines.size();
        int calls = sc.calls;
        p.tick(false, false);
        check(r.lines.size() == n2 && sc.calls == calls, "after leaving and inactive: inert again");

        // ---- line cap
        Script sc2 = new Script();
        Rec r2 = new Rec();
        DisplayProbe p2 = new DisplayProbe(sc2, r2);
        for (int i = 0; i < 500; i++) {
            sc2.q.add(snap(i % 2 == 0 ? 71 : 0, ok, i % 2, 0));
            p2.tick(true, true);
        }
        check(r2.lines.size() == DisplayProbe.MAX_LINES, "line cap " + DisplayProbe.MAX_LINES + " (got " + r2.lines.size() + ")");
        check(r2.last().indexOf("line cap reached") > 0, "cap announced");

        // ---- read() off the car: never throws, reports why
        DisplayProbe.Snap h = DisplayProbe.read();
        check(h != null && h.ctx == -1 && h.err != null, "read() on the host: no exception, err=" + (h == null ? null : h.err));

        // ---- reflective names exist in the exact base.jar (no class initialisation)
        String T = "de.vw.mib.asl.framework.internal.displaymanagement.ASLDisplayManagementTarget";
        String[] ints = {"currentContextId", "pendingContextId", "queuedContextId"};
        for (String s : ints) {
            check(declared(T, s).getType() == int.class, "base.jar: " + s + " is an int field");
        }
        check(declared(T, "isSwitchContextSequenceActive").getType() == boolean.class, "base.jar: isSwitchContextSequenceActive boolean");
        check(declared(T, "displayableSet").getType().getName().equals("de.vw.mib.collections.ints.IntSet"), "base.jar: displayableSet IntSet");
        check(hasMethod("de.vw.mib.collections.ints.IntSet", "toArray"), "base.jar: IntSet.toArray()");
        check(declared(T, "displayContextNames").getType().getName().equals("de.vw.mib.collections.ints.IntObjectMap"), "base.jar: displayContextNames IntObjectMap");
        Field ext = declared(T, "displayableExtents");
        check(Modifier.isStatic(ext.getModifiers()) && ext.getType().getName().equals("de.vw.mib.collections.ints.IntObjectMap"), "base.jar: static displayableExtents");
        check(hasMethod("de.vw.mib.collections.ints.IntObjectMap", "get", int.class)
                && hasMethod("de.vw.mib.collections.ints.IntObjectMap", "containsKey", int.class), "base.jar: IntObjectMap get/containsKey(int)");
        Field dw = Class.forName("de.vw.mib.graphics.Dimension", false, DisplayProbeTest.class.getClassLoader()).getField("width");
        check(dw.getType() == int.class && Modifier.isPublic(dw.getModifiers()), "base.jar: Dimension.width public int");
        Field api = declared("de.vw.mib.asl.framework.internal.displaymanagement.api.impl.ASLDisplaymanagementAPIImpl", "displayManagementTarget");
        check(Modifier.isPublic(api.getModifiers()) && Modifier.isStatic(api.getModifiers()) && api.getType().getName().equals(T),
                "base.jar: public static ASLDisplaymanagementAPIImpl.displayManagementTarget");
        Field sv = declared("de.vw.mib.asl.framework.internal.impl.displaymanagement.DisplayManagementServicesProvider", "services");
        check(Modifier.isStatic(sv.getModifiers()), "base.jar: static DisplayManagementServicesProvider.services");
        check(hasMethod("de.vw.mib.asl.framework.internal.impl.displaymanagement.DisplayManagementServicesImpl", "getDisplayableService")
                && hasMethod("de.vw.mib.asl.framework.internal.impl.displaymanagement.DisplayableServiceImpl", "isDisplayableShown", int.class),
                "base.jar: getDisplayableService().isDisplayableShown(int)");
        check(declared("de.vw.mib.asl.internal.carplay.target.HsmTarget", "properties").getType().getName()
                .equals("de.vw.mib.asl.internal.carplay.common.CarPlayGlobalProperies"), "base.jar: CarPlay HsmTarget.properties");
        String P = "de.vw.mib.asl.internal.carplay.common.CarPlayGlobalProperies";
        check(hasMethod(P, "isCanvasVisible") && hasMethod(P, "isCanvasDimed") && hasMethod(P, "getCurrentScreenSource")
                && hasMethod(P, "getConnectionState"), "base.jar: CarPlayGlobalProperies getters");

        System.out.println(fails == 0 ? "ALL PASS (display probe, " + checks + " checks)" : "TEST FAILED: " + fails);
        if (fails != 0) System.exit(1);
    }
}
