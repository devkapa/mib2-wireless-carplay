package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.internal.smartphoneintegration.common.DeviceASLExtended;
import de.vw.mib.asl.internal.smartphoneintegration.common.SmartPhoneIntegrationGlobalProperyAccessor;
import de.vw.mib.bap.mqbab2.common.api.APIFactory;
import java.lang.reflect.Field;

/**
 * Stage H v2: read-only "no wired smartphone activity" gate. Fails closed (any exception / not initialised = false).
 * 1. BAP view of ASL 2910018 (active connection method) == 0  (same call stage G already uses).
 * 2. SMI singleton (read via reflection so stage H never creates it): connection state IDLE (0),
 *    no CarPlay confirm popup, no device in the DSI device list (no cable-connected phone),
 *    no internal HFP/OCU call active (design section 3.4 gate condition 2).
 * callActive() is part of wiredIdle(); smiContextActive() is NOT a gate condition - it only picks the
 * error carrier (global Psid vs non-global Psicf) and must never block a close.
 * smiContextActive(): reflective read of the SMI HsmTarget's private appConnectRequestHandler and its
 * private inSMIContext (set by content-change events for HMI_SMARTPHONEINTEGRATION / HMI_MIRRORLINK;
 * exact sources: accessor "instance" line 19 / "target" line 32, HsmTarget field line 39 with the lazy
 * getter at lines 222-226 that must NOT be called, AppConnectContextRequestHandler.inSMIContext line 17).
 * reason() names the check that closed the gate last, for the RAM log (the logging-only run must show
 * whether e.g. a Bluetooth-paired phone keeps the device list non-empty).
 */
public final class StockGate implements Gate {
    /**
     * D-075: we wrote 2910018 = 2 ourselves (wcarhmi.cptile). Trial 29: the gate read our own value as "active
     * connection type 2" and closed for the rest of the session - Bluetooth CarPlay mode, Now Playing, audio focus
     * and the disconnect handling all stood down. Set before the property write, cleared after the write of 0 and
     * whenever the policy yields to a wired flow. The other checks (SMI state, device list, call) still close the gate
     * for a real wired phone.
     */
    static volatile boolean ownCarPlay;

    /** D-125: our wireless session is up (set by the poller, read at the next check) */
    static volatile boolean ownSession;

    private volatile String reason = "not checked yet";
    private String smiReason = "not checked yet";

    public boolean wiredIdle() {
        try {
            int type = APIFactory.getAPIFactory().getSmartphoneIntegrationService().getSmarphoneIntegrationActiveConnectionType();
            if (type != 0 && !(type == 2 && ownCarPlay)) {
                return this.closed("active connection type " + type);
            }
            SmartPhoneIntegrationGlobalProperyAccessor smi = accessor();
            if (smi == null) {
                return this.closed("SMI not initialised");
            }
            int state = smi.getCurrentConnectionState();
            if (state != 0) {
                return this.closed("SMI connection state " + state);
            }
            if (smi.isCarPlayConnectionConfirmPopupActive()) {
                return this.closed("CarPlay confirm popup active");
            }
            DeviceASLExtended[] list = smi.getDsiDevicelistASLExtended();
            if (list != null && list.length != 0) {
                return this.closed("SMI device list has " + list.length + " device(s)");
            }
            // D-125: during our own session a hands-free call is the CarPlay phone's own call, seen a second time over
            // Bluetooth. Closing here withdrew the call sound, the cluster's call state and the picture's row with it.
            // The car's own emergency/service call always closes the gate.
            if (ownSession ? ocuCall(smi) : smi.isInternalHFPorOCUCallActive()) {
                return this.closed("internal HFP/OCU call active");
            }
            this.reason = "idle";
            return true;
        } catch (Throwable t) {
            return this.closed("exception " + t);
        }
    }

    private static boolean ocuCall(SmartPhoneIntegrationGlobalProperyAccessor smi) {
        try {
            Field f = SmartPhoneIntegrationGlobalProperyAccessor.class.getDeclaredField("isInternalOCUCallActive");
            f.setAccessible(true);
            return f.getBoolean(smi);
        } catch (Throwable t) {
            return smi.isInternalHFPorOCUCallActive();      // unknown: as stock
        }
    }

    /** D-101: the stock CarPlay session over the cable is up (2910018 = 2 and not written by us) */
    static boolean stockCarPlay() {
        try {
            return !ownCarPlay
                    && APIFactory.getAPIFactory().getSmartphoneIntegrationService().getSmarphoneIntegrationActiveConnectionType() == 2;
        } catch (Throwable t) {
            return false;
        }
    }

    /** True while the App-Connect (SmartPhoneIntegration) context is the active HMI context. Fails closed. */
    public boolean smiContextActive() {
        try {
            SmartPhoneIntegrationGlobalProperyAccessor smi = accessor();
            if (smi == null) {
                return this.contextFailed("SMI not initialised");
            }
            Field tf = SmartPhoneIntegrationGlobalProperyAccessor.class.getDeclaredField("target");
            tf.setAccessible(true);
            Object target = tf.get(smi);
            if (target == null) {
                return this.contextFailed("SMI target absent");
            }
            Field hf = target.getClass().getDeclaredField("appConnectRequestHandler");
            hf.setAccessible(true);
            Object handler = hf.get(target);
            if (handler == null) {
                return this.contextFailed("context handler not created");
            }
            Field cf = handler.getClass().getDeclaredField("inSMIContext");
            cf.setAccessible(true);
            this.smiReason = "read";
            return cf.getBoolean(handler);
        } catch (Throwable t) {
            return this.contextFailed("exception " + t);
        }
    }

    public String smiContextReason() {
        return this.smiReason;
    }

    /** The SMI singleton or null; never creates it (HsmTarget.getAppConnectRequestHandler would). */
    private static SmartPhoneIntegrationGlobalProperyAccessor accessor() throws Exception {
        Field f = SmartPhoneIntegrationGlobalProperyAccessor.class.getDeclaredField("instance");
        f.setAccessible(true);
        return (SmartPhoneIntegrationGlobalProperyAccessor) f.get(null);
    }

    /** D-062 (AppConnectTarget): the SMI singleton or null, read the same way (never created). */
    static SmartPhoneIntegrationGlobalProperyAccessor smi() throws Exception {
        return accessor();
    }

    /** D-062: the SMI HsmTarget (accessor field "target", line 32) or null - for its task id and timer server. */
    static Object smiTarget() throws Exception {
        SmartPhoneIntegrationGlobalProperyAccessor smi = accessor();
        if (smi == null) {
            return null;
        }
        Field tf = SmartPhoneIntegrationGlobalProperyAccessor.class.getDeclaredField("target");
        tf.setAccessible(true);
        return tf.get(smi);
    }

    private boolean closed(String why) {
        this.reason = why;
        return false;
    }

    private boolean contextFailed(String why) {
        this.smiReason = why;
        return false;
    }

    public String reason() {
        return this.reason;
    }
}
