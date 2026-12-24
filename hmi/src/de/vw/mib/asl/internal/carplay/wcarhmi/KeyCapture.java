package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.api.system.ASLSystemAPI;
import de.vw.mib.asl.api.system.ASLSystemFactory;
import de.vw.mib.asl.api.system.KeyAdapter;
import de.vw.mib.asl.api.system.KeyListener;

/**
 * Route-B item 1/2 (2026-10-14): mirror the hard keys to the input seam while the CarPlay canvas is the
 * shown screen, and route the App-Connect key to a canvas re-entry (item 4). Uses the stock KeyListener
 * API (the same addKeyListener path stock CarPlay uses for its push-to-talk key), so it is non-consuming:
 * the keys still reach their stock handlers. The seam lines are the owner's to turn into CarPlay button /
 * Siri messages to the phone (the proprietary forward path is owner-side).
 *
 * Gating keeps this safe when CarPlay is not up: the media/PTT keys are mirrored ONLY while the canvas is
 * active (CanvasReentry.isActive()), so prev/next keep driving the stock radio/media the rest of the time;
 * the App-Connect key only sets the re-entry latch (the policy decides whether a session exists).
 */
public final class KeyCapture {
    /* keys we mirror (media transport + steering-wheel arrows + PTT for Siri) and the App-Connect key */
    static final int[] KEYS = new int[]{
            KeyListener.KEY_SMARTPHONE, KeyListener.KEY_PREVIOUS, KeyListener.KEY_NEXT,
            KeyListener.KEY_MFW_PTT_ON, KeyListener.KEY_MFW_ARROW_A_UP, KeyListener.KEY_MFW_ARROW_A_DOWN};
    static final int EDGE_RELEASED = 0;
    static final int EDGE_PRESSED = 1;
    static final int EDGE_LONG_PRESSED = 2;
    static final int EDGE_LONG_RELEASED = 3;
    private static boolean registered;
    /** D-076 (bridge): our wireless CarPlay music is the car's audio - prev/next go to the phone on any screen */
    static volatile boolean mediaActive;

    private KeyCapture() {
    }

    /** pure: decide what a key edge does. App-Connect -> re-entry latch; the rest -> seam, canvas-gated. */
    public static void onKey(int keyId, int edge) {
        try {
            if (keyId == KeyListener.KEY_SMARTPHONE) {
                if (edge == EDGE_PRESSED) {
                    CanvasReentry.request();   // the policy re-enters only if a session is actually up
                }
                return;
            }
            if (keyId == KeyListener.KEY_MFW_PTT_ON) {
                // D-087: the voice key goes through our speech applicant (stock CarPlay's behaviour: press and hold =
                // Siri on any screen, a short press stays the car's voice control); without a session it is the car's
                SiriApplicant.onPtt(edge);
                return;
            }
            if (!CanvasReentry.isActive()) {
                // D-076: off our screen only the steering-wheel track keys follow our music (stock wired CarPlay
                // skips tracks on any screen). D-087 (trial 38): the wheel's previous/next arrive as the MFW arrow A
                // keys (they turned the CarPlay knob: previous = left, next = right), so they count too
                if (!(mediaActive && isTrackKey(keyId))) {
                    return;                    // CarPlay not on screen: leave the key to its stock handler
                }
            }
            InputSeam.publish(InputSeam.keyLine(keyId, edge));
        } catch (Throwable t) {
            // input mirroring must never disturb the HMI
        }
    }

    /** the keys that skip tracks: the head unit's previous/next and the steering wheel's arrow A down/up (D-087) */
    static boolean isTrackKey(int keyId) {
        return keyId == KeyListener.KEY_PREVIOUS || keyId == KeyListener.KEY_NEXT
                || keyId == KeyListener.KEY_MFW_ARROW_A_DOWN || keyId == KeyListener.KEY_MFW_ARROW_A_UP;
    }

    public static synchronized void register(AslHmiSink.Log log) {
        if (registered) {
            return;
        }
        try {
            ASLSystemAPI api = ASLSystemFactory.getSystemApi();
            if (api == null) {
                if (log != null) {
                    log.log("KeyCapture: system API not ready");
                }
                return;
            }
            for (int i = 0; i < KEYS.length; i++) {
                final int kid = KEYS[i];
                api.addKeyListener(kid, new KeyAdapter() {
                    public void onPressed(int k) {
                        onKey(kid, EDGE_PRESSED);
                    }

                    public void onReleased(int k) {
                        onKey(kid, EDGE_RELEASED);
                    }

                    public void onLongPressed(int k) {
                        onKey(kid, EDGE_LONG_PRESSED);
                    }

                    public void onLongReleased(int k) {
                        onKey(kid, EDGE_LONG_RELEASED);
                    }
                });
            }
            registered = true;
            if (log != null) {
                log.log("KeyCapture: hard-key listeners registered (" + KEYS.length + " keys; App-Connect = canvas re-entry)");
            }
        } catch (Throwable t) {
            if (log != null) {
                log.log("KeyCapture: register failed: " + t);
            }
        }
    }
}
