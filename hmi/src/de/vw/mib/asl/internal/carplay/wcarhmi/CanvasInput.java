package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.internal.carplay.target.HsmTarget;
import de.vw.mib.genericevents.AbstractTarget;
import de.vw.mib.genericevents.EventGeneric;
import java.io.File;
import java.io.FileInputStream;

/**
 * Route-B item 1 (touch/rotary capture). The stock SMI state machine fires observers 1076641834 (touch) and
 * 1076641835 (rotary) from the Cm_0409 canvas only through internal transitions guarded by guard 18 =
 * getInteger(18985) == 6 && getInteger(22132) != 0 (HMI 18985 <- ASL 1470 CURRENT_AUDIO_COMPONENT, 6 = active
 * entertainment connection 156/162/167/240; HMI 22132 <- ASL 2910018 CURRENT_ACTIVE_CONNECTION_METHOD;
 * SmartPhoneIntegrationActivity.java:747-748, 1890-1937). It is NOT a "canvas-not-dimmed" guard (corrected
 * 2026-10-21). 2910018 is written only by the SMI DSI flow of a wired session, so during a wireless-only session these
 * observers never fire: D-069 delivers canvas touches through the DefaultCanvasController shadow -> CanvasTouch
 * instead. This observer stays as the fallback (and for rotary if guard 18 ever holds); once the shadow is live it
 * forwards nothing, so a touch is never sent twice. It is a stock AbstractTarget observer (donor pattern
 * radio/tagging/TaggingTarget), NON-consuming. Forwarded x/y are canvas-local pixels (0..W).
 *
 * maybeStart also hands the stock CarPlay HsmTarget to the D-069 audio-focus executor (AudioFocus), independent of
 * the touch markers.
 *
 * D-086 (trial 37): this class must be public. CarPlayMetaLog (package metalog) calls maybeStart through
 * Class.forName(...).getMethod(...).invoke(...), and reflection refuses a public member of a package-private class
 * from another package (IllegalAccessException, logged only to the stage-G carplaymeta.log). So AudioFocus never got
 * the target: trial 37 played 30 MB of decoded music into the CarPlay output while the car stayed on the radio
 * ("audio: CarPlay target not known yet"), and the display probe read -1 for every CarPlay field. With the class
 * public the hand-over runs; the observer itself becomes opt-in (wcarhmi.touch), because once our audio focus gives
 * the car's audio to CarPlay (ASL 1470 = 6) guard 18 opens and the stock observer would fire for the first time.
 */
public final class CanvasInput extends AbstractTarget {
    /* ARMED BY DEFAULT (D-051): static RE shows targets register by an auto-assigned id (not keyed by
     * classifier) and observer events go per-subscribed-service-id to each observer, so our canvas-input
     * observer cannot evict/misroute the stock radio tagging target (which observes different ids; we use
     * a classifier != its 1/128). Opt OUT with wcarhmi.notouch. wcarhmi.touch (optional) only sets a
     * classifier override "<cls> <sub>". */
    static final String[] MARK = {"/fs/sda0/wcarhmi.touch", "/net/mmx/fs/sda0/wcarhmi.touch", "/mnt/app/eso/hmi/lsd/jars/wcarhmi.touch"};
    static final String[] OFF = {"/fs/sda0/wcarhmi.notouch", "/net/mmx/fs/sda0/wcarhmi.notouch", "/mnt/app/eso/hmi/lsd/jars/wcarhmi.notouch"};
    static final int OBS_TOUCH = 1076641834;
    static final int OBS_ROTARY = 1076641835;
    private static boolean started;
    private final int clsf, subclsf;

    private CanvasInput(HsmTarget t, int clsf, int subclsf) throws Exception {
        super(t.getMainObject());
        this.clsf = clsf;
        this.subclsf = subclsf;
        String task = this.getEventDispatcher().getTaskId(t.getTargetId());
        this.getEventDispatcher().registerTarget(this, task);
    }

    public int getClassifier() {
        return this.clsf;
    }

    public int getSubClassifier() {
        return this.subclsf;
    }

    public void gotEvent(EventGeneric e) throws Exception {
        int id = e.getReceiverEventId();
        if (id == 8) {
            this.addObserver(OBS_TOUCH);
            this.addObserver(OBS_ROTARY);
            return;
        }
        if (id == 9) {
            this.removeObserver(OBS_TOUCH);
            this.removeObserver(OBS_ROTARY);
            return;
        }
        if (!CanvasReentry.isActive() || (id == OBS_TOUCH && CanvasTouch.shadowLive)) {
            return;   // only mirror while our CarPlay canvas is the shown screen; the D-069 shadow owns touches
        }
        try {
            if (id == OBS_TOUCH) {
                onTouch(e.getInt(0), e.getInt(1), e.getInt(3));
            } else if (id == OBS_ROTARY) {
                onRotary(e.getInt(0));
            }
        } catch (Throwable t) {
            // never let a capture error reach the dispatcher
        }
    }

    /** map a canvas-local touch (x,y 0..W, released flag) to a seam T line. Static for host testing. */
    static void onTouch(int x, int y, int released) {
        /* InputSeam.touchLine expects screen px (it subtracts the canvas x-offset); the observer already
         * gives canvas-local, so add the offset back so the net result is the canvas-local coordinate. */
        InputSeam.publish(InputSeam.touchLine(x + InputSeam.CANVAS_X, y, 4096, 4096, released != 0 ? 2 : 1));
    }

    /** map a rotary event (0 left, 1 right, else push/select) to a seam R line. Static for host testing. */
    static void onRotary(int dir) {
        InputSeam.publish(InputSeam.rotaryLine(dir == 0 ? -1 : (dir == 1 ? 1 : 0)));
    }

    /** D-086: opt-in (wcarhmi.touch present, wcarhmi.notouch absent). It never ran before trial 38 (D-086), the D-069
     *  shadow owns touches, and arming it would also forward the rotary knob - one new behaviour at a time. */
    static boolean armed() {
        return WcarHmiBridge.anyExists(MARK) && !WcarHmiBridge.anyExists(OFF);
    }

    /** read "<cls> <sub>" from the first present marker; defaults avoid the stock 1/128 pair. */
    private static int[] readClsf() {
        int[] d = new int[]{0x5743, 0x61};   // 'WC' / 97 - deliberately not the radio tagging 1/128
        for (int i = 0; i < MARK.length; i++) {
            FileInputStream in = null;
            try {
                File f = new File(MARK[i]);
                if (!f.exists() || f.length() == 0 || f.length() > 32) {
                    continue;
                }
                in = new FileInputStream(f);
                byte[] b = new byte[32];
                int n = in.read(b);
                int[] v = new int[2];
                int vi = 0, cur = 0;
                boolean any = false;
                for (int k = 0; k < n && vi < 2; k++) {
                    int c = b[k] & 0xff;
                    if (c >= '0' && c <= '9') {
                        cur = cur * 10 + (c - '0');
                        any = true;
                    } else if (any) {
                        v[vi++] = cur;
                        cur = 0;
                        any = false;
                    }
                }
                if (any && vi < 2) {
                    v[vi++] = cur;
                }
                if (vi == 2) {
                    return v;
                }
            } catch (Throwable t) {
                // next marker
            } finally {
                try {
                    if (in != null) {
                        in.close();
                    }
                } catch (Throwable t) {
                    // ignore
                }
            }
        }
        return d;
    }

    /** called from CarPlayMetaLog (reflectively) with the CarPlay HsmTarget; off unless the marker exists. */
    public static synchronized void maybeStart(Object hsmTarget) {
        try {
            AudioFocus.setCarPlayTarget(hsmTarget);   // D-069: the executor registers lazily, only once media PCM plays
            WcarHmiBridge.log("AudioFocus: the stock CarPlay target handed over ("
                    + (hsmTarget instanceof HsmTarget ? "HsmTarget" : String.valueOf(hsmTarget)) + ")");
        } catch (Throwable t) {
            WcarHmiBridge.log("AudioFocus: CarPlay target not handed over: " + t);
        }
        if (started || !(hsmTarget instanceof HsmTarget) || !armed()) {
            return;
        }
        try {
            int[] c = readClsf();
            new CanvasInput((HsmTarget) hsmTarget, c[0], c[1]);
            started = true;
            WcarHmiBridge.log("CanvasInput: touch/rotary observer ARMED (classifier " + c[0] + "/" + c[1] + ")");
        } catch (Throwable t) {
            WcarHmiBridge.log("CanvasInput: not started: " + t);
        }
    }
}
