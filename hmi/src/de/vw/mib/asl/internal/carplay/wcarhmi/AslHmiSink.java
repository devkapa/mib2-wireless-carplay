package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.genericevents.ThreadSwitchingTarget;

/**
 * Stage H: the exact stock writes of SMI ASLHandler.updateConnectingPopUpPropertiesAndEventsToModel()
 * (K4525 ASLHandler.java:366-377) minus every SMI state change, executed on the ASL thread via the stock
 * ServiceManager.aslThreadSwitch.enqueue() pattern (CoreServiceStatusHandling.java:134). Nothing else is written:
 * never 2910018 (BAP/cluster + HMI context guards), never 2910017/2910016, never DSI, never observers.
 */
public final class AslHmiSink implements HmiSink {
    static final int P_REQUESTED_CONNECTION_METHOD = 2910019; // ASL -> HMI 26743 -> popup model 11595
    static final int P_REQUESTED_DEVICE_NAME = 2910020;       // ASL -> HMI 67991 -> popup model 36597 (+ Psid 45776)
    static final int METHOD_CARPLAY = 2;                      // SmartPhoneIntegrationHelper.convertConnectionMethod(4)
    static final int EV_CONNECTION_START = 2910004;           // sub 43 IT#9 -> IT#10 copy -> 1234003688 -> dyn SM 499 (Psisc)
    static final int EV_CONNECTION_PROCESS_CANCELLED = 2910020; // only HMI consumer: deactivation trigger of dyn SM 499

    private final Gate gate;
    private final Log log;

    public interface Log {
        void log(String s);
    }

    public AslHmiSink(Gate gate, Log log) {
        this.gate = gate;
        this.log = log;
    }

    public void showConnecting(final String label) {
        this.onAslThread(new Runnable() {
            public void run() {
                if (!AslHmiSink.this.gate.wiredIdle()) {
                    AslHmiSink.this.log.log("show skipped on ASL thread: wired activity");
                    return;
                }
                ServiceManager.aslPropertyManager.valueChangedString(P_REQUESTED_DEVICE_NAME, label);
                ServiceManager.aslPropertyManager.valueChangedInteger(P_REQUESTED_CONNECTION_METHOD, METHOD_CARPLAY);
                ServiceManager.eventDispatcher.createAndSubmitHMIEvent(EV_CONNECTION_START);
                AslHmiSink.this.log.log("popup open requested (label len=" + label.length() + ")");
            }
        }, "show");
    }

    public void closeConnecting() {
        this.onAslThread(new Runnable() {
            public void run() {
                if (!AslHmiSink.this.gate.wiredIdle()) {
                    AslHmiSink.this.log.log("close skipped on ASL thread: wired flow owns the popup");
                    return;
                }
                ServiceManager.eventDispatcher.createAndSubmitHMIEvent(EV_CONNECTION_PROCESS_CANCELLED);
                AslHmiSink.this.log.log("popup close requested");
            }
        }, "close");
    }

    private void onAslThread(final Runnable r, final String what) {
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (ts == null || ServiceManager.aslPropertyManager == null || ServiceManager.eventDispatcher == null) {
            this.log.log(what + " skipped: ASL services not ready");
            return;
        }
        ts.enqueue(new Runnable() {
            public void run() {
                try {
                    r.run();
                } catch (Throwable t) {
                    AslHmiSink.this.log.log(what + " failed on ASL thread: " + t);
                }
            }
        });
    }
}
