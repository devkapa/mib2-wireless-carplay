package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * Route-B item 4 (2026-10-14): a one-shot latch so the App-Connect hard key can ask the feedback policy
 * to re-enter the CarPlay canvas after the user left it (HOME/back). The key listener runs on the
 * keypanel thread and only sets the latch; FeedbackPolicy (the single owner of the canvas state) consumes
 * it on its own tick and re-fires the enter sequence, so there is no cross-thread canvas-state race.
 */
public final class CanvasReentry {
    private static volatile boolean requested;
    private static volatile boolean active;   // true while our CarPlay canvas is the shown screen
    /** D-074: 2910018 = 2 is ours - the stock App-Connect key / menu tile enter the CarPlay screen themselves */
    static volatile boolean stockRoutes;

    private CanvasReentry() {
    }

    /** set by the policy on enter/leave; read by KeyCapture to gate media-key mirroring */
    public static void setActive(boolean on) {
        active = on;
    }

    public static boolean isActive() {
        return active;
    }

    /** called from the key listener: ask for a canvas re-entry on the next policy tick */
    public static void request() {
        if (!stockRoutes) {
            requested = true;
        }
    }

    /** called from the policy tick: true at most once per request */
    public static boolean consume() {
        if (!requested) {
            return false;
        }
        requested = false;
        return true;
    }
}
