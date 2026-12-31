package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.framework.api.dsiproxy.DSIProxyFactory;
import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.genericevents.Target;
import de.vw.mib.genericevents.ThreadSwitchingTarget;
import java.lang.reflect.Field;
import java.util.HashMap;
import java.util.Iterator;
import org.dsi.ifc.bluetooth.DSIBluetooth;
import org.dsi.ifc.bluetooth.DSIBluetoothListener;

/**
 * D-075: the car's Bluetooth through the stock DSIBluetooth service (the one the stock phone ASL drives).
 *
 * 1. drop A2DP - fallback for BtSpiMode. Trial 29: the ASI BluetoothSmartphoneIntegration proxy never left "unborn" in the
 * HMI process (no stock Java code uses it), so iOS kept the car's A2DP ("VW BT 0000") as its media route: music
 * played over Bluetooth only, and no CarPlay audio stream was ever set up. Calls and Siri over HFP worked.
 *
 * This drops only the phone's media link for the CarPlay phone through the same DSI call the stock phone ASL makes
 * (StateBluetoothServiceConnectInit.disconnectBT: requestDisconnectService(mac, 65536)). HFP stays, so calls keep working
 * while the phone moves media to CarPlay. The phone's entry comes from the stock ASL phone data
 * (ASLPhoneData.trustedBTDevices -> ConnectedDevice: connectedServices[] and device = TrustedDevice deviceAddress /
 * activeServiceTypes), read by reflection so a missing class only switches this off. Runs on the ASL thread like every
 * stock DSI call.
 *
 * D-077 (trial 30): the D-075 build tested and dropped 32768 (SERVICETYPE_A2DP_AVRCP_SINK, the car-side "equipment"
 * bit) and so never found a media link to drop: music stayed on A2DP all session, without one log line. For a
 * connected phone the stock code's media profile is 65536 (SERVICETYPE_A2DP_AVRCP_SOURCE: PhoneUtil.isMediaDeviceProfile,
 * getMediaProfile, and the 65536 in disconnectBT); its phone profile is 22 (HFP 2, SIMAP 4, HANDSET 16). The phone's
 * service set is now logged on every change. Marker wcarhmi.btfull ({@link #full}) drops every active service instead,
 * as stock CarPlay mode (CBT_CTRL::updateSmartphoneMode) and the LIVI receiver (BlueZ Device.Disconnect) do; the stock
 * ASL's own "drop all" is requestDisconnectService(mac, activeServiceTypes).
 *
 * 2. connect HFP - the App-Connect row tap with no session. Trial 29: before ignition the car does not reconnect the
 * phone by itself, the tap only re-browsed the car's Wi-Fi, and App-Connect showed "connection failed"; a connection
 * the phone started worked. The tap now asks for HFP to the paired phone of that name (requestConnectService(addr,
 * SERVICETYPE_TELEPHONY_HFP, DEVICEROLE_PRIO), as HsmPhoneBluetoothServiceConnect.connectService does); once the
 * link is up iOS opens our iAP2 service and joins the car's Wi-Fi, as when the phone starts it.
 *
 * D-081 (trials 32/33): six drops never took. Trial 33 ran with the ignition off (slog clamp S/15 off; the car's
 * Bluetooth app also refuses HMI connects then, CBT_APP::isConnectionAllowed). The only drop sent with the ignition on
 * (trial 32 #5, mask 0x10022) removed HFP and left A2DP. Every DSIBluetooth request is "sync" in the ASL proxy and the
 * pending-response lock is per service instance (DSIProxyTarget.handleSyncInvoke / isBlocked), so a refused request
 * that gets no response holds every later disconnect - ours and the stock phone ASL's - in the proxy queue until its
 * timeout. Now: one requestDisconnectService per service bit in the stock order (StateBluetoothServiceConnectInit.
 * disconnectBT: 65536, then 2, then 4; the rest after), a response listener on our target that logs
 * responseDisconnectService / asyncException (timeouts) / deviceDisonnectionInfo, the ignition state with each round,
 * and the phone's service set is still logged (on change) after the last round, so the trial shows when Bluetooth
 * really goes down.
 */
final class BtDsi {
    static final int MEDIA = 65536;          // DSIBluetooth.SERVICETYPE_A2DP_AVRCP_SOURCE = a phone's A2DP/AVRCP (stock media profile)
    static final int HFP = 2;                // DSIBluetooth.SERVICETYPE_TELEPHONY_HFP
    static final int ROLE_PRIO = 1;          // DSIBluetooth.DEVICEROLE_PRIO
    static final int MAX_REQUESTS = 6;       // per session: the stock phone ASL may reconnect A2DP; never fight it forever

    private static int requests;             // D-081: drop rounds this session (each round = one call per service bit)
    private static boolean disabled;
    private static boolean listening;        // D-081: our DSIBluetoothListener is registered on the SMI target
    static volatile AslHmiSink.Log listenerLog;
    /** D-079: set when a tap's connect was skipped because the ignition (clamp S) is off; the poller fails the tap */
    static volatile long ignitionRefusedAt = -1L;
    private static int lastServices = -1;    // change-only log of the phone's service set (-1 = not logged this session)
    /** D-077: marker wcarhmi.btfull - drop every active service of the CarPlay phone, not only its media link */
    static volatile boolean full;

    private BtDsi() {
    }

    /** a new session (or none): the request budget starts again */
    static synchronized void reset() {
        requests = 0;
        lastServices = -1;
    }

    /** the services to disconnect for a phone with this service set: its media link, or with full every service (pure) */
    static int dropMask(int services, boolean all) {
        return all ? services : services & MEDIA;
    }

    /** D-081: a service mask as single service bits in the stock disconnect order: media 65536, HFP 2, SIMAP 4, then the
     *  remaining bits from the lowest (pure) */
    static int[] split(int mask) {
        int n = 0;
        for (int b = 0; b < 32; b++) {
            if ((mask & (1 << b)) != 0) {
                n++;
            }
        }
        int[] out = new int[n];
        int k = 0;
        int[] first = {MEDIA, HFP, 4};
        for (int i = 0; i < first.length; i++) {
            if ((mask & first[i]) != 0) {
                out[k++] = first[i];
                mask &= ~first[i];
            }
        }
        for (int b = 0; b < 32; b++) {
            if ((mask & (1 << b)) != 0) {
                out[k++] = 1 << b;
            }
        }
        return out;
    }

    /** a phone's service set: TrustedDevice.activeServiceTypes plus ConnectedDevice.connectedServices[] (pure) */
    static int services(int active, int[] connected) {
        int s = active;
        for (int i = 0; connected != null && i < connected.length; i++) {
            if (connected[i] > 0) {
                s |= connected[i];
            }
        }
        return s;
    }

    /** worker thread: queue one check-and-drop on the ASL thread */
    static void check(final String mac, final AslHmiSink.Log log) {
        synchronized (BtDsi.class) {
            if (disabled) {
                return;                      // D-081: past MAX_REQUESTS drop() still runs, log-only (service changes)
            }
        }
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (ts == null) {
            return;
        }
        ts.enqueue(new Runnable() {
            public void run() {
                try {
                    drop(mac, log);
                } catch (LinkageError e) {
                    synchronized (BtDsi.class) {
                        disabled = true;
                    }
                    log.log("btspi: A2DP fallback disabled (" + e + ")");
                } catch (Throwable t) {
                    log.log("btspi: A2DP fallback failed: " + t);
                }
            }
        });
    }

    /** the App-Connect tap with no session: ask for HFP to the paired phone named name (ASL thread, never throws) */
    static void connect(final String name, final AslHmiSink.Log log) {
        synchronized (BtDsi.class) {
            if (disabled) {
                return;
            }
        }
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (ts == null || name == null || name.length() == 0) {
            return;
        }
        ts.enqueue(new Runnable() {
            public void run() {
                try {
                    Object[] dev = find(null, name);
                    if (dev == null) {
                        log.log("bt-connect: no paired phone named " + WcarHmiBridge.red(name) + " - tap left to Wi-Fi browsing");
                        return;
                    }
                    String addr = (String) dev[0];
                    int active = ((Integer) dev[1]).intValue();
                    if (active != 0) {
                        // D-088 (trial 37): connected by the car with no iAP2 link - iOS never opens it itself then
                        log.log("bt-connect: " + WcarHmiBridge.red(addr) + " already connected (services 0x" + Integer.toHexString(active) + ")");
                        requestIap(addr, "tap", log);
                        return;
                    }
                    if (!clampSOn()) {
                        // D-079 (trials 30/31, FACT-ARTIFACT /eso/bin/apps/bluetooth): CBT_APP::isConnectionAllowed
                        // refuses "Clamp S off!" and CBT_TOPO_2TEL::hmiConnect drops the request without a reply; with
                        // the ignition off only the phone can start the connection
                        ignitionRefusedAt = System.currentTimeMillis();
                        log.log("bt-connect: skipped - the ignition (clamp S) is off and the car's Bluetooth app refuses "
                                + "car-side connects; switch the ignition on, or connect from the phone");
                        return;
                    }
                    DSIBluetooth bt = service();
                    if (bt == null) {
                        log.log("bt-connect: DSIBluetooth not available");
                        return;
                    }
                    listen(log);
                    bt.requestConnectService(addr, HFP, ROLE_PRIO);
                    log.log("bt-connect: requestConnectService(" + WcarHmiBridge.red(addr) + ", HFP, PRIO) - the phone joins over Bluetooth");
                } catch (LinkageError e) {
                    synchronized (BtDsi.class) {
                        disabled = true;
                    }
                    log.log("bt-connect: disabled (" + e + ")");
                } catch (Throwable t) {
                    log.log("bt-connect: failed: " + t);
                }
            }
        });
    }

    /**
     * D-088 (OI-1, trial 37): on a connection the car starts (its own reconnect at ignition, or the tap's HFP request)
     * iOS does not open iAP2 by itself; the accessory must (MFi reconnect rule). libbtiap's connect_out does it -
     * CMGR link, SDP query for the phone's iAP2 record, RFCOMM client open - when this request file names the phone
     * and install.sh armed it (W2_BTOUT=1; otherwise the module ignores the file). One line: the BD_ADDR as 12 hex
     * digits, display order. Written on the App-Connect tap with the phone already connected, and once per Bluetooth
     * connection when the phone has been up AUTO_SETTLE_MS with no iAP2 link and no session. Marker wcarhmi.nobtout =
     * never written.
     */
    static String CONNECT_REQ = "/dev/shmem/wcar_btconnect.req";
    static final long AUTO_POLL_MS = 1000L;
    static final long AUTO_SETTLE_MS = 2500L;   // a phone that opens iAP2 itself does so within this (D-133: was 4 s; libbtiap drops a late request)
    static final int AUTO_NONE = 0;
    static final int AUTO_REQUEST = 1;
    /** D-088: marker wcarhmi.nobtout - no connect_out requests */
    static volatile boolean noout;
    private static long autoPollAt = -1L, autoSeenAt = -1L;
    private static boolean autoSent, autoBroken;
    private static String autoErr = "";

    /** D-088: hand the phone's address to libbtiap's connect_out (ASL thread; never throws) */
    static boolean requestIap(String addr, String why, AslHmiSink.Log log) {
        String hex = norm(addr);
        if (noout) {
            log.log("bt-connect: " + why + " - no connect_out request (marker wcarhmi.nobtout)");
            return false;
        }
        if (hex.length() != 12) {
            log.log("bt-connect: " + why + " - no connect_out request (address " + WcarHmiBridge.red(addr) + " is not 6 bytes)");
            return false;
        }
        boolean ok = AslFeedbackSink.writeAtomically(CONNECT_REQ, hex + "\n");
        log.log("bt-connect: " + why + " - connect_out request for " + WcarHmiBridge.red(addr)
                + (ok ? " written (libbtiap opens iAP2 to the phone when W2_BTOUT armed it)" : " could not be written"));
        return ok;
    }

    /**
     * D-088: the automatic request, one step per poll of the phone's service set (synchronized; pure apart from the
     * per-connection state). services 0 = not connected: the state starts again. A link (stage BT_LINK or later)
     * during the connection settles it - the phone opened iAP2 itself, or a session ran; after the session the car
     * does not reopen it. Otherwise, once the phone has been up AUTO_SETTLE_MS, one request while allowed.
     */
    static synchronized int autoStep(int services, boolean allowed, boolean linked, long now) {
        if (services == 0) {
            autoSeenAt = -1L;
            autoSent = false;
            return AUTO_NONE;
        }
        if (autoSeenAt < 0L || now < autoSeenAt) {
            autoSeenAt = now;
        }
        if (linked) {
            autoSent = true;
            return AUTO_NONE;
        }
        if (autoSent || !allowed || now - autoSeenAt < AUTO_SETTLE_MS) {
            return AUTO_NONE;
        }
        autoSent = true;
        return AUTO_REQUEST;
    }

    /** host tests: a fresh per-connection state */
    static synchronized void autoReset() {
        autoPollAt = -1L;
        autoSeenAt = -1L;
        autoSent = false;
    }

    /** D-088, poll thread: every AUTO_POLL_MS read the phone's service set on the ASL thread and apply autoStep */
    static void autoConnect(final String name, final boolean allowed, final boolean linked, final AslHmiSink.Log log, final long now) {
        synchronized (BtDsi.class) {
            if (disabled || autoBroken || name == null || name.length() == 0) {
                return;
            }
            if (autoPollAt >= 0L && now >= autoPollAt && now - autoPollAt < AUTO_POLL_MS) {
                return;
            }
            autoPollAt = now;
        }
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (ts == null) {
            return;
        }
        ts.enqueue(new Runnable() {
            public void run() {
                try {
                    Object[] dev = find(null, name);
                    int svc = dev == null ? 0 : ((Integer) dev[1]).intValue();
                    if (autoStep(svc, allowed && !noout, linked, now) == AUTO_REQUEST) {
                        requestIap((String) dev[0], "the phone has been connected over Bluetooth for "
                                + (AUTO_SETTLE_MS / 100L) + "00 ms (services 0x" + Integer.toHexString(svc)
                                + ") with no iAP2 link", log);
                    }
                    autoErr = "";
                } catch (LinkageError e) {
                    synchronized (BtDsi.class) {
                        autoBroken = true;
                    }
                    log.log("bt-connect: automatic connect_out disabled (" + e + ")");
                } catch (Throwable t) {
                    if (!String.valueOf(t).equals(autoErr)) {
                        autoErr = String.valueOf(t);
                        log.log("bt-connect: automatic connect_out check failed: " + t);
                    }
                }
            }
        });
    }

    static final long WATCH_MS = 15000L;
    private static long lastWatchAt = -1L;
    private static String lastWatch;
    private static boolean notifying;        // D-085: our listener gets the reconnect / service-request notifications
    /** D-085: marker wcarhmi.nobtwatch - no bt-watch */
    static volatile boolean nowatch;
    private static boolean watchBroken;      // D-085: a LinkageError switched bt-watch off for this run

    /** D-085: the logged view of a paired phone's stock TrustedDevice (pure) */
    static String describe(int role, int cls, int security, int linkMode, int strength, int last, int active, int offered) {
        return "role " + role + " class 0x" + Integer.toHexString(cls) + " security " + security + " linkMode " + linkMode
                + " linkkeyStrength " + strength + " lastConnected 0x" + Integer.toHexString(last) + " active 0x"
                + Integer.toHexString(active) + " offered 0x" + Integer.toHexString(offered);
    }

    /**
     * D-085, read-only (trial 36): with the ignition on (clamp S since 134 s), neither the car's own reconnect
     * (CBT_ACTION_CLAMPSSWITCHED::onClampSOn -> initializeReconnect) nor the tap's requestConnectService brought up a link
     * - the tap's HFP request stayed pending 96 s and failed when the phone dropped A2DP - while a connection started on
     * the phone worked. The native app (/eso/bin/apps/bluetooth c18bfb4c) keeps per-service reconnect lists
     * (CBT_RECONMGR, persisted), drops a device whose link key "has become invalid" (CBT_APP::updDeviceRecord),
     * refuses a reconnect for an insufficient key (CBT_ACTION_RECONNECTSERVICE) and blacklists a failed slot for the
     * cycle (CBT_RECO_TOPO). This logs the facts that tell those apart: the paired phone's TrustedDevice fields on
     * change (every WATCH_MS, poll thread -> ASL thread), and once per run our listener subscribes to the car's
     * service-request state (8), reconnect indicator (10) and prioritized-reconnect (17) updates. No request is sent.
     */
    static void watch(final String name, final AslHmiSink.Log log, long now) {
        synchronized (BtDsi.class) {
            if (disabled || nowatch || watchBroken || name == null || name.length() == 0) {
                return;
            }
            if (lastWatchAt >= 0L && now >= lastWatchAt && now - lastWatchAt < WATCH_MS) {
                return;
            }
            lastWatchAt = now;
        }
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (ts == null) {
            return;
        }
        ts.enqueue(new Runnable() {
            public void run() {
                try {
                    Object[] e = locate(null, name);
                    String d;
                    if (e == null) {
                        d = "not in the car's trusted list";
                    } else {
                        Object td = e[1];
                        Class c = td.getClass();
                        d = describe(c.getField("deviceRole").getInt(td), c.getField("deviceClass").getInt(td),
                                c.getField("deviceSecurity").getInt(td), c.getField("linkMode").getInt(td),
                                c.getField("linkkeyStrength").getInt(td), c.getField("lastConnectedServiceTypes").getInt(td),
                                c.getField("activeServiceTypes").getInt(td), c.getField("offeredServiceTypes").getInt(td));
                    }
                    boolean changed;
                    synchronized (BtDsi.class) {
                        changed = !d.equals(lastWatch);
                        lastWatch = d;
                    }
                    if (changed) {
                        log.log("bt-watch: paired phone " + WcarHmiBridge.red(name) + ": " + d
                                + " (clamp S " + (clampSOn() ? "on" : "off") + ")");
                    }
                    boolean sub;
                    synchronized (BtDsi.class) {
                        sub = !notifying;
                        notifying = true;
                    }
                    if (sub) {
                        listen(log);
                        DSIBluetooth bt = service();
                        if (bt != null) {
                            bt.setNotification(new int[]{8, 10, 17}, new BtDsiListener());
                            log.log("bt-watch: subscribed to the car's service-request state, reconnect indicator and "
                                    + "prioritized-reconnect updates (read-only)");
                        }
                    }
                } catch (LinkageError le) {
                    synchronized (BtDsi.class) {
                        watchBroken = true;
                    }
                    log.log("bt-watch: disabled (" + le + ")");
                } catch (Throwable t) {
                    log.log("bt-watch: failed: " + t);
                }
            }
        });
    }

    /** D-081: register our DSIBluetoothListener on the SMI target once (ASL thread), so responses and timeouts are logged */
    private static void listen(AslHmiSink.Log log) {
        listenerLog = log;
        synchronized (BtDsi.class) {
            if (listening) {
                return;
            }
            listening = true;
        }
        try {
            Object t = StockGate.smiTarget();
            if (t instanceof Target) {
                DSIProxyFactory.getDSIProxyAPI().getDSIProxy().addResponseListener((Target) t, DSIBluetoothListener.class, new BtDsiListener());
                log.log("btspi: DSIBluetooth response listener registered (disconnect results and timeouts are logged)");
            }
        } catch (Throwable e) {
            log.log("btspi: DSIBluetooth response listener not registered: " + e);
        }
    }

    /** D-079: the stock phone ASL's clamp-S flag (ASLPhoneData.isClampSOn, kept by HsmPhonePhoneAvailability); unknown
     *  (class or field missing) = on, i.e. the request goes out as before */
    static boolean clampSOn() {
        try {
            Class pd = Class.forName("de.vw.mib.asl.internal.phone.ASLPhoneData");
            Object data = pd.getMethod("getInstance", new Class[0]).invoke(null, new Object[0]);
            return data == null || pd.getField("isClampSOn").getBoolean(data);
        } catch (Throwable t) {
            return true;
        }
    }

    private static DSIBluetooth service() throws Exception {
        Object t = StockGate.smiTarget();
        if (!(t instanceof Target)) {
            return null;
        }
        return (DSIBluetooth) DSIProxyFactory.getDSIProxyAPI().getDSIProxy().getService((Target) t, DSIBluetooth.class);
    }

    private static void drop(String mac, AslHmiSink.Log log) throws Exception {
        Object[] dev = find(mac, null);
        if (dev == null) {
            log.log("btspi: A2DP fallback - " + WcarHmiBridge.red(mac) + " is not a connected Bluetooth device (nothing to drop)");
            synchronized (BtDsi.class) {
                requests++;
            }
            return;
        }
        String addr = (String) dev[0];
        int svc = ((Integer) dev[1]).intValue();
        boolean all = full;
        boolean changed;
        synchronized (BtDsi.class) {
            changed = svc != lastServices;
            lastServices = svc;
        }
        if (changed) {
            log.log("btspi: phone " + WcarHmiBridge.red(addr) + " services 0x" + Integer.toHexString(svc)
                    + " (media " + ((svc & MEDIA) != 0 ? "up" : "down") + ", phone " + ((svc & 22) != 0 ? "up" : "down")
                    + (all ? "; btfull" : "") + ")");
        }
        int mask = dropMask(svc, all);
        if (mask == 0) {
            return;                          // nothing of ours to drop: no log spam on the 10 s re-check
        }
        synchronized (BtDsi.class) {
            if (requests >= MAX_REQUESTS) {
                return;                      // D-081: budget spent - log-only from here (the change line above)
            }
        }
        DSIBluetooth bt = service();
        if (bt == null) {
            log.log("btspi: A2DP fallback - DSIBluetooth not available, retrying");
            return;
        }
        listen(log);
        int[] bits = split(mask);
        StringBuffer sent = new StringBuffer();
        for (int i = 0; i < bits.length; i++) {
            bt.requestDisconnectService(addr, bits[i]);   // D-081: one service per call, stock order
            sent.append(i == 0 ? "0x" : " + 0x").append(Integer.toHexString(bits[i]));
        }
        int n;
        synchronized (BtDsi.class) {
            n = ++requests;
        }
        log.log("btspi: " + (all ? "Bluetooth drop (btfull)" : "A2DP fallback") + " - requestDisconnectService("
                + WcarHmiBridge.red(addr) + ", " + sent + ") round #" + n + ", ignition " + (clampSOn() ? "on" : "OFF (the car's "
                + "Bluetooth app may refuse)") + (all ? " (every active service, as stock CarPlay mode)" : " (media link only; HFP kept for calls)"));
    }

    /**
     * {deviceAddress, services} of the trusted device whose address is mac (any case/separator) or, with mac null, whose
     * name is name (case and apostrophe form ignored), or null; services = {@link #services(int, int[])}
     */
    static Object[] find(String mac, String name) throws Exception {
        Object[] e = locate(mac, name);
        if (e == null) {
            return null;
        }
        Object td = e[1], cd = e[2];
        int active = td.getClass().getField("activeServiceTypes").getInt(td);
        int[] conn = null;
        try {
            conn = (int[]) cd.getClass().getField("connectedServices").get(cd);
        } catch (Throwable t) {
            // older layout: activeServiceTypes alone
        }
        return new Object[]{e[0], new Integer(services(active, conn))};
    }

    /** the stock ASLPhoneData entry for mac (or the phone named name): {deviceAddress, TrustedDevice, ConnectedDevice} */
    private static Object[] locate(String mac, String name) throws Exception {
        String want = mac != null ? norm(mac) : null;
        String wantName = name != null ? normName(name) : null;
        if (want != null ? want.length() != 12 : wantName == null || wantName.length() == 0) {
            return null;
        }
        Class pd = Class.forName("de.vw.mib.asl.internal.phone.ASLPhoneData");
        Object data = pd.getMethod("getInstance", new Class[0]).invoke(null, new Object[0]);
        if (data == null) {
            return null;
        }
        HashMap map = (HashMap) pd.getField("trustedBTDevices").get(data);
        if (map == null) {
            return null;
        }
        synchronized (map) {
            for (Iterator it = map.values().iterator(); it.hasNext();) {
                Object cd = it.next();
                if (cd == null) {
                    continue;
                }
                Field df = cd.getClass().getField("device");
                Object td = df.get(cd);
                if (td == null) {
                    continue;
                }
                String addr = (String) td.getClass().getField("deviceAddress").get(td);
                String dn = (String) td.getClass().getField("deviceName").get(td);
                boolean hit = want != null ? addr != null && norm(addr).equals(want) : dn != null && normName(dn).equals(wantName);
                if (addr != null && hit) {
                    return new Object[]{addr, td, cd};
                }
            }
        }
        return null;
    }

    /** names compare without case and with U+2019 as ' (iOS writes "Sam’s iPhone", the car may keep either) */
    static String normName(String n) {
        return n.trim().replace('\u2019', '\'').toLowerCase();
    }

    static String norm(String mac) {
        StringBuffer b = new StringBuffer(12);
        for (int i = 0; mac != null && i < mac.length(); i++) {
            char c = Character.toUpperCase(mac.charAt(i));
            if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')) {
                b.append(c);
            }
        }
        return b.toString();
    }
}
