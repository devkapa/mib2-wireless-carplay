package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * Stage H v2: one parsed snapshot of a "wcar-status/2" producer file
 * (/dev/shmem/wcar_arm.txt = install.sh, wcar_bt.txt = iap2btd, wcar_status.txt = wcard_v2).
 * Contract (research/architecture/K4525_WCAR_HMI_FEEDBACK_DESIGN.md section 3):
 *   key=value lines, UTF-8, at most 1024 bytes, written atomically (tmp + rename), the LAST line is version=.
 *   proto=2 src=arm|bt|air run=<id> seq=<n> hb=<n> stage=0..8 err=<code|empty> [name= wired= media= ev= detail=]
 *   D-069 (wcard_v2 2.13+): audio=<0|1> = the main audio stream (type 100) is writing PCM into the stock AudioStream
 *   now; atype=<media|default|alert|telephony|speechRecognition|-> = its audioType; alt=<0|1> / alttype= the same for
 *   the ALT output (stream 101, nav prompts). Each 1 while PCM reached that stock AudioStream in the last second.
 *   Absent = 0 / "-".
 * A legacy wcard_v2 2.4 file (no proto=, hmi= present) is mapped to a stage so the old daemon still works.
 * Java 1.3 only: no split/regex/StringBuilder/autoboxing; own literals only.
 */
public final class StatusV2 {
    public static final int MAX_BYTES = 1024;
    public static final int MAX_NAME = 32;

    public static final int OFF = 0;
    public static final int ARMED = 1;
    public static final int BT_LINK = 2;
    public static final int AUTH_OK = 3;
    public static final int WIFI_SENT = 4;
    public static final int JOINED = 5;
    public static final int SESSION_SETUP = 6;
    public static final int CONNECTED = 7;
    public static final int STREAMING = 8;

    public final String src;
    public final String run;
    public final String err;
    public final String name;
    public final int stage;
    public final int seq;
    public final int hb;        // -1 = absent (legacy producer)
    public final boolean wired;
    public final boolean media;
    public final boolean legacy;
    public final boolean audio;   // D-069: main audio stream playing PCM now
    public final String atype;    // D-069: its audioType, "-" when none/absent
    public final boolean alt;     // D-069: alt audio stream (101) playing PCM now
    public final String alttype;  // D-069: its audioType
    public int ui;                // D-073: wcard_v2's count of the phone's requestUI commands (its "car" icon)
    public String cpbt = "";      // D-074: the phone's Bluetooth address from disableBluetooth ("" = none)
    // D-079: the phone's modes (wcard_v2 from modesChanged): turn-by-turn / phone call owner (0 none, 1 phone, 2 car),
    // speech mode (-1 none, 1 speaking, 2 recognizing), main screen / main audio owner (any CarPlay navigation app)
    public int nav, call, speech = -1, mscr, maud;

    /** Sentinel for "file does not exist" (the producer is gone); distinct from null = incomplete write. */
    public static final StatusV2 ABSENT = new StatusV2("", "", "", "", -1, 0, -1, false, false, true, false, "-", false, "-");

    private StatusV2(String src, String run, String err, String name, int stage, int seq, int hb,
                     boolean wired, boolean media, boolean legacy, boolean audio, String atype,
                     boolean alt, String alttype) {
        this.src = src;
        this.run = run;
        this.err = err;
        this.name = name;
        this.stage = stage;
        this.seq = seq;
        this.hb = hb;
        this.wired = wired;
        this.media = media;
        this.legacy = legacy;
        this.audio = audio;
        this.atype = atype == null || atype.length() == 0 ? "-" : atype;
        this.alt = alt;
        this.alttype = alttype == null || alttype.length() == 0 ? "-" : alttype;
    }

    /** D-074: "xx:xx:xx:xx:xx:xx" (hex, any case) or "" - the only form passed on to the Bluetooth service */
    static String macOrEmpty(String v) {
        if (v == null || v.length() != 17) {
            return "";
        }
        for (int i = 0; i < 17; i++) {
            char c = v.charAt(i);
            if (i % 3 == 2) {
                if (c != ':') {
                    return "";
                }
            } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
                return "";
            }
        }
        return v;
    }

    /** @return null when the text is not a complete snapshot (keep the previous one). */
    public static StatusV2 parse(String text) {
        if (text == null || text.length() == 0) {
            return null;
        }
        String proto = null, src = "", run = "", err = "", name = "", hmi = null, peer = "";
        int stage = -1, seq = 0, hb = -1;
        boolean wired = false, media = false, audio = false, alt = false, complete = false;
        String atype = "-", alttype = "-";
        int ui = 0;
        String cpbt = "";
        int nav = 0, call = 0, speech = -1, mscr = 0, maud = 0;
        int pos = 0;
        int len = text.length();
        while (pos < len) {
            int nl = text.indexOf('\n', pos);
            if (nl < 0) {
                nl = len;
            }
            String line = text.substring(pos, nl);
            pos = nl + 1;
            if (line.length() > 0 && line.charAt(line.length() - 1) == '\r') {
                line = line.substring(0, line.length() - 1);
            }
            int eq = line.indexOf('=');
            if (eq <= 0) {
                continue;
            }
            String k = line.substring(0, eq);
            String v = line.substring(eq + 1);
            complete = false; // version= must be the LAST key line
            if (k.equals("proto")) {
                proto = v;
            } else if (k.equals("src")) {
                src = clean(v, 8);
            } else if (k.equals("run")) {
                run = clean(v, 24);
            } else if (k.equals("seq")) {
                seq = toInt(v, 0);
            } else if (k.equals("hb")) {
                hb = toInt(v, -1);
            } else if (k.equals("stage")) {
                stage = toInt(v, -1);
            } else if (k.equals("err")) {
                err = clean(v, 24);
            } else if (k.equals("name")) {
                name = clean(v, MAX_NAME);
            } else if (k.equals("wired")) {
                wired = v.equals("1");
            } else if (k.equals("media")) {
                media = v.equals("1");
            } else if (k.equals("audio")) {
                audio = v.equals("1");
            } else if (k.equals("atype")) {
                atype = clean(v, 24);
            } else if (k.equals("alt")) {
                alt = v.equals("1");
            } else if (k.equals("alttype")) {
                alttype = clean(v, 24);
            } else if (k.equals("ui")) {
                ui = toInt(v, 0);
            } else if (k.equals("cpbt")) {
                cpbt = macOrEmpty(v);
            } else if (k.equals("nav")) {
                nav = toInt(v, 0);
            } else if (k.equals("call")) {
                call = toInt(v, 0);
            } else if (k.equals("speech")) {
                speech = toInt(v, -1);
            } else if (k.equals("mscr")) {
                mscr = toInt(v, 0);
            } else if (k.equals("maud")) {
                maud = toInt(v, 0);
            } else if (k.equals("hmi")) {
                hmi = v;
            } else if (k.equals("peer")) {
                peer = clean(v, MAX_NAME);
            } else if (k.equals("version")) {
                complete = v.length() > 0;
            }
        }
        if (!complete) {
            return null;
        }
        if (name.length() == 0) {
            name = peer;
        }
        if (proto != null && proto.equals("2")) {
            if (stage < OFF || stage > STREAMING) {
                return null;
            }
            StatusV2 r = new StatusV2(src, run, err, name, stage, seq, hb, wired, media, false, audio, atype, alt, alttype);
            r.ui = ui;
            r.cpbt = cpbt;
            r.nav = nav;
            r.call = call;
            r.speech = speech;
            r.mscr = mscr;
            r.maud = maud;
            return r;
        }
        if (hmi == null) {
            return null;
        }
        // legacy wcard_v2 2.4: hmi=OFF|AVAILABLE|CONNECTING|CONNECTED, no heartbeat, no errors
        int st = OFF;
        if (hmi.equals("AVAILABLE")) {
            st = ARMED;
        } else if (hmi.equals("CONNECTING")) {
            st = SESSION_SETUP;
        } else if (hmi.equals("CONNECTED")) {
            st = CONNECTED;
        }
        return new StatusV2("air", "", "", name, st, 0, -1, false, false, true, false, "-", false, "-");
    }

    static int toInt(String v, int dflt) {
        if (v == null || v.length() == 0 || v.length() > 9) {
            return dflt;
        }
        int r = 0;
        for (int i = 0; i < v.length(); i++) {
            char c = v.charAt(i);
            if (c < '0' || c > '9') {
                return dflt;
            }
            r = r * 10 + (c - '0');
        }
        return r;
    }

    /** Printable, trimmed, length-limited; control characters dropped (the HMI renders names). */
    static String clean(String s, int max) {
        StringBuffer b = new StringBuffer();
        for (int i = 0; i < s.length() && b.length() < max; i++) {
            char c = s.charAt(i);
            if (c >= 0x20 && c != 0x7f) {
                b.append(c);
            }
        }
        return b.toString().trim();
    }

    public static String stageName(int s) {
        switch (s) {
            case ARMED: return "ARMED";
            case BT_LINK: return "BT_LINK";
            case AUTH_OK: return "AUTH_OK";
            case WIFI_SENT: return "WIFI_SENT";
            case JOINED: return "JOINED";
            case SESSION_SETUP: return "SESSION_SETUP";
            case CONNECTED: return "CONNECTED";
            case STREAMING: return "STREAMING";
            default: return "OFF";
        }
    }
}
