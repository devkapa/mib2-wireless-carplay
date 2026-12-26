package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.api.navbap.ASLNavBAPAPI;
import de.vw.mib.asl.api.navbap.ASLNavBAPFactory;
import de.vw.mib.asl.framework.internal.framework.GenericCollector;
import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.genericevents.ThreadSwitchingTarget;
import generated.de.vw.mib.asl.internal.ListManager;

/**
 * D-097: the phone's turn-by-turn directions on the cluster's navigation screen, for any CarPlay navigation app that
 * hands its turns to the car. They go where the car's own navigation puts its guidance (HsmTargetBap, k4525-exact), so
 * the stock BAP navigation functions draw them:
 *   lists 751 + 838  maneuver rows {main element, direction, z-level, side streets}
 *   ASL 732          guidance status (0 off, 1 active), ASL 738 the current road
 *   ASLNavBAPAPI     distance to the turn + bargraph, turn-to road + exit number, distance and time to the destination
 *   list 742         D-100 the lanes, drawn only while the car's own setting "lane guidance" is on
 * The car's own guidance always wins: while it runs nothing here writes. Written on the ASL thread, changes only.
 * D-101: a stock CarPlay session over the cable is shown the same way from its own file. Stock then sets "navigation on
 * the mobile device" (2910009) whenever the phone starts guiding, so that is taken back for as long as we draw.
 * Opt-out marker wcarhmi.nocnav. Road names are never logged.
 */
final class ClusterNav {
    static final int P_GUIDANCE_STATUS = 732;
    static final int P_CURRENT_STREET = 738;
    static final int L_MANEUVER = 751, L_MANEUVER_2 = 838, L_LANES = 742;
    static final int BAR_FROM_M = 300;             // the closing-in bar is shown over the last 300 m
    static final int THEN_WITHIN_M = 300;          // the turn after next, when it follows this closely
    static final long EMPTY_KEEP_MS = 3000L;       // the phone sends an empty turn list every few seconds and on a reroute

    static final long REROUTE_KEEP_MS = 10000L;    // D-125: iOS reports 5 (rerouting), then 0, then the new route

    /** where the decisions go: the car, or a recorder in the host test */
    interface Out {
        boolean carGuiding();

        void show(Shown s, Shown before);

        void clear(boolean carGuiding);

        /** cable only: stock may have announced "navigation on the mobile device" again */
        void hold();
    }

    /** everything on the screen */
    static final class Shown {
        int[][] rows = {{ManeuverMap.NO_INFO, 0}};
        String road = "", turnTo = "", exit = "", lanes = "";
        int dist = -1, total = -1, secs = -1;

        String rowKey() {
            StringBuffer b = new StringBuffer();
            for (int i = 0; i < this.rows.length; i++) {
                b.append(this.rows[i][0]).append('/').append(this.rows[i][1]).append(' ');
            }
            return b.toString();
        }

        boolean same(Shown o) {
            return o != null && this.rowKey().equals(o.rowKey()) && this.road.equals(o.road) && this.turnTo.equals(o.turnTo)
                    && this.exit.equals(o.exit) && this.lanes.equals(o.lanes)
                    && this.dist == o.dist && this.total == o.total && this.secs == o.secs;
        }
    }

    private static ClusterNav inst;
    private final Out out;
    private Shown shown;                            // null = nothing of ours on the cluster
    private boolean leftTraffic;                    // the phone does not send the side with every turn
    private long lastTurnAt;
    private String said = "";
    private long rerouteAt = -1L;
    private boolean wired;                          // which session the shown directions belong to
    private int held;

    ClusterNav(Out out) {
        this.out = out;
    }

    static synchronized ClusterNav get() {
        if (inst == null) {
            inst = new ClusterNav(new Car());
        }
        return inst;
    }

    /** ours = our wireless session, cable = a stock CarPlay session */
    void tick(boolean ours, boolean cable, long now, AslHmiSink.Log l) {
        boolean w = cable && !ours;
        if (w != this.wired) {
            this.step(null, false, now, l);         // never carry one session's directions into the other
            this.wired = w;
        }
        this.step(ours ? RouteFeed.read(RouteFeed.PATH) : w ? RouteFeed.read(RouteFeed.WIRED) : null, ours || w, now, l);
        if (!w || this.shown == null) {
            this.held = 0;
        } else if (this.held++ < 10 || this.held % 5 == 0) {
            this.out.hold();
        }
    }

    void step(RouteFeed.Route r, boolean enabled, long now, AslHmiSink.Log l) {
        if (enabled && r == null && this.shown != null) {
            return;                                 // the file is being rewritten: look again next second
        }
        boolean car = this.out.carGuiding();
        if (r != null && r.live && r.state == 5) {
            this.rerouteAt = now;
        } else if (r == null || !r.live || r.state != 0) {
            this.rerouteAt = -1L;
        }
        // a 0 right after "rerouting" is not the end of the route: the old turn goes (decide), the screen stays
        boolean between = r != null && r.live && r.state == 0 && this.shown != null && this.rerouteAt >= 0L
                && now >= this.rerouteAt && now - this.rerouteAt < REROUTE_KEEP_MS;
        boolean want = enabled && r != null && (r.guiding() || between) && !car && (this.shown != null || r.hasTurn());
        if (!want) {
            String why = !enabled ? "session over or switched off" : car ? "the car's own navigation guides"
                    : r != null && r.guiding() ? "the app sends no turns" : "no route";
            if (this.shown != null) {
                this.shown = null;
                this.out.clear(car);
                l.log("cnav: directions withdrawn (" + why + ")");
            } else if (r != null && r.guiding() && !why.equals(this.said)) {
                l.log("cnav: the phone guides, not shown (" + why + ")");
            }
            this.said = why;
            return;
        }
        Shown s = this.decide(r, now);
        if (s.same(this.shown)) {
            return;
        }
        if (this.shown == null ? s.lanes.length() > 0 : !s.lanes.equals(this.shown.lanes)) {
            l.log("cnav: " + LaneRows.parse(s.lanes).length + " lanes");
        }
        if (this.shown == null || !s.rowKey().equals(this.shown.rowKey())) {
            l.log("cnav: turn " + r.man[0].type + (this.leftTraffic ? " (left traffic)" : "") + " angle " + r.man[0].angle + " -> "
                    + s.rowKey() + "in " + s.dist + " m, turn-to road " + s.turnTo.length() + " chars");
        }
        this.out.show(s, this.shown);
        this.shown = s;
        this.said = "";
    }

    private Shown decide(RouteFeed.Route r, long now) {
        Shown s = new Shown();
        RouteFeed.Man a = r.man[0], b = r.man[1];
        if (a.side >= 0) {
            this.leftTraffic = a.side == 1;
        }
        if (a.idx < 0 && this.shown != null && now - this.lastTurnAt < EMPTY_KEEP_MS && now >= this.lastTurnAt) {
            s.rows = this.shown.rows;
            s.turnTo = this.shown.turnTo;
            s.exit = this.shown.exit;
        } else if (a.idx >= 0) {
            this.lastTurnAt = now;
            int[] first = ManeuverMap.map(a.type, this.leftTraffic, a.angle);
            boolean then = first[0] != ManeuverMap.NO_INFO && b.type > 0 && b.dist >= 0 && b.dist <= THEN_WITHIN_M;
            s.rows = then ? new int[][]{first, ManeuverMap.map(b.type, b.side >= 0 ? b.side == 1 : this.leftTraffic, b.angle)}
                    : new int[][]{first};
            s.turnTo = a.type < 0 ? "" : a.after;
            s.exit = a.type < 0 ? "" : a.exit;
        }
        s.lanes = r.lanes;
        s.road = r.road;
        s.dist = r.manDist;
        s.total = r.dist;
        s.secs = r.timeLeft < 0 ? -1 : r.timeLeft / 60 * 60;        // the cluster shows minutes
        return s;
    }

    /** 0-100, full at BAR_FROM_M, empty at the turn */
    static int bar(int dist) {
        return dist < 0 || dist > BAR_FROM_M ? 0 : dist * 100 / BAR_FROM_M;
    }

    /** the stock BAP function accepts the bar only for these elements */
    static boolean barAllowed(int e) {
        return e >= 3 && e <= 5 || e >= 13 && e <= 27 || e >= 32 && e <= 35;
    }

    private static final class Car implements Out {
        public boolean carGuiding() {
            return NavHandover.get().carGuiding();
        }

        public void show(final Shown s, final Shown before) {
            this.run(new Runnable() {
                public void run() {
                    ASLNavBAPAPI api = ASLNavBAPFactory.getNavBAPApi();
                    if (before == null || !s.rowKey().equals(before.rowKey())) {
                        rows(s.rows);
                    }
                    if (before == null || !s.turnTo.equals(before.turnTo) || !s.exit.equals(before.exit)) {
                        api.updateBapTurnToInfo(s.turnTo, s.exit);
                    }
                    if (before == null || !s.lanes.equals(before.lanes)) {
                        lanes(LaneRows.parse(s.lanes));
                    }
                    if (before == null || !s.road.equals(before.road)) {
                        ServiceManager.aslPropertyManager.valueChangedString(P_CURRENT_STREET, s.road);
                    }
                    if (s.dist >= 0) {
                        boolean bar = s.dist <= BAR_FROM_M && barAllowed(s.rows[0][0]);
                        api.updateBapDistanceToNextManeuver(s.dist, 0, bar, bar ? ClusterNav.bar(s.dist) : 0);
                    }
                    if (s.total >= 0 && (before == null || s.total != before.total)) {
                        api.updateBapDistanceToDestination(s.total, 255, false);
                    }
                    if (s.secs >= 0 && (before == null || s.secs != before.secs)) {
                        api.updateBapTimeToDestinationRTT((long) s.secs);
                    }
                    if (before == null) {
                        ServiceManager.aslPropertyManager.valueChangedInteger(P_GUIDANCE_STATUS, 1);
                        NavHandover.get().clusterShowsPhone(true);
                    }
                }
            });
        }

        public void clear(final boolean carGuiding) {
            this.run(new Runnable() {
                public void run() {
                    NavHandover.get().clusterShowsPhone(false);
                    if (carGuiding) {
                        return;                     // the car's own guidance has already taken these values over
                    }
                    ServiceManager.aslPropertyManager.valueChangedInteger(P_GUIDANCE_STATUS, 0);
                    rows(new int[][]{{0, 0}});
                    lanes(new LaneRows.Row[0]);
                    ASLNavBAPAPI api = ASLNavBAPFactory.getNavBAPApi();
                    api.updateBapTurnToInfo("", "");
                    api.updateBapDistanceToNextManeuver(0, 0, false, 0);
                }
            });
        }

        public void hold() {
            this.run(new Runnable() {
                public void run() {
                    NavHandover.get().holdStockText();
                }
            });
        }

        static void rows(int[][] r) {
            GenericCollector[] a = new GenericCollector[r.length];
            for (int i = 0; i < r.length; i++) {
                a[i] = new GenericCollector();
                a[i].setIntItem(0, r[i][0]);
                a[i].setIntItem(1, r[i][1]);
                a[i].setIntItem(2, 0);
                a[i].setStringItem(3, "");
            }
            ListManager.getGenericASLList(L_MANEUVER).updateList(a);
            ListManager.getGenericASLList(L_MANEUVER_2).updateList(a);
        }

        /** markings and lane kind are not known from the phone (values as sent by the upstream cluster projects) */
        static void lanes(LaneRows.Row[] r) {
            GenericCollector[] a = new GenericCollector[r.length];
            for (int i = 0; i < r.length; i++) {
                a[i] = new GenericCollector();
                a[i].setIntItem(0, r[i].direction);
                a[i].setStringItem(1, r[i].sides);
                a[i].setIntItem(2, 0);
                a[i].setIntItem(3, 0);
                a[i].setIntItem(4, 0);
                a[i].setIntItem(5, 15);
                a[i].setIntItem(6, r[i].advice);
            }
            ListManager.getGenericASLList(L_LANES).updateList(a);
        }

        private void run(final Runnable r) {
            ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
            if (ts == null) {
                return;
            }
            ts.enqueue(new Runnable() {
                public void run() {
                    try {
                        r.run();
                    } catch (Throwable t) {
                        WcarHmiBridge.log("cnav: " + t);
                    }
                }
            });
        }
    }
}
