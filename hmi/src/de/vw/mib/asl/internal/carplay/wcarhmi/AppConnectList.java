package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.internal.smartphoneintegration.transformer.SmartPhoneIntegrationDeviceListCollector;
import org.dsi.ifc.smartphoneintegration.Device;

/**
 * D-062 (owner, 2026-10-17: "unlike MIB3, doesn't show paired devices ... B please"): the phone wcard_v2 is paired
 * with appears in the stock App-Connect device list (ASL list 2910025) as "<name> (wireless)", and a tap on it asks
 * wcard_v2 to connect now.
 *
 * Stock facts this relies on (FACT-ARTIFACT, exact K4525 decompile, research/notes/2026-10-17_WCAR_APPCONNECT_LIST.md):
 * - SMI fills 2910025 only in DSIHandler.updateHmiDeviceList -> DeviceList.updateDeviceList (max 2 DSI devices),
 *   replacing the whole list; rows are SmartPhoneIntegrationDeviceListCollector, rendered by the stock transformer
 *   (column 0 = name, column 2 = CarPlay when the DSI method has bit 2 or 4). Nothing else reads the list.
 * - A tap sends HMI event SELECT_DEVICE_LIST2 (1076641839: int0 = list index, int1 = model method) to every
 *   observer. SMI sets its connection state to 1 (list locked, 45 s reset timer 100012), then ignores an index
 *   outside its DSI array. Its own 100012 handler later does exactly setCurrentConnectionState(0).
 *
 * Rules (all on the SMI task thread, see AppConnectTarget, so the list is never written concurrently with SMI):
 * - our row is shown only while App-Connect lists NO device and SMI is idle (state 0, no call): then its index (0)
 *   is outside SMI's DSI array, so a tap can never select a real device; any cable device or SMI activity removes
 *   it, and every SMI rebuild drops it until the next sync re-adds it;
 * - a tap on our row writes the connect request for wcard_v2, tells the poller (connecting popup), and then lifts
 *   SMI's state-1 lock early with the same call SMI's own timer would make, only while that state is still the
 *   unresolved one from this tap (timer running, index still outside the DSI array).
 * Pure Java 1.3 (host-testable through the two ports); framework types only in AppConnectTarget.
 */
final class AppConnectList {
    static final int ROW_DEVICE_ID = 0x57430001;   // 'WC' + 1: never a DSI device id (those are small)
    static final int DSI_CARPLAY = 4;             // SmartPhoneIntegrationHelper.convertModelToDsiConnectionmethod(2)
    static final String SUFFIX = " (wireless)";

    /** The list as SMI keeps it (GenericASLList 2910025 on the car, a fake in the host test). */
    interface ListPort {
        boolean windowed();
        int count();
        Object row(int i);
        void replace(Object[] rows);
    }

    /** The SMI state this needs (SmartPhoneIntegrationGlobalProperyAccessor + its HsmTarget timer on the car). */
    interface SmiPort {
        int state();
        int dsiCount();
        boolean callActive();
        boolean resetTimerActive();
        void endConnecting();   // setCurrentConnectionState(0): SMI's own 100012 action
    }

    /** One list row: the stock collector, so the stock transformer renders it unchanged. */
    static final class Row extends SmartPhoneIntegrationDeviceListCollector {
        final String label;

        Row(String label) {
            super(new Device(ROW_DEVICE_ID, label, 0, "", DSI_CARPLAY));
            this.label = label;
        }
    }

    private Row row;
    private String lastWhy = "";
    /** D-074: the index of our row in the App-Connect list, -1 = not shown (written on the SMI thread) */
    static volatile int shownIndex = -1;

    /**
     * The phone name from wcard_v2's RAM record (/dev/shmem/wcar_phones.txt: proto=1, slot=1, name=..., version=...
     * last), or null when the file is absent, incomplete (no version= last line) or has no name.
     */
    static String phoneName(String text) {
        if (text == null) {
            return null;
        }
        String name = null;
        String last = "";
        int pos = 0;
        while (pos < text.length()) {
            int nl = text.indexOf('\n', pos);
            if (nl < 0) {
                nl = text.length();
            }
            String line = text.substring(pos, nl);
            if (line.endsWith("\r")) {
                line = line.substring(0, line.length() - 1);
            }
            pos = nl + 1;
            if (line.length() == 0) {
                continue;
            }
            if (line.startsWith("name=")) {
                name = line.substring(5);
            }
            last = line;
        }
        if (!last.startsWith("version=") || name == null) {
            return null;
        }
        StringBuffer b = new StringBuffer(name.length());
        for (int i = 0; i < name.length(); i++) {
            char c = name.charAt(i);
            if (c >= ' ' && c != 0x7f) {
                b.append(c);
            }
        }
        String n = b.toString().trim();
        return n.length() == 0 ? null : n;
    }

    /** "<name> (wireless)" within the popup label budget, or null when the phone record has no usable name. */
    static String label(String name) {
        if (name == null) {
            return null;
        }
        String n = name.trim();
        if (n.length() == 0) {
            return null;
        }
        int room = StatusV2.MAX_NAME - SUFFIX.length();
        if (n.length() > room) {
            n = n.substring(0, room).trim();
        }
        return n + SUFFIX;
    }

    /** null = show our row; otherwise why it is withheld. stockRows = list rows that are not ours. */
    static String withhold(boolean enabled, String name, int stockRows, SmiPort smi) {
        if (!enabled) {
            return "off";
        }
        if (label(name) == null) {
            return "no remembered phone";
        }
        if (smi.callActive()) {
            return "phone call active";
        }
        int st = smi.state();
        if (st != 0) {
            return "App-Connect busy (SMI state " + st + ")";
        }
        int dsi = smi.dsiCount();
        if (stockRows != 0 || dsi != 0) {
            return "a cable device is listed (" + stockRows + " row(s), " + dsi + " device(s))";
        }
        return null;
    }

    /**
     * SMI thread: make the list match the rules. Returns a log line when something changed (row added/removed or
     * the reason changed), else null. Stock rows are always kept, in their order.
     */
    String sync(ListPort list, SmiPort smi, boolean enabled, String name) {
        if (list.windowed()) {
            throw new IllegalStateException("device list is windowed - not touching it");
        }
        int n = list.count();
        if (n < 0 || n > 8) {
            throw new IllegalStateException("unexpected device list size " + n);
        }
        Object[] stock = new Object[n];
        int ns = 0;
        int ours = 0;
        for (int i = 0; i < n; i++) {
            Object o = list.row(i);
            if (o instanceof Row) {
                ours++;
            } else {
                stock[ns++] = o;
            }
        }
        String why = withhold(enabled, name, ns, smi);
        String want = why == null ? label(name) : null;
        shownIndex = want != null ? ns : -1;          // D-074: our row's index for ASL 2910017 (stock "active row")
        if (want != null && (this.row == null || !this.row.label.equals(want))) {
            this.row = new Row(want);
        }
        boolean ok = want == null ? ours == 0 : ours == 1 && ns == 0 && n == 1 && list.row(0) == this.row;
        String out = null;
        if (!ok) {
            Object[] rows = new Object[ns + (want != null ? 1 : 0)];
            for (int i = 0; i < ns; i++) {
                rows[i] = stock[i];
            }
            if (want != null) {
                rows[ns] = this.row;
            }
            list.replace(rows);
            out = want != null ? "appconnect list: row shown (" + WcarHmiBridge.red(want) + ")"
                    : "appconnect list: row removed (" + why + ")";
        }
        String w = why == null ? "" : why;
        if (!w.equals(this.lastWhy)) {
            if (out == null) {
                out = "appconnect list: " + (why == null ? "row stays" : "withheld: " + why);
            }
            this.lastWhy = w;
        }
        return out;
    }

    /**
     * D-063 evidence (read-only): one line describing what App-Connect sees - its state, the call flag and every DSI
     * device (id, DSI method, connection type, blacklisted, redacted name, address shape) plus the connected device.
     * Logged on change so a trial shows exactly what happens when the phone is plugged in during a wireless session
     * (the input to the wireless-over-wired priority design). Names keep 3 characters, addresses only their shape.
     */
    static String describe(int state, boolean call, int[] id, int[] method, int[] type, boolean[] black, String[] name,
            String[] addr, int connectedId, int connectedLastMethod) {
        StringBuffer b = new StringBuffer(160);
        b.append("smi: state ").append(state).append(call ? " call" : "").append(", ").append(id.length).append(" device(s)");
        for (int i = 0; i < id.length; i++) {
            b.append(" [id ").append(id[i]).append(" m").append(method[i]).append(" t").append(type[i])
                    .append(black[i] ? " blacklisted" : "").append(' ').append(WcarHmiBridge.red(name[i]))
                    .append(" addr ").append(addrShape(addr[i])).append(']');
        }
        if (connectedId >= 0) {
            b.append(", connected id ").append(connectedId).append(" last-m").append(connectedLastMethod);
        }
        return b.toString();
    }

    static String addrShape(String a) {
        if (a == null || a.length() == 0) {
            return "-";
        }
        String tail = a.length() > 2 ? a.substring(a.length() - 2) : a;
        return "len=" + a.length() + (a.indexOf(':') >= 0 ? " mac-like" : "") + " ..." + tail;
    }

    /** SMI thread: the label of our row at that index, or null for a stock row / out of range. */
    static String tapped(ListPort list, int index) {
        if (index < 0 || index >= list.count()) {
            return null;
        }
        Object o = list.row(index);
        return o instanceof Row ? ((Row) o).label : null;
    }

    /**
     * SMI thread, shortly after our tap: lift SMI's lock only while it is the unresolved state 1 our tap caused
     * (reset timer still running, index still outside the DSI array). 1 = released, 0 = not (yet) in that state,
     * -1 = SMI moved on by itself (another state / a real device appeared) - leave it alone.
     */
    static int release(SmiPort smi, int tapIndex) {
        int st = smi.state();
        if (st == 0) {
            return 0;
        }
        if (st != 1 || !smi.resetTimerActive() || smi.dsiCount() > tapIndex) {
            return -1;
        }
        smi.endConnecting();
        return 1;
    }
}
