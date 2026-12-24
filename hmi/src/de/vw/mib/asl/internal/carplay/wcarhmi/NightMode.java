package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.datapool.ASLDatapool;
import de.vw.mib.genericevents.ThreadSwitchingTarget;
import org.osgi.framework.ServiceReference;

/**
 * D-079: CarPlay follows the car's day/night. Stock decides it in AslTargetSystemGeneral.processDayNight
 * (DSIGeneralVehicleStates.updateDisplayDayNightDesign - the headlights / light sensor - and the coded day/night mode)
 * and stores the result in datapool 1583 CURRENT_DAY_NIGHT_MODE_VALUE before it fires event 4300038 to CarPlay
 * (ASLHandler.handleDayNightMode -> DSICarplay.requestNightMode). Stage H reads the same value every 5 s on the ASL
 * thread and writes /dev/shmem/wcar_night.txt "night=0|1"; wcard_v2 puts it in /info and sends setNightMode +
 * appearance updates. Read-only for the car. Opt-out marker wcarhmi.nonight.
 */
final class NightMode {
    static final int P_CURRENT_DAY_NIGHT_MODE_VALUE = 1583;
    static final String SERVICE_NAME = "de.vw.mib.datapool.ASLDatapool";
    static final long PERIOD_MS = 5000L;
    static String PATH = "/dev/shmem/wcar_night.txt";

    private static long lastAt = -1000000L;
    private static int written = -1;

    private NightMode() {
    }

    /** poller: on = stage H on and not opted out; off removes the file (wcard_v2 then keeps its last value) */
    static void tick(boolean on, final AslHmiSink.Log log) {
        if (!on) {
            if (written >= 0) {
                WcarHmiBridge.deleteQuietly(PATH);
                written = -1;
            }
            return;
        }
        long now = System.currentTimeMillis();
        if (now - lastAt < PERIOD_MS && now >= lastAt) {
            return;
        }
        lastAt = now;
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (ts == null || ServiceManager.bundleContext == null) {
            return;
        }
        try {
            ts.enqueue(new Runnable() {
                public void run() {
                    try {
                        ServiceReference ref = ServiceManager.bundleContext.getServiceReference(SERVICE_NAME);
                        ASLDatapool dp = ref == null ? null : (ASLDatapool) ServiceManager.bundleContext.getService(ref);
                        if (dp == null) {
                            return;
                        }
                        set(dp.getInteger(P_CURRENT_DAY_NIGHT_MODE_VALUE, 0) != 0 ? 1 : 0, log);
                    } catch (Throwable t) {
                        if (log != null) {
                            log.log("night: read failed: " + t);
                        }
                    }
                }
            });
        } catch (Throwable t) {
            // never into the poller
        }
    }

    /** the car's day/night value (ASL thread, or a host test); written on change only */
    static synchronized void set(int night, AslHmiSink.Log log) {
        if (night == written) {
            return;
        }
        if (WcarHmiBridge.writeSmall(PATH, "night=" + night + "\nversion=1\n")) {
            written = night;
            if (log != null) {
                log.log("night: the car is in " + (night != 0 ? "NIGHT" : "DAY") + " mode (datapool 1583) -> " + PATH);
            }
        }
    }
}
