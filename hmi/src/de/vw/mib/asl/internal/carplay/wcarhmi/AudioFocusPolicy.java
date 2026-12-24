package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * D-069 audio focus, pure decision logic (no framework types, host-tested in AudioFocusTest).
 * Research: research/notes/2026-10-21_WCAR_HMI_TOUCH_AUDIOFOCUS.md section 3.
 *
 * Stock wired CarPlay gets the amplifier route for media like this (K = work/decompiled/k4525-exact/src):
 *   DSICarplay.updateMainAudioType(MEDIA) -> CarPlayAudiohandling.handleAudioSourceChange(2): status(162) := 1 and
 *   requestEntertainmentConnection() = ev 1400009 {subcontext 2, context 7} to the entertainment manager
 *   (K/.../carplay/audio/CarPlayAudiohandling.java:41-51,178-180) -> EM switches context 7, sends ACTIVATE 1400003
 *   -> stock CarPlay target setAudioConnection(162) = ev 4000002 (K/.../carplay/target/ASLEventHandler.java:148-157)
 *   -> sound answer 100003 -> status(162) := 3, ACTIVATED 1400000 (K/.../carplay/target/ASLHandler.java:93-172)
 *   -> the native audio manager reports active entertainment connection 162 -> ASL 1470 := 6.
 * Every DSICarplay call on that path is behind properties.isConnected() for channel 162, which is false while only
 * our wireless session runs (no dio_manager session) - so the stage-H executor (AudioFocus) runs exactly the two
 * non-DSI statements of handleAudioSourceChange(2) and lets the stock chain do the rest.
 * Give-back = the stock autoplay statement (ev 1400025 ACTIVATE_CONTEXT with the context that was active before
 * CarPlay, K/.../carplay/common/CarPlayModeHandling.java:258-261); the EM then sends DEACTIVATE to CarPlay and the
 * stock handler releases 162 (ASLEventHandler.java:159-175).
 *
 * Two halves:
 *  - desire(...) on the stage-H poll thread: REQUEST / HOLD / RELEASE from the daemon status + gate.
 *  - decide(...) on the CarPlay target's own thread with a fresh read of the stock CarPlay state.
 */
public final class AudioFocusPolicy {
    public static final int RELEASE = 0;   // nothing of ours should hold the route
    public static final int HOLD = 1;      // keep a granted route, do not start a new request
    public static final int REQUEST = 2;   // media PCM is playing now: take the CarPlay media route

    public static final int A_NONE = 0;
    public static final int A_REQUEST = 1;      // status(162):=1 + requestEntertainmentConnection()
    public static final int A_UNLOCK = 2;       // changeVolumeLock(false) (stock: connected + device owns audio)
    public static final int A_GIVE_BACK = 3;    // changeVolumeLock(true) + ev 1400025 {previous context}
    public static final int A_FORGET = 4;       // drop ownership, touch nothing (stock owns the route now)

    public static final long RELEASE_AFTER_MS = 2000L;   // audio=0 this long -> release (owner contract)
    public static final long GRANT_TIMEOUT_MS = 15000L;  // request not granted -> forget, retry later
    public static final long RETRY_MS = 10000L;
    public static final int CTX_CARPLAY = 7;

    /** Read of the stock CarPlay target state (CarPlayGlobalProperies), taken on the CarPlay thread. */
    public static final class Stock {
        public boolean connected;       // isConnected(): a wired CarPlay session (dio_manager) is up
        public int status162;           // getCurrentSoundStatus(162): 0 none, 1 requested, 2 connecting, 3 granted
        public boolean activeEnt;       // isActiveEntertainment(): EM context 7 is the active entertainment source
        public int prevContext = -1;    // getLastEntertainmentContextForAutoplay()
    }

    // ---- poll-thread half -------------------------------------------------------------------------------------
    private long lastAudioAt = -1L;
    // D-104: music played right before a call: keep the route a while after it, so that the radio does not cut in
    // before the phone starts the music again. (No play key is sent: ours is a toggle and could pause it.)
    public static final long AFTER_CALL_MS = 15000L;
    private long lastMediaAt = -1L;
    private boolean call;            // the last audio was a call
    private boolean musicBefore;     // and music was playing up to AFTER_CALL_MS before it

    /** media/default are the AirPlay main-audio types that map to the stock media channel 162 */
    public static boolean isMedia(String atype) {
        return "media".equals(atype) || "default".equals(atype);
    }

    /**
     * @param enabled  wcarhmi.on and no wcarhmi.noaudio
     * @param gateIdle StockGate.wiredIdle(): no wired phone, no SMI activity, no internal HFP/OCU call
     */
    public int desire(boolean enabled, int stage, boolean audio, String atype, boolean gateIdle, long now) {
        if (audio) {
            this.lastAudioAt = now;
        }
        if (!enabled || stage < StatusV2.CONNECTED || !gateIdle) {
            this.lastAudioAt = -1L;
            this.lastMediaAt = -1L;
            this.call = false;
            return RELEASE;
        }
        if (audio && isMedia(atype)) {
            this.lastMediaAt = now;
            this.call = false;
            return REQUEST;
        }
        if (audio) {
            boolean c = "telephony".equals(atype);
            if (c && !this.call) {
                this.musicBefore = this.lastMediaAt >= 0L && now >= this.lastMediaAt && now - this.lastMediaAt <= AFTER_CALL_MS;
            }
            this.call = c;
            return HOLD;    // telephony/speech/alert on the main stream: never start, never drop mid-call
        }
        if (this.lastAudioAt >= 0L && now - this.lastAudioAt <= (this.call && this.musicBefore ? AFTER_CALL_MS : RELEASE_AFTER_MS) && now >= this.lastAudioAt) {
            return HOLD;
        }
        this.call = false;
        return RELEASE;
    }

    // ---- CarPlay-thread half ----------------------------------------------------------------------------------
    private boolean owned;
    private boolean granted;
    private boolean unlocked;
    private boolean suppressed;      // the user (or a stock flow) took the source away while we played
    private long requestedAt = -1L;
    private long retryAt = -1L;
    private int giveBackContext = -1;
    private String why = "";
    // D-089 (trial 39: radio picked, the phone kept playing, CarPlay never got the source back). Stock answers a source
    // change with CarPlayAudiohandling.takeMainAudio (ASLHandler.checkForSync): the phone pauses, and a play in CarPlay
    // takes the main audio back, after which stock makes CarPlay the source again.
    private volatile int takes;       // main-audio takes asked for (the poll thread writes one request per new value)
    private boolean taken;            // asked; waiting for the phone to take the main audio back
    private boolean carOwned;         // since the take the phone reported the car as the main-audio owner (maud 2)
    private boolean retook;           // the phone took it back: noted in the next request's reason

    public int decide(int desire, Stock s, long now) {
        return this.decide(desire, -1, s, now);
    }

    /** @param maud the phone's main-audio owner from its modesChanged (wcard_v2 maud=: 0 none, 1 phone, 2 car; -1 unknown) */
    public int decide(int desire, int maud, Stock s, long now) {
        if (this.taken) {
            if (maud == 2) {
                this.carOwned = true;
            } else if (maud == 1 && this.carOwned) {
                // the user played in CarPlay: the phone took the main audio back (our take allows it "anytime")
                this.taken = false;
                this.carOwned = false;
                this.suppressed = false;
                this.retook = true;
            }
        }
        if (s.connected) {
            // a wired CarPlay session owns channel 162 and the EM context now: never touch it
            if (this.owned) {
                this.clear();
                this.why = "wired CarPlay connected - stock owns the route";
                return A_FORGET;
            }
            return A_NONE;
        }
        if (this.owned) {
            boolean grantedNow = s.status162 == 3 && s.activeEnt;
            if (grantedNow && !this.granted) {
                this.granted = true;
            }
            if (desire == RELEASE) {
                if (s.status162 == 1 || s.status162 == 2) {
                    if (now - this.requestedAt < GRANT_TIMEOUT_MS && now >= this.requestedAt) {
                        this.why = "release deferred: activation in flight";
                        return A_NONE;   // let the EM handshake settle, then give back
                    }
                }
                boolean ours = s.activeEnt || s.status162 != 0;
                this.giveBackContext = s.prevContext;
                this.clear();
                if (ours) {
                    this.why = "give back (previous context " + s.prevContext + ")";
                    return A_GIVE_BACK;
                }
                this.why = "released (source already elsewhere)";
                return A_FORGET;
            }
            if (this.granted && !s.activeEnt && s.status162 != 1 && s.status162 != 2) {
                // granted earlier, now another source is active: the user picked radio/media - respect it
                this.clear();
                this.suppressed = true;
                this.takes++;
                this.taken = true;
                this.carOwned = false;
                this.why = "source taken by another context - main audio take #" + this.takes + " asks the phone to pause; "
                        + "not re-requesting until the phone takes the audio back or it stops";
                return A_FORGET;
            }
            if (!this.granted && now - this.requestedAt >= GRANT_TIMEOUT_MS && now >= this.requestedAt) {
                this.clear();
                this.retryAt = now + RETRY_MS;
                this.why = "request not granted within " + GRANT_TIMEOUT_MS + " ms (status162=" + s.status162 + ")";
                return A_FORGET;
            }
            if (this.granted && !this.unlocked) {
                this.unlocked = true;
                this.why = "granted (status162=3, active entertainment)";
                return A_UNLOCK;
            }
            return A_NONE;
        }
        if (desire == RELEASE) {
            this.suppressed = false;   // audio ended: the next play may request again
            this.taken = false;
            this.carOwned = false;
            this.retook = false;
            return A_NONE;
        }
        if (desire != REQUEST || this.suppressed || (this.retryAt >= 0L && now < this.retryAt)) {
            return A_NONE;
        }
        if (s.activeEnt && s.status162 == 3) {
            // CarPlay is already the active source (e.g. EM last mode 7 restored at start-up): adopt it
            this.owned = true;
            this.granted = true;
            this.unlocked = true;
            this.requestedAt = now;
            this.why = "adopted an already granted CarPlay route";
            return A_UNLOCK;
        }
        if (s.status162 != 0) {
            this.why = "stock status162=" + s.status162 + " - waiting";
            return A_NONE;
        }
        this.owned = true;
        this.granted = false;
        this.unlocked = false;
        this.requestedAt = now;
        this.retryAt = -1L;
        this.why = (this.retook ? "the phone took the main audio back - request" : "request") + " (prev context " + s.prevContext + ")";
        this.retook = false;
        return A_REQUEST;
    }

    private void clear() {
        this.owned = false;
        this.granted = false;
        this.unlocked = false;
        this.requestedAt = -1L;
    }

    /** D-089: main-audio takes asked for so far (read by the poll thread) */
    public int takes() {
        return this.takes;
    }

    public boolean isOwned() {
        return this.owned;
    }

    public boolean isGranted() {
        return this.granted;
    }

    /** previous EM context captured at the last A_GIVE_BACK (-1/7 = none: stock leaves CarPlay as the source) */
    public int giveBackContext() {
        return this.giveBackContext;
    }

    public static boolean validGiveBack(int ctx) {
        return ctx >= 0 && ctx != CTX_CARPLAY;
    }

    public String why() {
        return this.why;
    }

    public static String name(int desire) {
        return desire == REQUEST ? "REQUEST" : desire == HOLD ? "HOLD" : "RELEASE";
    }
}
