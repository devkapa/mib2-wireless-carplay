package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.asl.internal.phone.callstacks.transformer.PhoneCallstacksCallstacksCollector;
import de.vw.mib.genericevents.ThreadSwitchingTarget;
import generated.de.vw.mib.asl.internal.ListManager;
import org.dsi.ifc.telephoneng.CallStackEntry;

/**
 * D-097: phone calls from the steering wheel while wireless CarPlay runs. iap2btd (--phone) writes the phone's calls and
 * recent calls to /dev/shmem/wcar_tel.txt; the calls go to the stock CarPlay call table (AudioFocus, CarPlay task), the
 * recents to the car's own call lists the cluster reads (1104 dialled, 1105 missed, 1106 received, 1107 all). What the
 * driver does on the cluster comes back through the TelephoneBindingFactoryCarPlay stages as one request file that
 * iap2btd turns into InitiateCall / AcceptCall / EndCall. Opt-out marker wcarhmi.notel (stock phone screen).
 * Numbers and names stay in RAM; the log gets counts.
 */
public final class WcarTel {
    static String PATH = "/dev/shmem/wcar_tel.txt";
    static String REQ = "/dev/shmem/wcar_tel.req";
    static final int L_DIALLED = 1104, L_MISSED = 1105, L_RECEIVED = 1106, L_ALL = 1107;

    static final class Call {
        int status, dir;
        String uuid = "", number = "", name = "";

        /** iAP2 1 sending, 2 ringing, 3 connecting, 4 active, 5 held -> DSI 3 connecting, 1 active, 2 holding */
        int dsiStatus() {
            return this.status == 4 ? 1 : this.status == 5 ? 2 : 3;
        }

        int dsiDirection() {
            return this.dir == 1 ? 0 : this.dir == 2 ? 1 : 2;
        }
    }

    static final class Recent {
        int type;                                   // 1 incoming, 2 outgoing, 3 missed
        long when;                                  // seconds since 1970, 0 unknown
        String number = "", name = "";
    }

    static final class Snap {
        boolean live;
        int battery = -1, charging = -1;            // percent; 0 no, 1 charging, 2 charged
        Call[] calls = new Call[0];
        Recent[] recents = new Recent[0];
        Recent[] favourites = new Recent[0];
    }

    private static volatile boolean ours;
    private static volatile Snap snap = new Snap();
    private static String lastRecents = "";
    private static boolean listsOurs;
    private static int seq;
    private static long missedAfter = -1;           // the newest call the driver knows of; -1 = no list seen this session
    private static final Runnable[] stages = new Runnable[64];   // the live cluster functions of ours, by function id
    private static String told17 = "", told43 = "", told45 = "", told60 = "";
    private static volatile String phone = "";      // D-133: the phone's own name; never logged

    private WcarTel() {
    }

    static void off() {
        ours = false;
        snap = new Snap();
        missedAfter = -1;
    }

    /** poller, once per second */
    static void tick(boolean on, AslHmiSink.Log l) {
        if (!on) {
            off();
            if (listsOurs) {
                listsOurs = false;
                lastRecents = "";
                publish(new Recent[0]);
                l.log("tel: recent calls withdrawn");
            }
            return;
        }
        Snap s = parse(WcarHmiBridge.readUpTo(PATH, 8192));
        if (s != null) {
            snap = s;
            if (s.live && s.recents.length > 0 && missedAfter < 0) {
                missedAfter = newest(s.recents);    // calls missed before the drive are no news
            }
            String k = key(s.recents);
            if (s.live && !k.equals(lastRecents)) {
                lastRecents = k;
                listsOurs = true;
                publish(s.recents);
                l.log("tel: " + s.recents.length + " recent calls -> cluster lists");
            } else if (s.live && listsOurs && ++keepAt % 3 == 0) {
                keep(s.recents);
            }
        }
        ours = true;
        told17 = tell(17, told17, phone);
        told43 = tell(43, told43, battery() + (batteryLow() ? "!" : ""));
        told45 = tell(45, told45, "" + missed());
        told60 = tell(60, told60, key(favouriteRows()));
    }

    /** a cluster function of ours wants to hear of changes; taking down an old one leaves its successor alone */
    public static void stage(int fct, Runnable r, boolean on) {
        if (on) {
            stages[fct] = r;
        } else if (stages[fct] == r) {
            stages[fct] = null;
        }
    }

    static boolean staged(int fct) {
        return stages[fct] != null;
    }

    private static String tell(final int fct, String before, String now) {
        final Runnable r = stages[fct];
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (r != null && ts != null && !now.equals(before)) {
            ts.enqueue(new Runnable() {
                public void run() {
                    try {
                        r.run();
                    } catch (Throwable t) {
                        WcarHmiBridge.log("tel: function " + fct + " " + t);
                    }
                }
            });
        }
        return now;
    }

    /** the five steps the car's own function sends, 254 = the phone did not say */
    public static int battery() {
        int b = snap.battery;
        return b < 0 || b > 100 ? 254 : b < 20 ? 19 : b < 40 ? 39 : b < 60 ? 59 : b < 80 ? 79 : 100;
    }

    /** D-133, poller: the phone's name as the driver set it on the phone ("" = not known yet: the last one stays) */
    static void named(String n) {
        if (n != null && n.trim().length() > 0) {
            phone = n.trim();
        }
    }

    /** the name for the cluster's phone screen; the car's own text until the phone's name is known */
    public static String userName() {
        String n = phone;
        return n.length() > 0 ? n : "Apple CarPlay";
    }

    public static boolean batteryLow() {
        Snap s = snap;
        return s.battery >= 0 && s.battery <= 10 && s.charging <= 0;
    }

    /** calls missed since this session began or since the driver cleared the notice */
    public static int missed() {
        Recent[] r = snap.recents;
        int n = 0;
        for (int i = 0; missedAfter >= 0 && i < r.length; i++) {
            if (r[i].type == 3 && r[i].when > missedAfter) {
                n++;
            }
        }
        return n;
    }

    public static void missedSeen() {
        if (missedAfter >= 0) {
            missedAfter = Math.max(missedAfter, newest(snap.recents));
        }
    }

    private static long newest(Recent[] r) {
        long t = 0;
        for (int i = 0; i < r.length; i++) {
            t = Math.max(t, r[i].when);
        }
        return t;
    }

    private static Recent[] favouriteRows() {
        return snap.favourites;
    }

    /** {name, number} per favourite */
    public static String[][] favourites() {
        Recent[] f = snap.favourites;
        String[][] a = new String[f.length][];
        for (int i = 0; i < f.length; i++) {
            a[i] = new String[]{f[i].name, f[i].number};
        }
        return a;
    }

    /** the cluster's phone functions are ours (asked when the car builds them) */
    public static boolean active() {
        return ours;
    }

    /** the phone has answered: it takes calls from the car */
    public static boolean ready() {
        return ours && snap.live;
    }

    public static void note(String s) {
        WcarHmiBridge.log("tel: " + s);
    }

    static Call[] calls() {
        Snap s = snap;
        return ours && s.live ? s.calls : new Call[0];
    }

    /** a dial string as the phone accepts it, or null */
    public static String clean(String n) {
        if (n == null) {
            return null;
        }
        StringBuffer b = new StringBuffer();
        int digits = 0;
        for (int i = 0; i < n.length(); i++) {
            char c = n.charAt(i);
            if (c >= '0' && c <= '9') {
                digits++;
                b.append(c);
            } else if (c == '*' || c == '#' || c == '+' && b.length() == 0) {
                b.append(c);
            } else if (c != ' ' && c != '-' && c != '(' && c != ')' && c != '/' && c != '.' && c != 0xA0) {
                return null;
            }
        }
        return digits == 0 || b.length() > 40 ? null : b.toString();
    }

    public static boolean dial(String number) {
        String n = clean(number);
        return n != null && ready() && send("dial", "num=" + n + "\n");
    }

    public static boolean redial() {
        return ready() && send("redial", "");
    }

    public static boolean accept() {
        return ready() && send("accept", "");
    }

    public static boolean end() {
        return ready() && send("end", "");
    }

    private static synchronized boolean send(String op, String extra) {
        boolean ok = WcarHmiBridge.writeSmall(REQ, "proto=1\nseq=" + ++seq + "\nop=" + op + "\n" + extra + "version=1\n");
        WcarHmiBridge.log("tel: " + op + " from the cluster " + (ok ? "requested" : "- request not written"));
        return ok;
    }

    /** null when absent or incomplete */
    static Snap parse(String text) {
        if (text == null) {
            return null;
        }
        Snap s = new Snap();
        Call[] c = new Call[8];
        Recent[] r = new Recent[32];
        Recent[] f = new Recent[16];
        int nc = 0, nr = 0, nf = 0;
        boolean complete = false;
        int pos = 0;
        while (pos < text.length()) {
            int nl = text.indexOf('\n', pos);
            if (nl < 0) {
                nl = text.length();
            }
            String line = text.substring(pos, nl);
            pos = nl + 1;
            complete = false;
            if (line.equals("live=1")) {
                s.live = true;
            } else if (line.startsWith("version=")) {
                complete = line.length() > 8;
            } else if (line.startsWith("call=") && nc < c.length) {
                Call x = new Call();
                x.status = num(field(line, 5, 0));
                x.dir = num(field(line, 5, 1));
                x.uuid = field(line, 5, 2);
                x.number = field(line, 5, 3);
                x.name = field(line, 5, 4);
                if (x.uuid.length() > 0 && x.status >= 1 && x.status <= 5) {     // 6 = hanging up: gone for the cluster
                    c[nc++] = x;
                }
            } else if (line.startsWith("rec=") && nr < r.length) {
                Recent x = new Recent();
                x.type = num(field(line, 4, 0));
                x.when = big(field(line, 4, 1));
                x.number = field(line, 4, 2);
                x.name = field(line, 4, 3);
                if (x.number.length() > 0) {
                    r[nr++] = x;
                }
            } else if (line.startsWith("fav=") && nf < f.length) {
                Recent x = new Recent();
                x.number = field(line, 4, 0);
                x.name = field(line, 4, 1);
                if (clean(x.number) != null) {      // an e-mail address (FaceTime) cannot be dialled
                    f[nf++] = x;
                }
            } else if (line.startsWith("battery=")) {
                s.battery = line.equals("battery=-1") ? -1 : num(line.substring(8));
            } else if (line.startsWith("charging=")) {
                s.charging = line.equals("charging=-1") ? -1 : num(line.substring(9));
            }
        }
        if (!complete) {
            return null;
        }
        s.calls = new Call[nc];
        System.arraycopy(c, 0, s.calls, 0, nc);
        s.recents = new Recent[nr];
        System.arraycopy(r, 0, s.recents, 0, nr);
        s.favourites = new Recent[nf];
        System.arraycopy(f, 0, s.favourites, 0, nf);
        return s;
    }

    private static String field(String line, int from, int n) {
        int p = from;
        for (int i = 0; i < n; i++) {
            p = line.indexOf('\t', p) + 1;
            if (p == 0) {
                return "";
            }
        }
        int e = line.indexOf('\t', p);
        return e < 0 ? line.substring(p) : line.substring(p, e);
    }

    private static long big(String v) {
        try {
            return Long.parseLong(v);
        } catch (NumberFormatException e) {
            return 0;
        }
    }

    private static int num(String v) {
        try {
            return Integer.parseInt(v);
        } catch (NumberFormatException e) {
            return 0;
        }
    }

    static String key(Call[] c) {
        StringBuffer b = new StringBuffer();
        for (int i = 0; i < c.length; i++) {
            b.append(c[i].uuid).append('|').append(c[i].dsiStatus()).append('|').append(c[i].dsiDirection()).append('|')
                    .append(c[i].number).append('|').append(c[i].name).append('\n');
        }
        return b.toString();
    }

    private static String key(Recent[] r) {
        StringBuffer b = new StringBuffer("n" + r.length);
        for (int i = 0; i < r.length; i++) {
            b.append(r[i].type).append('|').append(r[i].number).append('|').append(r[i].name).append('\n');
        }
        return b.toString();
    }

    /** the car's list rows for one call type (0 = all), newest first as the phone sends them. No date: the car would show
     *  the phone's UTC time as local time. */
    static PhoneCallstacksCallstacksCollector[] rows(Recent[] r, int type) {
        int n = 0;
        for (int i = 0; i < r.length; i++) {
            if (type == 0 || r[i].type == type) {
                n++;
            }
        }
        PhoneCallstacksCallstacksCollector[] a = new PhoneCallstacksCallstacksCollector[n];
        n = 0;
        for (int i = 0; i < r.length; i++) {
            if (type != 0 && r[i].type != type) {
                continue;
            }
            CallStackEntry e = new CallStackEntry();
            e.clEntryID = i + 1;
            e.clNumber = r[i].number;
            e.clName = r[i].name;
            e.clEntryType = r[i].type == 1 ? 1 : r[i].type == 3 ? 2 : 0;    // DSI: 1 received, 2 missed, 0 dialled
            a[n] = new PhoneCallstacksCallstacksCollector();
            a[n].callListEntry = e;
            a[n].entryType = e.clEntryType;
            n++;
        }
        return a;
    }

    private static int keepAt, refills;

    /**
     * D-125: the car's phone software empties these lists itself when the hands-free link goes down, which happens a few
     * seconds into every session, before or after we filled them - so the history was there on some drives only. Every
     * third second: put it back when the "all" list no longer has our number of rows.
     */
    private static void keep(final Recent[] r) {
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (ts == null) {
            return;
        }
        ts.enqueue(new Runnable() {
            public void run() {
                try {
                    int n = ListManager.getGenericASLList(L_ALL).getItemCount();
                    if (listsOurs && n != rows(r, 0).length) {
                        if (refills++ < 20) {
                            WcarHmiBridge.log("tel: the car had " + n + " rows in the call list - ours put back");
                        }
                        publish(r);
                    }
                } catch (Throwable t) {
                    if (refills++ < 3) {
                        WcarHmiBridge.log("tel: list check " + t);
                    }
                }
            }
        });
    }

    private static void publish(final Recent[] r) {
        ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
        if (ts == null) {
            return;
        }
        ts.enqueue(new Runnable() {
            public void run() {
                try {
                    ListManager.getGenericASLList(L_DIALLED).updateList(rows(r, 2));
                    ListManager.getGenericASLList(L_MISSED).updateList(rows(r, 3));
                    ListManager.getGenericASLList(L_RECEIVED).updateList(rows(r, 1));
                    ListManager.getGenericASLList(L_ALL).updateList(rows(r, 0));
                } catch (Throwable t) {
                    WcarHmiBridge.log("tel: lists " + t);
                }
            }
        });
    }
}
