package de.vw.mib.asl.internal.carplay.metalog;

/** WS3: unit test for the cluster marquee window (CarPlayMetaLog.marquee), pure string math. */
public class ScrollTest {
    static int fails;
    static void check(boolean ok, String what) {
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) fails++;
    }

    public static void main(String[] a) {
        // fits -> returned whole at every offset
        check(CarPlayMetaLog.marquee("Short", 15, 0).equals("Short"), "fits: whole at off 0");
        check(CarPlayMetaLog.marquee("Short", 15, 7).equals("Short"), "fits: whole at any off");
        check(CarPlayMetaLog.marquee("", 15, 3).equals(""), "empty stays empty");
        check(CarPlayMetaLog.marquee(null, 15, 3).equals(""), "null -> empty");
        check(CarPlayMetaLog.marquee("illicit illicit illi", 15, 9).equals("illicit illicit illi"), "20 narrow letters fit: whole");
        check(!CarPlayMetaLog.fits("WWWWWWWWWWWWWWW", 15), "15 wide letters do not fit");

        // D-097: every window of every pass fits the line, and is never needlessly short (no jump to a second line)
        String[] rows = {"A Very Long Song Title That Scrolls", "WWW MMM iiiiiiiiiiii llllllll WWWWWWWWWWWW", "Mmmmmmmmmmmmmmmmmmmmmmmm iiiiiiiiiiiiiiiiii"};
        boolean fit = true, full = true, whole = true;
        for (int r = 0; r < rows.length; r++) {
            String seen = "";
            for (int off = 0; off < 200; off++) {
                String w = CarPlayMetaLog.marquee(rows[r], 15, off);
                fit &= CarPlayMetaLog.fits(w, 15);
                full &= !CarPlayMetaLog.fits(w + "W", 15);
                seen += w.charAt(0);
            }
            whole &= seen.indexOf(rows[r].substring(1) + "   " + rows[r].charAt(0)) >= 0;
        }
        check(fit, "every window fits one line");
        check(full, "every window fills the line");
        check(whole, "the whole text and the gap pass by");

        // hold at the start, then one character per step, then the same again
        String s = rows[0];
        String w0 = CarPlayMetaLog.marquee(s, 15, 0);
        check(s.startsWith(w0), "off 0 = head");
        check(CarPlayMetaLog.marquee(s, 15, 5).equals(w0), "rests at the start for 5 steps");
        check(s.substring(1).startsWith(CarPlayMetaLog.marquee(s, 15, 6)), "then moves by one character");
        int period = s.length() + 3 + 5;
        check(CarPlayMetaLog.marquee(s, 15, period).equals(w0), "wraps after len+gap+hold");
        check(CarPlayMetaLog.marquee(s, 15, period * 3 + 9).equals(CarPlayMetaLog.marquee(s, 15, 9)), "offset is modulo the period");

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
        System.out.println((fails == 0 ? "ALL PASS" : fails + " FAILED") + " (marquee)");
        System.exit(fails == 0 ? 0 : 1);
    }
}
