package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.datapool.I18nDatapool;
import de.vw.mib.datapool.I18nListener;
import de.vw.mib.hmi.internal.ServiceManagerCommon;
import de.vw.mib.i18n.I18nGuiUpdater;
import de.vw.mib.i18n.I18nLanguage;
import de.vw.mib.threads.MIBInvoker;

import java.util.ArrayList;
import java.util.List;

/** Host test of the App-Connect wording override against fake datapool / HMI-thread services (base.jar types). */
public class AppConnectTextTest {
    static int checks, fails;

    static void check(boolean ok, String what) {
        checks++;
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) fails++;
    }

    /** a stock-like language table: id -> "s<id>", 5469 = the K4525 en_GB welcome text (literal backslash-n) */
    static class Lang implements I18nLanguage {
        final String welcome;
        final List<String> compat = new ArrayList<String>();
        Lang(String welcome) { this.welcome = welcome; }
        public void checkCompatibility(I18nLanguage o) { compat.add(o == null ? "null" : o.getClass().getName()); }
        public int getScaleStringUpperLimit() { return 6693; }
        public String getScalarString(int id) {
            if (id < 0 || id >= 6693) throw new IndexOutOfBoundsException("" + id);
            return id == 5469 ? welcome : "s" + id;
        }
        public int getStringArrayUpperLimit() { return 343; }
        public String[] getStringArray(int id) { return new String[]{"a" + id}; }
    }

    /** I18nDatapoolImpl's contract: languageChanged(tag, lang) swaps + notifies when lang differs */
    static class Pool implements I18nDatapool, I18nGuiUpdater {
        I18nLanguage cur;
        final List<String> changes = new ArrayList<String>();
        public String getString(int id) { return cur.getScalarString(id); }
        public String[] getStrings(int id) { return cur.getStringArray(id); }
        public void registerI18nListener(I18nListener l) { }
        public void deregisterI18nListener(I18nListener l) { }
        public void languageChanged(String tag, I18nLanguage l) {
            if (l != cur) { changes.add(tag + ":" + (l instanceof AppConnectText ? "wrapped" : "plain")); cur = l; }
        }
        public I18nLanguage getCurrentLanguage() { return cur; }
    }

    public static void main(String[] args) {
        final List<String> log = new ArrayList<String>();
        AslHmiSink.Log lg = new AslHmiSink.Log() { public void log(String s) { log.add(s); } };
        final List<Runnable> hmiQueue = new ArrayList<Runnable>();
        MIBInvoker inv = new MIBInvoker() { public void invoke(Runnable r) { hmiQueue.add(r); } };

        String stock = "Welcome to App-Connect\\nPlease connect a device via USB.";
        check(("Welcome to App-Connect\\nPlease connect a device via USB or wirelessly.").equals(AppConnectText.rewrite(stock)),
                "rewrite keeps the HMI's own line-break escape and only changes the USB sentence");
        check(AppConnectText.rewrite("Willkommen bei App-Connect\\nBitte verbinden Sie ein Gerät per USB.") == null, "other language -> null");
        check(AppConnectText.rewrite(AppConnectText.rewrite(stock)) == null, "already rewritten -> null (never doubled)");
        check(AppConnectText.rewrite(null) == null, "null -> null");

        // not ready: no datapool yet
        ServiceManagerCommon.i18nDatapool = null;
        ServiceManagerCommon.hmiThreadInvoker = inv;
        AppConnectText.tick(true, lg);
        check(hmiQueue.isEmpty() && log.size() == 1 && ((String) log.get(0)).indexOf("not ready") > 0, "datapool missing -> nothing queued, noted once");

        Pool pool = new Pool();
        Lang en = new Lang(stock);
        pool.cur = en;
        ServiceManagerCommon.i18nDatapool = pool;
        AppConnectText.tick(true, lg);
        check(pool.changes.isEmpty() && hmiQueue.size() == 1, "install is queued for the HMI thread, nothing changed off-thread");
        ((Runnable) hmiQueue.remove(0)).run();
        check(pool.changes.size() == 1 && "null:wrapped".equals(pool.changes.get(0)), "languageChanged(null tag -> compatibility check skipped, wrapper)");
        check(pool.getString(5469).endsWith("via USB or wirelessly.") && pool.getString(5470).equals("s5470")
                && pool.getStrings(7)[0].equals("a7") && pool.cur.getScaleStringUpperLimit() == 6693
                && pool.cur.getStringArrayUpperLimit() == 343, "only 5469 changes; other ids, arrays and limits delegate");
        boolean oob = false;
        try { pool.getString(7000); } catch (IndexOutOfBoundsException e) { oob = true; }
        check(oob, "out-of-range ids behave exactly like the stock table (same exception for the datapool's handler)");

        AppConnectText.tick(true, lg);
        check(hmiQueue.isEmpty() && pool.changes.size() == 1, "second tick: already installed -> nothing");

        // the user changes the system language: stock loads a new table (validated against our wrapper)
        Lang en2 = new Lang(stock);
        pool.cur.checkCompatibility(en2);
        check(en.compat.size() == 1 && en.compat.get(0).endsWith("$Lang"), "stock compatibility check reaches the original table with the new one");
        pool.languageChanged("en_GB", en2);
        AppConnectText.tick(true, lg);
        ((Runnable) hmiQueue.remove(0)).run();
        check(pool.cur instanceof AppConnectText && pool.getString(5469).endsWith("or wirelessly."), "after a stock language change the next tick re-applies");

        // stage H switched off (card out / wcarhmi.off / wcarhmi.notext): original object back
        AppConnectText.tick(false, lg);
        ((Runnable) hmiQueue.remove(0)).run();
        check(pool.cur == en2 && pool.getString(5469).equals(stock), "off -> the exact original language object is restored");
        AppConnectText.tick(false, lg);
        check(hmiQueue.isEmpty(), "off again -> nothing to do");

        // German: left alone
        Lang de = new Lang("Willkommen bei App-Connect\\nBitte verbinden Sie ein Gerät per USB.");
        pool.languageChanged("de_DE", de);
        int n = log.size();
        AppConnectText.tick(true, lg);
        AppConnectText.tick(true, lg);
        check(hmiQueue.isEmpty() && pool.cur == de && log.size() == n + 1, "non-English welcome text: untouched, noted once");

        // the language changed between the poller's read and the HMI-thread run: do not clobber it
        pool.languageChanged("en_GB", en);
        AppConnectText.tick(true, lg);
        Lang raced = new Lang(stock);
        pool.languageChanged("en_GB", raced);
        ((Runnable) hmiQueue.remove(0)).run();
        check(pool.cur == raced, "install skipped when the current language changed in between");

        System.out.println(fails == 0 ? "ALL PASS (appconnect text, " + checks + " checks)" : "TEST FAILED: " + fails);
        if (fails != 0) System.exit(1);
    }
}
