package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.datapool.ASLDatapool;
import de.vw.mib.genericevents.ThreadSwitchingTarget;
import org.osgi.framework.ServiceReference;

/**
 * Stage H (2026-10-09): read-only access to the BT-connected phone's display name, so the
 * "connecting" popup can show the real phone while the wireless daemon still has no peer name.
 *
 * Property (3 independent FACT-ARTIFACT evidences, exact K4525 base.jar 7d85b8d5...):
 *  - ASL 3606 PHONE_DEVICE_NAME, String: generated ...phone/bluetooth/ASLPhoneBluetoothPropertyManager.java:219
 *    (second phone slot = 4011 SECOND_PHONE_DEVICE_NAME; A2DP media device = 1122 - different properties).
 *  - Stock reader: de.vw.mib.bap.mqbab2.common.api.phone.PhoneASLDataAdapter.getBluetoothDeviceName()
 *    returns getDataPool().getString(3606, "").
 *  - Cluster consumer: BAP telephone function ActiveUser sends ASL 3606 to the FSG.
 * Writer: phone/util/PhoneUtil.setDeviceName -> writeStringToDatapool(3606, name), called only from
 * HsmPhonePhoneAvailability with the BT mobile-equipment friendly name (DSIMobileEquipmentListener) -
 * a BT source, not media/USB.
 *
 * Connection gate: ASL 1118 CURRENT_PHONE_PROFILE (0 = no phone profile connected; stock reader
 * PhoneASLDataAdapter.getCurrentPhoneProfile). 3606 is never cleared by stock, so without the gate a
 * long-gone phone's name would be shown.
 *
 * Rules kept (see research/architecture/K4525_APPCONNECT_STATUS_TRACE.md §3):
 *  - READ ONLY: no valueChanged*, no observers, no DSI, no writes of any telephone property.
 *  - The two-argument getString/getInteger only (the one-argument forms throw DatapoolException when
 *    the property was never written since boot).
 *  - ASLDatapool caches are ASL-thread-only (same trace): the actual read runs on the ASL thread via
 *    ServiceManager.aslThreadSwitch.enqueue (the stage-H idiom); the poller only reads the cached String.
 *  - The OSGi lookup copies stock DataPoolAdapter.getDataPool() (gerService + getServiceReference(name)).
 * Java 1.3: no generics, no regex/StringBuilder, own literals only.
 */
final class BtPhoneName implements PeerNameSource {
    static final int P_PHONE_DEVICE_NAME = 3606;
    static final int P_CURRENT_PHONE_PROFILE = 1118;
    static final String SERVICE_NAME = "de.vw.mib.datapool.ASLDatapool";

    private String cached = "";

    /** Cached value, poller-thread safe (String reference reads are atomic). */
    public String bluetoothPhoneName() {
        return this.cached;
    }

    /** Enqueue one datapool read on the ASL thread. Never throws; safe to call from any thread. */
    void refresh(final AslHmiSink.Log log) {
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (ts == null || ServiceManager.bundleContext == null) {
            return; // framework not up yet: keep the previous value
        }
        try {
            ts.enqueue(new Runnable() {
                public void run() {
                    try {
                        BtPhoneName.this.readOnAslThread(log);
                    } catch (Throwable t) {
                        if (log != null) {
                            log.log("btname read failed on ASL thread: " + t);
                        }
                    }
                }
            });
        } catch (Throwable t) {
            // enqueue must never throw into the poller
        }
    }

    private void readOnAslThread(AslHmiSink.Log log) {
        ServiceReference ref = ServiceManager.bundleContext.getServiceReference(SERVICE_NAME);
        if (ref == null) {
            return; // service not registered yet: keep the previous value
        }
        ASLDatapool dp = (ASLDatapool) ServiceManager.bundleContext.getService(ref);
        if (dp == null) {
            return;
        }
        int profile = dp.getInteger(P_CURRENT_PHONE_PROFILE, 0);
        String name = profile != 0 ? dp.getString(P_PHONE_DEVICE_NAME, "") : "";
        if (name == null) {
            name = "";
        }
        if (name.length() > StatusV2.MAX_NAME) {
            name = name.substring(0, StatusV2.MAX_NAME);
        }
        if (!name.equals(this.cached)) {
            if (log != null) {
                log.log("btname changed: profile=" + profile + " name=" + WcarHmiBridge.red(name));
            }
            this.cached = name;
        }
    }
}
