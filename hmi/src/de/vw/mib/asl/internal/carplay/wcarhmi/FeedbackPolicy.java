package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * Stage H v2 (ported from the 2026-10-13 prototype, logic unchanged): maps the merged chain view onto the stock SMI popups.
 *
 *   stage 2..6 (BT link .. AirPlay session setup) -> Psisc "connecting" popup (2910020/2910019=2/ev 2910004),
 *                    refreshed in place on every stage advance while it is younger than REOPEN_AGE_MS,
 *                    otherwise closed (ev 2910020) and re-opened on the next allowed tick
 *   stage 7/8       -> close Psisc; with the canvas marker AND a media path: ev 2910012, then ev 2910002
 *   error           -> Psicf (ev 2910007; i18n 5452 "Connection failed. Please make sure ... unlocked.")
 *                      (D-078: an error that ends a CONNECTED session - session_lost - is a disconnect, see below)
 *   7/8 -> <=1      -> leave the canvas (ev 2910013) if entered, then Psid (ev 2910006) if our label is still
 *                      the one the HMI copied into 45776 (gate stayed idle since our last 2910004)
 *   2..6 -> <=1     -> close Psisc silently
 *
 * Facts it relies on (exact K4525 resources, see the design doc): Psisc popupinfo 609 = timeout 20000 ms,
 * timemin 2000 ms, global, close on touch/hard key; Psicf 605 = 3000/2000 ms, NOT global (home contexts
 * Mirrorlink,SmartPhoneIntegration); Psid 606 = 2000/2000 ms, global.
 * Gate: nothing is shown or closed while the stock (wired) flow may own the popups; 2 idle polls in a row needed.
 * Rate limit: at most one HMI action per MIN_ACTION_GAP_MS (= the popups' minimum display time).
 * Live only (2026-10-17, owner report "iPhone (wireless)" with nothing connecting): Psisc is OPENED only while
 *   the chain made progress within LIVE_MS. The producers keep their last stage for the whole run, so a failed
 *   attempt left WIFI_SENT behind and two things re-opened the popup on that leftover: a BT phone-name change
 *   (the label changed -> counted as a reason to open) and the gate going idle after a call or wired use
 *   (shownStage reset -> "show the current stage again"). A name change now only refreshes an OPEN popup.
 * requestUI (D-073): the phone's CarPlay "car" icon asks for the car's own UI (wcard_v2 counts it, ui=); while our
 *   canvas is shown it is left (ev 2910013, the path used on disconnect) and NOT re-entered by itself until the
 *   App-Connect key (CanvasReentry) asks for CarPlay again or the session ends - trial 27 sent it twice, unanswered.
 * Tap (D-062): a tap on the remembered phone in the App-Connect list opens Psisc with that phone's label at once,
 *   while the chain is still idle (the request goes to wcard_v2). As soon as the chain moves the stage logic owns the
 *   popup; if nothing moved within TAP_MS (= the popup's own life) the failure popup says so, once.
 * Pure Java 1.3, no framework types (host-testable).
 */
public final class FeedbackPolicy {
    public static final long POPUP_LIFE_MS = 20000L;     // popupinfo 609 timeout (Psisc closes itself)
    public static final long REOPEN_AGE_MS = 15000L;     // refresh in place only while clearly inside that life
    public static final long MIN_ACTION_GAP_MS = 2000L;  // popupinfo timemin of Psisc/Psicf/Psid
    public static final long CANVAS_STEP_MS = 1000L;     // D-078: context -> enter, one poll apart (no popup timing involved)
    public static final long HOLD_POPUP_MS = 8000L;      // D-078: keep "connecting" up this long after CONNECTED for the canvas
    public static final long NOPICTURE_MS = 6000L;       // D-079: entered on the screen hand-over, no frame since: leave
    public static final long REENTER_MS = 1500L;         // D-079: canvas not shown this long after the context: 2910002 again
    public static final long ERROR_COOLDOWN_MS = 10000L;
    public static final long STICKY_CAP_MS = 120000L;
    public static final long LIVE_MS = 30000L;           // a stage rise this recent = an attempt in progress
    public static final long TAP_MS = POPUP_LIFE_MS;     // D-062: wait this long for the chain to move after a tap
    public static final String DEFAULT_NAME = "iPhone";

    /** Switches read from SD markers by the bridge. */
    public static final class Markers {
        public boolean on;       // wcarhmi.on (and no wcarhmi.off)
        public boolean verbose;  // wcarhmi.verbose: the ${0} line carries the chain step (trial mode)
        public boolean sticky;   // wcarhmi.sticky: re-open an expired popup while the stage is unchanged
        public boolean canvas;   // wcarhmi.canvas: allow the CarPlay-canvas context switch (needs media=1)
        public boolean cptile;   // D-074 wcarhmi.cptile: stock "CarPlay active" (2910018=2) during our session
    }

    private final FeedbackSink sink;
    private final PeerNameSource btName;
    private int lastStage;
    private int shownStage = -1;
    private boolean popupOurs;
    private long openedAt;
    private long lastActionAt = -1000000L;
    private String lastLabel = "";
    private boolean labelFresh;
    private boolean canvas;
    private boolean ctxRequested;
    private String pendingError;
    private boolean pendingDisconnected;
    private long cooldownUntil = -1L;
    private int errorStage = -1;
    private long errorAttempt = -2L;     // attemptStart of the attempt whose failure was already shown
    private long connectedAt = -1L;      // D-078: when the stage first reached CONNECTED (-1 = below)
    private long enteredAt = -1L;        // D-079: when the entry (step B, 2910012) went out, -1 = not in an entry
    private boolean reEnterTried;        // D-079: the one 2910002 retry of this entry was sent
    private boolean noPicture;           // D-079: left for lack of frames - re-enter only on a decoded frame
    private int idleStreak;
    private boolean smiContext;
    private String lastAction = "none";
    private long tapAt = -1L;            // D-062: time of the last tap on our App-Connect row, -1 = none pending
    private String tapWhy;               // D-079: why the pending tap was refused (null = it just timed out)
    private int lastUi = -1;             // D-073: last seen requestUI count (-1 = not seen yet: no action on a stale count)
    private boolean heldOut;             // D-073: the phone asked for the car UI - no automatic canvas entry
    private boolean cpActive;            // D-074: we wrote 2910018 = 2 (and 2910017 = cpRow)
    private int cpRow = -1;
    private int ourRow = -1;             // D-074: our App-Connect row index (bridge, from AppConnectList)
    private int canvasShown = -1;        // D-074: display probe - 1 = context 71 with displayable 59 on screen, -1 unknown
    private int shownZero;
    private boolean seenShown;           // the probe confirmed our canvas on screen since it was entered
    private String tapLabel = "";
    private int canvasEntries;           // D-075: counts every (re-)entry of our canvas (bridge -> key-frame request)
    private boolean leftAwait;           // D-075: we left (requestUI) - a probe "shown" is stale until it read 0 once

    public FeedbackPolicy(FeedbackSink sink, PeerNameSource btName) {
        this.sink = sink;
        this.btName = btName;
    }

    /** D-079: the phone took the main screen (modesChanged resource 1 = the phone), or a frame is decoded; after a
     *  no-picture leave only a decoded frame counts */
    private boolean screenTaken(ChainState.View v) {
        return v.media || (v.mscr == 1 && !this.noPicture);
    }

    /** D-079: the tap cannot work (the car's Bluetooth app refuses car-side connects with the ignition off): fail the
     *  pending tap on the next step instead of after TAP_MS. Nothing pending: nothing to do. */
    public void tapRefused(String why, long now) {
        if (this.tapAt >= 0L) {
            this.tapAt = now - TAP_MS;
            this.tapWhy = why;
        }
    }

    /** D-062: the user tapped the remembered phone (label = its row text) at 'now'. */
    public void tap(String label, long now) {
        if (this.lastStage >= StatusV2.CONNECTED && !this.cpActive) {   // D-074: with 2910018 = 2 stock enters itself
            // D-073: already connected - the row is the way back into CarPlay after HOME/MENU or the phone's car
            // icon (this car has capacitive MENU/HOME/VOL keys and no App-Connect hard key)
            CanvasReentry.request();
        }
        this.leftAwait = false;               // D-075: the user asked for CarPlay again - follow the probe at once
        this.tapAt = now;
        this.tapLabel = label == null || label.length() == 0 ? DEFAULT_NAME + " (wireless)" : label;
        this.lastAction = "tap";
    }

    public void step(ChainState.View v, boolean gateIdle, Markers m, long now) {
        int st = v.stage;
        if (this.tapAt >= 0L && (v.progressAt >= this.tapAt || st >= StatusV2.CONNECTED)) {
            this.tapAt = -1L;   // the chain moved after the tap (or is already connected): the stage logic owns it
        }
        if (v.error != null) {
            if (this.lastStage >= StatusV2.CONNECTED && st < StatusV2.CONNECTED) {
                // D-078 (trial 31, phone Wi-Fi off): wcard_v2 reports a lost session as an error (session_lost, then
                // the same attempt's attempt_timeout). A session that was up and is gone is a disconnect - Psid, as
                // stock shows it - not "Connection failed ... unlocked" (Psicf). The attempt is marked as handled so
                // its later timeout stays quiet.
                this.pendingDisconnected = true;
                this.errorAttempt = v.attemptStart;
                this.shownStage = st;         // "connecting" again only once the chain rises (the phone rejoins)
            } else {
                this.pendingError = v.error;
            }
        }
        if (this.lastStage >= StatusV2.CONNECTED && st <= StatusV2.ARMED) {
            this.pendingDisconnected = true;
        }
        boolean attemptEnded = this.lastStage >= StatusV2.BT_LINK && this.lastStage <= StatusV2.SESSION_SETUP
                && st <= StatusV2.ARMED;
        this.lastStage = st;
        this.idleStreak = gateIdle && !v.wired ? this.idleStreak + 1 : 0;

        if (!m.on) {
            this.cpOff(now);
            if (this.popupOurs) {
                this.sink.closeConnecting();
                this.mark(now, "close-switch-off");
            }
            if (this.canvas) {
                this.sink.leaveCanvas();
                CanvasReentry.setActive(false);
                this.mark(now, "leave-canvas-switch-off");
            }
            this.reset();
            return;
        }
        if (this.idleStreak == 0) {
            // stock (wired) flow, a call or a USB iPhone: it owns the SMI popups now. Never close them.
            if (this.popupOurs) {
                this.popupOurs = false;
                this.lastAction = "yield-to-wired";
            }
            this.labelFresh = false;
            this.canvas = false;
            this.ctxRequested = false;
            this.cpActive = false;            // D-074: the wired flow writes 2910018 itself - never touch it then
            StockGate.ownCarPlay = false;     // D-075: from now on a 2 in 2910018 is the wired session's
            CanvasReentry.stockRoutes = false;
            this.pendingError = null;
            this.pendingDisconnected = false;
            this.shownStage = -1; // after the stock flow, show the current stage again once idle
            return;
        }
        if (this.idleStreak < 2) {
            return;
        }
        if (this.popupOurs && now - this.openedAt >= POPUP_LIFE_MS) {
            this.popupOurs = false; // the HMI's own 20 s timer closed it (or the user touched it earlier)
            this.lastAction = "expired";
        }
        if (now - this.lastActionAt < MIN_ACTION_GAP_MS && now >= this.lastActionAt) {
            // D-078: the second step into the CarPlay screen (enter after the context request) needs one poll, not
            // the popups' 2 s minimum display time - trial 31 sat 4 s on the App-Connect screen between the steps
            boolean enterStep = this.ctxRequested && !this.canvas && !this.heldOut && st >= StatusV2.CONNECTED
                    && m.canvas && this.screenTaken(v) && this.pendingError == null && !this.pendingDisconnected;
            if (!enterStep || now - this.lastActionAt < CANVAS_STEP_MS) {
                return;
            }
        }
        if (this.pendingError != null && v.attemptStart >= 0L && v.attemptStart == this.errorAttempt) {
            // one failure message per attempt: join_timeout (45 s) and attempt_timeout (120 s) both fire for
            // the same failed attempt; trial 18 showed "failed" and then a Psid for one attempt (2026-10-17)
            this.lastAction = "failure-already-shown:" + this.pendingError;
            this.pendingError = null;
        }
        if (this.pendingError != null) {
            if (this.cpOff(now)) {
                return;
            }
            if (this.canvas) {
                this.sink.leaveCanvas();
                CanvasReentry.setActive(false);
                this.canvas = false;
                this.ctxRequested = false;
                this.mark(now, "leave-canvas-before-error");
                return;
            }
            if (this.smiContext || !this.labelFresh) {
                this.sink.showFailed(); // Psicf; also leaves Psisc (sub 582 TT on 2910007). Not global:
                this.mark(now, "failed:" + this.pendingError); // visible only in App-Connect/MirrorLink
            } else {
                this.sink.showDisconnected(); // global Psid carries our label outside App-Connect
                this.mark(now, "failed-as-disconnected:" + this.pendingError);
            }
            this.popupOurs = false;
            this.pendingError = null;
            this.cooldownUntil = now + ERROR_COOLDOWN_MS;
            this.errorStage = st;
            this.errorAttempt = v.attemptStart;
            return;
        }
        if (this.pendingDisconnected) {
            if (this.cpOff(now)) {
                return;
            }
            if (this.canvas) {
                this.sink.leaveCanvas();
                CanvasReentry.setActive(false);
                this.canvas = false;
                this.ctxRequested = false;
                this.mark(now, "leave-canvas");
                return;
            }
            this.pendingDisconnected = false;
            if (this.labelFresh) {
                this.sink.showDisconnected();
                this.popupOurs = false;
                this.mark(now, "disconnected");
                return;
            }
        }
        boolean uiAsked = this.lastUi >= 0 && v.ui > this.lastUi;
        this.lastUi = v.ui;
        if (st < StatusV2.CONNECTED) {
            this.heldOut = false;             // a new session enters the CarPlay screen as before
        }
        if (st >= StatusV2.CONNECTED && this.connectedAt < 0L) {
            this.connectedAt = now;               // D-078: start of the popup hold for the canvas
        } else if (st < StatusV2.CONNECTED) {
            this.connectedAt = -1L;
            this.noPicture = false;               // D-079: a new session enters on the screen hand-over again
            this.enteredAt = -1L;
        }
        if (st >= StatusV2.CONNECTED) {
            this.shownStage = -1; // a later re-connect attempt (7 -> 2..6) shows the popup again
            // D-074: follow the stock display - the menu tile / our row / the App-Connect key enter the CarPlay screen
            // without us once 2910018 = 2, and HOME / MENU leave it without us
            if (this.canvasShown != 1) {
                this.leftAwait = false;
            }
            if (this.canvasShown == 1 && !this.leftAwait) {
                this.shownZero = 0;
                if (this.canvas) {
                    this.seenShown = true;
                } else if (m.canvas && v.media) {
                    this.canvas = true;
                    this.seenShown = true;
                    this.heldOut = false;
                    this.ctxRequested = false;
                    this.canvasEntries++;
                    CanvasReentry.setActive(true);
                    this.lastAction = "canvas-entered-by-hmi";
                }
            } else if (this.canvasShown == 0 && this.canvas && this.seenShown && ++this.shownZero >= 2) {
                this.canvas = false;
                this.seenShown = false;
                this.heldOut = true;          // HOME / MENU: the user went to the car's screens - no automatic return
                this.ctxRequested = false;
                CanvasReentry.setActive(false);
                this.lastAction = "canvas-left-by-hmi";
            }
            if (uiAsked) {
                this.heldOut = true;
                if (this.canvas) {
                    if (this.cpActive) {
                        this.sink.leaveToMenu();      // D-075: stock OEM-button leave -> the main menu
                    } else {
                        this.sink.leaveCanvas();
                    }
                    CanvasReentry.setActive(false);
                    this.canvas = false;
                    this.ctxRequested = false;
                    this.leftAwait = true;
                    this.mark(now, this.cpActive ? "leave-to-menu-requestUI" : "leave-canvas-requestUI");
                    return;
                }
            }
            // D-078: with the canvas the "connecting" popup stays up until the CarPlay screen replaces it (closed in the
            // enter step below), so the bare App-Connect screen never shows in between (owner, trial 31). Without the
            // canvas, held out, or no picture within HOLD_POPUP_MS: closed on CONNECTED as before.
            boolean holdPopup = m.canvas && !this.canvas && !this.heldOut
                    && this.connectedAt >= 0L && now - this.connectedAt < HOLD_POPUP_MS && now >= this.connectedAt;
            if (this.popupOurs && !holdPopup) {
                this.sink.closeConnecting();
                this.popupOurs = false;
                this.mark(now, "close-connected");
                return;
            }
            if (m.canvas && CanvasReentry.consume()) {
                // Route-B item 4: the App-Connect hard key asked to return to the CarPlay screen after the
                // user left it (HOME/back) - re-run the enter sequence (single-owner, on this tick)
                this.canvas = false;
                this.heldOut = false;
                this.ctxRequested = false;
                this.mark(now, "reenter-requested");
            }
            // D-079 (first-connect animation): iOS draws its CarPlay launch animation into the first ~35 frames, so the
            // CarPlay screen must be up when the phone takes the screen, not after the first decoded frame (trial 31:
            // entered 4.6 s after frame 1, the animation played on an invisible layer). Stock order (wired STARTED,
            // trial-16 slog): 2910017/2910018 = 2 + HMI 2910002 (step A), then 2910012 (step B, App-Connect becomes the
            // main context and with 22132 = 2 goes straight to Cm_0409 - no App-Connect menu in between).
            if (this.canvas && !this.seenShown && this.canvasShown == 0 && !this.reEnterTried && this.enteredAt >= 0L
                    && now - this.enteredAt >= REENTER_MS && now >= this.enteredAt) {
                this.sink.enterCanvas();             // step B landed on the App-Connect menu (no cptile, a race): once more
                this.reEnterTried = true;
                this.mark(now, "enter-canvas-again");
                return;
            }
            if (this.canvas && !v.media && !this.seenShown && this.enteredAt >= 0L && now - this.enteredAt >= NOPICTURE_MS
                    && now >= this.enteredAt) {
                this.sink.leaveCanvas();             // the phone took the screen but sends no picture: not a black screen
                CanvasReentry.setActive(false);
                this.canvas = false;
                this.ctxRequested = false;
                this.enteredAt = -1L;
                this.noPicture = true;
                this.mark(now, "leave-canvas-no-picture");
                return;
            }
            if (m.canvas && this.screenTaken(v) && !this.canvas && !this.heldOut) {
                if (!this.ctxRequested) {            // step A
                    this.sink.setCanvasSize();       // stage H2: full skin size before the bridge is entered
                    if (m.cptile && (!this.cpActive || (this.ourRow >= 0 && this.ourRow != this.cpRow))) {
                        this.sink.setActiveCarPlay(true, this.ourRow);
                        this.cpActive = true;
                        this.cpRow = this.ourRow;
                        CanvasReentry.stockRoutes = true;
                    }
                    if (this.popupOurs) {
                        this.sink.closeConnecting();   // D-078: the CarPlay screen replaces "connecting"
                        this.popupOurs = false;
                    }
                    this.sink.enterCanvas();
                    this.ctxRequested = true;
                    this.mark(now, "enter-canvas");
                } else {                             // step B, one poll later
                    this.sink.requestSmiContext();
                    this.canvas = true;
                    this.canvasEntries++;
                    this.seenShown = false;
                    this.shownZero = 0;
                    this.enteredAt = now;
                    this.reEnterTried = false;
                    CanvasReentry.setActive(true);
                    this.mark(now, "smi-context");
                }
                return;
            }
            if (m.cptile && m.canvas && v.media && this.canvas && (!this.cpActive || (this.ourRow >= 0 && this.ourRow != this.cpRow))) {
                this.sink.setActiveCarPlay(true, this.ourRow);
                this.cpActive = true;
                this.cpRow = this.ourRow;
                CanvasReentry.stockRoutes = true;
                this.mark(now, "cp-active");
                return;
            }
            if (!m.cptile && this.cpActive) {
                this.cpOff(now);
            }
            return;
        }
        this.ctxRequested = false;
        if (st >= StatusV2.BT_LINK) {
            if (now < this.cooldownUntil && st <= this.errorStage) {
                return;
            }
            String label = this.label(v, m, st);
            if (!this.popupOurs) {
                boolean stickyOk = m.sticky && v.attemptStart >= 0L && now - v.attemptStart < STICKY_CAP_MS;
                boolean live = v.progressAt >= 0L && now - v.progressAt < LIVE_MS && now >= v.progressAt;
                if ((live && st != this.shownStage) || stickyOk) {
                    this.sink.showConnecting(label);
                    this.popupOurs = true;
                    this.openedAt = now;
                    this.shownStage = st;
                    this.lastLabel = label;
                    this.labelFresh = true;
                    this.mark(now, "open:" + StatusV2.stageName(st));
                }
                return;
            }
            if (st != this.shownStage || !label.equals(this.lastLabel)) {
                if (now - this.openedAt < REOPEN_AGE_MS) {
                    this.sink.showConnecting(label); // copy chain refreshes 36597 in place; timer not restarted
                    this.shownStage = st;
                    this.lastLabel = label;
                    this.labelFresh = true;
                    this.mark(now, "update:" + StatusV2.stageName(st));
                } else {
                    this.sink.closeConnecting();
                    this.popupOurs = false;
                    this.shownStage = -1;
                    this.mark(now, "close-for-reopen");
                }
            }
            return;
        }
        if (this.tapAt >= 0L) {
            if (now - this.tapAt < TAP_MS && now >= this.tapAt) {
                if (!this.popupOurs) {
                    this.sink.showConnecting(this.tapLabel);
                    this.popupOurs = true;
                    this.openedAt = now;
                    this.shownStage = st;
                    this.lastLabel = this.tapLabel;
                    this.labelFresh = true;
                    this.mark(now, "open:tap");
                }
                return;   // waiting for the phone: keep the tap popup
            }
            this.tapAt = -1L;   // nothing moved within the popup's life: say so once
            this.sink.showFailed();
            this.popupOurs = false;
            this.cooldownUntil = now + ERROR_COOLDOWN_MS;
            this.errorStage = st;
            this.mark(now, "failed:" + (this.tapWhy != null ? this.tapWhy : "tap_no_phone"));
            this.tapWhy = null;
            return;
        }
        if (this.popupOurs) {
            this.sink.closeConnecting();
            this.popupOurs = false;
            this.mark(now, attemptEnded ? "close-attempt-ended" : "close-idle");
        }
        this.shownStage = -1;
    }

    String label(ChainState.View v, Markers m, int st) {
        String name = v.name;
        if (name.length() == 0 && this.btName != null) {
            name = this.btName.bluetoothPhoneName();
        }
        if (name.length() == 0) {
            name = DEFAULT_NAME;
        }
        String suffix = m.verbose ? " - " + stepWord(st) : " (wireless)";
        int room = StatusV2.MAX_NAME - suffix.length();
        if (room < 6) {
            room = 6;
        }
        if (name.length() > room) {
            name = name.substring(0, room).trim();
        }
        return name + suffix;
    }

    static String stepWord(int st) {
        switch (st) {
            case StatusV2.BT_LINK: return "Bluetooth";
            case StatusV2.AUTH_OK: return "verified";
            case StatusV2.WIFI_SENT: return "Wi-Fi sent";
            case StatusV2.JOINED: return "on Wi-Fi";
            case StatusV2.SESSION_SETUP: return "pairing";
            default: return "wireless";
        }
    }

    private void mark(long now, String what) {
        this.lastActionAt = now;
        this.lastAction = what;
    }

    /** D-074: undo 2910018/2910017 (before any leave / Psid, stock order); true when it wrote */
    private boolean cpOff(long now) {
        CanvasReentry.stockRoutes = false;
        if (!this.cpActive) {
            return false;
        }
        this.sink.setActiveCarPlay(false, -1);
        this.cpActive = false;
        this.cpRow = -1;
        this.mark(now, "cp-inactive");
        return true;
    }

    /** D-074: bridge, every poll before step: the display probe's view of our canvas (1 on screen, 0 not, -1 unknown) */
    public void setCanvasShown(int shown) {
        this.canvasShown = shown;
    }

    /** D-074: bridge, every poll: our App-Connect row index (-1 = not shown) */
    public void setOurRow(int row) {
        this.ourRow = row;
    }

    /** D-075: how often our canvas was (re-)entered; the bridge asks the receiver for a key frame on each change */
    public int canvasEntries() {
        return this.canvasEntries;
    }

    public boolean isCpActive() {
        return this.cpActive;
    }

    private void reset() {
        this.tapAt = -1L;
        this.cpActive = false;
        this.cpRow = -1;
        this.seenShown = false;
        this.shownZero = 0;
        this.heldOut = false;
        this.popupOurs = false;
        this.canvas = false;
        CanvasReentry.setActive(false);
        this.ctxRequested = false;
        this.shownStage = -1;
        this.pendingError = null;
        this.pendingDisconnected = false;
        this.labelFresh = false;
        this.connectedAt = -1L;
    }

    /** Bridge sets this every poll from a read-only reflective look at SMI AppConnectContextRequestHandler.inSMIContext. */
    public void setSmiContext(boolean inSmi) {
        this.smiContext = inSmi;
    }

    public String lastAction() {
        return this.lastAction;
    }

    public boolean isPopupOurs() {
        return this.popupOurs;
    }

    public boolean isCanvas() {
        return this.canvas;
    }
}
