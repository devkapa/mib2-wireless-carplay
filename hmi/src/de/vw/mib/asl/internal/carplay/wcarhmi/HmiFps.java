package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.animation.control.AnimationManager;
import de.vw.mib.repaint.RepaintManager;
import de.vw.mib.widgets.internal.ServiceManager;

/**
 * D-076: the stock HMI's own frame rate. RepaintManagerImpl and AnimationManagerImpl both default to 30 Hz (system
 * properties de.vw.mib.repaint.frequency / de.vw.mib.animation.frequency, range 1..60, not set on this unit's lsd
 * command line); GL presents with swap interval 1, so the panel refresh stays the hard ceiling. Both managers have
 * public setters that change the running timers (setRefreshFrequency -> repaintTimer.setDelay); no stock code calls
 * them. Behind the SD-root marker wcarhmi.fps60 stage H sets both to 60 Hz at run time; removing the marker puts back
 * the values it found. Nothing persists: an HMI restart is back at stock 30 Hz.
 */
final class HmiFps {
    static final int TARGET_HZ = 60;     // the managers' own maximum
    private static int oldRepaint = -1;  // -1 = not changed by us
    private static int oldAnim = -1;
    private static boolean disabled;

    private HmiFps() {
    }

    /** bridge poll thread: on = the marker is present (and stage H is on) */
    static synchronized void tick(boolean on, AslHmiSink.Log log) {
        if (disabled || on == (oldRepaint >= 0)) {
            return;
        }
        try {
            RepaintManager rm = ServiceManager.repaintManager;
            AnimationManager am = ServiceManager.animationManager;
            if (rm == null || am == null) {
                return;                  // HMI widgets not up yet: next poll
            }
            if (on) {
                int r = rm.getRefreshFrequency();
                int a = am.getAnimationFrequency();
                int amax = am.getMaximalAnimationFrequency();
                rm.setRefreshFrequency(TARGET_HZ);
                am.setAnimationFrequency(amax > 0 && amax < TARGET_HZ ? amax : TARGET_HZ);
                oldRepaint = r;
                oldAnim = a;
                log.log("hmi-fps: repaint " + r + " -> " + rm.getRefreshFrequency() + " Hz, animation " + a + " -> "
                        + am.getAnimationFrequency() + " Hz (wcarhmi.fps60)");
            } else {
                rm.setRefreshFrequency(oldRepaint);
                am.setAnimationFrequency(oldAnim);
                log.log("hmi-fps: back to repaint " + oldRepaint + " Hz, animation " + oldAnim + " Hz");
                oldRepaint = -1;
                oldAnim = -1;
            }
        } catch (LinkageError e) {
            disabled = true;
            log.log("hmi-fps: disabled (" + e + ")");
        } catch (Throwable t) {
            disabled = true;
            log.log("hmi-fps: failed, left alone for this run: " + t);
        }
    }
}
