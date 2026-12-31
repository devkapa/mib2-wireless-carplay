package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.asl.internal.carplay.audio.CarPlayAudiohandling;
import de.vw.mib.asl.api.carplay.ASLCarPlayFactory;
import de.vw.mib.asl.internal.carplay.api.impl.ASLCarplayServicesImpl;
import de.vw.mib.asl.internal.carplay.common.CarPlayGlobalProperies;
import de.vw.mib.asl.internal.carplay.target.HsmTarget;
import de.vw.mib.bap.mqbab2.common.api.APIFactory;
import de.vw.mib.genericevents.AbstractTarget;
import de.vw.mib.genericevents.EventGeneric;
import java.lang.reflect.Field;
import java.util.Hashtable;
import org.dsi.ifc.carplay.CallState;
import org.dsi.ifc.carplay.TelephonyState;

/**
 * D-069 audio focus executor (car side of AudioFocusPolicy + AudioChannelPolicy). Runs on the stock CarPlay target's
 * own task thread: a small AbstractTarget is registered on that task (same pattern as CanvasInput, D-051) and switched
 * to with triggerMe(EV_TICK), so the stock CarPlayGlobalProperies / CarPlayAudiohandling objects are only touched from
 * the thread that owns them, and the sound answers to our own channel requests come back to this target.
 *
 * Inert until wcard_v2 reports PCM: nothing is registered, read or sent until enabled && (audio=1 || alt=1) was seen
 * once (no daemon, no session, idle streams, wired phone, internal call, wcarhmi.noaudio or no wcarhmi.on = nothing).
 * What it does when armed (stock methods/events only, never a DSICarplay call, never ASL 1470 / 2910018):
 *   MEDIA (atype media|default, channel 162 via the entertainment manager, AudioFocusPolicy):
 *     request  : properties.setCurrentSoundStatus(162, 1); audiohandling.requestEntertainmentConnection()
 *     granted  : audiohandling.changeVolumeLock(false)
 *     give back: audiohandling.changeVolumeLock(true); ev 1400025 ACTIVATE_CONTEXT {previous context} from the CarPlay target
 *   ALT (alt=1, nav prompts)          : audiohandling.setAudioConnection(155, true) / releaseAudioConnection(155, true)
 *   ALERT (atype alert)               : audiohandling.setAudioConnection(ringtone, false) / releaseAudioConnection(ringtone, false)
 *                                       (none when the ringtone connection is 151 or unknown)
 *   TEL (atype telephony) 151+163, SPEECH (atype speechRecognition) 152+153: own ev 4000002 / 4000004 (see AudioChannelPolicy)
 * On-car evidence: every change of the stock view (connected, status of 162/155/151/163/152/153/ringtone, activeEnt,
 * prev context, volume lock, ASL 1470 via the BAP sound API, SMI connection type) and every sound answer to our own
 * requests is logged to the RAM log ("audio: ...").
 */
final class AudioFocus extends AbstractTarget {
    static final int EV_TICK = 100169;
    static final int EV_SET_ANSWER = 100171;          // our sender event ids: the sound target answers to them
    static final int EV_RELEASE_ANSWER = 100172;
    static final int EV_SET_CONNECTION = 4000002;     // ASL_SOUND_SET_CONNECTION
    static final int EV_RELEASE_CONNECTION = 4000004; // ASL_SOUND_RELEASE_CONNECTION
    static final int EV_ACTIVATE_CONTEXT = 1400025;   // ASLEntertainmentmanagerServiceIds.ACTIVATE_CONTEXT
    static final long AUX_RELEASE_MS = 2000L;
    static final long ALT_RELEASE_MS = 500L;          // the daemon's alt=1 already spans the last second

    private static volatile Object hsm;               // the stock CarPlay HsmTarget (CanvasInput.maybeStart)
    private static AudioFocus instance;
    private static boolean failed;
    private static boolean noTargetSaid;
    private String lastCalls = "";                    // D-097
    private static volatile Snapshot snap = new Snapshot();
    private static volatile boolean pending;
    private static AslHmiSink.Log log;
    private static volatile boolean altOpen;          // D-133: the car's channel for alerts is open and ours

    /** poll-thread inputs, handed over as one immutable object */
    static final class Snapshot {
        int mediaDesire = AudioFocusPolicy.RELEASE;
        boolean enabled;     // on, no noaudio, stage >= 7, gate idle
        boolean audio;
        String atype = "-";
        boolean alt;
        int maud = -1;       // D-089: the phone's main-audio owner (wcard_v2 maud=)
        boolean commEnabled; // D-090: on, our session up (>= CONNECTED), gate idle, no cable, no wcarhmi.nocomm
        CommFeed.Comm comm;  // D-090: the phone's carrier + signal (null = no file)
    }

    private final HsmTarget target;
    private final AudioFocusPolicy media = new AudioFocusPolicy();
    private AudioChannelPolicy alt, alert, tel, speech;
    private String lastView = "";
    private boolean linked;
    private String lastFail = "";
    private long lastFailAt;
    private String lastComm = "";     // D-090: the telephony state last handed to the stock properties ("" = none of ours)

    private AudioFocus(HsmTarget t) throws Exception {
        super(t.getMainObject());
        this.target = t;
        String task = this.getEventDispatcher().getTaskId(t.getTargetId());
        this.getEventDispatcher().registerTarget(this, task);
    }

    public int getClassifier() {
        return 0x5743;   // 'WC' (as CanvasInput), never the radio tagging 1/128
    }

    public int getSubClassifier() {
        return 0x62;
    }

    /** CanvasInput.maybeStart hands over the stock CarPlay HsmTarget (always, independent of the touch marker). */
    static void setCarPlayTarget(Object t) {
        if (t instanceof HsmTarget) {
            hsm = t;
        }
    }

    /** D-072 DisplayProbe: the stock CarPlay HsmTarget handed over by CanvasInput.maybeStart, or null (read-only use). */
    static Object carPlayTarget() {
        return hsm;
    }

    /** poll thread, once per second */
    static synchronized void tick(int mediaDesire, boolean enabled, boolean audio, String atype, boolean altOn, int maud,
                                  boolean commEnabled, CommFeed.Comm comm, AslHmiSink.Log l) {
        log = l;
        Snapshot s = new Snapshot();
        s.maud = maud;
        s.commEnabled = commEnabled;
        s.comm = comm;
        s.mediaDesire = mediaDesire;
        s.enabled = enabled;
        s.audio = audio;
        s.atype = atype == null ? "-" : atype;
        s.alt = altOn;
        deliver(s);
    }

    /**
     * D-133, poll thread, ten times a second in a session: an alert (Waze) is often shorter than the one-second poll. Its
     * announcement goes to the CarPlay task at once, and again until the car has opened the channel.
     * @return what wcard_v2 is told: "1" open, "0" not yet (it holds the sound back), "-" we do not open one
     */
    static synchronized String altLook(boolean altOn) {
        Snapshot o = snap;
        if (failed || !o.enabled) {
            return "-";
        }
        if (o.alt != altOn || altOn && !altOpen) {
            Snapshot s = new Snapshot();
            s.maud = o.maud;
            s.commEnabled = o.commEnabled;
            s.comm = o.comm;
            s.mediaDesire = o.mediaDesire;
            s.enabled = true;
            s.audio = o.audio;
            s.atype = o.atype;
            s.alt = altOn;
            deliver(s);
        }
        return altOpen ? "1" : "0";
    }

    private static void deliver(Snapshot s) {
        boolean enabled = s.enabled, audio = s.audio, altOn = s.alt, commEnabled = s.commEnabled;
        CommFeed.Comm comm = s.comm;
        snap = s;
        if (failed) {
            return;
        }
        if (instance == null) {
            boolean commWanted = commEnabled && comm != null && comm.live || WcarTel.calls().length > 0;
            if (!(enabled && (audio || altOn)) && !commWanted) {
                return;   // inert: nothing registered until PCM plays (or, D-090, the phone's network arrives) in a session
            }
            Object t = hsm;
            if (t == null) {
                if (!noTargetSaid) {
                    noTargetSaid = true;
                    say("audio: CarPlay target not known yet (CanvasInput.maybeStart has not handed it over)");
                }
                return;
            }
            try {
                instance = new AudioFocus((HsmTarget) t);
                say("audio: focus executor registered on the CarPlay task");
            } catch (Throwable e) {
                failed = true;
                say("audio: executor not started: " + e);
                return;
            }
        }
        if (!pending) {
            pending = true;
            try {
                instance.triggerMe(EV_TICK);
            } catch (Throwable e) {
                pending = false;
                say("audio: tick not delivered: " + e);
            }
        }
    }

    /** D-089: main-audio takes the media policy asked for (0 before the executor exists) */
    static int takes() {
        AudioFocus i = instance;
        return i == null ? 0 : i.media.takes();
    }

    public void gotEvent(EventGeneric e) throws Exception {
        int id = e.getReceiverEventId();
        try {
            if (id == EV_TICK) {
                pending = false;
                this.onCarPlayThread(snap, System.currentTimeMillis());
            } else if (id == EV_SET_ANSWER || id == EV_RELEASE_ANSWER) {
                say("audio: sound answer " + (id == EV_SET_ANSWER ? "SET" : "RELEASE") + " channel=" + e.getInt(0)
                        + " result=" + e.getResult());
            }
        } catch (Throwable t) {
            say("audio: event " + id + " failed: " + where(t));
        }
    }

    /** D-125: the exception with its first frames; trial 46 logged 464 times a bare NullPointerException */
    static String where(Throwable t) {
        java.io.StringWriter w = new java.io.StringWriter();
        t.printStackTrace(new java.io.PrintWriter(w, true));
        String s = w.toString();
        StringBuffer b = new StringBuffer();
        int lines = 0;
        for (int i = 0; i < s.length() && lines < 9; i++) {
            char c = s.charAt(i);
            if (c == '\n') {
                lines++;
                b.append(' ');
            } else if (c >= ' ') {
                b.append(c);
            }
        }
        return b.toString();
    }

    private void onCarPlayThread(Snapshot in, long now) throws Exception {
        CarPlayGlobalProperies p = (CarPlayGlobalProperies) field(this.target, "properties");
        CarPlayAudiohandling a = (CarPlayAudiohandling) field(this.target, "audiohandling");
        if (p == null || a == null) {
            say("audio: stock CarPlay objects absent");
            return;
        }
        this.clusterLink(p);
        int ring = p.getRingtoneConnection();
        if (this.alt == null) {
            this.alt = new AudioChannelPolicy("ALT", new int[]{155}, true, ALT_RELEASE_MS);
            // ringtone == 151 would pair with 163 in the stock answer path (DSI) and overlap TEL: no alert route then
            this.alert = new AudioChannelPolicy("ALERT", ring > 0 && ring != 151 ? new int[]{ring} : new int[0], true,
                    AUX_RELEASE_MS);
            this.tel = new AudioChannelPolicy("TEL", new int[]{151, 163}, false, AUX_RELEASE_MS);
            this.speech = new AudioChannelPolicy("SPEECH", new int[]{152, 153}, false, AUX_RELEASE_MS);
        }
        AudioFocusPolicy.Stock s = new AudioFocusPolicy.Stock();
        s.connected = p.isConnected();
        s.status162 = p.getCurrentSoundStatus(162);
        s.activeEnt = p.isActiveEntertainment();
        s.prevContext = p.getLastEntertainmentContextForAutoplay();
        String view = "connected=" + (s.connected ? 1 : 0) + " st162=" + s.status162 + " st155=" + p.getCurrentSoundStatus(155)
                + " st151=" + p.getCurrentSoundStatus(151) + " st163=" + p.getCurrentSoundStatus(163)
                + " st152=" + p.getCurrentSoundStatus(152) + " st153=" + p.getCurrentSoundStatus(153)
                + " ring=" + ring + (ring > 0 ? "/" + p.getCurrentSoundStatus(ring) : "")
                + " activeEnt=" + (s.activeEnt ? 1 : 0) + " prev=" + s.prevContext + " volLock=" + (p.isVolumeLock() ? 1 : 0)
                + " asl1470=" + audioComponent() + " smiType=" + smiType()
                + " | in: media=" + AudioFocusPolicy.name(in.mediaDesire) + " en=" + (in.enabled ? 1 : 0)
                + " audio=" + (in.audio ? 1 : 0) + " atype=" + in.atype + " alt=" + (in.alt ? 1 : 0);
        if (!view.equals(this.lastView)) {
            say("audio: stock " + view);
            this.lastView = view;
        }
        // ---- main media: channel 162 through the entertainment manager
        int act = this.media.decide(in.mediaDesire, in.maud, s, now);
        if (act != AudioFocusPolicy.A_NONE) {
            say("audio: MEDIA action " + act + " - " + this.media.why());
        }
        if (act == AudioFocusPolicy.A_REQUEST) {
            // == CarPlayAudiohandling.handleAudioSourceChange(2, ..) lines 178-180 without any DSI call
            p.setCurrentSoundStatus(162, 1);
            a.requestEntertainmentConnection();
        } else if (act == AudioFocusPolicy.A_UNLOCK) {
            a.changeVolumeLock(false);     // ASLHandler.java:162-163 (connected, device owns audio)
        } else if (act == AudioFocusPolicy.A_GIVE_BACK) {
            a.changeVolumeLock(true);      // ASLHandler.java:168 / :246-247 (stock state without a phone)
            int ctx = this.media.giveBackContext();
            if (AudioFocusPolicy.validGiveBack(ctx)) {
                EventGeneric ev = ServiceManager.mGenericEventFactory.newEvent(EV_ACTIVATE_CONTEXT);
                ev.setInt(0, ctx);
                this.target.sendSafe(ev);  // == CarPlayModeHandling.java:258-261 (stock autoplay give-back)
                say("audio: ACTIVATE_CONTEXT " + ctx + " sent");
            } else {
                say("audio: no previous context known - CarPlay stays the (silent) source, as stock");
            }
        }
        // D-125: what the cluster shows must never keep the sound routes below from running
        try {
            this.network(p, in, s.connected);
        } catch (Throwable t) {
            this.complain("cluster: network", t);
        }
        try {
            this.calls(p, s.connected);
        } catch (Throwable t) {
            this.complain("tel: calls", t);
        }
        // ---- alt + the non-media main types
        String t = in.atype;
        this.channel(this.alt, in.enabled, in.alt, s.connected, p, a, now);
        altOpen = this.alt.isHeld() && p.getCurrentSoundStatus(155) == 3;
        this.channel(this.alert, in.enabled, in.audio && "alert".equals(t), s.connected, p, a, now);
        this.channel(this.tel, in.enabled, in.audio && "telephony".equals(t), s.connected, p, a, now);
        this.channel(this.speech, in.enabled, in.audio && "speechRecognition".equals(t), s.connected, p, a, now);
    }

    /**
     * D-125: the stock target connects itself to the cluster's phone functions in initializeDSI(), which runs when
     * dio_manager offers DSICarplay - only once a phone has been on the cable. In a purely wireless drive that link was
     * missing (trial 46: a NullPointerException every second; no network, no calls, no call sound). Same three calls here;
     * stock repeats them when a cable comes.
     */
    private void clusterLink(CarPlayGlobalProperies p) {
        if (this.linked || this.target.getClusterService() != null) {
            return;
        }
        this.linked = true;
        try {
            ASLCarplayServicesImpl c = (ASLCarplayServicesImpl) ASLCarPlayFactory.getCarPlayApi().getServices();
            Field f = this.target.getClass().getDeclaredField("clusterService");
            f.setAccessible(true);
            c.setTarget(this.target);
            f.set(this.target, c);
            c.setGlobalProperties(p);
            c.sendCarplayActiveUpdate();       // setGlobalProperties told the listeners "active"; the truth is p.isConnected()
            say("cluster: phone functions linked (no cable session yet in this drive)");
        } catch (Throwable t) {
            this.complain("cluster: link", t);
        }
    }

    /** each kind of failure once with its place, then every minute */
    private void complain(String what, Throwable t) {
        long now = System.currentTimeMillis();
        if (!what.equals(this.lastFail) || now - this.lastFailAt > 60000L || now < this.lastFailAt) {
            this.lastFail = what;
            this.lastFailAt = now;
            say(what + " failed: " + where(t));
        }
    }

    private void network(CarPlayGlobalProperies p, Snapshot in, boolean connected) {
        // ---- D-090: the phone's carrier + signal -> the stock telephony state the cluster's phone screen reads
        //      (== DSIHandler.handleUpdateTelephonyState; both setters notify the cluster service themselves)
        CommFeed.Comm cm = in.comm;
        String key = !connected && in.commEnabled && cm != null ? cm.key() : "";
        if (connected) {
            this.lastComm = "";            // a wired session: dio_manager owns the telephony state, never touch it
        } else if (!key.equals(this.lastComm)) {
            if (key.length() > 0) {
                p.setCurrentTelephonyState(new TelephonyState(CommFeed.signal(cm), cm.reg, cm.airplane, cm.carrier));
                p.setTelephonyStateValid(true);
                say("cluster: network " + WcarHmiBridge.red(cm.carrier) + " signal " + CommFeed.signal(cm) + "/5 reg " + cm.reg
                        + (cm.airplane ? " airplane" : "") + " -> stock telephony state");
            } else {
                p.setTelephonyStateValid(false);
                p.setCurrentTelephonyState(new TelephonyState());
                say("cluster: network cleared (session over, no data or stage H off)");
            }
            this.lastComm = key;
        }
    }

    private void calls(CarPlayGlobalProperies p, boolean connected) {
        // ---- D-097: the phone's calls -> the stock call table the cluster's phone screen reads
        //      (== DSIHandler.handledsiUpdateCallState without its "a car call is running" disconnect)
        WcarTel.Call[] calls = connected ? new WcarTel.Call[0] : WcarTel.calls();
        String ck = WcarTel.key(calls);
        if (connected) {
            this.lastCalls = "";
        } else if (!ck.equals(this.lastCalls)) {
            Hashtable h = new Hashtable();
            for (int i = 0; i < calls.length; i++) {
                WcarTel.Call c = calls[i];
                h.put(c.uuid, new CallState(c.number, c.name, c.dsiStatus(), c.dsiDirection(), c.uuid));
            }
            p.setCurrentCallStates(h);
            this.target.getClusterService().sendCallStatesUpdate();
            this.lastCalls = ck;
            say("tel: " + calls.length + " call(s) -> cluster" + (calls.length > 0 ? ", first status " + calls[0].status : ""));
        }
    }

    private void channel(AudioChannelPolicy c, boolean enabled, boolean want, boolean connected,
                         CarPlayGlobalProperies p, CarPlayAudiohandling a, long now) {
        boolean busy = false;
        for (int i = 0; i < c.channels.length; i++) {
            if (p.getCurrentSoundStatus(c.channels[i]) != 0) {
                busy = true;
            }
        }
        int act = c.step(enabled, want, connected, busy, now);
        if (act == AudioChannelPolicy.NONE) {
            return;
        }
        say("audio: " + c.name + " " + AudioChannelPolicy.actionName(act) + (c.viaStock ? " (stock)" : " (own)"));
        if (act == AudioChannelPolicy.FORGET) {
            return;
        }
        for (int i = 0; i < c.channels.length; i++) {
            int ch = c.channels[i];
            if (c.viaStock) {
                if (act == AudioChannelPolicy.SET) {
                    a.setAudioConnection(ch, ch == 155);      // DSIHandler.java:83-85 (duck) / handleAudioSourceChange(1)
                } else {
                    a.releaseAudioConnection(ch, ch == 155);  // DSIHandler.java:87-89 (unduck)
                }
            } else {
                EventGeneric ev = ServiceManager.mGenericEventFactory.newEvent(
                        act == AudioChannelPolicy.SET ? EV_SET_CONNECTION : EV_RELEASE_CONNECTION);
                ev.setInt(0, ch);
                ev.setSenderEventId(act == AudioChannelPolicy.SET ? EV_SET_ANSWER : EV_RELEASE_ANSWER);
                this.sendSafe(ev);   // same event content as CarPlayAudiohandling.setAudioConnection/releaseAudioConnection
            }
        }
    }

    private static Object field(Object o, String name) throws Exception {
        Field f = o.getClass().getDeclaredField(name);
        f.setAccessible(true);
        return f.get(o);
    }

    private static String audioComponent() {
        try {
            return String.valueOf(APIFactory.getAPIFactory().getSoundService().getCurrentAudioComponent());
        } catch (Throwable t) {
            return "?";
        }
    }

    private static String smiType() {
        try {
            return String.valueOf(APIFactory.getAPIFactory().getSmartphoneIntegrationService().getSmarphoneIntegrationActiveConnectionType());
        } catch (Throwable t) {
            return "?";
        }
    }

    private static void say(String s) {
        AslHmiSink.Log l = log;
        if (l != null) {
            l.log(s);
        } else {
            WcarHmiBridge.log(s);
        }
    }
}
