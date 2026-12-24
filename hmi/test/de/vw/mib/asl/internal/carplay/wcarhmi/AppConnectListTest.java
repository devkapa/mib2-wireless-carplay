package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.internal.smartphoneintegration.transformer.SmartPhoneIntegrationDeviceListCollector;
import de.vw.mib.asl.internal.smartphoneintegration.transformer.SmartPhoneIntegrationDeviceListsTransformer;
import org.dsi.ifc.smartphoneintegration.Device;

import java.util.ArrayList;
import java.util.List;

/** Host test of the D-062 App-Connect row logic against fake list/SMI ports; rows rendered by the REAL stock transformer. */
public class AppConnectListTest {
    static int checks, fails;

    static void check(boolean ok, String what) {
        checks++;
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) fails++;
    }

    /** GenericASLList 2910025 as SMI uses it: whole-list replace, row access. */
    static class FakeList implements AppConnectList.ListPort {
        Object[] rows = new Object[0];
        boolean windowed;
        int writes;
        public boolean windowed() { return windowed; }
        public int count() { return rows.length; }
        public Object row(int i) { return rows[i]; }
        public void replace(Object[] r) { rows = r; writes++; }
    }

    static class FakeSmi implements AppConnectList.SmiPort {
        int state, dsi;
        boolean call, timer;
        final List<String> calls = new ArrayList<String>();
        public int state() { return state; }
        public int dsiCount() { return dsi; }
        public boolean callActive() { return call; }
        public boolean resetTimerActive() { return timer; }
        public void endConnecting() { calls.add("state0"); state = 0; timer = false; }
    }

    static SmartPhoneIntegrationDeviceListCollector usb(String name) {
        return new SmartPhoneIntegrationDeviceListCollector(new Device(3, name, 1, "00:11", 4));
    }

    public static void main(String[] args) {
        // ---- the RAM phone record wcard_v2 writes
        check("Sam’s iPhone".equals(AppConnectList.phoneName("proto=1\nslot=1\nname=Sam’s iPhone\nversion=wcard-2.8\n")),
                "record parsed, U+2019 kept");
        check(AppConnectList.phoneName("proto=1\nslot=1\nname=Sam's iPhone\n") == null, "no version= last line (incomplete write) -> null");
        check(AppConnectList.phoneName(null) == null && AppConnectList.phoneName("") == null, "absent/empty -> null");
        check("Phone".equals(AppConnectList.phoneName("proto=1\r\nname=Ph\u0007one \r\nversion=x\r\n")), "CRLF, control chars dropped, trimmed");
        check(AppConnectList.phoneName("proto=1\nname=  \nversion=x\n") == null, "blank name -> null");

        // ---- label
        check("Sam's iPhone (wireless)".equals(AppConnectList.label("Sam's iPhone")), "label = name + (wireless)");
        String lng = AppConnectList.label("A very long phone name that goes on and on");
        check(lng.length() <= StatusV2.MAX_NAME && lng.endsWith(" (wireless)"), "long name cut to the popup budget (" + lng.length() + ")");
        check(AppConnectList.label(" ") == null && AppConnectList.label(null) == null, "no usable name -> no label");

        // ---- the stock transformer renders our row exactly like a cable iPhone row with the CarPlay plate
        AppConnectList.Row r = new AppConnectList.Row("Sam's iPhone (wireless)");
        SmartPhoneIntegrationDeviceListsTransformer tf = new SmartPhoneIntegrationDeviceListsTransformer();
        check("Sam's iPhone (wireless)".equals(tf.getString(0, r)), "stock transformer: column 0 = our label");
        check(tf.getBoolean(2, r) && !tf.getBoolean(1, r) && !tf.getBoolean(3, r) && !tf.getBoolean(4, r),
                "stock transformer: CarPlay plate only (no MirrorLink / Android Auto / CarLife)");
        check(r.getDeviceID() == AppConnectList.ROW_DEVICE_ID && r.getDeviceConnectionMethod() == 4, "synthetic DSI device: own id, method 4 (CarPlay)");

        // ---- sync
        AppConnectList al = new AppConnectList();
        FakeList l = new FakeList();
        FakeSmi smi = new FakeSmi();
        String s = al.sync(l, smi, true, "Sam's iPhone");
        check(l.rows.length == 1 && l.rows[0] instanceof AppConnectList.Row && s != null && s.indexOf("row shown") > 0,
                "empty list, SMI idle -> our row at index 0");
        Object first = l.rows[0];
        check(al.sync(l, smi, true, "Sam's iPhone") == null && l.writes == 1 && l.rows[0] == first, "steady state: no write, same row object");
        l.rows = new Object[0];   // SMI rebuilt the list from DSI (updateHmiDeviceList)
        al.sync(l, smi, true, "Sam's iPhone");
        check(l.rows.length == 1 && l.rows[0] == first, "SMI rebuild dropped it -> re-added on the next sync");

        // a cable phone appears: SMI rebuilds with its row; ours must go, stock row kept untouched
        Object cable = usb("Work phone");
        l.rows = new Object[]{cable};
        smi.dsi = 1;
        s = al.sync(l, smi, true, "Sam's iPhone");
        check(l.rows.length == 1 && l.rows[0] == cable && s.indexOf("cable device") > 0, "cable device listed (SMI rebuilt) -> no row of ours");
        l.rows = new Object[]{cable, first};   // e.g. our row survived a partial update
        al.sync(l, smi, true, "Sam's iPhone");
        check(l.rows.length == 1 && l.rows[0] == cable, "cable device + our row -> ours removed, stock row kept");
        l.rows = new Object[0];
        smi.dsi = 0;
        al.sync(l, smi, true, "Sam's iPhone");
        check(l.rows.length == 1, "cable gone -> row back");

        // SMI busy / call / switch off / phone record gone: removed
        smi.state = 1;
        s = al.sync(l, smi, true, "Sam's iPhone");
        check(l.rows.length == 0 && s.indexOf("busy") > 0, "SMI connecting (state 1) -> removed");
        smi.state = 0;
        al.sync(l, smi, true, "Sam's iPhone");
        smi.call = true;
        s = al.sync(l, smi, true, "Sam's iPhone");
        check(l.rows.length == 0 && s.indexOf("call") > 0, "phone call active -> removed (no tap can reach SMI's call branch)");
        smi.call = false;
        al.sync(l, smi, true, "Sam's iPhone");
        s = al.sync(l, smi, false, "Sam's iPhone");
        check(l.rows.length == 0 && s.indexOf("off") > 0, "stage H off (card out / wcarhmi.off / nolist) -> removed");
        int w0 = l.writes;
        check(al.sync(l, smi, false, "Sam's iPhone") == null && l.writes == w0, "off and already removed: no write, no log");
        al.sync(l, smi, true, "Sam's iPhone");
        s = al.sync(l, smi, true, null);
        check(l.rows.length == 0 && s.indexOf("no remembered phone") > 0, "phone record gone (uninstall) -> removed");

        // name change -> new label
        al.sync(l, smi, true, "Sam's iPhone");
        al.sync(l, smi, true, "Sam's iPhone 16");
        check(l.rows.length == 1 && "Sam's iPhone 16 (wireless)".equals(((AppConnectList.Row) l.rows[0]).label), "renamed phone -> label follows");

        // refuses odd list shapes
        boolean threw = false;
        l.windowed = true;
        try { al.sync(l, smi, true, "x"); } catch (IllegalStateException e) { threw = true; }
        check(threw, "windowed list -> refuse (feature stops)");
        l.windowed = false;
        threw = false;
        l.rows = new Object[9];
        try { al.sync(l, smi, true, "x"); } catch (IllegalStateException e) { threw = true; }
        check(threw, "implausible list size -> refuse");

        // ---- taps
        l.rows = new Object[0];
        al.sync(l, smi, true, "Sam's iPhone");
        check("Sam's iPhone (wireless)".equals(AppConnectList.tapped(l, 0)), "tap on index 0 = our row");
        check(AppConnectList.tapped(l, 1) == null && AppConnectList.tapped(l, -1) == null, "out of range -> not ours");
        l.rows = new Object[]{cable};
        check(AppConnectList.tapped(l, 0) == null, "tap on a stock row -> left to SMI");

        // ---- release of SMI's state-1 lock after our tap
        FakeSmi m = new FakeSmi();
        check(AppConnectList.release(m, 0) == 0 && m.calls.isEmpty(), "SMI has not handled the tap yet (state 0) -> retry later");
        m.state = 1; m.timer = true;
        check(AppConnectList.release(m, 0) == 1 && m.calls.size() == 1 && m.state == 0, "state 1 + reset timer + index outside DSI -> state 0 (SMI's own timer action)");
        m.state = 1; m.timer = false;
        check(AppConnectList.release(m, 0) == -1 && m.calls.size() == 1, "no reset timer running -> not ours to touch");
        m.state = 1; m.timer = true; m.dsi = 1;
        check(AppConnectList.release(m, 0) == -1 && m.calls.size() == 1, "a real device took index 0 meanwhile -> leave SMI alone");
        m.state = 5; m.dsi = 0;
        check(AppConnectList.release(m, 0) == -1 && m.calls.size() == 1, "SMI connected something (state 5) -> leave it alone");

        // ---- D-063 evidence line (read-only plug-in observation)
        String obs = AppConnectList.describe(3, false, new int[]{7}, new int[]{4}, new int[]{1}, new boolean[]{false},
                new String[]{"Sam's iPhone"}, new String[]{"F0:99:B6:12:34:56"}, -1, -1);
        check(obs.equals("smi: state 3, 1 device(s) [id 7 m4 t1 len=12 'Sam~' addr len=17 mac-like ...56]"), "evidence line: " + obs);
        check(obs.indexOf("iPhone") < 0 && obs.indexOf("B6:12") < 0, "evidence line keeps the name and address redacted");
        check(AppConnectList.describe(5, true, new int[0], new int[0], new int[0], new boolean[0], new String[0], new String[0], 7, 4)
                .equals("smi: state 5 call, 0 device(s), connected id 7 last-m4"), "connected device + call flag shown");
        check(AppConnectList.addrShape(null).equals("-") && AppConnectList.addrShape("ab").equals("len=2 ...ab"), "address shape edge cases");

        System.out.println(fails == 0 ? "ALL PASS (appconnect list, " + checks + " checks)" : "TEST FAILED: " + fails);
        if (fails != 0) System.exit(1);
    }
}
