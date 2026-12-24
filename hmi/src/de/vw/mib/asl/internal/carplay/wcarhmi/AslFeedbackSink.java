package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.api.smartphoneintegration.ASLSmartphoneIntegrationAPI;
import de.vw.mib.asl.api.smartphoneintegration.ASLSmartphoneIntegrationFactory;
import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.genericevents.AbstractTarget;
import de.vw.mib.genericevents.ThreadSwitchingTarget;
import generated.de.vw.mib.asl.internal.ListManager;
import generated.de.vw.mib.asl.internal.carplay.transformer.CarPlayCanvasDimensionCollector;
import java.io.File;
import java.io.FileOutputStream;

/**
 * Stage H v2 (ported from the 2026-10-13 prototype, logic unchanged): FeedbackSink on the ASL thread (stage-H idiom: aslThreadSwitch.enqueue,
 * gate re-checked on the ASL thread, every call inside catch Throwable). Extends the shipped stage-H AslHmiSink
 * behaviour with the failure / disconnected popups and the optional CarPlay-canvas events.
 */
public final class AslFeedbackSink implements FeedbackSink {
    static final int P_REQUESTED_CONNECTION_METHOD = 2910019;
    static final int P_REQUESTED_DEVICE_NAME = 2910020;
    static final int METHOD_CARPLAY = 2;
    static final int EV_CONNECTION_START = 2910004;
    static final int EV_CONNECTION_PROCESS_CANCELLED = 2910020;
    static final int EV_CONNECTION_FAILED = 2910007;
    static final int EV_CONNECTION_LOST = 2910006;
    static final int EV_CP_CONTEXTSWITCH_TO_CP = 2910012;
    static final int EV_CONNECTION_FOUND_CARPLAY = 2910002;
    static final int EV_CP_CONTEXTSWITCH_LEFT_CP = 2910013;
    static final int LIST_CARPLAY_CANVAS_DIMENSION = 2910008;   // an ASL LIST id, not an HMI event
    static final int P_ACTIVE_CONNECTION_ROW = 2910017;         // D-074: the active device's App-Connect row (-1 = none)
    static final int P_ACTIVE_CONNECTION_METHOD = 2910018;      // D-074: 0 none, 1 MirrorLink, 2 CarPlay, 3 AA, 4 CarLife
    static final int OBS_LEFT_CARPLAY_WITH_OEM_BUTTON = 6100007; // D-075: ASLSmartphoneIntegrationServiceIds
    static String GEOM_FILE = "/dev/shmem/wcar_hmi.txt";

    private final Gate gate;
    private final AslHmiSink.Log log;

    public AslFeedbackSink(Gate gate, AslHmiSink.Log log) {
        this.gate = gate;
        this.log = log;
    }

    public void showConnecting(final String label) {
        this.onAslThread(new Runnable() {
            public void run() {
                ServiceManager.aslPropertyManager.valueChangedString(P_REQUESTED_DEVICE_NAME, label);
                ServiceManager.aslPropertyManager.valueChangedInteger(P_REQUESTED_CONNECTION_METHOD, METHOD_CARPLAY);
                ServiceManager.eventDispatcher.createAndSubmitHMIEvent(EV_CONNECTION_START);
            }
        }, "show(len=" + label.length() + ")");
    }

    public void closeConnecting() {
        this.event(EV_CONNECTION_PROCESS_CANCELLED, "close");
    }

    public void showFailed() {
        this.event(EV_CONNECTION_FAILED, "failed");
    }

    public void showDisconnected() {
        this.event(EV_CONNECTION_LOST, "disconnected");
    }

    public void requestSmiContext() {
        this.event(EV_CP_CONTEXTSWITCH_TO_CP, "smi-context");
    }

    public void enterCanvas() {
        this.event(EV_CONNECTION_FOUND_CARPLAY, "enter-canvas");
    }

    public void leaveCanvas() {
        this.event(EV_CP_CONTEXTSWITCH_LEFT_CP, "leave-canvas");
    }

    public void leaveToMenu() {
        this.onAslThread(new Runnable() {
            public void run() {
                Object t = null;
                try {
                    t = StockGate.smiTarget();
                } catch (Throwable e) {
                    // fall through to the generic leave
                }
                if (t instanceof AbstractTarget) {
                    ((AbstractTarget) t).triggerObserver(OBS_LEFT_CARPLAY_WITH_OEM_BUTTON, null);
                } else {
                    ServiceManager.eventDispatcher.createAndSubmitHMIEvent(EV_CP_CONTEXTSWITCH_LEFT_CP);
                    AslFeedbackSink.this.log.log("leave-to-menu: SMI target absent - generic leave (2910013) instead");
                }
            }
        }, "leave-to-menu(6100007)");
    }

    private void event(final int id, String what) {
        this.onAslThread(new Runnable() {
            public void run() {
                ServiceManager.eventDispatcher.createAndSubmitHMIEvent(id);
            }
        }, what);
    }

    public void setCanvasSize() {
        this.onAslThread(new Runnable() {
            public void run() {
                int w = ServiceManager.configManagerDiag.getLayoutCarplayCanvasDimensionWidth();
                int h = ServiceManager.configManagerDiag.getLayoutCarplayCanvasDimensionHeight();
                if (w <= 0 || h <= 0 || w > 4096 || h > 4096) {
                    AslFeedbackSink.this.log.log("canvas-size: skin values " + w + "x" + h + " implausible - list left as is");
                    return;
                }
                CarPlayCanvasDimensionCollector c = new CarPlayCanvasDimensionCollector();
                c.carplay_height = h;
                c.carplay_width = w;
                ListManager.getGenericASLList(LIST_CARPLAY_CANVAS_DIMENSION).updateList(new Object[]{c});
                AslFeedbackSink.this.log.log("canvas-size: list 2910008 := " + w + "x" + h);
            }
        }, "canvas-size");
    }

    public void setActiveCarPlay(final boolean on, final int row) {
        this.onAslThread(new Runnable() {
            public void run() {
                if (on) {
                    StockGate.ownCarPlay = true;     // D-075: before the write - the gate must never see our 2 as wired
                    ServiceManager.aslPropertyManager.valueChangedInteger(P_ACTIVE_CONNECTION_METHOD, METHOD_CARPLAY);
                    if (row >= 0) {
                        ServiceManager.aslPropertyManager.valueChangedInteger(P_ACTIVE_CONNECTION_ROW, row);
                    }
                } else {
                    ServiceManager.aslPropertyManager.valueChangedInteger(P_ACTIVE_CONNECTION_ROW, -1);
                    ServiceManager.aslPropertyManager.valueChangedInteger(P_ACTIVE_CONNECTION_METHOD, 0);
                    StockGate.ownCarPlay = false;
                }
            }
        }, on ? "cp-active(2910018=2, row " + row + ")" : "cp-inactive(2910017=-1, 2910018=0)");
    }

    public void publishGeometry() {
        this.onAslThread(new Runnable() {
            public void run() {
                int w = ServiceManager.configManagerDiag.getLayoutCarplayCanvasDimensionWidth();
                int h = ServiceManager.configManagerDiag.getLayoutCarplayCanvasDimensionHeight();
                int x = ServiceManager.configManagerDiag.getCarplayCanvasOffsetX();
                int mmw = 174;                                    // stock fallbacks (sendStartService)
                int mmh = 105;
                ASLSmartphoneIntegrationAPI api = ASLSmartphoneIntegrationFactory.getSmartphoneIntegrationApi();
                if (api != null) {
                    mmw = (int) (api.getPixelDimensionWidth() * (double) w);
                    mmh = (int) (api.getPixelDimensionHeight() * (double) h);
                }
                String body = "w=" + w + "\nh=" + h + "\nx=" + x + "\ny=0\nmmw=" + mmw + "\nmmh=" + mmh + "\nsrc=stageh2\n";
                if (!writeAtomically(GEOM_FILE, body)) {
                    AslFeedbackSink.this.log.log("geometry: write failed");
                    return;
                }
                AslFeedbackSink.this.log.log("geometry: " + w + "x" + h + " at " + x + ",0, " + mmw + "x" + mmh + " mm -> " + GEOM_FILE);
            }
        }, "geometry");
    }

    /** tmp + rename, so wcard_v2 never reads a half-written file; when the rename is refused (/dev/shmem on the
     *  unit, trials 23/24: "geometry: write failed") the body is written in place instead - wcard_v2 2.13 only
     *  accepts the file once its last line (src=...) is there. Never throws. */
    static boolean writeAtomically(String path, String body) {
        FileOutputStream out = null;
        try {
            byte[] b = body.getBytes("UTF-8");
            File tmp = new File(path + ".tmp");
            out = new FileOutputStream(tmp);
            out.write(b);
            out.close();
            out = null;
            File dst = new File(path);
            dst.delete();
            if (tmp.renameTo(dst)) {
                return true;
            }
            tmp.delete();
            out = new FileOutputStream(dst);
            out.write(b);
            out.close();
            out = null;
            return true;
        } catch (Throwable t) {
            return false;
        } finally {
            try {
                if (out != null) {
                    out.close();
                }
            } catch (Throwable t) {
                // ignore
            }
        }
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
                    if (!AslFeedbackSink.this.gate.wiredIdle()) {
                        AslFeedbackSink.this.log.log(what + " skipped on ASL thread: gate closed");
                        return;
                    }
                    r.run();
                    AslFeedbackSink.this.log.log(what + " done");
                } catch (Throwable t) {
                    AslFeedbackSink.this.log.log(what + " failed on ASL thread: " + t);
                }
            }
        });
    }
}
