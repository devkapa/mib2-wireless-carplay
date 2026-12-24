package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * D-090 (trial 40: the cluster's phone screen said "Apple CarPlay" / "unknown network"). The cluster's network line is
 * BAP NetworkProviderCarPlay = CarPlayASLDataAdapter.getCarPlayCellularNetworkOperator() = the stock CarPlay
 * properties' TelephonyState.mobileOperator, valid only once setTelephonyStateValid(true); signal strength 0-5 goes the
 * same way (SignalQualityCarPlay, x20). Stock fills it from dio_manager (DSICarplay updateTelephonyState ->
 * DSIHandler.handleUpdateTelephonyState). In our session the tunnel iAP2 engine (iap2btd --tunnel --comms) subscribes
 * the phone's communications updates (0x4157/0x4158) and writes /dev/shmem/wcar_comm.txt; AudioFocus hands it to the
 * same two stock setters on the CarPlay task. This class is the pure file parser; the carrier is logged only redacted.
 */
public final class CommFeed {
    static String PATH = "/dev/shmem/wcar_comm.txt";   // overridden by the host test

    /** parsed snapshot */
    static final class Comm {
        boolean live;
        String carrier = "";
        int signal = -1;
        int reg = -1;
        boolean airplane;

        /** change key for the change-only hand-over */
        String key() {
            return live ? carrier + "|" + signal + "|" + reg + "|" + (airplane ? 1 : 0) : "";
        }
    }

    private CommFeed() {
    }

    /** pure: parse the engine's file; null when incomplete (no version= last line) */
    static Comm parse(String text) {
        if (text == null || text.length() == 0) {
            return null;
        }
        Comm c = new Comm();
        boolean complete = false;
        int pos = 0;
        int len = text.length();
        while (pos < len) {
            int nl = text.indexOf('\n', pos);
            if (nl < 0) {
                nl = len;
            }
            String line = text.substring(pos, nl);
            pos = nl + 1;
            int eq = line.indexOf('=');
            if (eq <= 0) {
                continue;
            }
            String k = line.substring(0, eq);
            String v = line.substring(eq + 1);
            complete = false;
            if (k.equals("live")) {
                c.live = v.equals("1");
            } else if (k.equals("carrier")) {
                c.carrier = v.trim();
            } else if (k.equals("signal")) {
                c.signal = toInt(v);
            } else if (k.equals("reg")) {
                c.reg = toInt(v);
            } else if (k.equals("airplane")) {
                c.airplane = v.equals("1");
            } else if (k.equals("version")) {
                complete = v.length() > 0;
            }
        }
        if (c.live && c.carrier.length() == 0 && c.signal < 0) {
            c.live = false;     // nothing the cluster could show yet
        }
        return complete ? c : null;
    }

    /** the stock TelephonyState signal: 0-5 (the cluster multiplies by 20), anything else 0 */
    static int signal(Comm c) {
        return c.signal >= 0 && c.signal <= 5 ? c.signal : 0;
    }

    private static int toInt(String v) {
        try {
            return Integer.parseInt(v.trim());
        } catch (NumberFormatException e) {
            return -1;
        }
    }

    /** bridge poll: the current file, or null (absent / incomplete) */
    static Comm read() {
        return parse(WcarHmiBridge.readSmall(PATH));
    }
}
