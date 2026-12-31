package de.vw.mib.asl.internal.carplay.metalog;

/** WS3: unit test for the cluster marquee window (CarPlayMetaLog.marquee), pure string math. */
public class ScrollTest {
    static int fails;
    static void check(boolean ok, String what) {
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) fails++;
    }

    static String strip(String s) {
        StringBuffer b = new StringBuffer();
        for (int i = 0; i < s.length(); i++) if (s.charAt(i) != ' ') b.append(s.charAt(i));
        return b.toString();
    }

    public static void main(String[] a) {
        // fits -> returned whole at every offset
        check(CarPlayMetaLog.marquee("Short", 15, 0).equals("Short"), "fits: whole at off 0");
        check(CarPlayMetaLog.marquee("Short", 15, 7).equals("Short"), "fits: whole at any off");
        check(CarPlayMetaLog.marquee("", 15, 3).equals(""), "empty stays empty");
        check(CarPlayMetaLog.marquee(null, 15, 3).equals(""), "null -> empty");
        check(CarPlayMetaLog.marquee("illicit illicit illi", 15, 9).equals("illicit illicit illi"), "20 narrow letters fit: whole");
        check(!CarPlayMetaLog.fits("WWWWWWWWWWWWWWW", 15), "15 wide letters do not fit");

        // D-133: rolling, one character per step, always narrower than the widest page of D-125 (which stayed on one line)
        String[] rows = {"A Very Long Song Title That Scrolls", "WWW MMM iiiiiiiiiiii llllllll WWWWWWWWWWWW", "Mmmmmmmmmmmmmmmmmmmmmmmm iiiiiiiiiiiiiiiiii",
                "  Two  spaces and a trailing one ", "Bohemian Rhapsody - Remastered 2011", "\u6771\u4eac\u6771\u4eac\u6771\u4eac\u6771\u4eac\u6771\u4eac\u6771\u4eac"};
        for (int w = 3; w < 25; w++) {
            boolean fit = true, smooth = true, all = true, rest = true;
            for (int r = 0; r < rows.length; r++) {
                if (CarPlayMetaLog.fits(rows[r], w)) {
                    continue;
                }
                String t = rows[r].trim() + "   ";
                int cycle = t.length() + 5;
                StringBuffer first = new StringBuffer();
                for (int off = 0; off < 2 * cycle; off++) {
                    String x = CarPlayMetaLog.marquee(rows[r], w, off);
                    fit &= CarPlayMetaLog.fits(x, w - 1) && x.length() > 0;
                    int o = off % cycle < 5 ? 0 : off % cycle - 5;
                    smooth &= (t + t).substring(o).startsWith(x);          // exactly one character further per step
                    rest &= off % cycle > 5 || x.equals(CarPlayMetaLog.marquee(rows[r], w, 0));
                    if (off >= 5 && off < cycle) first.append(x.charAt(0));
                }
                all &= first.toString().equals(t);
            }
            check(fit && smooth && all && rest, "width " + w + ": rolls by one character inside one line, rests at the start, shows it all");
        }
        check(CarPlayMetaLog.marquee("                              ", 5, 3).equals(""), "blanks only");
        check(CarPlayMetaLog.marquee("A Very Long Song Title", 12, -1).length() > 0, "any offset");

        // D-086: CarPlayMetaLog.startCanvasInput's reflective call must be allowed from this package (metalog). Trial 37:
        // CanvasInput was package-private, invoke threw IllegalAccessException and AudioFocus never got the CarPlay
        // target. Same call shape; a non-HsmTarget argument hands nothing over and starts no observer.
        String why = "invoked";
        try {
            Class.forName("de.vw.mib.asl.internal.carplay.wcarhmi.CanvasInput")
                 .getMethod("maybeStart", new Class[]{Object.class}).invoke(null, new Object[]{"not a target"});
        } catch (Throwable e) {
            why = e.toString();
        }
        check("invoked".equals(why), "D-086: metalog may invoke wcarhmi.CanvasInput.maybeStart reflectively (" + why + ")");
        System.out.println((fails == 0 ? "ALL PASS" : fails + " FAILED") + " (pages)");
        System.exit(fails == 0 ? 0 : 1);
    }
}
