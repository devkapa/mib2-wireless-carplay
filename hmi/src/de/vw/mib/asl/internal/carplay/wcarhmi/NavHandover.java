package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.api.exboxm.ASLExboxmFactory;
import de.vw.mib.asl.api.exboxm.guidance.ExboxGuidanceManager;
import de.vw.mib.asl.api.exboxm.guidance.GuidanceState;
import de.vw.mib.asl.api.navigation.ASLNavigationFactory;
import de.vw.mib.asl.api.navigation.ASLNavigationServices;
import de.vw.mib.asl.api.navigation.ASLNavigationServicesListener;
import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.genericevents.ThreadSwitchingTarget;

/**
 * D-079: navigation hand-over between the phone (any CarPlay navigation app - Apple Maps, Waze, ...) and the car's own
 * navigation, as stock wired CarPlay does (FACT-ARTIFACT k4525-exact):
 *   phone guides  -> CarPlayModeHandling.handleModeChanges: ASL 2910009 ROUTE_GUIDANCE_ACTIVE = true,
 *                    navServices.stopGuidance(6 SOURCE_SMARTPHONE_INTEGRATION) when the service is up,
 *                    ExboxGuidanceManager.changeSmartphoneGuidanceStateTo(ACTIVE);
 *   phone stops   -> 2910009 = false, Exbox INACTIVE (car guidance is not restarted);
 *   car guides    -> NavigationHandler.updateGuidanceActive -> requestModeChange(nav appState true): here the request
 *                    file wcard_v2 turns into changeModes {appStateID 3, state} (tbt=1 / tbt=-1, seq bumped).
 * The phone side arrives as status nav= (wcard_v2 from modesChanged: turnByTurn entity 1 = the phone). Nothing names
 * the app. Stock only does this while its wired session is connected (isConnected), so for our wireless session it
 * never happened. Everything on the ASL thread (aslThreadSwitch); our own navigation-services handle and listener, as
 * carplay.target.HsmTarget makes its own (getASLNavigationServices(listener)). Opt-out marker wcarhmi.nonav.
 */
final class NavHandover implements ASLNavigationServicesListener {
    static final int P_ROUTE_GUIDANCE_ACTIVE = 2910009;
    static final int SOURCE_SMARTPHONE_INTEGRATION = 6;
    static final long OWN_STOP_MS = 5000L;     // the guidance-off our own stopGuidance causes is not a car request
    static String REQ = "/dev/shmem/wcar_nav.req";
    static boolean ENABLED = true;             // host tests switch the ASL side off

    private static NavHandover inst;
    private ASLNavigationServices nav;         // ASL thread only
    private boolean wantPhone;                 // poller: the phone guides (applied on the ASL thread)
    private boolean applied;                   // ASL: 2910009 = true / car guidance stopped by us
    private boolean clusterShown;              // D-097: ClusterNav draws the phone's route on the cluster
    private boolean ours;                      // poller: our wireless session is up
    private boolean carGuiding;
    private long ownStopAt = -1L;
    private int seq;
    private long initTriedAt = -1000000L;      // getASLNavigationServices retried at most every 30 s
    private AslHmiSink.Log log;

    private NavHandover() {
    }

    static synchronized NavHandover get() {
        if (inst == null) {
            inst = new NavHandover();
        }
        return inst;
    }

    /** poller: ours = our session up and the stock gate idle; navOwner = status nav= (1 = the phone guides) */
    void tick(boolean ours, int navOwner, AslHmiSink.Log l) {
        boolean phone = ours && navOwner == 1;
        boolean change;
        synchronized (this) {
            this.log = l;
            this.ours = ours;
            change = phone != this.wantPhone;
            this.wantPhone = phone;
        }
        long now = System.currentTimeMillis();
        boolean init = ENABLED && this.nav == null && (now - this.initTriedAt >= 30000L || now < this.initTriedAt);
        if (init) {
            this.initTriedAt = now;
        }
        if (change || init) {
            this.enqueue();
        }
    }

    private void enqueue() {
        if (!ENABLED) {
            this.applyOnAslThread();
            return;
        }
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (ts == null) {
            return;
        }
        try {
            ts.enqueue(new Runnable() {
                public void run() {
                    NavHandover.this.applyOnAslThread();
                }
            });
        } catch (Throwable t) {
            // never into the poller
        }
    }

    private void applyOnAslThread() {
        boolean want;
        synchronized (this) {
            want = this.wantPhone;
        }
        try {
            if (ENABLED && this.nav == null) {
                this.nav = ASLNavigationFactory.getNavigationApi().getASLNavigationServices(this);
            }
            if (want == this.applied) {
                return;
            }
            this.applied = want;
            if (ENABLED) {
                ServiceManager.aslPropertyManager.valueChangedBoolean(P_ROUTE_GUIDANCE_ACTIVE, want && !this.shown());
            }
            if (want) {
                boolean stopped = false;
                if (ENABLED && this.nav != null && this.nav.isServiceAvailable() && this.nav.isGuidanceActive()) {
                    synchronized (this) {
                        this.ownStopAt = System.currentTimeMillis();
                    }
                    this.nav.stopGuidance(SOURCE_SMARTPHONE_INTEGRATION);
                    stopped = true;
                }
                this.exbox(GuidanceState.ACTIVE);
                this.say("nav: the phone guides (CarPlay navigation app) - 2910009 = true"
                        + (stopped ? ", the car's guidance stopped (stopGuidance 6)" : ", the car was not guiding"));
            } else {
                this.exbox(GuidanceState.INACTIVE);
                this.say("nav: the phone stopped guiding - 2910009 = false");
            }
        } catch (LinkageError e) {
            this.say("nav: disabled (" + e + ")");
            ENABLED = false;
        } catch (Throwable t) {
            this.say("nav: " + t);
        }
    }

    private synchronized boolean shown() {
        return this.clusterShown;
    }

    synchronized boolean carGuiding() {
        return this.carGuiding;
    }

    /** D-097, ASL thread: with 2910009 the cluster only says "navigation on the mobile device" (BAP InfoStates 6), so it is
     *  false while the phone's own directions are drawn there and true again when they are withdrawn */
    void clusterShowsPhone(boolean on) {
        synchronized (this) {
            this.clusterShown = on;
        }
        if (ENABLED && this.applied) {
            ServiceManager.aslPropertyManager.valueChangedBoolean(P_ROUTE_GUIDANCE_ACTIVE, !on);
        }
    }

    /** D-101, ASL thread: the same for a stock session. Never set true again here: stock does that itself, and false when
     *  the phone stops guiding */
    void holdStockText() {
        if (ENABLED && !this.applied && this.shown()) {
            ServiceManager.aslPropertyManager.valueChangedBoolean(P_ROUTE_GUIDANCE_ACTIVE, false);
        }
    }

    private void exbox(GuidanceState s) {
        if (!ENABLED) {
            return;
        }
        try {
            ExboxGuidanceManager m = ASLExboxmFactory.getExboxmApi().getExboxGuidanceManager();
            if (m != null) {
                m.changeSmartphoneGuidanceStateTo(s);
            }
        } catch (Throwable t) {
            // no external box on this car: nothing to tell
        }
    }

    /** ASLNavigationServicesListener: the car's own route guidance started or ended */
    public void updateGuidanceActive(boolean active) {
        boolean live, echo;
        int n;
        synchronized (this) {
            if (active == this.carGuiding) {
                return;
            }
            this.carGuiding = active;
            live = this.ours;
            long now = System.currentTimeMillis();
            echo = !active && this.ownStopAt >= 0L && now - this.ownStopAt < OWN_STOP_MS && now >= this.ownStopAt;
            if (live && !echo) {
                this.seq++;
            }
            n = this.seq;
        }
        // the file always carries the car's state (wcard_v2's /info at the next session start); a new seq only while our
        // session is up and the change is not the echo of our own stopGuidance - that one becomes a changeModes
        WcarHmiBridge.writeSmall(REQ, "tbt=" + (active ? "1" : "-1") + "\nseq=" + n + "\n");
        if (live && !echo) {
            this.say("nav: the car's navigation " + (active ? "started guiding - asking the phone for turn-by-turn"
                    : "stopped - turn-by-turn given back") + " (request #" + n + ")");
        }
    }

    public void updateServiceAvailable(boolean available) {
    }

    public void importContactResult(int r) {
    }

    public void updateContactCapacity(int c) {
    }

    private void say(String s) {
        AslHmiSink.Log l = this.log;
        if (l != null) {
            l.log(s);
        } else {
            WcarHmiBridge.log(s);
        }
    }

    /** host test */
    synchronized boolean applied() {
        return this.applied;
    }
}
