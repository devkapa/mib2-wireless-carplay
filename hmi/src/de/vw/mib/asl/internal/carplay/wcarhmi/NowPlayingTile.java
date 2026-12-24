package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.api.smartphoneintegration.ASLSmartphoneIntegrationAppConnectAppAdapter;
import de.vw.mib.asl.internal.carplay.metalog.CarPlayMetaLog;
import de.vw.mib.asl.internal.smartphoneintegration.common.SmartPhoneIntegrationGlobalProperyAccessor;
import java.util.ArrayList;

/**
 * D-076: the song on the car's own screen. Stock K4525 shows CarPlay now-playing nowhere outside the CarPlay canvas
 * (carplay HsmTarget never subscribes DSICarplay attributes 3-6), so there is no stock path to feed. The home-screen
 * App-Connect tile shows a device-name string that stock pushes through
 * SmartPhoneIntegrationGlobalProperyAccessor.getAdapterList() -> ASLSmartphoneIntegrationAppConnectAppAdapter
 * .updateDevicename(String) (the HMI tile model). During our session that string becomes "Title - Artist"; at the end
 * the phone name goes back. Re-asserted every 5 s because stock rewrites it when its device list changes.
 * SMI task only (AppConnectTarget EV_SYNC), like every other SMI access of stage H. Opt-out marker wcarhmi.nonptile.
 * D-077 (trial 30: "on 0 App-Connect tile adapter(s)"): the list is filled only by the home-screen tile component
 * (AppConnectTileApiListener -> registerAppConnectAppAdapter -> setAppAdapterInterface), so 0 most likely means no
 * App-Connect tile on the home screen (INFERENCE); the log now tells that apart from an SMI that is not up yet.
 */
final class NowPlayingTile {
    static final long REASSERT_MS = 5000L;
    private static String shown;          // null = the stock name is in place
    private static long pushedAt;

    private NowPlayingTile() {
    }

    /** the tile text for title/artist, or null when there is nothing to show (pure, host-tested) */
    static String text(String title, String artist) {
        String t = title == null ? "" : title.trim();
        String a = artist == null ? "" : artist.trim();
        if (t.length() == 0 && a.length() == 0) {
            return null;
        }
        return a.length() == 0 ? t : t.length() == 0 ? a : t + " – " + a;
    }

    /** SMI task: sessionUp = our wireless session is connected and the feature is on */
    static String sync(boolean sessionUp, String phoneName, long now) throws Exception {
        String want = null;
        if (sessionUp && CarPlayMetaLog.isWirelessValid()) {
            want = text(CarPlayMetaLog.getWirelessTitle(), CarPlayMetaLog.getWirelessArtist());
        }
        if (want == null) {
            if (shown == null) {
                return null;
            }
            shown = null;
            push(phoneName == null ? "" : phoneName);
            return "nptile: phone name restored";
        }
        if (want.equals(shown) && now - pushedAt < REASSERT_MS && now >= pushedAt) {
            return null;
        }
        boolean changed = !want.equals(shown);
        int n = push(want);
        shown = want;
        pushedAt = now;
        if (!changed) {
            return null;
        }
        return "nptile: song text (len=" + want.length() + ") on " + (n < 0 ? "no adapter - SMI not ready"
                : n + " App-Connect tile adapter(s)" + (n == 0 ? " - none registered (no App-Connect tile on the home screen?)" : ""));
    }

    private static int push(String s) throws Exception {
        SmartPhoneIntegrationGlobalProperyAccessor smi = StockGate.smi();   // never creates the singleton
        if (smi == null) {
            return -1;
        }
        ArrayList l = smi.getAdapterList();
        int n = 0;
        for (int i = 0; l != null && i < l.size(); i++) {
            Object o = l.get(i);
            if (o instanceof ASLSmartphoneIntegrationAppConnectAppAdapter) {
                ((ASLSmartphoneIntegrationAppConnectAppAdapter) o).updateDevicename(s);
                n++;
            }
        }
        return n;
    }
}
