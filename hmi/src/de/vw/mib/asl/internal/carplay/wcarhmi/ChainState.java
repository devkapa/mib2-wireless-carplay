package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * Stage H v2 (ported from the 2026-10-13 prototype, logic unchanged): merges the three producer snapshots into one view of the wireless chain.
 *  - freshness: a producer with a heartbeat is fresh while hb changed within STALE_MS; a legacy producer
 *    (no hb) is fresh while its file parses;
 *  - run id: when install.sh (src=arm) is fresh, bt/air snapshots from another run are ignored;
 *  - stage: max over fresh producers, forced to OFF when arm is fresh and says OFF (not armed / uninstalled);
 *  - errors: an err= with a seq newer than the last one seen from that producer is reported ONCE (the first
 *    snapshot of each producer is a baseline: errors that happened before stage H looked are not replayed);
 *  - derived errors: join_timeout (WIFI_SENT for JOIN_TIMEOUT_MS without JOINED) and attempt_timeout
 *    (an attempt in BT_LINK..SESSION_SETUP for ATTEMPT_CAP_MS without CONNECTED), once per attempt;
 *  - progressAt: when the merged stage last ROSE inside the current attempt (-1 when idle). The producers keep
 *    their furthest stage for the whole run, so after a failed attempt the stage stays at e.g. WIFI_SENT for
 *    the rest of the session; progressAt is what tells a live attempt from that leftover (2026-10-17).
 * Pure Java 1.3, no framework types (host-testable).
 */
public final class ChainState {
    public static final long STALE_MS = 15000L;
    public static final long JOIN_TIMEOUT_MS = 45000L;
    public static final long ATTEMPT_CAP_MS = 120000L;

    /** The merged view handed to FeedbackPolicy every poll. */
    public static final class View {
        public int stage;
        public String error;     // null = no new error this poll
        public boolean wired;    // iPhone on USB (mm-ipod running) per install.sh
        public boolean media;    // wcard_v2 reports a rendered media path
        public boolean audio;    // D-069: wcard_v2 main audio stream is playing PCM now
        public String atype = "-"; // D-069: its audioType
        public boolean alt;      // D-069: alt audio stream (nav prompts) playing PCM now
        public String alttype = "-";
        public String name = ""; // phone name from the daemon (may be empty)
        public int ui;           // D-073: the phone's requestUI count (wcard_v2 ui=)
        public String cpbt = ""; // D-074: the phone's Bluetooth address while it asked the car to drop Bluetooth
        public int nav, call, speech = -1, mscr, maud;   // D-079: the phone's modes (see StatusV2)
        public boolean anyFresh;
        public long attemptStart = -1L;
        public long progressAt = -1L;
    }

    private static final class Track {
        StatusV2 snap;
        int lastHb = -2;
        long hbChangedAt;
        boolean baselined;
        int lastErrSeq = -1;

        boolean fresh(long now) {
            if (this.snap == null) {
                return false;
            }
            if (this.snap.hb < 0) {
                return true;
            }
            return now - this.hbChangedAt < STALE_MS && now >= this.hbChangedAt;
        }

        /** @return a new error code or null. */
        String accept(StatusV2 s, long now) {
            if (s == null) {
                return null;           // incomplete write: keep the previous snapshot
            }
            if (s == StatusV2.ABSENT) {
                this.snap = null;      // file gone: the producer stopped (keep the error baseline)
                return null;
            }
            if (s.hb != this.lastHb) {
                this.lastHb = s.hb;
                this.hbChangedAt = now;
            }
            this.snap = s;
            if (!this.baselined) {
                this.baselined = true;
                this.lastErrSeq = s.seq;
                return null;
            }
            if (s.err.length() > 0 && s.seq > this.lastErrSeq) {
                this.lastErrSeq = s.seq;
                return s.err;
            }
            if (s.seq > this.lastErrSeq && s.err.length() == 0) {
                this.lastErrSeq = s.seq;
            }
            return null;
        }
    }

    private final Track arm = new Track();
    private final Track bt = new Track();
    private final Track air = new Track();
    private int lastStage;
    private long attemptStart = -1L;
    private long progressAt = -1L;
    private long wifiSentAt = -1L;
    private boolean joinReported;
    private boolean capReported;

    /** One poll. Snapshots may be null (file absent or incomplete: the previous one is kept by the caller). */
    public View update(StatusV2 armS, StatusV2 btS, StatusV2 airS, long now) {
        View v = new View();
        String e1 = this.arm.accept(armS, now);
        String e2 = this.bt.accept(btS, now);
        String e3 = this.air.accept(airS, now);
        boolean armFresh = this.arm.fresh(now);
        String run = armFresh ? this.arm.snap.run : null;
        boolean btFresh = this.bt.fresh(now) && sameRun(run, this.bt.snap);
        boolean airFresh = this.air.fresh(now) && sameRun(run, this.air.snap);
        v.anyFresh = armFresh || btFresh || airFresh;
        int st = StatusV2.OFF;
        if (btFresh && this.bt.snap.stage > st) {
            st = this.bt.snap.stage;
        }
        if (airFresh && this.air.snap.stage > st) {
            st = this.air.snap.stage;
        }
        if (armFresh) {
            if (this.arm.snap.stage == StatusV2.OFF) {
                st = StatusV2.OFF;
            } else if (this.arm.snap.stage > st) {
                st = this.arm.snap.stage;
            }
            v.wired = this.arm.snap.wired;
        }
        if (airFresh) {
            v.media = this.air.snap.media;
            v.audio = this.air.snap.audio;
            v.atype = this.air.snap.atype;
            v.alt = this.air.snap.alt;
            v.alttype = this.air.snap.alttype;
            v.name = this.air.snap.name;
            v.ui = this.air.snap.ui;
            v.cpbt = this.air.snap.cpbt;
            v.nav = this.air.snap.nav;
            v.call = this.air.snap.call;
            v.speech = this.air.snap.speech;
            v.mscr = this.air.snap.mscr;
            v.maud = this.air.snap.maud;
        }
        v.stage = st;
        // error precedence: the producer closest to the phone wins when several report in one poll
        String err = e3 != null && airFresh ? e3 : (e2 != null && btFresh ? e2 : (e1 != null && armFresh ? e1 : null));
        // attempt bookkeeping
        if (st >= StatusV2.BT_LINK && this.lastStage <= StatusV2.ARMED) {
            this.attemptStart = now;
            this.joinReported = false;
            this.capReported = false;
            this.wifiSentAt = -1L;
        }
        if (st <= StatusV2.ARMED) {
            this.attemptStart = -1L;
            this.progressAt = -1L;
            this.wifiSentAt = -1L;
        } else if (st >= StatusV2.BT_LINK && st > this.lastStage) {
            this.progressAt = now;
        }
        if (st == StatusV2.WIFI_SENT) {
            if (this.wifiSentAt < 0L) {
                this.wifiSentAt = now;
            }
        } else if (st > StatusV2.WIFI_SENT) {
            this.wifiSentAt = -1L;
        }
        if (err == null && this.wifiSentAt >= 0L && !this.joinReported && now - this.wifiSentAt >= JOIN_TIMEOUT_MS) {
            this.joinReported = true;
            err = "join_timeout";
        }
        if (err == null && this.attemptStart >= 0L && !this.capReported && st < StatusV2.CONNECTED
                && now - this.attemptStart >= ATTEMPT_CAP_MS) {
            this.capReported = true;
            err = "attempt_timeout";
        }
        v.error = err;
        v.attemptStart = this.attemptStart;
        v.progressAt = this.progressAt;
        this.lastStage = st;
        return v;
    }

    private static boolean sameRun(String run, StatusV2 s) {
        if (run == null || run.length() == 0 || s == null || s.legacy || s.run.length() == 0) {
            return true;
        }
        return run.equals(s.run);
    }
}
