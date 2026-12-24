package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * D-069 touch: receives the raw touches of the Cm_0409 CarPlay canvas (displayable 59) from the stage-H shadow of
 * de.vw.mib.widgets.controller.DefaultCanvasController (consumeTouchEvent: super first, then this; non-consuming),
 * because the stock SMI state machine drops them: every canvas-touch internal transition of SubICarplayBridge is
 * guarded by evalBoolean(18) = getInteger(18985) == 6 && getInteger(22132) != 0 (HMI 18985 <- ASL 1470 current
 * audio component, 22132 <- ASL 2910018 active connection method; SmartPhoneIntegrationActivity.java:747-748,
 * 1890-1937), and 2910018 is only set by the SMI DSI flow of a wired session. So observer 1076641834 never fires
 * for us (CanvasInput stays as the fallback for the case it ever does).
 *
 * Called on the HMI thread: does only a gate check and a bounded in-memory enqueue stamped with the HMI time; a
 * stage-H worker thread sends each event at once (InputSeam.publishAt: one localhost UDP datagram per event, D-073).
 * D-073 (trial 27: taps had to be exact, swipes did nothing): no pacing and no coalescing any more - iOS needs every
 * point with its timing to see a swipe's velocity - and FLICK (type 4) counts as a move: the stock controller feeds
 * it into the same drag accumulator (DefaultTouchAreaController.consumeTouchEvent case 4), so a fast swipe arrives
 * mostly as FLICKs, which were dropped before.
 * Gate: our CarPlay canvas is the shown screen (CanvasReentry.isActive(), set by FeedbackPolicy only after it
 * entered the canvas for a live wcard_v2 session with media=1) and wcarhmi.notouch is absent. Otherwise this is a
 * single volatile read per canvas touch.
 *
 * Mapping = the stock widget-relative computation (DefaultTouchAreaController.consumeTouchEvent:
 * x = clamp(touchX - absX, 0, W), y = clamp(touchY - absY, 0, H)); TouchEvent types (base.jar de.vw.mib.event.
 * TouchEvent): 1 PRESS -> phase 0 (down), 3 DRAG / 4 FLICK -> 1 (move), 0 RELEASE / 2 CLICK / 11 CANCEL -> 2 (up);
 * two-finger (6, 7, 8), rotate (5), zoom (9) and right-click (10) are dropped (the stock ASL drops them too,
 * ASLHandler.handleHmiSimpleTouchEvent posts only gesture param 0). Every raw type is counted for the bridge log.
 */
public final class CanvasTouch {
    static final int CAP = 256;
    static volatile boolean disabled;      // wcarhmi.notouch (bridge marker check)
    /** D-074: our wireless session owns the CarPlay canvas (bridge: stage H on, CONNECTED, media, stock flow idle). A
     *  canvas touch only arrives while the canvas is on screen, so this is the gate - also when the stock menu tile
     *  entered the screen without us. */
    static volatile boolean sessionUp;
    static volatile boolean shadowLive;    // the shadow delivered at least one canvas touch this HMI run
    static volatile long dropped;
    static final long[] rawTypes = new long[16];   // raw TouchEvent types seen while the canvas was ours (15 = other)

    private static final String[] ring = new String[CAP];
    private static final int[] ringMs = new int[CAP];
    private static int head, count;
    private static int lastPhase = 2;      // nothing pressed
    private static int lastX, lastY;
    private static Thread worker;

    private CanvasTouch() {
    }

    /** the canvas is ours (D-074): our session, or our own entered canvas (host tests) */
    static boolean ours() {
        return !disabled && (sessionUp || CanvasReentry.isActive());
    }

    /** HMI thread, from the DefaultCanvasController shadow. rx/ry = touch minus the widget's absolute origin.
     *  @return true when the touch is ours: the shadow then keeps it from the stock SMI CarPlay path (D-074 - with
     *  2910018 = 2 and CarPlay audio, stock guard 18 would post it to dio_manager, which has no session) */
    public static boolean onCanvasTouch(int type, int rx, int ry, int w, int h) {
        shadowLive = true;
        if (!ours()) {
            return false;
        }
        rawTypes[type >= 0 && type < 15 ? type : 15]++;
        int phase = phaseOf(type);
        if (phase < 0) {
            return true;
        }
        int x = clamp(rx, w);
        int y = clamp(ry, h);
        if (offer(phase, x, y, InputSeam.nowMs())) {
            ensureWorker();
        }
        return true;
    }

    static int phaseOf(int type) {
        switch (type) {
            case 1: return 0;
            case 3:
            case 4: return 1;
            case 0:
            case 2:
            case 11: return 2;
            default: return -1;
        }
    }

    static int clamp(int v, int max) {
        if (v < 0) {
            return 0;
        }
        return max > 0 && v > max ? max : v;
    }

    static boolean offer(int phase, int x, int y) {
        return offer(phase, x, y, InputSeam.nowMs());
    }

    /** @return true when an event was queued. A move/up without a down is dropped, up is once; every move is kept. */
    static synchronized boolean offer(int phase, int x, int y, int ms) {
        if (phase == 1 && lastPhase == 2) {
            return false;                  // drag without a press (e.g. finger entered from outside)
        }
        if (phase == 2 && lastPhase == 2) {
            return false;                  // released + clicked for one tap: one up is enough
        }
        if (count == CAP) {
            dropped++;
            return false;
        }
        lastPhase = phase == 1 ? 0 : phase;
        lastX = x;
        lastY = y;
        int at = (head + count) % CAP;
        ring[at] = "T " + x + " " + y + " " + phase;
        ringMs[at] = ms;
        count++;
        CanvasTouch.class.notifyAll();
        return true;
    }

    /** next queued event line (no newline) or null (non-blocking); its HMI time in msOut[0] */
    static synchronized String poll(int[] msOut) {
        if (count == 0) {
            return null;
        }
        String s = ring[head];
        if (msOut != null) {
            msOut[0] = ringMs[head];
        }
        ring[head] = null;
        head = (head + 1) % CAP;
        count--;
        return s;
    }

    static String poll() {
        String s = poll(null);
        return s == null ? null : s + "\n";
    }

    /** bridge poll: the canvas was left while a finger was down -> send the up so the phone sees no stuck touch */
    static void releaseIfLeft() {
        boolean queued;
        synchronized (CanvasTouch.class) {
            if (CanvasReentry.isActive() || lastPhase == 2) {   // the policy clears it when the screen is left
                return;
            }
            queued = offer(2, lastX, lastY, InputSeam.nowMs());
        }
        if (queued) {
            ensureWorker();
        }
    }

    /** change-only summary for the bridge log: which raw types the stock widget delivered (swipe evidence) */
    static String summary() {
        return "press=" + rawTypes[1] + " drag=" + rawTypes[3] + " flick=" + rawTypes[4] + " release=" + rawTypes[0]
                + " click=" + rawTypes[2] + " cancel=" + rawTypes[11] + " two-finger=" + (rawTypes[6] + rawTypes[7] + rawTypes[8])
                + " other=" + (rawTypes[5] + rawTypes[9] + rawTypes[10] + rawTypes[12] + rawTypes[13] + rawTypes[14] + rawTypes[15])
                + " dropped=" + dropped + " sent=" + InputSeam.sent + " sendErr=" + InputSeam.sendErrors;
    }

    static synchronized void reset() {
        head = 0;
        count = 0;
        lastPhase = 2;
        for (int i = 0; i < CAP; i++) {
            ring[i] = null;
        }
    }

    private static synchronized void ensureWorker() {
        if (worker != null) {
            return;
        }
        worker = new Thread(new Runnable() {
            public void run() {
                int[] ms = new int[1];
                while (true) {
                    try {
                        synchronized (CanvasTouch.class) {
                            while (count == 0) {
                                CanvasTouch.class.wait();
                            }
                        }
                        String s;
                        while ((s = poll(ms)) != null) {
                            InputSeam.publishAt(s, ms[0]);   // at once: one datagram per event
                        }
                    } catch (Throwable t) {
                        try {
                            Thread.sleep(200L);
                        } catch (Throwable t2) {
                            return;
                        }
                    }
                }
            }
        }, "WcarHmi-touch");
        worker.setDaemon(true);
        worker.setPriority(Thread.NORM_PRIORITY + 1);   // touch latency first; the work per event is one datagram
        worker.start();
    }
}
