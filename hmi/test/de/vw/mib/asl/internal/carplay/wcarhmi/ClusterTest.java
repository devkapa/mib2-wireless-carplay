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
        int shows, clears, holds;
        public void hold() { holds++; }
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
        // D-125: iOS reroutes as 5, 0, new route: the 0 is not the end, and no old turn stays on the screen
        Rec ro = new Rec();
        ClusterNav rn = new ClusterNav(ro);
        rn.step(RouteFeed.parse(route(1, 400, 0, 2, -1, none, "Old St", -1, -1)), true, 1000, l);
        rn.step(RouteFeed.parse(route(5, 390, 0, 2, -1, none, "Old St", -1, -1)), true, 2000, l);
        rn.step(RouteFeed.parse(route(0, -1, -1, -1, -1, none, "", -1, -1)), true, 3000, l);
        rn.step(RouteFeed.parse(route(0, -1, -1, -1, -1, none, "", -1, -1)), true, 6000, l);
        check(ro.clears == 0 && ro.last != null && ro.last.rowKey().equals("1/0 ") && ro.last.turnTo.length() == 0, "rerouting: the screen stays, the old turn goes");
        rn.step(RouteFeed.parse(route(1, 150, 1, 1, -1, none, "New St", -1, -1)), true, 7000, l);
        check(ro.clears == 0 && ro.last.turnTo.equals("New St"), "the new route follows without a gap");
        rn.step(RouteFeed.parse(route(0, -1, -1, -1, -1, none, "", -1, -1)), true, 8000, l);
        check(ro.clears == 1, "a 0 without rerouting ends the route at once");
        rn.step(RouteFeed.parse(route(1, 150, 1, 1, -1, none, "New St", -1, -1)), true, 9000, l);
        rn.step(RouteFeed.parse(route(5, 150, 1, 1, -1, none, "New St", -1, -1)), true, 10000, l);
        rn.step(RouteFeed.parse(route(0, -1, -1, -1, -1, none, "", -1, -1)), true, 21000, l);
        check(ro.clears == 2, "no new route within 10 s: withdrawn");

        check(ClusterNav.bar(300) == 100 && ClusterNav.bar(150) == 50 && ClusterNav.bar(0) == 0 && ClusterNav.bar(301) == 0, "closing-in bar");

        // D-100: lanes and exit numbers
        String cap = "0,0,-32768,-90;1,0,-32768,0;2,2,90,0";          // the upstream Apple Maps capture
        LaneRows.Row[] w = LaneRows.parse(cap);
        check(w.length == 3 && w[0].direction == 64 && w[0].sides.equals("") && w[0].advice == 0 && w[1].direction == 0
                && w[2].direction == 192 && w[2].sides.length() == 1 && w[2].sides.charAt(0) == 0 && w[2].advice == 2, "three lanes, the right one best");
        w = LaneRows.parse("3,1,-32768,0/90/90;1,2,-32768,-45");
        check(w.length == 2 && w[0].pos == 1 && w[0].direction == 32 && w[0].advice == 2 && w[1].direction == 255 && w[1].sides.length() == 2
                && w[1].advice == 0, "lanes sorted left to right; two arrows and none marked: no advice");
        String[] bad = {"", "x", "1", "1,2", "1,2,3", "0,0,0,0;0,0,0,0", "0,0,-32768,", "0,0,0,a", "0,1,0,;", ";;"};
        boolean none2 = true;
        for (int i = 0; i < bad.length; i++) none2 &= LaneRows.parse(bad[i]).length == 0;
        check(none2, "unreadable lanes show nothing");
        boolean sweep = true;
        for (int an = -200; an <= 200; an++) { int d = LaneRows.direction(an); sweep &= an < -180 || an > 180 ? d == 255 : d >= 0 && d < 256 && d % 16 == 0; }
        check(sweep, "every lane angle gives one of 16 directions");
        Rec lo = new Rec();
        ClusterNav ln = new ClusterNav(lo);
        String lr = route(1, 850, 0, 23, 1, none, "M1", -1, -1);
        String withLanes = lr.substring(0, lr.indexOf("road=")) + "lanes=" + cap + "\nm1_exit=12A\n" + lr.substring(lr.indexOf("road="));
        ln.step(RouteFeed.parse(withLanes), true, 1000, l);
        check(lo.last.exit.equals("12A") && lo.last.lanes.equals(cap) && lo.shows == 1 && log.indexOf("cnav: 3 lanes") > 0, "exit number and lanes reach the cluster");
        ln.step(RouteFeed.parse(withLanes), true, 2000, l);
        ln.step(RouteFeed.parse(lr), true, 3000, l);
        check(lo.shows == 2 && lo.last.lanes.equals("") && lo.last.exit.equals(""), "lanes go when the phone hides them");

        // D-101: the same over the cable, from its own file
        File cd = new File(a[0]);
        cd.mkdirs();
        RouteFeed.PATH = new File(cd, "rg.txt").getPath();
        RouteFeed.WIRED = new File(cd, "rgw.txt").getPath();
        new File(RouteFeed.PATH).delete();
        WcarHmiBridge.writeSmall(RouteFeed.WIRED, route(1, 640, 0, 1, 1, none, "Low Rd", -1, -1));
        Rec co = new Rec();
        ClusterNav cn = new ClusterNav(co);
        cn.tick(false, false, 1000, l);
        check(co.shows == 0 && co.holds == 0, "no session: the cable's file is not used");
        for (int i = 2; i < 42; i++) cn.tick(false, true, i * 1000L, l);
        check(co.shows == 1 && co.last.dist == 640 && co.holds > 10 && co.holds < 20, "cable: shown once, the stock text held off");
        cn.tick(true, true, 43000, l);
        check(co.clears == 1 && co.last == null, "our wireless session takes over: the cable's directions go");
        WcarHmiBridge.writeSmall(RouteFeed.PATH, route(1, 300, 0, 2, 1, none, "Up Rd", -1, -1));
        int before = co.holds;
        cn.tick(true, true, 44000, l);
        check(co.last != null && co.last.dist == 300 && co.holds == before, "wireless file while both are there; no hold");
        cn.tick(false, true, 45000, l);
        check(co.clears == 2 && co.last != null && co.last.dist == 640, "back to the cable");
        co.car = true;
        cn.tick(false, true, 46000, l);
        check(co.clears == 3 && co.last == null, "cable: the car's own navigation wins");
        co.car = false;
        cn.tick(false, true, 47000, l);
        cn.tick(false, false, 48000, l);
        check(co.clears == 4 && co.last == null, "unplugged: withdrawn");
        check(!StockGate.stockCarPlay(), "no smartphone service: not a cable session");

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
        WcarHmiBridge.writeLog(null);                            // D-112: this thread only queues
        check(WcarHmiBridge.readSmall(WcarHmiBridge.RAMLOG).indexOf("tel: dial from the cluster") > 0, "the request is logged");
        check(WcarHmiBridge.readSmall(WcarHmiBridge.RAMLOG).indexOf("61400") < 0, "no number in the log");

        // D-100: battery, missed calls, favourites
        WcarTel.off();                                          // a new session
        String live = "proto=1\nseq=4\nlive=1\n", ver = "version=iap2btd-tel-1\n";
        String old = "rec=3\t1000\t0400000001\tAnn\n";
        int[][] steps = {{0, 19}, {19, 19}, {20, 39}, {59, 59}, {60, 79}, {80, 100}, {100, 100}, {-1, 254}, {101, 254}};
        boolean lv = true;
        for (int i = 0; i < steps.length; i++) {
            WcarHmiBridge.writeSmall(WcarTel.PATH, live + old + "battery=" + steps[i][0] + "\ncharging=0\n" + ver);
            WcarTel.tick(true, l);
            lv &= WcarTel.battery() == steps[i][1] && WcarTel.batteryLow() == (steps[i][0] >= 0 && steps[i][0] <= 10);
        }
        check(lv, "battery in the car's five steps, low at 10 percent");
        WcarHmiBridge.writeSmall(WcarTel.PATH, live + old + "battery=5\ncharging=1\n" + ver);
        WcarTel.tick(true, l);
        check(!WcarTel.batteryLow() && WcarTel.missed() == 0, "charging: no warning; a call missed before the drive is no news");
        String favs = "";
        for (int i = 0; i < 6; i++) favs += "fav=040000010" + i + "\tFav" + i + "\n";
        WcarHmiBridge.writeSmall(WcarTel.PATH, live + "rec=3\t3000\t0400000002\t\nrec=1\t2500\t0400000003\t\nrec=3\t2000\t0400000004\t\n"
                + old + favs + "fav=a@example.com\tMail\n" + ver);
        WcarTel.tick(true, l);
        check(WcarTel.missed() == 2 && WcarTel.favourites().length == 6 && WcarTel.favourites()[1][0].equals("Fav1")
                && WcarTel.favourites()[1][1].equals("0400000101"), "two calls missed on the way; favourites, without the one that is no number");
        stages();
        WcarHmiBridge.writeLog(null);
        check(log.indexOf("0400000") < 0 && WcarHmiBridge.readSmall(WcarHmiBridge.RAMLOG).indexOf("0400000") < 0, "no number in the log");

        // the factory: ours in a session, stock-identical outside one
        String F = "de.vw.mib.bap.mqbab2.telephone.functions.carplay.TelephoneBindingFactoryCarPlay";
        Object mine = Class.forName(F).newInstance();
        String[] own = {"FSGSetup", "FSGOperationState", "MobileServiceSupport", "DialNumber", "HangupCall", "AcceptCall",
                "MobileBatteryLevel", "MissedCallIndication", "FavoriteList", "ActiveUser"};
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
        presets(a);
        System.out.println((fails == 0 ? "ALL PASS" : fails + " FAILED") + " (cluster)");
        System.exit(fails == 0 ? 0 : 1);
    }

    static Object last;                                  // what the function sent to the cluster

    static Object fake(final Class c) {
        return java.lang.reflect.Proxy.newProxyInstance(ClusterTest.class.getClassLoader(), new Class[]{c}, new java.lang.reflect.InvocationHandler() {
            public Object invoke(Object p, Method m, Object[] a) throws Throwable {
                String n = m.getName();
                if (n.equals("dequeueBAPEntity")) return ((Class) a[1]).newInstance();
                if (n.equals("getPropertyListener") || n.equals("getArrayListener")) return fake(m.getReturnType());
                if (a != null && a.length > 0) last = a[0];
                return m.getReturnType() == Boolean.TYPE ? Boolean.TRUE : null;
            }
        });
    }

    static Object stage(String name) throws Exception {
        java.lang.reflect.Constructor c = Class.forName("de.vw.mib.bap.mqbab2.telephone.functions.carplay.WcarTelStages$" + name).getDeclaredConstructor(new Class[0]);
        c.setAccessible(true);
        de.vw.mib.bap.mqbab2.common.api.stages.Function f = (de.vw.mib.bap.mqbab2.common.api.stages.Function) c.newInstance(new Object[0]);
        f.setDelegate((de.vw.mib.bap.mqbab2.common.api.stages.BAPStageContext) fake(de.vw.mib.bap.mqbab2.common.api.stages.BAPStageContext.class));
        return f;
    }

    /** the three new cluster functions against the car's own message classes */
    static void stages() throws Exception {
        // D-133 whose phone it is
        de.vw.mib.bap.mqbab2.common.api.stages.BAPStage u = (de.vw.mib.bap.mqbab2.common.api.stages.BAPStage) stage("User");
        de.vw.mib.bap.mqbab2.generated.telephone.serializer.ActiveUser_Status us = (de.vw.mib.bap.mqbab2.generated.telephone.serializer.ActiveUser_Status) u.init(null);
        check(us.userName.toString().equals("Apple CarPlay") && u.getFunctionId() == us.getFunctionId() && WcarTel.staged(17), "no name yet: the car's own text");
        WcarTel.named("Test\u2019s iPhone ");
        WcarTel.named("");
        us = (de.vw.mib.bap.mqbab2.generated.telephone.serializer.ActiveUser_Status) u.init(null);
        check(us.userName.toString().equals("Test\u2019s iPhone"), "the phone's name on the cluster");
        u.uninitialize();
        check(!WcarTel.staged(17), "the name function ends");
        de.vw.mib.bap.mqbab2.common.api.stages.BAPStage b = (de.vw.mib.bap.mqbab2.common.api.stages.BAPStage) stage("Battery");
        de.vw.mib.bap.mqbab2.generated.telephone.serializer.MobileBatteryLevel_Status bs =
                (de.vw.mib.bap.mqbab2.generated.telephone.serializer.MobileBatteryLevel_Status) b.init(null);
        check(bs.chargeLevel_Mobile1 == 254 && bs.chargeLevel_Mobile2 == 255 && b.getFunctionId() == bs.getFunctionId(), "battery function");
        de.vw.mib.bap.functions.Property m = (de.vw.mib.bap.functions.Property) stage("Missed");
        de.vw.mib.bap.mqbab2.generated.telephone.serializer.MissedCallIndication_Status ms =
                (de.vw.mib.bap.mqbab2.generated.telephone.serializer.MissedCallIndication_Status) ((de.vw.mib.bap.mqbab2.common.api.stages.BAPStage) m).init(null);
        check(ms.missedCalls == 2 && ms.missedNumbers == 65535 && ((de.vw.mib.bap.mqbab2.common.api.stages.BAPStage) m).getFunctionId() == ms.getFunctionId(), "missed call function: 2");
        de.vw.mib.bap.mqbab2.generated.telephone.serializer.MissedCallIndication_SetGet q = new de.vw.mib.bap.mqbab2.generated.telephone.serializer.MissedCallIndication_SetGet();
        q.missedCalls = 1;
        m.setGetProperty(q, (de.vw.mib.bap.functions.PropertyListener) fake(de.vw.mib.bap.functions.PropertyListener.class));
        check(WcarTel.missed() == 2 && last.equals(new Integer(65)), "a wrong request is refused");
        q.missedCalls = 0;
        q.missedNumbers = 0;
        m.setGetProperty(q, (de.vw.mib.bap.functions.PropertyListener) fake(de.vw.mib.bap.functions.PropertyListener.class));
        check(WcarTel.missed() == 0 && ((de.vw.mib.bap.mqbab2.generated.telephone.serializer.MissedCallIndication_Status) last).missedCalls == 0, "seen: the notice goes");
        de.vw.mib.bap.functions.Array f = (de.vw.mib.bap.functions.Array) stage("Favourites");
        Object ch = ((de.vw.mib.bap.mqbab2.common.api.stages.BAPStage) f).init(null);
        check(ch instanceof de.vw.mib.bap.mqbab2.generated.telephone.serializer.FavoriteList_ChangedArray && ((de.vw.mib.bap.mqbab2.common.api.stages.BAPStage) f).getFunctionId() == 60, "favourites function");
        de.vw.mib.bap.mqbab2.generated.telephone.serializer.FavoriteList_GetArray g = new de.vw.mib.bap.mqbab2.generated.telephone.serializer.FavoriteList_GetArray();
        g.getArrayHeader().setRecordAddress(0);
        g.getArrayHeader().mode.arrayPositionIsTransmitted = true;
        g.getArrayHeader().start = 0;
        g.getArrayHeader().elements = 4;
        Method page = f.getClass().getDeclaredMethod("page", new Class[]{g.getClass()});
        page.setAccessible(true);
        de.vw.mib.bap.mqbab2.generated.telephone.serializer.FavoriteList_StatusArray sa =
                (de.vw.mib.bap.mqbab2.generated.telephone.serializer.FavoriteList_StatusArray) page.invoke(f, new Object[]{g});
        de.vw.mib.bap.mqbab2.generated.telephone.serializer.FavoriteList_Data d0 = sa == null || sa.getArrayData().size() == 0 ? null
                : (de.vw.mib.bap.mqbab2.generated.telephone.serializer.FavoriteList_Data) sa.getArrayData().get(0);
        check(d0 != null && sa.getArrayData().size() == 4 && d0.name.toString().equals("Fav0") && d0.telNumber.toString().equals("0400000100"),
                "the cluster asks for the first page and gets four favourites" + (sa == null ? " (no answer)" : " (" + sa.getArrayData().size() + ")"));
        ((de.vw.mib.bap.mqbab2.common.api.stages.BAPStage) m).uninitialize();
        de.vw.mib.bap.mqbab2.common.api.stages.BAPStage b2 = (de.vw.mib.bap.mqbab2.common.api.stages.BAPStage) stage("Battery");
        b2.init(null);
        b.uninitialize();
        boolean kept = WcarTel.staged(43);
        b2.uninitialize();
        check(kept && !WcarTel.staged(43) && !WcarTel.staged(45), "a new battery function outlives the old one's end");
    }

    static void presets(String[] a) throws Exception {
        String P = "de.vw.mib.asl.internal.carplay.wcarhmi.PresetProbe";
        File here = new File(ClusterTest.class.getProtectionDomain().getCodeSource().getLocation().getPath());
        URL probe = here.toURI().toURL(), base = new File(a[1]).toURI().toURL();
        Method stock = new URLClassLoader(new URL[]{probe, base}, ClusterTest.class.getClassLoader().getParent()).loadClass(P)
                .getMethod("run", new Class[]{Integer.TYPE, Integer.TYPE});
        String on = new File(a[0], "on").getPath(), off = new File(a[0], "nopresets").getPath();
        WcarHmiBridge.ON = new String[]{on};
        WcarHmiBridge.OFF = new String[0];
        RadioKeys.NOPRESETS = new String[]{off};
        new File(on).delete();
        new File(off).delete();
        boolean same = true;
        String diff = "";
        for (int c = 0; c < 7; c++) for (int s = -1; s < 4; s++) {
            String x = (String) stock.invoke(null, new Object[]{new Integer(c), new Integer(s)}), y = PresetProbe.run(c, s);
            if (!x.equals(y)) { same = false; if (diff.length() == 0) diff = "\n-- stock\n" + x + "-- ours\n" + y; }
        }
        check(same, "radio list function without wcarhmi.on = the stock one" + diff);
        WcarHmiBridge.writeSmall(on, "1");
        check(PresetProbe.run(1, 0).indexOf("init list=2") > 0 && PresetProbe.run(1, 1).indexOf("init list=1") > 0
                && PresetProbe.run(2, 0).indexOf("init list=0") > 0 && PresetProbe.run(1, 7).indexOf("init list=0") > 0, "radio playing: presets or stations as set in the radio menu; other sources unchanged");
        WcarHmiBridge.writeSmall(off, "1");
        check(PresetProbe.run(1, 0).equals(stock.invoke(null, new Object[]{new Integer(1), new Integer(0)})), "wcarhmi.nopresets brings the stock answer back");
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
