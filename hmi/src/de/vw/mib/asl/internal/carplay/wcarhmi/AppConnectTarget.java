package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.internal.list.impl.GenericASLList;
import de.vw.mib.asl.internal.smartphoneintegration.common.DeviceASLExtended;
import de.vw.mib.asl.internal.smartphoneintegration.common.SmartPhoneIntegrationGlobalProperyAccessor;
import de.vw.mib.genericevents.AbstractTarget;
import de.vw.mib.genericevents.EventGeneric;
import java.io.FileOutputStream;

/**
 * D-062 framework side of AppConnectList: a stock AbstractTarget registered in the SMI (App-Connect) target's own
 * task (EventDispatcherImpl.registerTarget(target, taskId) - one thread per task), so every list write happens on
 * the thread that owns list 2910025 and never races SMI's rebuild. Same registration pattern as CanvasInput.
 *   ev 8 (registered)        -> addObserver(SELECT_DEVICE_LIST2); the framework sends every observer its own copy
 *                               (ServiceEntry.triggerObserver), so SMI still gets every tap - nothing is consumed
 *   EV_SYNC (poller, 1 s)    -> AppConnectList.sync on the SMI thread
 *   SELECT_DEVICE_LIST2      -> our row? write /dev/shmem/wcar_connect.req, note the tap for the poller, arm EV_RELEASE
 *   EV_RELEASE (own timer)   -> AppConnectList.release (retried while SMI has not processed the tap yet)
 * Any Throwable stops the feature for this run (logged once); the next SMI rebuild then drops our row by itself.
 * Off unless stage H is on and wcard_v2 published a phone record; wcarhmi.nolist opts out.
 */
final class AppConnectTarget extends AbstractTarget {
    static final int SELECT_DEVICE_LIST2 = 1076641839;
    static final int SMI_RESET_TIMER = 100012;
    static final int EV_SYNC = 5743001;     // receiver event ids are per target; these are only ever sent to us
    static final int EV_RELEASE = 5743002;
    static final long RELEASE_DELAY_MS = 400L;
    static final int RELEASE_TRIES = 5;
    static String CONNECT_REQ = "/dev/shmem/wcar_connect.req";

    private static AppConnectTarget instance;
    private static volatile boolean failed;
    private static volatile boolean enabled;
    static volatile boolean npTile;          // D-076: our wireless session is up and the song goes on the App-Connect tile
    private boolean npOff;
    private static volatile String phone;
    private static volatile long tapAt = -1L;
    private static volatile String tapLabel = "";

    private final AbstractTarget smiTarget;
    private final AslHmiSink.Log log;
    private final AppConnectList logic = new AppConnectList();
    private int tapIndex = -1;
    private int releaseTries;
    private String lastObserved = "";
    private boolean observeOff;

    private AppConnectTarget(AbstractTarget smi, AslHmiSink.Log log) throws Exception {
        super(smi.getMainObject());
        this.smiTarget = smi;
        this.log = log;
        String task = this.getEventDispatcher().getTaskId(smi.getTargetId());
        if (task == null) {
            throw new IllegalStateException("App-Connect task unknown");
        }
        this.getEventDispatcher().registerTarget(this, task);
    }

    public int getClassifier() {
        return 0x5743;   // not the AbstractTarget default 128/1 (radio tagging); see CanvasInput
    }

    public int getSubClassifier() {
        return 0x62;
    }

    /** Poller thread, every poll: publish the switch + phone, register once, ask for a sync on the SMI thread. */
    static void tick(boolean on, String phoneName, AslHmiSink.Log log) throws Exception {
        enabled = on;
        phone = phoneName;
        if (failed) {
            return;
        }
        if (instance == null) {
            if (!on || AppConnectList.label(phoneName) == null) {
                return;   // register lazily: only once there is something to show
            }
            Object t = StockGate.smiTarget();
            if (!(t instanceof AbstractTarget)) {
                return;   // SMI not up yet
            }
            try {
                instance = new AppConnectTarget((AbstractTarget) t, log);
            } catch (Throwable e) {
                failed = true;
                log.log("appconnect list: helper not registered (" + e + ") - feature off for this run");
                return;
            }
            log.log("appconnect list: helper registered in the App-Connect task");
        }
        instance.triggerMe(EV_SYNC);
    }

    /** Poller thread: time of the last tap on our row (-1 = none) and its label. */
    static long lastTapAt() {
        return tapAt;
    }

    static String lastTapLabel() {
        return tapLabel;
    }

    public void gotEvent(EventGeneric e) throws Exception {
        int id = e.getReceiverEventId();
        try {
            if (id == 8) {
                this.addObserver(SELECT_DEVICE_LIST2);
                return;
            }
            if (id == 9) {
                this.removeObserver(SELECT_DEVICE_LIST2);
                return;
            }
            if (failed) {
                return;
            }
            if (id == EV_SYNC) {
                String s = this.logic.sync(this.list(), this.smi(), enabled, phone);
                if (s != null) {
                    this.log.log(s);
                }
                if (!this.npOff) {
                    try {
                        String np = NowPlayingTile.sync(npTile, phone, System.currentTimeMillis());
                        if (np != null) {
                            this.log.log(np);
                        }
                    } catch (Throwable t) {
                        this.npOff = true;        // D-076: the tile text is an extra - never let it stop the row
                        this.log.log("nptile: off for this run (" + t + ")");
                    }
                }
                if (!this.observeOff) {
                    try {
                        this.observe();
                    } catch (Throwable t) {
                        this.observeOff = true;   // evidence logging only: never let it stop the row
                        this.log.log("appconnect list: device observation off (" + t + ")");
                    }
                }
            } else if (id == SELECT_DEVICE_LIST2) {
                this.onTap(e.getInt(0), e.getInt(1));
            } else if (id == EV_RELEASE) {
                this.onRelease();
            }
        } catch (Throwable t) {
            failed = true;
            this.log.log("appconnect list: stopped for this run after " + t + " (event " + id + ")");
        }
    }

    private void onTap(int index, int method) throws Exception {
        String label = AppConnectList.tapped(this.list(), index);
        if (label == null) {
            this.log.log("appconnect list: tap on row " + index + " - a stock row, left to App-Connect");
            return;
        }
        boolean req = writeRequest();
        this.log.log("appconnect list: TAP on our row " + index + " (method " + method + ") - connect request "
                + (req ? "written" : "NOT written"));
        tapLabel = label;
        tapAt = System.currentTimeMillis();
        this.tapIndex = index;
        this.releaseTries = 0;
        this.startTimer(EV_RELEASE, RELEASE_DELAY_MS, false);
    }

    private void onRelease() throws Exception {
        int r = AppConnectList.release(this.smi(), this.tapIndex);
        if (r == 1) {
            this.log.log("appconnect list: App-Connect connecting lock lifted (state 1 -> 0, what its 45 s timer does)");
        } else if (r == 0 && ++this.releaseTries < RELEASE_TRIES) {
            this.startTimer(EV_RELEASE, RELEASE_DELAY_MS, false);
        } else {
            this.log.log("appconnect list: App-Connect lock left to its own timer ("
                    + (r < 0 ? "it moved on by itself" : "state 1 never seen") + ")");
        }
    }

    /** D-063 evidence: log App-Connect's view of the devices on change (read-only; see AppConnectList.describe). */
    private void observe() throws Exception {
        SmartPhoneIntegrationGlobalProperyAccessor smi = StockGate.smi();
        if (smi == null) {
            return;
        }
        DeviceASLExtended[] d = smi.getDsiDevicelistASLExtended();
        int n = d == null ? 0 : d.length;
        int[] id = new int[n], method = new int[n], type = new int[n];
        boolean[] black = new boolean[n];
        String[] name = new String[n], addr = new String[n];
        for (int i = 0; i < n; i++) {
            id[i] = d[i].getDeviceID();
            method[i] = d[i].getConnectionMethod();
            type[i] = d[i].getDsiDevice() != null ? d[i].getDsiDevice().getConnectionType() : -1;
            black[i] = d[i].isBlacklisted();
            name[i] = d[i].getDeviceName();
            addr[i] = d[i].getDeviceAddress();
        }
        DeviceASLExtended c = smi.getCurrentConnectionState() == 5 ? smi.getCurrentConnectedDevice() : null;
        String line = AppConnectList.describe(smi.getCurrentConnectionState(), smi.isInternalHFPorOCUCallActive(), id, method,
                type, black, name, addr, c != null ? c.getDeviceID() : -1, c != null ? c.getLastConnectionMethod() : -1);
        if (!line.equals(this.lastObserved)) {
            this.lastObserved = line;
            this.log.log(line);
        }
    }

    private static boolean writeRequest() {
        FileOutputStream out = null;
        try {
            out = new FileOutputStream(CONNECT_REQ);
            out.write("tap\n".getBytes());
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

    private AppConnectList.ListPort list() throws Exception {
        SmartPhoneIntegrationGlobalProperyAccessor smi = StockGate.smi();
        if (smi == null || smi.getModelDevicelist() == null) {
            throw new IllegalStateException("SMI not initialised");
        }
        final GenericASLList l = smi.getModelDevicelist().getList();
        if (l == null) {
            throw new IllegalStateException("list 2910025 absent");
        }
        return new AppConnectList.ListPort() {
            public boolean windowed() {
                return l.isWindowingEnabled();
            }

            public int count() {
                return l.getItemCount();
            }

            public Object row(int i) {
                return l.getRowItem(i);
            }

            public void replace(Object[] rows) {
                l.updateList(rows);
            }
        };
    }

    private AppConnectList.SmiPort smi() throws Exception {
        final SmartPhoneIntegrationGlobalProperyAccessor smi = StockGate.smi();
        if (smi == null) {
            throw new IllegalStateException("SMI not initialised");
        }
        final AbstractTarget t = this.smiTarget;
        return new AppConnectList.SmiPort() {
            public int state() {
                return smi.getCurrentConnectionState();
            }

            public int dsiCount() {
                DeviceASLExtended[] d = smi.getDsiDevicelistASLExtended();
                return d == null ? 0 : d.length;
            }

            public boolean callActive() {
                return smi.isInternalHFPorOCUCallActive();
            }

            public boolean resetTimerActive() {
                return t.getTimerServer().isTimerActive(t.getTargetId(), SMI_RESET_TIMER);
            }

            public void endConnecting() {
                smi.setCurrentConnectionState(0);
            }
        };
    }
}
