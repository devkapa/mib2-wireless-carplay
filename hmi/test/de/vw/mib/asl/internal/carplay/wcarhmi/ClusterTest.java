package de.vw.mib.asl.internal.carplay.wcarhmi;

import java.io.File;
import java.lang.reflect.Method;
import java.net.URL;
import java.net.URLClassLoader;

/** D-097: cluster directions, calls/recents parsing, dial strings, and the telephone factory against the stock class. */
public class ClusterTest {
    static int fails;

    static void check(boolean ok, String what) {
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) fails++;
    }

    static boolean map(int type, boolean left, int angle, int e, int d) {
        int[] r = ManeuverMap.map(type, left, angle);
        return r[0] == e && r[1] == d;
    }

    static String route(int state, int manDist, int idx, int type, int side, int angle, String after, int t2, int d2) {
        return "proto=1\nseq=1\nlive=1\napp=Any\nappsupp=1\nstate=" + state + "\ndist_m=12000\nman_dist_m=" + manDist
                + "\ntleft_s=754\ncur=" + idx + "\nm1_idx=" + idx + "\nm1_type=" + type + "\nm1_side=" + side + "\nm1_angle=" + angle
                + "\nm2_idx=" + (idx + 1) + "\nm2_type=" + t2 + "\nm2_side=-1\nm2_angle=-32768\nm2_dist_m=" + d2
                + "\nroad=A=B Street\nm1_after=" + after + "\nversion=iap2btd-rg-1\n";
    }

    static final class Rec implements ClusterNav.Out {
        boolean car;
        ClusterNav.Shown last;
        int shows, clears;
        public boolean carGuiding() { return car; }
        public void show(ClusterNav.Shown s, ClusterNav.Shown before) { last = s; shows++; }
        public void clear(boolean c) { last = null; clears++; }
    }

    public static void main(String[] a) throws Exception {
        final StringBuffer log = new StringBuffer();
        AslHmiSink.Log l = new AslHmiSink.Log() { public void log(String s) { log.append(s).append('\n'); } };
        int none = ManeuverMap.NO_ANGLE;
        check(map(1, true, none, 13, 64) && map(2, true, none, 13, 192) && map(3, true, none, 13, 0), "left / right / straight");
        check(map(47, true, none, 13, 96) && map(48, true, none, 13, 160) && map(49, true, none, 13, 32) && map(50, true, none, 13, 224), "sharp / slight");
        check(map(28, true, none, 22, 64) && map(29, true, none, 22, 0) && map(30, true, none, 22, 192) && map(31, true, none, 22, 128), "left-traffic roundabout, no angle");
        check(map(28, false, none, 21, 192) && map(30, false, none, 21, 64), "right-traffic roundabout, no angle");
        check(map(30, true, 90, 22, 192) && map(28, true, -90, 22, 64) && map(29, true, 0, 22, 0) && map(31, true, 180, 22, 128) && map(29, true, -45, 22, 32), "roundabout by its exit angle");
        check(map(8, true, none, 16, 32) && map(8, false, none, 15, 224) && map(22, false, none, 16, 32) && map(23, true, none, 15, 224), "motorway exits");
        check(map(12, true, none, 3, 0) && map(24, true, none, 3, 64) && map(25, true, none, 3, 192) && map(4, true, none, 25, 128), "arrival, U-turn");
        check(map(-1, true, none, 1, 0) && map(99, true, none, 1, 0), "unknown type draws no arrow");
        boolean ok = true;
        for (int t = -1; t < 60; t++) for (int an = -200; an <= 200; an += 7) for (int s = 0; s < 2; s++) {
            int[] r = ManeuverMap.map(t, s == 1, an);
            ok &= r[0] >= 0 && r[0] <= 38 && r[1] >= 0 && r[1] < 256 && r[1] % 16 == 0;
        }
        check(ok, "every input gives a valid element and one of 16 directions");

        check(RouteFeed.parse("live=1\nstate=1\n") == null, "incomplete route file is ignored");
        Rec out = new Rec();
        ClusterNav n = new ClusterNav(out);
        n.step(RouteFeed.parse(route(1, 850, 0, 2, 1, none, "High St", 1, 120)), true, 1000, l);
        check(out.last != null && out.last.rowKey().equals("13/192 13/64 ") && out.last.dist == 850 && out.last.total == 12000
                && out.last.secs == 720 && out.last.turnTo.equals("High St") && out.last.road.equals("A=B Street"), "right in 850 m, then left");
        n.step(RouteFeed.parse(route(1, 850, 0, 2, 1, none, "High St", 1, 120)), true, 2000, l);
        check(out.shows == 1, "unchanged route is not written again");
        n.step(null, true, 3000, l);
        check(out.clears == 0, "a file being rewritten withdraws nothing");
        n.step(RouteFeed.parse(route(5, 850, -1, -1, -1, none, "", -1, -1)), true, 4000, l);
        check(out.last.rowKey().equals("13/192 13/64 "), "empty turn list: the last turn stays");
        n.step(RouteFeed.parse(route(5, 850, -1, -1, -1, none, "", -1, -1)), true, 6000, l);
        check(out.last.rowKey().equals("1/0 "), "after 3 s it is hidden");
        n.step(RouteFeed.parse(route(1, 200, 1, 30, -1, none, "", 1, 900)), true, 7000, l);
        check(out.last.rowKey().equals("22/192 "), "left traffic remembered; a far second turn is not shown");
        out.car = true;
        n.step(RouteFeed.parse(route(1, 190, 1, 30, -1, none, "", 1, 900)), true, 8000, l);
        check(out.clears == 1 && out.last == null, "the car's own navigation wins");
        out.car = false;
        n.step(RouteFeed.parse(route(1, 180, 1, 30, -1, none, "", 1, 900)), true, 9000, l);
        n.step(RouteFeed.parse(route(2, 0, 1, 12, -1, none, "", -1, -1)), true, 10000, l);
        check(out.clears == 2, "arrived: withdrawn");
        n.step(RouteFeed.parse(route(1, 180, 1, 30, -1, none, "", 1, 900)), true, 11000, l);
        n.step(null, false, 12000, l);
        check(out.clears == 3, "session over: withdrawn");
        n.step(RouteFeed.parse(route(1, -1, -1, -1, -1, none, "", -1, -1)), true, 13000, l);
        check(out.last == null && log.indexOf("the app sends no turns") > 0, "an app without turns takes nothing over");
        check(log.indexOf("High") < 0 && log.indexOf("Street") < 0, "no road name in the log");
        check(ClusterNav.bar(300) == 100 && ClusterNav.bar(150) == 50 && ClusterNav.bar(0) == 0 && ClusterNav.bar(301) == 0, "closing-in bar");

        // calls + recents
        String tel = "proto=1\nseq=4\nlive=1\nrecents=3\ncall=2\t1\tU-1\t0400000003\tBob\ncall=6\t1\tU-2\t1\t\n"
                + "rec=3\t1700000000\t+61400000001\tAnn\nrec=2\t0\t0400000002\t\nrec=1\t0\t0400000004\tCy\n";
        check(WcarTel.parse(tel) == null, "incomplete phone file is ignored");
        WcarTel.Snap s = WcarTel.parse(tel + "version=iap2btd-tel-1\n");
        check(s.live && s.calls.length == 1 && s.calls[0].dsiStatus() == 3 && s.calls[0].dsiDirection() == 0 && s.calls[0].name.equals("Bob"),
                "an incoming call; one hanging up is left out");
        check(s.recents.length == 3 && WcarTel.rows(s.recents, 0).length == 3 && WcarTel.rows(s.recents, 3).length == 1
                && WcarTel.rows(s.recents, 3)[0].callListEntry.clNumber.equals("+61400000001")
                && WcarTel.rows(s.recents, 0)[0].callListEntry.clEntryType == 2 && WcarTel.rows(s.recents, 0)[1].callListEntry.clEntryType == 0
                && WcarTel.rows(s.recents, 0)[2].callListEntry.clEntryType == 1, "recents by type");
        check("+61400000001".equals(WcarTel.clean("+61 (400) 000-001")) && WcarTel.clean("Bob") == null && WcarTel.clean("") == null
                && WcarTel.clean(null) == null && WcarTel.clean("1+2") == null, "dial strings");
        File dir = new File(a[0]);
        dir.mkdirs();
        WcarTel.PATH = new File(dir, "tel.txt").getPath();
        WcarTel.REQ = new File(dir, "tel.req").getPath();
        WcarHmiBridge.RAMLOG = new File(dir, "log.txt").getPath();
        new File(WcarHmiBridge.RAMLOG).delete();
        check(!WcarTel.dial("123"), "no session: no dialling");
        WcarHmiBridge.writeSmall(WcarTel.PATH, tel + "version=iap2btd-tel-1\n");
        WcarTel.tick(true, l);
        check(WcarTel.dial("+61 400 000 001") && WcarHmiBridge.readSmall(WcarTel.REQ).indexOf("\nop=dial\nnum=+61400000001\nversion=1\n") > 0, "dial request");
        check(WcarHmiBridge.readSmall(WcarHmiBridge.RAMLOG).indexOf("61400") < 0, "no number in the log");

        // the factory: ours in a session, stock-identical outside one
        String F = "de.vw.mib.bap.mqbab2.telephone.functions.carplay.TelephoneBindingFactoryCarPlay";
        Object mine = Class.forName(F).newInstance();
        String[] own = {"FSGSetup", "FSGOperationState", "MobileServiceSupport", "DialNumber", "HangupCall", "AcceptCall"};
        for (int i = 0; i < own.length; i++) {
            Object st = mine.getClass().getMethod("createNew" + own[i] + "Stage", new Class[0]).invoke(mine, new Object[0]);
            check(st.getClass().getName().indexOf("WcarTelStages$") > 0, own[i] + " is ours in a session");
        }
        Object list = mine.getClass().getMethod("createNewCombinedNumbersStage", new Class[0]).invoke(mine, new Object[0]);
        check(list.getClass().getName().endsWith(".CombinedNumbers"), "the car's own call list in a session");
        WcarTel.off();
        ClassLoader stock = new URLClassLoader(new URL[]{new File(a[1]).toURI().toURL()}, ClusterTest.class.getClassLoader().getParent());
        Object theirs = stock.loadClass(F).newInstance();
        Method[] ms = stock.loadClass("de.vw.mib.bap.mqbab2.generated.telephone.TelephoneBindingFactory").getMethods();
        int same = 0;
        String diff = "";
        for (int i = 0; i < ms.length; i++) {
            if (!ms[i].getName().startsWith("createNew")) continue;
            String x = desc(ms[i].invoke(theirs, new Object[0]));
            String y = desc(mine.getClass().getMethod(ms[i].getName(), new Class[0]).invoke(mine, new Object[0]));
            if (x.equals(y)) same++; else diff += " " + ms[i].getName() + ": " + x + " / " + y;
        }
        check(diff.length() == 0 && same >= 40, "outside a session all " + same + " functions equal the stock factory" + diff);
        System.out.println((fails == 0 ? "ALL PASS" : fails + " FAILED") + " (cluster)");
        System.exit(fails == 0 ? 0 : 1);
    }

    /** class + the values of the simple fields (function id, result code, result class) */
    static String desc(Object o) throws Exception {
        if (o == null) return "null";
        StringBuffer b = new StringBuffer(o.getClass().getName());
        java.lang.reflect.Field[] f = o.getClass().getDeclaredFields();
        for (int i = 0; i < f.length; i++) {
            if (java.lang.reflect.Modifier.isStatic(f[i].getModifiers())) continue;
            f[i].setAccessible(true);
            Object v = f[i].get(o);
            if (v instanceof Integer || v instanceof Boolean || v instanceof Class) b.append(' ').append(f[i].getName()).append('=').append(v);
        }
        return b.toString();
    }
}
