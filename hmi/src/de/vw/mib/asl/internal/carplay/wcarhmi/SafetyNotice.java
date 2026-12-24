package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.framework.api.diagnosis.config.Coding;
import java.io.File;
import java.io.FileOutputStream;
import java.lang.reflect.Field;
import java.util.List;

/**
 * D-107: the "For your own safety, please follow traffic regulations at all times." message at every start
 * (view Psaid_B2DA, popup 85; it opens when ASL property 1610 becomes 1, which stock copies from unit coding byte 23
 * bit 1 = coding id 101 while the HMI starts).
 *
 * 1. hidden(): the shadow of AccessImpl.getBoolean asks here for coding id 101. With the owner's choice "off" the HMI
 *    reads the bit as 0 and never opens the message. The coding itself is not written. Takes effect at the next start.
 * 2. onlyPopup(): the shadow of PopupHandler asks here. Stock draws an opaque black picture (Carplay_Blackscreen) over
 *    CarPlay while any popup with a button is open; for this one message the cover stays off, so CarPlay shows below it.
 *
 * The choice is one empty file on the partition where the stock programs keep their logs: present = no message.
 * Used very early at boot, therefore no HMI types here besides the coding interface; nothing may throw.
 */
public final class SafetyNotice {
    static final int CODING_ID = 101;
    static final String VIEW = "PO_SYS_ALERT_INITIAL_DISCLAIMER";
    static final String SHORT_VIEW = "Psaid_B2DA";
    static String FILE = "/mnt/ota/wcar_nonotice";
    static String[] STOCK = {"/fs/sda0/wcarhmi.stocknotice", "/mnt/app/eso/hmi/lsd/jars/wcarhmi.stocknotice"};

    private SafetyNotice() {
    }

    static boolean off() {
        try {
            return new File(FILE).exists() && !WcarHmiBridge.anyExists(STOCK);
        } catch (Throwable t) {
            return false;
        }
    }

    /** true = the HMI must read this coding bit as 0. Called for every coding read, so the id is compared first. */
    public static boolean hidden(Object access, int id) {
        try {
            return id == CODING_ID && access instanceof Coding && off();
        } catch (Throwable t) {
            return false;
        }
    }

    /** Keeps the choice; returns what is stored afterwards. */
    static boolean setOff(boolean off) {
        try {
            File f = new File(FILE);
            if (off) {
                new FileOutputStream(f).close();
            } else {
                f.delete();
            }
        } catch (Throwable t) {
            WcarHmiBridge.log("safety message: choice not stored: " + t);
        }
        return off();
    }

    /** true = the safety message is the only popup with a button that is open now. */
    public static boolean onlyPopup() {
        try {
            if (WcarHmiBridge.anyExists(STOCK)) {
                return false;
            }
            Object m = de.vw.mib.desktop.internal.common.ServiceManager.popupStackManager;
            Field f = m.getClass().getDeclaredField("popupViewHandlers");
            f.setAccessible(true);
            return onlyNotice((List) f.get(m));
        } catch (Throwable t) {
            return false;
        }
    }

    private static boolean onlyNotice(List handlers) {
        boolean found = false;
        for (int i = 0; i < handlers.size(); i++) {
            de.vw.mib.desktop.internal.viewhandler.SmartViewHandler h =
                    (de.vw.mib.desktop.internal.viewhandler.SmartViewHandler) handlers.get(i);
            de.vw.mib.widgets.models.PopupViewModel v = (de.vw.mib.widgets.models.PopupViewModel) h.getView();
            if (v == null || v.get_restrictionMode() != 1) {
                continue;                        // no button: stock does not cover CarPlay for it either
            }
            if (!isNotice(h.getName(), h.getShortViewHandlerName())) {
                return false;
            }
            found = true;
        }
        return found;
    }

    static boolean isNotice(String name, String shortName) {
        return VIEW.equals(name) || SHORT_VIEW.equals(shortName);
    }
}
