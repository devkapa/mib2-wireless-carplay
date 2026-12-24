package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * D-097: parser of /dev/shmem/wcar_rg.txt (iap2btd --routeguidance: iAP2 0x5201/0x5202 of whichever CarPlay
 * navigation app guides) and the pure decision what the cluster shows. No car types: host-tested.
 */
final class RouteFeed {
    static String PATH = "/dev/shmem/wcar_rg.txt";
    /** D-101: the same format from libwirednav.so inside the stock mm-ipod (CarPlay over the cable) */
    static String WIRED = "/dev/shmem/wcar_rgw.txt";

    static final class Man {
        int idx = -1, type = -1, side = -1, angle = ManeuverMap.NO_ANGLE, dist = -1;
        String after = "", exit = "";
    }

    static final class Route {
        boolean live;
        int state = -1, dist = -1, manDist = -1, timeLeft = -1, cur = -1;
        String road = "", lanes = "";
        final Man[] man = {new Man(), new Man(), new Man()};

        /** the phone reports 1 route set, 3 loading, 4 locating, 5 rerouting, 6 proceed to route; 0 none, 2 arrived */
        boolean guiding() {
            return this.live && (this.state == 1 || this.state >= 3 && this.state <= 6);
        }

        /** some apps only say that they guide and never send a turn */
        boolean hasTurn() {
            return this.man[0].idx >= 0 || this.manDist >= 0;
        }
    }

    private RouteFeed() {
    }

    static Route read(String path) {
        return parse(WcarHmiBridge.readUpTo(path, 4096));
    }

    /** null when absent or incomplete (no version= last line) */
    static Route parse(String text) {
        if (text == null) {
            return null;
        }
        Route r = new Route();
        boolean complete = false;
        int pos = 0;
        while (pos < text.length()) {
            int nl = text.indexOf('\n', pos);
            if (nl < 0) {
                nl = text.length();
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
                r.live = v.equals("1");
            } else if (k.equals("state")) {
                r.state = num(v);
            } else if (k.equals("dist_m")) {
                r.dist = num(v);
            } else if (k.equals("man_dist_m")) {
                r.manDist = num(v);
            } else if (k.equals("tleft_s")) {
                r.timeLeft = num(v);
            } else if (k.equals("cur")) {
                r.cur = num(v);
            } else if (k.equals("road")) {
                r.road = v.trim();
            } else if (k.equals("lanes")) {
                r.lanes = v.trim();
            } else if (k.equals("version")) {
                complete = v.length() > 0;
            } else if (k.length() > 3 && k.charAt(0) == 'm' && k.charAt(2) == '_' && k.charAt(1) >= '1' && k.charAt(1) <= '3') {
                Man m = r.man[k.charAt(1) - '1'];
                String f = k.substring(3);
                if (f.equals("idx")) {
                    m.idx = num(v);
                } else if (f.equals("type")) {
                    m.type = num(v);
                } else if (f.equals("side")) {
                    m.side = num(v);
                } else if (f.equals("angle")) {
                    m.angle = num(v);
                } else if (f.equals("dist_m")) {
                    m.dist = num(v);
                } else if (f.equals("after")) {
                    m.after = v.trim();
                } else if (f.equals("exit")) {
                    m.exit = v.trim();
                }
            }
        }
        return complete ? r : null;
    }

    private static int num(String v) {
        try {
            long l = Long.parseLong(v.trim());
            return l > Integer.MAX_VALUE ? Integer.MAX_VALUE : l < Integer.MIN_VALUE ? -1 : (int) l;
        } catch (NumberFormatException e) {
            return -1;
        }
    }
}
