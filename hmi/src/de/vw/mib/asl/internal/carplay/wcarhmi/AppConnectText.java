package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.datapool.I18nDatapool;
import de.vw.mib.hmi.internal.ServiceManagerCommon;
import de.vw.mib.i18n.I18nGuiUpdater;
import de.vw.mib.i18n.I18nLanguage;
import de.vw.mib.threads.MIBInvoker;

/**
 * App-Connect wording (2026-10-17, owner: "the App-Connect screen still shows the USB wording").
 *
 * The App-Connect main view (Sm_B005) shows K4525 en_GB scalar text 5469 "Welcome to App-Connect\nPlease connect a
 * device via USB." (FACT-ARTIFACT: en_GB.res scalar table 5469 -> pool 2690; neighbours 5470 "Available devices",
 * 5471 "Preferred connection type:"). Texts come from ServiceManagerCommon.i18nDatapool (I18nDatapoolImpl, base.jar):
 * getString(id) -> currentLanguage.getScalarString(id); the scaled datapool falls back to it for ids it has no
 * scaled variant of. I18nGuiUpdater.languageChanged(tag, language) swaps the current language and refreshes every
 * registered view; a null tag skips the compatibility check (the only use of the tag in I18nDatapoolImpl).
 *
 * This class wraps the current language: every call is delegated, only 5469 returns the same string with
 * "via USB." -> "via USB or wirelessly." (derived from the live string, so the HMI's own line-break escape is kept;
 * a language whose 5469 does not contain "via USB." is left alone). RAM only - nothing on the unit's storage
 * changes; switching stage H off (card out / wcarhmi.off / wcarhmi.notext) puts the original object back, and a
 * later stock language change replaces the wrapper, which the next tick re-applies.
 * Pure Java 1.3 apart from the base.jar types; installed and removed on the HMI thread (hmiThreadInvoker).
 */
final class AppConnectText implements I18nLanguage {
    static final int WELCOME_ID = 5469;
    static final String FROM = "via USB.";
    static final String TO = "via USB or wirelessly.";

    private final I18nLanguage d;
    private final String text;
    private static String lastNote = "";

    private AppConnectText(I18nLanguage d, String text) {
        this.d = d;
        this.text = text;
    }

    /** The replacement for the stock welcome string, or null when it is not the expected (English) text. */
    static String rewrite(String orig) {
        if (orig == null || orig.indexOf(TO) >= 0) {
            return null;
        }
        int i = orig.indexOf(FROM);
        if (i < 0) {
            return null;
        }
        return orig.substring(0, i) + TO + orig.substring(i + FROM.length());
    }

    I18nLanguage original() {
        return this.d;
    }

    public void checkCompatibility(I18nLanguage other) {
        this.d.checkCompatibility(other instanceof AppConnectText ? ((AppConnectText) other).d : other);
    }

    public int getScaleStringUpperLimit() {
        return this.d.getScaleStringUpperLimit();
    }

    public String getScalarString(int id) {
        return id == WELCOME_ID ? this.text : this.d.getScalarString(id);
    }

    public int getStringArrayUpperLimit() {
        return this.d.getStringArrayUpperLimit();
    }

    public String[] getStringArray(int id) {
        return this.d.getStringArray(id);
    }

    /** Poller thread, every marker re-check: make the current language match `enabled` (on the HMI thread). */
    static void tick(boolean enabled, final AslHmiSink.Log log) {
        I18nDatapool dp = ServiceManagerCommon.i18nDatapool;
        final MIBInvoker hmi = ServiceManagerCommon.hmiThreadInvoker;
        if (!(dp instanceof I18nGuiUpdater) || hmi == null) {
            note(log, "appconnect text: i18n datapool not ready");
            return;
        }
        final I18nGuiUpdater gui = (I18nGuiUpdater) dp;
        final I18nLanguage cur = gui.getCurrentLanguage();
        if (cur == null) {
            return;
        }
        if (!enabled) {
            if (cur instanceof AppConnectText) {
                hmi.invoke(new Runnable() {
                    public void run() {
                        try {
                            if (gui.getCurrentLanguage() == cur) {
                                gui.languageChanged(null, ((AppConnectText) cur).original());
                                log.log("appconnect text: stock wording restored");
                            }
                        } catch (Throwable t) {
                            log.log("appconnect text: restore failed: " + t);
                        }
                    }
                });
            }
            return;
        }
        if (cur instanceof AppConnectText) {
            return;
        }
        String orig;
        try {
            orig = cur.getScalarString(WELCOME_ID);
        } catch (Throwable t) {
            note(log, "appconnect text: id " + WELCOME_ID + " not readable (" + t + ")");
            return;
        }
        final String text = rewrite(orig);
        if (text == null) {
            note(log, "appconnect text: current language has no \"" + FROM + "\" in " + WELCOME_ID + " - left unchanged");
            return;
        }
        hmi.invoke(new Runnable() {
            public void run() {
                try {
                    if (gui.getCurrentLanguage() == cur) {
                        gui.languageChanged(null, new AppConnectText(cur, text));
                        log.log("appconnect text: welcome line now says \"" + TO + "\"");
                    }
                } catch (Throwable t) {
                    log.log("appconnect text: install failed: " + t);
                }
            }
        });
    }

    private static void note(AslHmiSink.Log log, String s) {
        if (!s.equals(lastNote)) {
            lastNote = s;
            log.log(s);
        }
    }
}
