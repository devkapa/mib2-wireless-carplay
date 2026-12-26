package de.vw.mib.asl.internal.carplay.metalog;

import de.vw.mib.asl.framework.api.dsiproxy.DSIProxy;
import de.vw.mib.asl.framework.api.dsiproxy.DSIProxyFactory;
import de.vw.mib.asl.framework.api.dsiproxy.DSIServiceStateListener;
import de.vw.mib.asl.internal.carplay.target.HsmTarget;
import de.vw.mib.asl.internal.media.clients.player.TrackInfo;
import de.vw.mib.bap.mqbab2.common.api.APIFactory;
import de.vw.mib.bap.mqbab2.common.api.media.datatypes.MediaCurrentTrackInfo;
import de.vw.mib.bap.mqbab2.common.api.media.MediaService;
import de.vw.mib.bap.mqbab2.common.api.radio.RadioService;
import de.vw.mib.bap.mqbab2.common.api.smartphoneintegration.SmartphoneIntegrationService;
import org.dsi.ifc.carplay.AppState;
import org.dsi.ifc.carplay.CallState;
import org.dsi.ifc.carplay.DSICarplay;
import org.dsi.ifc.carplay.DSICarplayListener;
import org.dsi.ifc.carplay.DeviceInfo;
import org.dsi.ifc.carplay.PlaybackInfo;
import org.dsi.ifc.carplay.Resource;
import org.dsi.ifc.carplay.TelephonyState;
import org.dsi.ifc.carplay.TrackData;
import org.dsi.ifc.global.ResourceLocator;

/**
 * WS1 stage G: logging + CarPlay now-playing text to the cluster (cache read by the CurrentStationInfo shadow).
 * Subscribes the CarPlay DSI now-playing attributes (3 NOWPLAYINGDATA, 4 PLAYBACKSTATE,
 * 5 PLAYPOSITION, 6 COVERARTURL) that the stock K4525 HsmTarget never subscribes
 * ({8,7,8,2,9,12}) and records what arrives, plus the current media audio source seen by the
 * BAP media service. It writes nothing to TrackInfo, BAP, datapools or DSI beyond setNotification.
 * Attached from the shadowed stock PopupHandler constructor (last step of HsmTarget.initHandler()).
 */
public final class CarPlayMetaLog implements DSIServiceStateListener, DSICarplayListener {
    private static final int[] ATTRS = new int[]{3, 4, 5, 6};
    private static final long POSITION_LOG_INTERVAL_MS = 5000L;
    private static CarPlayMetaLog instance;
    private static final long PERIODIC_MS = 15000L;

    private final HsmTarget target;
    private DSICarplay dsi;
    private boolean subscribed;
    private long lastPositionLog;
    private int positionUpdates;

    /* WS3 (2026-10-14): marquee the CarPlay title/artist/album rows across the monochrome cluster line.
     * Rows at or under the line width are shown whole; longer rows scroll one char per tick with a gap,
     * re-pushed through the same BAP TrackInfo path as a static write. Width/period are tunable because
     * the exact cluster line length is a bench unknown (BUILD_MANIFEST WS2 risk 2). */
    private static final int SCROLL_DEFAULT_WIDTH = 12;   // average characters (D-097); D-125: 15 still wrapped in the car
    private static final long SCROLL_DEFAULT_MS = 400L;
    private static final String[] WIDTH_MARKERS = new String[]{"/fs/sda0/clustertext.width", "/net/mmx/fs/sda0/clustertext.width", "/mnt/app/eso/hmi/lsd/jars/clustertext.width"};
    private static final String[] MS_MARKERS = new String[]{"/fs/sda0/clustertext.scrollms", "/net/mmx/fs/sda0/clustertext.scrollms", "/mnt/app/eso/hmi/lsd/jars/clustertext.scrollms"};
    private int scrollOffset;
    private int lastDuration;
    private String lastRowKey = "";
    /* shared cluster-scroll config (read from the marker files), used by this CarPlay scroller and by the
     * radio CurrentStationInfo shadow so both scroll at one width and speed */
    private static int sCfgWidth = SCROLL_DEFAULT_WIDTH;
    private static long sCfgMs = SCROLL_DEFAULT_MS;
    private static long sCfgReadAt;

    public static synchronized void attach(HsmTarget hsmTarget) {
        if (instance != null) {
            MetaLogSink.log("attach: already attached, ignoring");
            return;
        }
        instance = new CarPlayMetaLog(hsmTarget);
        instance.registerServiceStateListener();
        instance.startPeriodicSnapshot();
        instance.startScroller();
        startStageH();
        startCanvasInput(instance.target);
    }

    /** Route-B item 1: start the touch/rotary observer (reflective, isolated like startStageH);
     *  it is off unless the wcarhmi.touch marker exists at HMI start. */
    private static void startCanvasInput(HsmTarget t) {
        try {
            Class.forName("de.vw.mib.asl.internal.carplay.wcarhmi.CanvasInput")
                 .getMethod("maybeStart", new Class[]{Object.class}).invoke(null, new Object[]{t});
        } catch (Throwable e) {
            MetaLogSink.log("CanvasInput start skipped: " + e);
        }
    }

    /** WS3: one low-priority daemon tick that re-pushes the windowed rows while any row overflows. */
    private void startScroller() {
        try {
            Thread t = new Thread(new Runnable() {
                public void run() {
                    while (true) {
                        long ms = clusterScrollMs();
                        try {
                            Thread.sleep(ms < 150L ? 150L : ms);
                            MetaLogSink.writeQueued();
                            CarPlayMetaLog.this.scrollTick();
                        } catch (Throwable e) {
                            MetaLogSink.log("scroll tick failed: " + e);
                        }
                    }
                }
            }, "CarPlayMetaLog-scroll");
            t.setDaemon(true);
            t.setPriority(Thread.MIN_PRIORITY);
            t.start();
        } catch (Throwable e) {
            MetaLogSink.log("scroll thread not started: " + e);
        }
    }

    private static synchronized void readScrollCfg() {
        long now = System.currentTimeMillis();
        if (now - sCfgReadAt < 5000L && now >= sCfgReadAt) {
            return;
        }
        sCfgReadAt = now;
        int w = readIntMarker(WIDTH_MARKERS, SCROLL_DEFAULT_WIDTH);
        if (w < 8) {
            w = 8;
        }
        if (w > 64) {
            w = 64;
        }
        sCfgWidth = w;
        long ms = (long) readIntMarker(MS_MARKERS, (int) SCROLL_DEFAULT_MS);
        if (ms < 150L) {
            ms = 150L;
        }
        if (ms > 2000L) {
            ms = 2000L;
        }
        sCfgMs = ms;
    }

    /** Shared with the radio shadow: the cluster line width in chars (marker-tunable, cached 5 s). */
    public static int clusterWidth() {
        readScrollCfg();
        return sCfgWidth;
    }

    /** Shared with the radio shadow: the scroll step period in ms (marker-tunable, cached 5 s). */
    public static long clusterScrollMs() {
        readScrollCfg();
        return sCfgMs;
    }

    private static int readIntMarker(String[] paths, int dflt) {
        for (int i = 0; i < paths.length; i++) {
            java.io.FileInputStream in = null;
            try {
                java.io.File f = new java.io.File(paths[i]);
                if (!f.exists() || f.length() > 16L) {
                    continue;
                }
                in = new java.io.FileInputStream(f);
                byte[] b = new byte[16];
                int n = in.read(b);
                int v = 0;
                boolean any = false;
                for (int k = 0; k < n; k++) {
                    int c = b[k] & 0xff;
                    if (c < 48 || c > 57) {
                        break;
                    }
                    v = v * 10 + (c - 48);
                    any = true;
                }
                if (any) {
                    return v;
                }
            } catch (Throwable t) {
                // next marker
            } finally {
                try {
                    if (in != null) {
                        in.close();
                    }
                } catch (Throwable t) {
                    // ignore
                }
            }
        }
        return dflt;
    }

    /**
     * D-125: a row that is too wide for one line is shown in pages, cut between words; every page fits one line and
     * stands still for PAGE_STEPS scroll steps. Until D-124 the text rolled one character per step: the cluster places
     * each new text afresh, so a rolling text kept changing its place between the two lines. off counts scroll steps.
     * The name is from the rolling version; the radio shadow uses it too.
     */
    public static String marquee(String s, int w, int off) {
        if (s == null) {
            return "";
        }
        if (fits(s, w)) {
            return s;
        }
        int n = page(s, w, -1, null);
        if (n < 1) {
            return "";                                      // blanks only
        }
        int k = (off / PAGE_STEPS % n + n) % n;
        String[] out = new String[1];
        page(s, w, k, out);
        return out[0];
    }

    /** cuts s into pages; returns their number, out[0] = page k */
    private static int page(String s, int w, int k, String[] out) {
        int n = 0, i = 0, len = s.length();
        while (true) {
            while (i < len && s.charAt(i) == ' ') {
                i++;
            }
            if (i >= len) {
                return n;
            }
            int left = w * UNITS, j = i, cut = -1;
            while (j < len && (left -= units(s.charAt(j))) >= 0) {
                if (s.charAt(j) == ' ') {
                    cut = j;
                }
                j++;
            }
            if (j == i) {
                j++;                                        // never stand still, however narrow the line
            }
            int end = j >= len || s.charAt(j) == ' ' || cut < 0 ? j : cut;
            if (n == k) {
                out[0] = s.substring(i, end).trim();
            }
            n++;
            i = end;
        }
    }

    /* D-097: the cluster font is proportional and the cluster wraps a row that is too wide for its line. A window of a
     * fixed number of characters therefore changed its width at every step and jumped between one and two lines. The
     * window is now cut to a fixed drawn width: typical sans-serif advance widths, UNITS = the average character. */
    private static final int UNITS = 6;
    private static final int PAGE_STEPS = 7;       // a page stands 7 x 400 ms

    static int units(char c) {
        if (c == ' ' || ".,:;'|!iIjl".indexOf(c) >= 0) {
            return 3;
        }
        if ("ftr()[]{}/\\-\"*".indexOf(c) >= 0) {
            return 4;
        }
        if (c == 'm' || c == 'w' || c == 'M' || c == 'W' || c == '@' || c == '%' || c >= 0x2E80) {
            return 10;
        }
        return c >= 'A' && c <= 'Z' || c == '&' ? 8 : 6;
    }

    /** D-097: true when the row fits a line of w average characters */
    public static boolean fits(String s, int w) {
        int u = 0;
        for (int i = 0; i < s.length(); i++) {
            u += units(s.charAt(i));
        }
        return u <= w * UNITS;
    }

    private void scrollTick() {
        if (!ClusterTextSwitch.isOn() || !CarPlayNowPlaying.isValid()) {
            return;
        }
        try {
            if (APIFactory.getAPIFactory().getSmartphoneIntegrationService().getSmarphoneIntegrationActiveConnectionType() != 2) {
                return;
            }
        } catch (Throwable t) {
            return;
        }
        String ti = CarPlayNowPlaying.getTitle();
        String ar = CarPlayNowPlaying.getArtist();
        String al = CarPlayNowPlaying.getAlbum();
        int w = clusterWidth();
        boolean overflow = !fits(ti, w) || !fits(ar, w) || !fits(al, w);
        if (!overflow) {
            return;
        }
        this.scrollOffset++;
        this.pushRows(marquee(ti, w, this.scrollOffset), marquee(ar, w, this.scrollOffset), marquee(al, w, this.scrollOffset), this.lastDuration);
    }

    /* D-073: wireless CarPlay now-playing - the phone's iAP2 NowPlayingUpdate over the session tunnel, which stage H
     * reads from /dev/shmem/wcar_np.txt (wcarhmi.NowPlayingFeed). Kept apart from CarPlayNowPlaying, which follows the
     * wired DSI and is cleared when that DSI unregisters. The rows go into TrackInfo (the list-58 trigger that re-runs
     * the CurrentStationInfo shadow) only while the car's audio component is CarPlay (6), so no other source's track
     * list is ever written; the shadow shows them in its no-wired-connection branch. */
    private static String wlTitle = "";
    private static String wlArtist = "";
    private static String wlAlbum = "";
    private static boolean wlValid;
    private static String wlPushed;

    public static void setWireless(String t, String a, String al) {
        String key;
        boolean push = false;
        boolean cp = false;
        try {
            cp = APIFactory.getAPIFactory().getSoundService().getCurrentAudioComponent() == 6;
        } catch (Throwable x) {
            cp = false;
        }
        synchronized (CarPlayMetaLog.class) {
            wlTitle = t == null ? "" : t;
            wlArtist = a == null ? "" : a;
            wlAlbum = al == null ? "" : al;
            wlValid = wlTitle.length() != 0 || wlArtist.length() != 0;
            key = wlTitle + "\u0001" + wlArtist + "\u0001" + wlAlbum;
            if (!cp || !wlValid) {
                wlPushed = null;           // pushed (again) once CarPlay is the audio source
            } else if (!key.equals(wlPushed)) {
                wlPushed = key;
                push = ClusterTextSwitch.isOn();
            }
        }
        if (push) {
            pushTrackRows(wlTitle, wlArtist, wlAlbum, 0);
        }
    }

    public static synchronized void clearWireless() {
        wlTitle = "";
        wlArtist = "";
        wlAlbum = "";
        wlValid = false;
        wlPushed = null;
    }

    public static synchronized boolean isWirelessValid() { return wlValid && ClusterTextSwitch.isOn(); }
    public static synchronized String getWirelessTitle() { return wlTitle; }
    public static synchronized String getWirelessArtist() { return wlArtist; }
    public static synchronized String getWirelessAlbum() { return wlAlbum; }

    /** WS1/WS3: write the three now-playing rows + duration into the stock TrackInfo list (donor path). */
    private void pushRows(String title, String artist, String album, int duration) {
        pushTrackRows(title, artist, album, duration);
    }

    static void pushTrackRows(String title, String artist, String album, int duration) {
        try {
            TrackInfo.mMetaInfos[0].avdc_audio_current_track_info__title = title == null ? "" : title;
            TrackInfo.mMetaInfos[0].avdc_audio_current_track_info__artist = artist == null ? "" : artist;
            TrackInfo.mMetaInfos[0].avdc_audio_current_track_info__album = album == null ? "" : album;
            TrackInfo.mMetaInfos[0].avdc_audio_current_track_info__total_time = duration;
            TrackInfo.mMetaInfos[0].avdc_audio_current_track_info__is_cover_available = false;
            TrackInfo.CURRENT_TRACK_INFO.updateList(TrackInfo.mMetaInfos);
        } catch (Throwable t) {
            MetaLogSink.log("pushRows failed: " + t);
        }
    }

    /**
     * Stage H (wireless CarPlay status popup): loaded reflectively so that no linkage or verification error in
     * the wcarhmi package can reach this class or the PopupHandler shadow; run() only starts one daemon thread.
     */
    private static void startStageH() {
        try {
            Runnable r = (Runnable) Class.forName("de.vw.mib.asl.internal.carplay.wcarhmi.WcarHmiBridge").newInstance();
            r.run();
            MetaLogSink.log("stage H started");
        } catch (Throwable t) {
            MetaLogSink.log("stage H not started: " + t);
        }
    }

    /** WS2 diagnosis: every 15 s record the BAP radio RT/RT+ fields and gates plus the SMI connection type. */
    private void startPeriodicSnapshot() {
        try {
            Thread t = new Thread(new Runnable() {
                public void run() {
                    while (true) {
                        try {
                            Thread.sleep(PERIODIC_MS);
                            MetaLogSink.log("periodic " + CarPlayMetaLog.this.radioSnapshot() + " | " + CarPlayMetaLog.this.smiSnapshot() + " | " + CarPlayMetaLog.this.mediaSnapshot());
                        } catch (Throwable e) {
                            MetaLogSink.log("periodic failed: " + e);
                        }
                    }
                }
            }, "CarPlayMetaLog-periodic");
            t.setDaemon(true);
            t.setPriority(Thread.MIN_PRIORITY);
            t.start();
        } catch (Throwable e) {
            MetaLogSink.log("periodic thread not started: " + e);
        }
    }

    private String radioSnapshot() {
        try {
            RadioService rs = APIFactory.getAPIFactory().getRadioService();
            if (rs == null) {
                return "radio: service=null";
            }
            return "radio: fmTitle=" + MetaLogSink.red(rs.getCurrentFMRadioTextTitleName())
                    + " fmArtist=" + MetaLogSink.red(rs.getCurrentFMRadioTextArtistName())
                    + " rtPlusActive=" + rs.isRatioTextPlusActive()
                    + " rdsSetup=" + rs.isRDSSetupOptionEnabled();
        } catch (Throwable e) {
            return "radio: snapshot failed: " + e;
        }
    }

    private String smiSnapshot() {
        try {
            SmartphoneIntegrationService ss = APIFactory.getAPIFactory().getSmartphoneIntegrationService();
            return ss == null ? "smi: service=null" : "smi: activeConnectionType=" + ss.getSmarphoneIntegrationActiveConnectionType();
        } catch (Throwable e) {
            return "smi: snapshot failed: " + e;
        }
    }

    private CarPlayMetaLog(HsmTarget hsmTarget) {
        this.target = hsmTarget;
    }

    private void registerServiceStateListener() {
        try {
            DSIProxyFactory.getDSIProxyAPI().getDSIProxy().addServiceStateListener(DSICarplay.class, this);
            MetaLogSink.log("attach: DSICarplay service-state listener added (owner target id=" + this.target.getTargetId() + ")");
        } catch (Throwable t) {
            MetaLogSink.log("attach: addServiceStateListener failed: " + t);
        }
    }

    // ---- DSIServiceStateListener -------------------------------------------------------

    public void registered(String name, int n) {
        MetaLogSink.log("registered(" + name + ", " + n + ")");
        this.subscribe();
    }

    public void unregistered(String name, int n) {
        MetaLogSink.log("unregistered(" + name + ", " + n + ")");
        this.unsubscribe();
    }

    private synchronized void subscribe() {
        if (this.subscribed) {
            MetaLogSink.log("subscribe: already subscribed");
            return;
        }
        try {
            DSIProxy proxy = DSIProxyFactory.getDSIProxyAPI().getDSIProxy();
            this.dsi = (DSICarplay) proxy.getService(this.target, DSICarplay.class);
            if (this.dsi == null) {
                MetaLogSink.log("subscribe: getService(DSICarplay) returned null");
                return;
            }
            proxy.addResponseListener(this.target, DSICarplayListener.class, this);
            this.dsi.setNotification(ATTRS, this);
            this.subscribed = true;
            MetaLogSink.log("subscribe: setNotification({3,4,5,6}) done, DSICarplay version " + DSICarplay.VERSION);
        } catch (Throwable t) {
            MetaLogSink.log("subscribe failed: " + t);
        }
    }

    /**
     * Re-run the BAP CurrentStationInfo function on its own thread: write the same metadata into the
     * stock TrackInfo list (list 58 is in CurrentStationInfo.MEDIA_LISTENER_IDS), exactly as the
     * K4525-tested Android Auto donor does. Only while CarPlay is the active smartphone connection.
     */
    private void triggerBapRefresh(TrackData d, int valid) {
        try {
            if (!ClusterTextSwitch.isOn()) {
                return;
            }
            if (APIFactory.getAPIFactory().getSmartphoneIntegrationService().getSmarphoneIntegrationActiveConnectionType() != 2) {
                return;
            }
            boolean ok = d != null && valid == 1;
            String t = ok && d.title != null ? d.title : "";
            String a = ok && d.artist != null ? d.artist : "";
            String al = ok && d.album != null ? d.album : "";
            int dur = ok ? d.duration : 0;
            this.lastDuration = dur;
            /* WS3: a new track restarts the marquee from the left (every row shown whole first) */
            String key = t + "\u0001" + a + "\u0001" + al;
            if (!key.equals(this.lastRowKey)) {
                this.lastRowKey = key;
                this.scrollOffset = 0;
            }
            int w = clusterWidth();
            this.pushRows(marquee(t, w, this.scrollOffset), marquee(a, w, this.scrollOffset), marquee(al, w, this.scrollOffset), dur);
        } catch (Throwable t) {
            MetaLogSink.log("triggerBapRefresh failed: " + t);
        }
    }

    private synchronized void unsubscribe() {
        try {
            if (this.subscribed) {
                DSIProxyFactory.getDSIProxyAPI().getDSIProxy().removeResponseListener(this.target, DSICarplayListener.class, this);
            }
        } catch (Throwable t) {
            MetaLogSink.log("unsubscribe: removeResponseListener failed: " + t);
        }
        this.subscribed = false;
        this.dsi = null;
        CarPlayNowPlaying.clear();
        MetaLogSink.log("unsubscribe: done");
    }

    // ---- observations -----------------------------------------------------------------

    private String mediaSnapshot() {
        try {
            MediaService ms = APIFactory.getAPIFactory().getMediaService();
            if (ms == null) {
                return "media: service=null";
            }
            int src = ms.getCurrentAudioSource();
            MediaCurrentTrackInfo ti = ms.getCurrentTrackInfo();
            String t = ti == null ? "<null>" : MetaLogSink.red(ti.getCurrentTrackTitle());
            return "media: audioSource=" + src + " bapTitle=" + t;
        } catch (Throwable e) {
            return "media: snapshot failed: " + e;
        }
    }

    // ---- DSICarplayListener: the four attributes of interest ---------------------------

    public void updateNowPlayingData(TrackData d, int valid) {
        try {
            if (d != null && valid == 1) {
                CarPlayNowPlaying.set(d.title, d.artist, d.album);
            } else {
                CarPlayNowPlaying.clear();
            }
            this.triggerBapRefresh(d, valid);
        } catch (Throwable t) {
            MetaLogSink.log("updateNowPlayingData: cache/refresh failed: " + t);
        }
        if (d == null) {
            MetaLogSink.log("updateNowPlayingData(null, valid=" + valid + ") " + this.mediaSnapshot());
            return;
        }
        MetaLogSink.log("updateNowPlayingData(valid=" + valid + ") title=" + MetaLogSink.red(d.title)
                + " artist=" + MetaLogSink.red(d.artist) + " album=" + MetaLogSink.red(d.album)
                + " duration=" + d.duration + " genreLen=" + (d.genre == null ? -1 : d.genre.length())
                + " composerLen=" + (d.composer == null ? -1 : d.composer.length()) + " | " + this.mediaSnapshot());
    }

    public void updatePlaybackState(PlaybackInfo p, int valid) {
        if (p == null) {
            MetaLogSink.log("updatePlaybackState(null, valid=" + valid + ")");
            return;
        }
        MetaLogSink.log("updatePlaybackState(valid=" + valid + ") status=" + p.status + " shuffle=" + p.shuffleMode
                + " repeat=" + p.repeatMode + " app=" + MetaLogSink.red(p.playbackApp));
    }

    public void updatePlayposition(int position, int valid) {
        this.positionUpdates++;
        long now = System.currentTimeMillis();
        if (now - this.lastPositionLog >= POSITION_LOG_INTERVAL_MS) {
            this.lastPositionLog = now;
            MetaLogSink.log("updatePlayposition(valid=" + valid + ") position=" + position + " updatesSoFar=" + this.positionUpdates);
        }
    }

    public void updateCoverArtUrl(ResourceLocator r, int valid) {
        MetaLogSink.log("updateCoverArtUrl(valid=" + valid + ") " + (r == null ? "<null>" : "id=" + r.id + " url=" + MetaLogSink.red(r.url)));
    }

    // ---- other listener callbacks: presence only, no payload ---------------------------

    public void updateMode(Resource[] r, AppState[] a, int valid) {
        MetaLogSink.log("updateMode(valid=" + valid + ") resources=" + (r == null ? -1 : r.length) + " appStates=" + (a == null ? -1 : a.length));
    }

    public void responseModeChange(Resource[] r, AppState[] a, int valid) {
        MetaLogSink.log("responseModeChange(valid=" + valid + ")");
    }

    public void requestBTDeactivation(String s, int valid) {
        MetaLogSink.log("requestBTDeactivation(valid=" + valid + ")");
    }

    public void updateDeviceInfo(DeviceInfo info, int valid) {
        MetaLogSink.log("updateDeviceInfo(valid=" + valid + ") " + (info == null ? "<null>" : "airplayVersion=" + info.airplayVersion + " deviceNameLen=" + (info.deviceName == null ? -1 : info.deviceName.length())));
    }

    public void updateCallState(CallState[] c, int valid) {
        MetaLogSink.log("updateCallState(valid=" + valid + ") count=" + (c == null ? -1 : c.length));
    }

    public void updateTelephonyState(TelephonyState t, int valid) {
        MetaLogSink.log("updateTelephonyState(valid=" + valid + ")");
    }

    public void updateTextInputState(int state, int valid) {
        MetaLogSink.log("updateTextInputState(" + state + ", valid=" + valid + ")");
    }

    public void duckAudio(int n, double d) {
        MetaLogSink.log("duckAudio(" + n + ")");
    }

    public void unduckAudio(int n) {
        MetaLogSink.log("unduckAudio(" + n + ")");
    }

    public void oemAppSelected() {
        MetaLogSink.log("oemAppSelected()");
    }

    public void updateMainAudioType(int type, int valid) {
        MetaLogSink.log("updateMainAudioType(" + type + ", valid=" + valid + ")");
    }

    // ---- DSIListener ----------------------------------------------------------------

    public void asyncException(int n, String s, int n2) {
        MetaLogSink.log("asyncException(" + n + ", " + s + ", " + n2 + ")");
    }
}
