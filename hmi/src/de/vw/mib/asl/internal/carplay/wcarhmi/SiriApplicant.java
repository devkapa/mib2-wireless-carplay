package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.dialogactivation.ActivationState;
import de.vw.mib.dialogactivation.SpeechDialogActivationAdmin;
import de.vw.mib.dialogactivation.internal.SpeechDialogActivationApplicantAdapter;
import de.vw.mib.genericevents.ThreadSwitchingTarget;

/**
 * D-087 (trial 38): Siri from the steering-wheel voice (PTT) key the stock way, so the VW voice-control screen no longer
 * flashes up first.
 *
 * Stock (base.jar, FACT-ARTIFACT): the car's voice control (speechgeneral.ptt) and stock CarPlay are both speech
 * applicants of the modal SpeechDialogActivationAdmin. Alone (applicants count 1) the voice control starts its dialog on
 * a PTT press (StandAloneApplicant) - what happened in our sessions, before our Siri command took over. Stock CarPlay
 * registers its SpeechApplicant while a session is connected (ASLHandler CONNECTION_ESTABLISHED registerService,
 * CONNECTION_LOST unregister); with two applicants the voice control switches to MultipleSpeechApplicants and starts
 * only on a short press release while nobody holds the lock, and stock CarPlay's KeyHandler takes the lock on a LONG
 * press (readActivationState -> changeActivationState(ACTIVE) -> requestSIRIAction(1)) and sends button up on release
 * (StopSiri, requestSIRIAction(2)); a press while its Siri is active is button down again. Stock gives the lock back when
 * the speech channels 152/153 are released or the audio source changes (forceChangeState(INACTIVE)).
 *
 * The stock applicant talks to dio_manager over DSICarplay, which has no session for us, so this is our own applicant
 * with the same behaviour, registered only while our wireless session is up (and no wired one): long press -> the lock
 * -> "K 15 2" on the input seam (wcard_v2: requestSiri buttonDown), release -> "K 15 3" (buttonUp). A short press stays
 * the car's voice control, exactly as with wired CarPlay on this car. The lock is given back when the phone's speech
 * mode ends (status speech back to -1) or after NO_SPEECH_MS without one. Marker wcarhmi.nosiri = never registered.
 */
public final class SiriApplicant extends SpeechDialogActivationApplicantAdapter {
    static final int PTT = 15;                 // KeyListener.KEY_MFW_PTT_ON
    static final int SIRI_DOWN_EDGE = 2;       // "K 15 2" -> requestSiri siriAction 2 (button down), carplay_hid.c
    static final int SIRI_UP_EDGE = 3;         // "K 15 3" -> requestSiri siriAction 3 (button up)
    static final long NO_SPEECH_MS = 20000L;   // the lock held this long without a Siri speech mode is given back

    private static SiriApplicant inst;         // the registered applicant while our session is up
    static volatile AslHmiSink.Log log;
    static volatile boolean disabled;          // wcarhmi.nosiri (bridge marker check)
    private static boolean broken;             // a LinkageError switched this off for the run

    private volatile SpeechDialogActivationAdmin admin;
    private volatile boolean active, wantDown, held, downSent, speechSeen, releasing;
    private volatile long grantedAt = -1L;
    private int lastCount = -1;
    private String lastOther = "";

    SiriApplicant() {
        super(ServiceManager.bundleContext);
    }

    private static void say(String s) {
        AslHmiSink.Log l = log;
        if (l != null) {
            l.log(s);
        } else {
            WcarHmiBridge.log(s);
        }
    }

    private static void publish(int edge) {
        InputSeam.publish(InputSeam.keyLine(PTT, edge));
    }

    private static boolean onAsl(Runnable r) {
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (ts == null) {
            return false;
        }
        ts.enqueue(r);
        return true;
    }

    /** the registered applicant, or null (host tests) */
    static SiriApplicant current() {
        return inst;
    }

    /** host tests: an applicant that takes part without the OSGi registry */
    static SiriApplicant forTest(SpeechDialogActivationAdmin a) {
        SiriApplicant s = new SiriApplicant();
        s.setAdmin(a);
        inst = s;
        return s;
    }

    static void clearForTest() {
        inst = null;
    }

    /** poll thread, once per second: registered while our session is up; the lock follows the phone's speech mode */
    static void tick(boolean sessionUp, int speech, long now, AslHmiSink.Log l) {
        log = l;
        if (broken) {
            return;
        }
        SiriApplicant s = inst;
        boolean want = sessionUp && !disabled;
        try {
            if (want && s == null) {
                final SiriApplicant n = new SiriApplicant();
                inst = n;
                onAsl(new Runnable() {
                    public void run() {
                        try {
                            n.registerService();
                            say("siri: speech applicant registered (the voice key: short press = the car's voice control, "
                                    + "press and hold = Siri, as wired CarPlay)");
                        } catch (Throwable t) {
                            say("siri: speech applicant not registered: " + t);
                        }
                    }
                });
                return;
            }
            if (!want && s != null) {
                inst = null;
                final SiriApplicant o = s;
                onAsl(new Runnable() {
                    public void run() {
                        try {
                            o.giveBack("session ended");
                            o.unregisterService();
                            say("siri: speech applicant unregistered");
                        } catch (Throwable t) {
                            say("siri: unregister failed: " + t);
                        }
                    }
                });
                return;
            }
            if (s != null && s.active && !s.releasing) {
                if (speech != -1) {
                    s.speechSeen = true;
                }
                final String why = s.speechSeen && speech == -1 && !s.held ? "Siri finished"
                        : !s.speechSeen && now - s.grantedAt > NO_SPEECH_MS ? "no Siri speech within 20 s" : null;
                if (why != null) {
                    final SiriApplicant g = s;
                    g.releasing = true;
                    if (!onAsl(new Runnable() {
                        public void run() {
                            g.giveBack(why);
                        }
                    })) {
                        g.giveBack(why);
                    }
                }
            }
        } catch (LinkageError e) {
            broken = true;
            say("siri: disabled (" + e + ")");
        }
    }

    /** KeyCapture (the HMI key thread): the PTT key's edges; without our applicant the key stays the car's */
    static void onPtt(int edge) {
        final SiriApplicant s = inst;
        if (s == null) {
            return;
        }
        if (edge == KeyCapture.EDGE_LONG_PRESSED) {
            s.held = true;
            s.wantDown = true;
            Runnable ask = new Runnable() {
                public void run() {
                    SpeechDialogActivationAdmin a = s.admin;
                    if (a == null) {
                        s.wantDown = false;
                        say("siri: no speech admin yet - the voice key stays with the car");
                        return;
                    }
                    a.changeActivationState(ActivationState.ACTIVE, s);
                }
            };
            if (!onAsl(ask)) {
                ask.run();
            }
        } else if (edge == KeyCapture.EDGE_PRESSED) {
            if (s.active) {                     // stock KeyHandler: a press while Siri is active = button down again
                s.held = true;
                s.downSent = true;
                publish(SIRI_DOWN_EDGE);
            }
        } else if (edge == KeyCapture.EDGE_RELEASED || edge == KeyCapture.EDGE_LONG_RELEASED) {
            s.held = false;
            if (s.downSent) {
                s.downSent = false;
                publish(SIRI_UP_EDGE);
            }
        }
    }

    private void giveBack(String why) {
        if (this.downSent) {
            this.downSent = false;
            publish(SIRI_UP_EDGE);
        }
        SpeechDialogActivationAdmin a = this.admin;
        if (this.active && a != null) {
            say("siri: giving the speech lock back (" + why + ")");
            a.changeActivationState(ActivationState.INACTIVE, this);
        } else {
            this.active = false;
            this.releasing = false;
        }
    }

    public void setAdmin(SpeechDialogActivationAdmin a) {
        this.admin = a;
    }

    public void updateApplicantsCount(int n) {
        if (n != this.lastCount) {
            this.lastCount = n;
            say("siri: speech applicants " + n + (n > 1 ? " (the car's voice control now waits for a short press)" : ""));
        }
    }

    public void resultChangeActivationState(boolean ok, ActivationState st) {
        if (ok && ActivationState.ACTIVE.equals(st)) {
            this.active = true;
            this.releasing = false;
            this.grantedAt = System.currentTimeMillis();
            this.speechSeen = false;
            if (this.wantDown) {
                this.wantDown = false;
                this.downSent = true;
                publish(SIRI_DOWN_EDGE);
                say("siri: speech lock granted - Siri button down");
                if (!this.held) {               // released before the grant came back: a click
                    this.downSent = false;
                    publish(SIRI_UP_EDGE);
                }
            }
        } else if (ok && ActivationState.INACTIVE.equals(st)) {
            this.active = false;
            this.releasing = false;
            say("siri: speech lock given back");
        } else {
            this.wantDown = false;
            say("siri: another voice dialog holds the speech lock - no Siri");
        }
    }

    public void cancelActivation() {
        this.active = false;
        this.releasing = false;
        if (this.downSent) {
            this.downSent = false;
            publish(SIRI_UP_EDGE);
        }
        say("siri: the car took the speech lock back (another voice dialog)");
    }

    public void updateActivationState(ActivationState st) {
        String s = String.valueOf(st);
        if (!s.equals(this.lastOther)) {
            this.lastOther = s;
            say("siri: another speech applicant is now " + s);
        }
    }

    public void resultReadActivationState(ActivationState st) {
    }

    public void cancelRequest(int n) {
    }
}
