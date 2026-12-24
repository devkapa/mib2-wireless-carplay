package de.vw.mib.asl.internal.carplay.metalog;

import java.io.File;

/**
 * Behaviour switch for the stage-G jar. Default = LOGGING ONLY (stock cluster behaviour).
 * The cluster-text behaviour is active only while one of these marker files exists:
 *   /fs/sda0/clustertext.on                     (SD card in slot 1; remove the card = stock behaviour)
 *   /mnt/app/eso/hmi/lsd/jars/clustertext.on    (permanent, after successful tests)
 * Checked at most every 5 s; any error = behaviour off.
 */
public final class ClusterTextSwitch {
    private static final String[] MARKERS = new String[]{"/fs/sda0/clustertext.on", "/net/mmx/fs/sda0/clustertext.on", "/mnt/app/eso/hmi/lsd/jars/clustertext.on"};
    private static final long RECHECK_MS = 5000L;
    private static long lastCheck;
    private static boolean on;

    private ClusterTextSwitch() {
    }

    public static synchronized boolean isOn() {
        long now = System.currentTimeMillis();
        if (now - lastCheck >= RECHECK_MS || now < lastCheck) {
            lastCheck = now;
            boolean found = false;
            try {
                for (int i = 0; i < MARKERS.length && !found; i++) {
                    found = new File(MARKERS[i]).exists();
                }
            } catch (Throwable t) {
                found = false;
            }
            if (found != on) {
                MetaLogSink.log("ClusterTextSwitch: behaviour " + (found ? "ON" : "OFF (logging only)"));
            }
            on = found;
        }
        return on;
    }
}
