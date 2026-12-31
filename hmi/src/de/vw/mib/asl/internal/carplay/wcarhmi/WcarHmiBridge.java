package de.vw.mib.asl.internal.carplay.wcarhmi;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileWriter;
import java.io.PrintWriter;
import de.vw.mib.asl.internal.carplay.metalog.LogQueue;

/**
 * Stage H v2 entry point. Started reflectively from the stage-G CarPlayMetaLog.attach() (already inside the
 * PopupHandler shadow's catch-Throwable), so no linkage/verification error in this package can reach the HMI:
 *   Runnable r = (Runnable) Class.forName("de.vw.mib.asl.internal.carplay.wcarhmi.WcarHmiBridge").newInstance(); r.run();
 * run() only starts one daemon thread (MIN_PRIORITY). The thread waits START_DELAY_MS, then polls every 1 s.
 * Default = LOGGING ONLY. Popups only while a wcarhmi.on marker exists and no wcarhmi.off marker exists.
 *
 * v2 (design research/architecture/K4525_WCAR_HMI_FEEDBACK_DESIGN.md): merges the three producer files
 * wcar_arm.txt (install.sh), wcar_bt.txt (iap2btd), wcar_status.txt (wcard_v2, legacy layout accepted)
 * through ChainState and drives the stock App-Connect surfaces through FeedbackPolicy/AslFeedbackSink
 * (connecting popup stages 2-6, Psicf/Psid errors, optional CarPlay canvas behind wcarhmi.canvas + media=1).
 * Markers: wcarhmi.on/off (behaviour), wcarhmi.verbose (trial step labels), wcarhmi.sticky (re-open on
 * expiry, capped 120 s), wcarhmi.canvas (context switch, needs a proven media path), wcarhmi.sim2 +
 * wcar_sim2.txt (parked popup simulation, no daemons needed).
 */
public final class WcarHmiBridge implements Runnable {
    /* not final: the host test (test/BridgeTest.java) points them at a temp dir and shortens the delays */
    static String ARM = "/dev/shmem/wcar_arm.txt";
    static String BT = "/dev/shmem/wcar_bt.txt";
    static String STATUS = "/dev/shmem/wcar_status.txt";
    static String SIM2_SCRIPT = "/fs/sda0/wcar_sim2.txt";
    /* D-098: every switch also works from the unit itself (no SD card in the car) */
    static final String APP = "/mnt/app/eso/hmi/lsd/jars/";
    static String[] ON = new String[]{"/fs/sda0/wcarhmi.on", "/mnt/app/eso/hmi/lsd/jars/wcarhmi.on"};
    static String[] OFF = new String[]{"/fs/sda0/wcarhmi.off", APP + "wcarhmi.off"};
    static String[] VERBOSE = new String[]{"/fs/sda0/wcarhmi.verbose", APP + "wcarhmi.verbose"};
    static String[] STICKY = new String[]{"/fs/sda0/wcarhmi.sticky", APP + "wcarhmi.sticky"};
    static String[] CANVAS = new String[]{"/fs/sda0/wcarhmi.canvas", APP + "wcarhmi.canvas"};
    static String[] SIM2 = new String[]{"/fs/sda0/wcarhmi.sim2", APP + "wcarhmi.sim2"};
    static String[] NOTEXT = new String[]{"/fs/sda0/wcarhmi.notext", APP + "wcarhmi.notext"};   /* keep the stock App-Connect "via USB" wording */
    static boolean TEXT_ENABLED = true;   /* host tests switch the HMI-text override off (no HMI datapool there) */
    static boolean NOTICE_ENABLED = true;  /* D-107; host tests switch it off (no HMI pages there) */
    static String PHONES = "/dev/shmem/wcar_phones.txt";   /* D-062: wcard_v2's remembered phone (RAM, removed by uninstall) */
    static String KF_REQ = "/dev/shmem/wcar_kf.req";
    static String AUD_REQ = "/dev/shmem/wcar_audio.req";   /* D-089: the car took the main audio -> wcard_v2 changeModes take */   /* D-075: our canvas was (re-)entered -> wcard_v2 asks for a key frame */
    static String[] NOLIST = new String[]{"/fs/sda0/wcarhmi.nolist", APP + "wcarhmi.nolist"};   /* keep the stock App-Connect list untouched */
    static String[] NOAUDIO = new String[]{"/fs/sda0/wcarhmi.noaudio", APP + "wcarhmi.noaudio"};   /* D-069: opt out of the audio focus */
    static String[] NOPROBE = new String[]{"/fs/sda0/wcarhmi.noprobe", APP + "wcarhmi.noprobe"};   /* D-072: silence the read-only display probe */
    static String[] CPTILE = new String[]{"/fs/sda0/wcarhmi.cptile", APP + "wcarhmi.cptile"};   /* D-074: stock "CarPlay active" 2910018 = 2 */
    static String[] NOBTSPI = new String[]{"/fs/sda0/wcarhmi.nobtspi", APP + "wcarhmi.nobtspi"};   /* D-074: leave the car's Bluetooth alone */
    static String[] FPS60 = new String[]{"/fs/sda0/wcarhmi.fps60", APP + "wcarhmi.fps60"};   /* D-076: the stock HMI repaints/animates at 60 Hz */
    static String[] NONPTILE = new String[]{"/fs/sda0/wcarhmi.nonptile", APP + "wcarhmi.nonptile"};   /* D-076: no song text on the App-Connect tile */
    static String[] BTFULL = new String[]{"/fs/sda0/wcarhmi.btfull", APP + "wcarhmi.btfull"};   /* D-077: drop every Bluetooth service of the phone */
    static String[] NONAV = new String[]{"/fs/sda0/wcarhmi.nonav", APP + "wcarhmi.nonav"};       /* D-079: no navigation hand-over */
    static String[] NOBTWATCH = new String[]{"/fs/sda0/wcarhmi.nobtwatch", APP + "wcarhmi.nobtwatch"};   /* D-085: no read-only Bluetooth watch */
    static String[] NOSIRI = new String[]{"/fs/sda0/wcarhmi.nosiri", APP + "wcarhmi.nosiri"};   /* D-087: no speech applicant (the voice key stays the car's) */
    static String[] NOBTOUT = new String[]{"/fs/sda0/wcarhmi.nobtout", APP + "wcarhmi.nobtout"};   /* D-088: no connect_out requests (libbtiap never opens iAP2 to the phone) */
    static String[] NOCOMM = new String[]{"/fs/sda0/wcarhmi.nocomm", APP + "wcarhmi.nocomm"};   /* D-090: the phone's carrier is not handed to the cluster */
    static String[] NONIGHT = new String[]{"/fs/sda0/wcarhmi.nonight", APP + "wcarhmi.nonight"};   /* D-079: CarPlay does not follow day/night */
    static String[] NOGPS = new String[]{"/fs/sda0/wcarhmi.nogps", APP + "wcarhmi.nogps"};       /* D-079: the car's position is not sent */
    static String[] NOWFIRST = new String[]{"/fs/sda0/wcarhmi.nowfirst", APP + "wcarhmi.nowfirst"};   /* D-129: a plugged-in phone starts wired CarPlay as stock */
    static String[] KNOWN = new String[]{"/dev/shmem/wcar_phones.txt", "/mnt/app/wcar/state/wcar_phones.txt"};   /* a wireless phone is remembered */
    static String[] STACKOFF = new String[]{"/mnt/app/wcar/off", "/fs/sda0/wcarperm.off", "/fs/sdb0/wcarperm.off"};
    static String[] NOCNAV = new String[]{"/fs/sda0/wcarhmi.nocnav", APP + "wcarhmi.nocnav"};   /* D-097: no phone directions on the cluster */
    static String[] NOTEL = new String[]{"/fs/sda0/wcarhmi.notel", APP + "wcarhmi.notel"};   /* D-097: the stock cluster phone screen (no recents, no dialling) */
    static String ALTOPEN = "/dev/shmem/wcar_altopen.txt";   /* D-133: for wcard_v2: the car's channel for alerts is open */
    static boolean TEL_ENABLED = true;    /* D-097 calls/recents on the cluster; a LinkageError switches it off once */
    static boolean D079_ENABLED = true;   /* host tests switch nav/night/gps off (no navigation/datapool there) */
    static boolean FPS_ENABLED = true;    /* host tests switch the HMI frame-rate change off (no HMI widgets there) */
    static boolean BTSPI_ENABLED = true;   /* D-074 Bluetooth CarPlay mode; a LinkageError switches it off once */
    static boolean PROBE_ENABLED = true;   /* D-072 display probe; a LinkageError switches it off once */
    static DisplayProbe.Source PROBE_SOURCE;   /* host test only; null on the car = DisplayProbe.read() */
    static boolean AUDIO_ENABLED = true;   /* D-069 audio focus; host tests switch the CarPlay-target executor off */
    static boolean LIST_ENABLED = true;   /* host tests switch the App-Connect row off (no SMI there) */
    static boolean NP_ENABLED = true;     /* D-073 Now Playing feed for the cluster (CarPlayMetaLog wireless cache) */
    private static String lastTouchSummary = "";
    private static long lastTouchSummaryAt;
    static String RAMLOG = "/dev/shmem/wcarhmi.log";
    static long START_DELAY_MS = 10000L;     /* D-125: was 60 s; every user of the stock objects checks that they exist */
    static long POLL_MS = 1000L;
    static Gate GATE_OVERRIDE;      /* host test only; null on the car = StockGate */
    static FeedbackSink SINK_OVERRIDE;   /* host test only; null on the car = AslFeedbackSink */
    static PeerNameSource BTNAME_OVERRIDE;   /* host test only; null on the car = BtPhoneName */
    static long MARKER_RECHECK_MS = 5000L;
    static long SIM2_SCALE = 1L;   /* sim2: scenario-ms per real-ms (1 = real time on the car; host test speeds it up) */

    private static boolean started;

    public void run() {
        synchronized (WcarHmiBridge.class) {
            if (started) {
                return;
            }
            started = true;
        }
        Thread t = new Thread(new Poller(), "WcarHmi-poll");
        t.setDaemon(true);
        t.setPriority(Thread.MIN_PRIORITY);
        t.start();
    }

    static boolean anyExists(String[] paths) {
        for (int i = 0; i < paths.length; i++) {
            try {
                if (new File(paths[i]).exists()) {
                    return true;
                }
            } catch (Throwable t) {
                // treat as absent
            }
        }
        return false;
    }

    static String readSmall(String path) {
        return readUpTo(path, 2048);
    }

    static String readUpTo(String path, int max) {
        FileInputStream in = null;
        try {
            File f = new File(path);
            if (!f.exists() || f.length() > (long) max) {
                return null;
            }
            in = new FileInputStream(f);
            byte[] b = new byte[max];
            int n = 0;
            int r;
            while (n < b.length && (r = in.read(b, n, b.length - n)) > 0) {
                n += r;
            }
            return new String(b, 0, n, "UTF-8");
        } catch (Throwable t) {
            return null;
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

    /** D-079: a small RAM file, tmp + rename; where the rename is refused (/dev/shmem on the unit) written in place -
     *  every reader accepts a snapshot only when its last line is there. Never throws. */
    static boolean writeSmall(String path, String text) {
        FileOutputStream out = null;
        try {
            byte[] b = text.getBytes("UTF-8");
            File tmp = new File(path + ".tmp");
            out = new FileOutputStream(tmp);
            out.write(b);
            out.close();
            out = null;
            File dst = new File(path);
            dst.delete();
            if (!tmp.renameTo(dst)) {
                tmp.delete();
                out = new FileOutputStream(dst);
                out.write(b);
                out.close();
                out = null;
            }
            return true;
        } catch (Throwable t) {
            return false;
        } finally {
            try {
                if (out != null) {
                    out.close();
                }
            } catch (Throwable t) {
                // ignore
            }
        }
    }

    static void deleteQuietly(String path) {
        try {
            new File(path).delete();
        } catch (Throwable t) {
            // ignore
        }
    }

    private static final LogQueue LOG_QUEUE = new LogQueue();
    private static final Object LOG_FILE = new Object();   // D-112: taken by our lowest-priority threads only

    /** RAM log (survives a read-only SD at HMI start; the SD custom script copies it). Never throws, and never lets an HMI thread
     *  wait (D-112): those only queue the line, the poll thread writes it within a second. */
    static void log(String msg) {
        try {
            String line = "[WCARHMI " + System.currentTimeMillis() + "] " + msg;
            if (LogQueue.mayWrite()) {
                writeLog(line);
            } else {
                LOG_QUEUE.put(line);
            }
        } catch (Throwable t) {
            // logging must never throw into the HMI
        }
    }

    /** Writes what the HMI threads queued, then the given line (may be null). Lowest-priority threads only. */
    static void writeLog(String line) {
        if (line == null && LOG_QUEUE.isEmpty()) {
            return;
        }
        synchronized (LOG_FILE) {
            try {
                File f = new File(RAMLOG);
                boolean append = !f.exists() || f.length() < RAMLOG_MAX;
                PrintWriter w = new PrintWriter(new FileWriter(RAMLOG, append));
                String s;
                while ((s = LOG_QUEUE.take()) != null) {
                    w.println(s);
                }
                if (line != null) {
                    w.println(line);
                }
                w.close();
            } catch (Throwable t) {
                // logging must never throw into the HMI
            }
        }
    }

    static String red(String s) {
        if (s == null) {
            return "<null>";
        }
        return "len=" + s.length() + " '" + (s.length() > 3 ? s.substring(0, 3) + "~" : s) + "'";
    }

    static final long RAMLOG_MAX = 65536L;
    static final int MAX_CONSECUTIVE_ERRORS = 30;

    static final class Poller implements Runnable {
        private boolean on;
        private boolean verbose, sticky, canvas, sim2, nolist, noaudio, noprobe, cptile, nobtspi, fps60, nonptile;
        private boolean nonav, nonight, nogps;   // D-079
        private boolean nocnav, notel;           // D-097
        private final AudioFocusPolicy audioPolicy = new AudioFocusPolicy();
        private int lastAudioDesire = -1;
        private int lastTakes;                 // D-089: the last main-audio take count written to AUD_REQ
        private boolean nocomm;                // D-090: wcarhmi.nocomm
        private boolean lastAlt;
        private long lastTap = -1L;
        private int lastEntries;
        private final CanvasWatch watch = new CanvasWatch();
        private boolean watching;                    // D-128: session with a picture, canvas option on
        private String lastListErr = "";
        private long lastMarkerCheck = -1000000L;
        private StatusV2 lastArm, lastBt, lastAir;   // null = absent last poll (or never complete)
        private int errors;
        private SimScript2 script;
        private boolean wfirst, known;               // D-129
        private boolean session;                     // D-133: look for alerts between the polls
        private String altSaid = "";
        private StockGate earlyGate;

        /** D-133: the phone's alerts, ten times a second (see AudioFocus.altLook) */
        private void altLook() {
            String say = "-";
            if (this.session && AUDIO_ENABLED) {
                StatusV2 s = StatusV2.parse(readSmall(STATUS));
                if (s == null) {
                    return;                              // being written
                }
                try {
                    say = AudioFocus.altLook(s.alt);
                } catch (LinkageError e) {
                    AUDIO_ENABLED = false;
                    log("audio focus: disabled (" + e + ")");
                }
            }
            if (!say.equals(this.altSaid)) {
                this.altSaid = say;
                writeSmall(ALTOPEN, say);
            }
        }

        /**
         * D-133: the phone is usually connected over Bluetooth before our poll loop runs. Asking it for CarPlay
         * (BtDsi.autoConnect) starts here already: its settling time then passes while our Bluetooth side still starts,
         * and the request goes out as soon as iap2btd reports that it is there.
         */
        private void earlyConnect(boolean nowOn, AslHmiSink.Log logger) {
            if (!nowOn || !BTSPI_ENABLED || anyExists(NOBTSPI)) {
                return;
            }
            StatusV2 b = StatusV2.parse(readSmall(BT));
            if (this.earlyGate == null) {
                this.earlyGate = new StockGate();
                BtDsi.noout = anyExists(NOBTOUT);
            }
            boolean ready = b != null && b.stage >= StatusV2.ARMED && this.earlyGate.wiredIdle();
            BtDsi.autoConnect(AppConnectList.phoneName(readSmall(PHONES)), ready, b != null && b.stage >= StatusV2.BT_LINK,
                    logger, System.currentTimeMillis());
        }

        /** D-129: the start delay, but two things do not wait for it: the cable rule (the USB side reports a phone that is
         *  plugged in about 8 s after our start) and the "or wirelessly" wording. */
        private void early(AslHmiSink.Log logger) throws InterruptedException {
            long end = System.currentTimeMillis() + START_DELAY_MS;
            boolean text = TEXT_ENABLED;
            while (true) {
                long left = end - System.currentTimeMillis();
                if (left <= 0L || left > START_DELAY_MS) {
                    return;
                }
                if (GATE_OVERRIDE == null && LIST_ENABLED) {
                    boolean nowOn = anyExists(ON) && !anyExists(OFF);
                    try {
                        this.cableRule(nowOn, StatusV2.OFF, true);
                        AppConnectTarget.tick(false, null, logger);     // no list row yet
                        this.earlyConnect(nowOn, logger);
                    } catch (LinkageError e) {
                        LIST_ENABLED = false;
                        log("appconnect list: disabled (" + e + ")");
                    } catch (Throwable t) {
                        // not ready yet: the poll loop reports it when it stays
                    }
                    if (text) {
                        try {
                            AppConnectText.tick(nowOn && !anyExists(NOTEXT), logger);
                        } catch (LinkageError e) {
                            TEXT_ENABLED = text = false;
                            log("appconnect text: disabled (" + e + ")");
                        } catch (Throwable t) {
                            text = false;                               // the poll loop tries again
                        }
                    }
                }
                Thread.sleep(left < 500L ? left : 500L);
            }
        }

        private void cableRule(boolean nowOn, int stage, boolean look) {
            if (look) {
                this.wfirst = !anyExists(NOWFIRST);
                this.known = anyExists(KNOWN) && !anyExists(STACKOFF);
            }
            WirelessFirst.enabled = nowOn && this.wfirst;
            WirelessFirst.POLICY.step(WirelessFirst.enabled, this.known, stage, System.currentTimeMillis());
            WirelessFirst.quiet();                       // D-131
        }

        public void run() {
            final WcarHmiBridge.Logger logger = new WcarHmiBridge.Logger();
            try {
                AppConnectTarget.early = true;
                this.early(logger);
                AppConnectTarget.early = false;
            } catch (Throwable t) {
                return;
            }
            final StockGate stock = GATE_OVERRIDE == null ? new StockGate() : null;
            final Gate gate = stock != null ? (Gate) stock : GATE_OVERRIDE;
            FeedbackSink sink = SINK_OVERRIDE != null ? SINK_OVERRIDE : (FeedbackSink) new AslFeedbackSink(gate, logger);
            // the BT phone name (ASL 3606, read-only, refreshed on the ASL thread): gives the
            // popup the real phone while wcard_v2 is still peer-less (see BtPhoneName)
            final BtPhoneName btNameReal = BTNAME_OVERRIDE == null ? new BtPhoneName() : null;
            final PeerNameSource btName = btNameReal != null ? (PeerNameSource) btNameReal : BTNAME_OVERRIDE;
            ChainState chain = new ChainState();
            FeedbackPolicy policy = new FeedbackPolicy(sink, btName);
            FeedbackPolicy dryRun = new FeedbackPolicy(new DrySink(), btName);
            FeedbackPolicy.Markers m = new FeedbackPolicy.Markers();
            FeedbackPolicy.Markers dryM = new FeedbackPolicy.Markers();
            String lastReason = "";
            int lastStage = -1;
            log("v2 started (logging-only unless wcarhmi.on; files: arm/bt/status)");
            sink.publishGeometry();                  // stage H2: canvas geometry for wcard_v2 (read-only HMI side)
            final DisplayProbe probe = new DisplayProbe(PROBE_SOURCE != null ? PROBE_SOURCE : DisplayProbe.CAR, logger);
            KeyCapture.register(logger);             // Route-B: hard-key capture + App-Connect canvas re-entry (non-consuming, canvas-gated)
            while (true) {
                try {
                    for (int i = 0; i < 10; i++) {   // D-128: one poll = five looks at the CarPlay layer, ten for alerts
                        Thread.sleep(POLL_MS / 10L);
                        this.altLook();
                        if (this.watching && i % 2 == 1 && this.watch.step(probe.look(), System.currentTimeMillis())) {
                            this.askPicture("return=" + this.watch.returns);
                        }
                    }
                    writeLog(null);                  // D-112: the HMI threads' lines
                    long now = System.currentTimeMillis();
                    if (now - this.lastMarkerCheck >= MARKER_RECHECK_MS || now < this.lastMarkerCheck) {
                        this.lastMarkerCheck = now;
                        boolean nowOn = anyExists(ON) && !anyExists(OFF);
                        boolean nowV = anyExists(VERBOSE);
                        boolean nowS = anyExists(STICKY);
                        boolean nowC = anyExists(CANVAS);
                        boolean nowSim = anyExists(SIM2);
                        if (nowOn != this.on) {
                            log("switch: behaviour=" + (nowOn ? "ON" : "OFF(logging-only)"));
                        }
                        if (nowV != this.verbose || nowS != this.sticky || nowC != this.canvas || nowSim != this.sim2) {
                            log("markers: verbose=" + (nowV ? 1 : 0) + " sticky=" + (nowS ? 1 : 0)
                                    + " canvas=" + (nowC ? 1 : 0) + " sim2=" + (nowSim ? 1 : 0));
                        }
                        this.on = nowOn;
                        this.verbose = nowV;
                        this.sticky = nowS;
                        this.canvas = nowC;
                        this.sim2 = nowSim;
                        boolean nowNoList = anyExists(NOLIST);
                        if (nowNoList != this.nolist) {
                            log("markers: nolist=" + (nowNoList ? 1 : 0));
                        }
                        this.nolist = nowNoList;
                        boolean nowNoAudio = anyExists(NOAUDIO);
                        if (nowNoAudio != this.noaudio) {
                            log("markers: noaudio=" + (nowNoAudio ? 1 : 0));
                        }
                        this.noaudio = nowNoAudio;
                        boolean nowNoProbe = anyExists(NOPROBE);
                        if (nowNoProbe != this.noprobe) {
                            log("markers: noprobe=" + (nowNoProbe ? 1 : 0));
                        }
                        this.noprobe = nowNoProbe;
                        boolean nowCp = anyExists(CPTILE), nowNoBt = anyExists(NOBTSPI);
                        if (nowCp != this.cptile || nowNoBt != this.nobtspi) {
                            log("markers: cptile=" + (nowCp ? 1 : 0) + " nobtspi=" + (nowNoBt ? 1 : 0));
                        }
                        this.cptile = nowCp;
                        this.nobtspi = nowNoBt;
                        boolean nowFps = anyExists(FPS60), nowNoNp = anyExists(NONPTILE);
                        if (nowFps != this.fps60 || nowNoNp != this.nonptile) {
                            log("markers: fps60=" + (nowFps ? 1 : 0) + " nonptile=" + (nowNoNp ? 1 : 0));
                        }
                        this.fps60 = nowFps;
                        this.nonptile = nowNoNp;
                        boolean nowFull = anyExists(BTFULL);
                        if (nowFull != BtDsi.full) {
                            log("markers: btfull=" + (nowFull ? 1 : 0));
                        }
                        BtDsi.full = nowFull;
                        boolean nowNoWatch = anyExists(NOBTWATCH);
                        if (nowNoWatch != BtDsi.nowatch) {
                            log("markers: nobtwatch=" + (nowNoWatch ? 1 : 0));
                        }
                        BtDsi.nowatch = nowNoWatch;
                        boolean nowNoSiri = anyExists(NOSIRI);
                        if (nowNoSiri != SiriApplicant.disabled) {
                            log("markers: nosiri=" + (nowNoSiri ? 1 : 0));
                        }
                        SiriApplicant.disabled = nowNoSiri;
                        boolean nowNoOut = anyExists(NOBTOUT);
                        if (nowNoOut != BtDsi.noout) {
                            log("markers: nobtout=" + (nowNoOut ? 1 : 0));
                        }
                        BtDsi.noout = nowNoOut;
                        boolean nowNoComm = anyExists(NOCOMM);
                        if (nowNoComm != this.nocomm) {
                            log("markers: nocomm=" + (nowNoComm ? 1 : 0));
                        }
                        this.nocomm = nowNoComm;
                        boolean nowNoNav = anyExists(NONAV), nowNoNight = anyExists(NONIGHT), nowNoGps = anyExists(NOGPS);
                        if (nowNoNav != this.nonav || nowNoNight != this.nonight || nowNoGps != this.nogps) {
                            log("markers: nonav=" + (nowNoNav ? 1 : 0) + " nonight=" + (nowNoNight ? 1 : 0) + " nogps=" + (nowNoGps ? 1 : 0));
                        }
                        this.nonav = nowNoNav;
                        this.nonight = nowNoNight;
                        this.nogps = nowNoGps;
                        boolean nowNoCnav = anyExists(NOCNAV), nowNoTel = anyExists(NOTEL);
                        if (nowNoCnav != this.nocnav || nowNoTel != this.notel) {
                            log("markers: nocnav=" + (nowNoCnav ? 1 : 0) + " notel=" + (nowNoTel ? 1 : 0));
                        }
                        this.nocnav = nowNoCnav;
                        this.notel = nowNoTel;
                        CanvasTouch.disabled = anyExists(CanvasInput.OFF);   // wcarhmi.notouch also stops the D-069 shadow path
                        if (this.sim2 && this.script == null) {
                            this.script = new SimScript2(now);
                            log("sim2: scenario " + this.script.name() + " started");
                        }
                        if (!this.sim2 && this.script != null) {
                            this.script = null;
                            log("sim2: stopped");
                        }
                        if (btNameReal != null) {
                            btNameReal.refresh(logger);   // enqueue the ASL-thread datapool read
                        }
                        if (TEXT_ENABLED) {
                            try {   // App-Connect wording: RAM-only i18n override while stage H is on (AppConnectText)
                                AppConnectText.tick(this.on && !anyExists(NOTEXT), logger);
                            } catch (LinkageError e) {
                                TEXT_ENABLED = false;   // HMI framework types not resolvable here: stop trying
                                log("appconnect text: disabled (" + e + ")");
                            } catch (Throwable t) {
                                log("appconnect text: " + t);
                            }
                        }
                    }
                    if (NOTICE_ENABLED) {
                        try {   // D-107: the "Safety message at start" tick box on the Screen settings page
                            SafetyNoticeRow.tick(this.on && !anyExists(SafetyNotice.STOCK));
                        } catch (LinkageError e) {
                            NOTICE_ENABLED = false;
                            log("safety message row: disabled (" + e + ")");
                        } catch (Throwable t) {
                            log("safety message row: " + t);
                        }
                    }
                    // read the three producers: null text = incomplete write -> keep the previous snapshot;
                    // absent file = ABSENT (the producer is gone)
                    StatusV2 a = this.snapshot(ARM, this.lastArm);
                    StatusV2 b = this.snapshot(BT, this.lastBt);
                    StatusV2 c = this.snapshot(STATUS, this.lastAir);
                    if (this.sim2 && this.script != null) {
                        StatusV2[] sim = this.script.at(now);
                        a = sim[0];
                        b = sim[1];
                        c = sim[2];
                    }
                    this.lastArm = a;
                    this.lastBt = b;
                    this.lastAir = c;
                    ChainState.View v = chain.update(a, b, c, now);
                    StockGate.ownSession = this.on && v.stage >= StatusV2.CONNECTED && !v.wired;   // D-125
                    boolean gateIdle = gate.wiredIdle();
                    m.on = this.on;
                    m.verbose = this.verbose;
                    m.sticky = this.sticky;
                    m.canvas = this.canvas;
                    m.cptile = this.cptile;
                    // D-074: our session owns the canvas - the canvas touch gate (the screen may be entered by the stock tile)
                    CanvasTouch.sessionUp = this.on && this.canvas && v.stage >= StatusV2.CONNECTED && v.media && gateIdle && !v.wired;
                    // D-076: song on the App-Connect tile; wheel prev/next to the phone while our CarPlay music plays
                    boolean ours = this.on && v.stage >= StatusV2.CONNECTED && gateIdle && !v.wired;
                    this.session = ours && !this.noaudio;
                    AppConnectTarget.npTile = ours && !this.nonptile;
                    KeyCapture.mediaActive = ours && v.audio && AudioFocusPolicy.isMedia(v.atype);
                    SiriApplicant.tick(ours, v.speech, now, logger);   // D-087: registered while our session is up
                    if (FPS_ENABLED) {
                        HmiFps.tick(this.on && this.fps60, logger);
                    }
                    if (D079_ENABLED) {
                        // D-079: day/night always (wcard_v2 needs it for /info before a session), nav hand-over and the
                        // car's position only while our session is up and the stock gate is idle
                        try {
                            NightMode.tick(this.on && !this.nonight, logger);
                            NavHandover.get().tick(ours && !this.nonav, v.nav, logger);
                            GpsFeed.get().tick(ours && !this.nogps, logger);
                            boolean cnav = this.on && !this.nonav && !this.nocnav;
                            ClusterNav.get().tick(ours && cnav, cnav && StockGate.stockCarPlay(), now, logger);   // D-097, D-101
                        } catch (LinkageError e) {
                            D079_ENABLED = false;
                            log("d079: disabled (" + e + ")");
                        }
                    }
                    if (TEL_ENABLED) {
                        // D-097: before policy.step below marks CarPlay active - the cluster's phone functions are
                        // built at that moment and ask WcarTel whether the session is ours
                        try {
                            WcarTel.named(btName.bluetoothPhoneName().length() > 0 ? btName.bluetoothPhoneName() : v.name);
                            WcarTel.tick(ours && !this.notel, logger);
                        } catch (LinkageError e) {
                            TEL_ENABLED = false;
                            WcarTel.off();
                            log("tel: disabled (" + e + ")");
                        }
                    }
                    if (BTSPI_ENABLED && stock != null) {
                        // D-074: the phone's disableBluetooth -> the car's Bluetooth in CarPlay mode (stock dio_manager)
                        try {
                            BtSpiMode bt = BtSpiMode.get();
                            if (!gateIdle || v.wired) {
                                bt.yieldToStock();
                            } else if (this.on && !this.nobtspi && v.stage >= StatusV2.CONNECTED && v.cpbt.length() == 17) {
                                bt.want(v.cpbt, logger);
                            } else {
                                bt.want(null, logger);
                            }
                        } catch (LinkageError e) {
                            BTSPI_ENABLED = false;
                            log("btspi: disabled (" + e + ")");
                        }
                    }
                    if (v.stage != lastStage || v.error != null) {
                        log("stage " + v.stage + " (" + StatusV2.stageName(v.stage) + ")"
                                + (v.error != null ? " err=" + v.error : "")
                                + (v.wired ? " wired=1" : "")
                                + (v.media ? " media=1" : "")
                                + (v.audio ? " audio=1 atype=" + v.atype : "")
                                + (v.alt ? " alt=1 alttype=" + v.alttype : ""));
                        lastStage = v.stage;
                    }
                    if (LIST_ENABLED) {
                        // D-062: the remembered wireless phone as an App-Connect list row; a tap asks wcard_v2 to connect
                        try {
                            String phone = AppConnectList.phoneName(readSmall(PHONES));
                            this.cableRule(this.on, v.stage, now == this.lastMarkerCheck);   // D-129
                            AppConnectTarget.tick(this.on && !this.nolist, phone, logger);
                            if (BTSPI_ENABLED && stock != null && !this.nobtspi && phone != null) {
                                BtDsi.watch(phone, logger, now);   // D-085: read-only reconnect facts (bt-watch lines)
                                // D-088: connected by the car, no iAP2 link after a few seconds -> libbtiap opens it
                                BtDsi.autoConnect(phone, this.on && gateIdle && !v.wired, v.stage >= StatusV2.BT_LINK, logger, now);
                            }
                            long ir = BtDsi.ignitionRefusedAt;
                            if (ir >= 0L) {
                                BtDsi.ignitionRefusedAt = -1L;
                                policy.tapRefused("tap_ignition_off", now);   // D-079: say so now, not after 20 s
                            }
                            long ta = AppConnectTarget.lastTapAt();
                            if (ta != this.lastTap) {
                                this.lastTap = ta;
                                if (ta >= 0L && this.on) {
                                    policy.tap(AppConnectTarget.lastTapLabel(), now);
                                    log("tap: connecting popup for " + red(AppConnectTarget.lastTapLabel()));
                                    if (BTSPI_ENABLED && stock != null && !this.nobtspi && v.stage < StatusV2.BT_LINK && phone != null) {
                                        // D-075: before ignition the car does not page the phone itself - ask for HFP
                                        BtDsi.connect(phone, logger);
                                    }
                                }
                            }
                            this.lastListErr = "";
                        } catch (LinkageError e) {
                            LIST_ENABLED = false;   // SMI/list types not resolvable here: stop trying
                            log("appconnect list: disabled (" + e + ")");
                        } catch (Throwable t) {
                            if (!String.valueOf(t).equals(this.lastListErr)) {
                                this.lastListErr = String.valueOf(t);
                                log("appconnect list: " + t);
                            }
                        }
                    }
                    if (stock != null) {
                        policy.setSmiContext(stock.smiContextActive());
                        dryRun.setSmiContext(stock.smiContextActive());
                    }
                    policy.setCanvasShown(PROBE_ENABLED && !this.noprobe ? probe.canvasShown() : -1);
                    if (this.watch.takeGone()) {
                        policy.canvasWasGone();
                    }
                    boolean watchNow = PROBE_ENABLED && !this.noprobe && this.on && this.canvas
                            && v.stage >= StatusV2.CONNECTED && v.media;
                    if (!watchNow) {
                        this.watch.reset();
                    }
                    this.watching = watchNow;
                    policy.setOurRow(AppConnectList.shownIndex);
                    policy.step(v, gateIdle, m, now);
                    if (policy.canvasEntries() != this.lastEntries) {
                        // D-075: the phone only sends a frame when its picture changes - a static screen stayed black
                        // for 10-20 s after re-entry (trial 29); wcard_v2 consumes this file and sends forceKeyFrame
                        this.lastEntries = policy.canvasEntries();
                        this.askPicture("entry=" + this.lastEntries);
                    }
                    if (PROBE_ENABLED && !this.noprobe) {
                        // D-072: read-only display-context probe (context ids, displayable 59, CarPlay canvas/dim state),
                        // change-only logging; inert unless the canvas option is on and wcard_v2 streams (media=1)
                        try {
                            probe.tick(this.on && this.canvas && v.stage >= StatusV2.CONNECTED && v.media, policy.isCanvas());
                        } catch (LinkageError e) {
                            PROBE_ENABLED = false;
                            log("display probe: disabled (" + e + ")");
                        }
                    }
                    CanvasTouch.releaseIfLeft();             // D-069: no stuck finger when the canvas is left mid-press
                    // D-069 audio focus: desire from the daemon's audio=/atype= + gate, executed on the CarPlay task
                    int ad = this.audioPolicy.desire(this.on && !this.noaudio, v.stage, v.audio, v.atype, gateIdle && !v.wired, now);
                    if (ad != this.lastAudioDesire || v.alt != this.lastAlt) {
                        log("audio: desire " + AudioFocusPolicy.name(ad) + " (on=" + (this.on ? 1 : 0) + " noaudio="
                                + (this.noaudio ? 1 : 0) + " stage=" + v.stage + " audio=" + (v.audio ? 1 : 0)
                                + " atype=" + v.atype + " alt=" + (v.alt ? 1 : 0) + " gate=" + (gateIdle ? 1 : 0)
                                + (v.wired ? " wired=1" : "") + ")");
                        this.lastAudioDesire = ad;
                        this.lastAlt = v.alt;
                    }
                    if (AUDIO_ENABLED) {
                        try {
                            AudioFocus.tick(ad, this.on && !this.noaudio && v.stage >= StatusV2.CONNECTED && gateIdle && !v.wired,
                                    v.audio, v.atype, v.alt, v.maud,
                                    this.on && !this.nocomm && v.stage >= StatusV2.CONNECTED && gateIdle && !v.wired, CommFeed.read(),
                                    logger);
                            int tk = AudioFocus.takes();
                            if (tk != this.lastTakes) {
                                // D-089: the user picked another source while our music played -> the stock take
                                this.lastTakes = tk;
                                String body = "take=1\nseq=" + (int) ((now / 100L) % 2000000000L) + "\n";
                                log(AslFeedbackSink.writeAtomically(AUD_REQ, body)
                                        ? "audio: main audio take #" + tk + " requested (wcard_v2 asks the phone to pause; a play in CarPlay takes it back)"
                                        : "audio: main audio take request could not be written");
                            }
                        } catch (LinkageError e) {
                            AUDIO_ENABLED = false;   // CarPlay ASL types not resolvable here: stop trying
                            log("audio focus: disabled (" + e + ")");
                        }
                    }
                    if (NP_ENABLED) {
                        // D-073: the phone's Now Playing (tunnel engine -> wcar_np.txt) -> the cluster rows
                        try {
                            NowPlayingFeed.tick(this.on && v.stage >= StatusV2.CONNECTED && gateIdle && !v.wired, logger);
                            // D-131: plugged in to charge, and the music stopped with it
                            if (WirelessFirst.RESUME.step(NowPlayingFeed.status, v.call > 0 || v.speech > 0
                                    || v.audio && "telephony".equals(v.atype), now)) {
                                log("cable: the music paused when the phone was plugged in - asked it to play on");
                                InputSeam.publish(InputSeam.keyLine(KeyCapture.PLAY, KeyCapture.EDGE_PRESSED));
                            }
                        } catch (LinkageError e) {
                            NP_ENABLED = false;
                            log("nowplaying: disabled (" + e + ")");
                        }
                    }
                    {   // D-073 swipe evidence: which raw touch types the stock widget delivered, change-only, <= 1 per 5 s
                        String ts = CanvasTouch.summary();
                        if (!ts.equals(lastTouchSummary) && (now - lastTouchSummaryAt >= 5000L || now < lastTouchSummaryAt)) {
                            lastTouchSummary = ts;
                            lastTouchSummaryAt = now;
                            log("touch: " + ts);
                        }
                    }
                    if (!this.on) {
                        dryM.on = true;
                        dryM.verbose = this.verbose;
                        dryM.sticky = this.sticky;
                        dryM.canvas = this.canvas;
                        dryRun.step(v, gateIdle, dryM, now);   // log what would happen
                    }
                    if (stock != null && !stock.reason().equals(lastReason)) {
                        lastReason = stock.reason();
                        log("gate: " + lastReason);
                    }
                    this.errors = 0;
                } catch (Throwable t) {
                    this.errors++;
                    log("poll error " + this.errors + ": " + t);
                    if (this.errors >= MAX_CONSECUTIVE_ERRORS) {
                        log("too many errors - stage H stops");
                        return;
                    }
                }
            }
        }

        private void askPicture(String why) {
            if (!AslFeedbackSink.writeAtomically(KF_REQ, why + "\n")) {
                log("keyframe request: write failed");
            }
        }

        private StatusV2 snapshot(String path, StatusV2 last) {
            File f = new File(path);
            String text;
            try {
                if (!f.exists()) {
                    return StatusV2.ABSENT;
                }
                text = readSmall(path);
            } catch (Throwable t) {
                text = null;
            }
            if (text == null) {
                return last != null ? last : StatusV2.ABSENT;   // unreadable: treat like absent
            }
            StatusV2 s = StatusV2.parse(text);
            return s != null ? s : (last != null ? last : StatusV2.ABSENT);   // incomplete write: keep previous
        }
    }

    static final class Logger implements AslHmiSink.Log {
        public void log(String s) {
            WcarHmiBridge.log(s);
        }
    }

    static final class DrySink implements FeedbackSink {
        public void showConnecting(String label) {
            log("DRY-RUN would open connecting popup, label " + red(label));
        }

        public void closeConnecting() {
            log("DRY-RUN would close connecting popup");
        }

        public void showFailed() {
            log("DRY-RUN would show the failure popup (2910007)");
        }

        public void showDisconnected() {
            log("DRY-RUN would show the disconnected popup (2910006)");
        }

        public void setCanvasSize() {
            log("DRY-RUN would write the canvas size list 2910008");
        }

        public void publishGeometry() {
            log("DRY-RUN geometry publish skipped");
        }

        public void requestSmiContext() {
            log("DRY-RUN would request the App-Connect context (2910012)");
        }

        public void enterCanvas() {
            log("DRY-RUN would enter the CarPlay canvas (2910002)");
        }

        public void setActiveCarPlay(boolean on, int row) {
            log("DRY-RUN would " + (on ? "mark CarPlay active (2910018=2, row " + row + ")" : "clear the active CarPlay (2910017=-1, 2910018=0)"));
        }

        public void leaveCanvas() {
            log("DRY-RUN would leave the CarPlay canvas (2910013)");
        }

        public void leaveToMenu() {
            log("DRY-RUN would leave CarPlay with the OEM button (6100007)");
        }
    }

    /**
     * wcarhmi.sim2: parked popup simulation (design section 7.2). The scenario comes from wcar_sim2.txt on
     * the SD: the first line selects a built-in scenario (A happy, B auth fail, C join timeout, D drop)
     * or is a header comment; every further line is "t_ms src stage err [name]" with src = arm|bt|air.
     * Each simulated producer gets a heartbeat per simulated second and a seq per scripted event, so the
     * merge, freshness, error-once and timeout logic run exactly as with live producers.
     */
    static final class SimScript2 {
        private final long t0;
        private final int[][] events;      // {t_ms, srcIdx(0=arm,1=bt,2=air), stage, errIdx(-1=none)}
        private final String[] names;      // name= payload per event ("" = none)
        private String label = "custom";
        private long lastSec = -1;
        private int hb;

        SimScript2(long t0) {
            this.t0 = t0;
            int[][] builtIn;
            String[] namesIn;
            String first = "";
            String text = readSmall(SIM2_SCRIPT);
            if (text != null) {
                int nl = text.indexOf('\n');
                first = (nl < 0 ? text : text.substring(0, nl)).trim();
            }
            if (first.equals("A") || first.equals("B") || first.equals("C") || first.equals("D")) {
                builtIn = this.builtIn(first);
                namesIn = new String[builtIn.length];
                this.label = first;
                this.events = builtIn;
                this.names = namesIn;
                return;
            }
            // custom: parse the script lines (bounded; malformed lines are skipped), sorted by time
            int cap = 64;
            int[][] ev = new int[cap][];
            String[] nm = new String[cap];
            int n = 0;
            if (text != null) {
                int pos = 0;
                while (pos < text.length() && n < cap) {
                    int nl = text.indexOf('\n', pos);
                    if (nl < 0) {
                        nl = text.length();
                    }
                    String line = text.substring(pos, nl).trim();
                    pos = nl + 1;
                    if (line.length() == 0 || line.charAt(0) == '#') {
                        continue;
                    }
                    int[] e = parseSimLine(line);
                    if (e != null) {
                        ev[n] = e;
                        nm[n] = this.simName(line);
                        n++;
                    }
                }
            }
            for (int i = 1; i < n; i++) {   // insertion sort by t_ms (built-ins are already sorted)
                int[] e = ev[i];
                String s = nm[i];
                int j = i - 1;
                while (j >= 0 && ev[j][0] > e[0]) {
                    ev[j + 1] = ev[j];
                    nm[j + 1] = nm[j];
                    j--;
                }
                ev[j + 1] = e;
                nm[j + 1] = s;
            }
            if (n == 0) {
                builtIn = this.builtIn("A");
                this.label = "A(default)";
                this.events = builtIn;
                this.names = new String[builtIn.length];
                return;
            }
            this.label = "custom";
            this.events = new int[n][];
            this.names = new String[n];
            for (int i = 0; i < n; i++) {
                this.events[i] = ev[i];
                this.names[i] = nm[i];
            }
        }

        /** "t_ms src stage err [name...]" -> {t_ms, srcIdx, stage, errIdx}; err name resolved by caller. */
        private static int[] parseSimLine(String line) {
            if (line.length() == 0 || line.charAt(0) == '#') {
                return null;
            }
            int t = 0, i = 0;
            int p = 0;
            // t_ms
            for (; p < line.length() && line.charAt(p) >= '0' && line.charAt(p) <= '9'; p++) {
                t = t * 10 + (line.charAt(p) - '0');
                i = 1;
            }
            if (i == 0 || p >= line.length() || line.charAt(p) != ' ') {
                return null;
            }
            while (p < line.length() && line.charAt(p) == ' ') {
                p++;
            }
            // src
            int se = p;
            while (se < line.length() && line.charAt(se) != ' ') {
                se++;
            }
            String src = line.substring(p, se);
            int srcIdx = src.equals("arm") ? 0 : src.equals("bt") ? 1 : src.equals("air") ? 2 : -1;
            if (srcIdx < 0) {
                return null;
            }
            while (se < line.length() && line.charAt(se) == ' ') {
                se++;
            }
            int st = 0;
            int q = se;
            for (; q < line.length() && line.charAt(q) >= '0' && line.charAt(q) <= '9'; q++) {
                st = st * 10 + (line.charAt(q) - '0');
            }
            if (q == se || st < 0 || st > StatusV2.STREAMING) {
                return null;
            }
            while (q < line.length() && line.charAt(q) == ' ') {
                q++;
            }
            int errIdx = -1;
            int er = q;
            while (er < line.length() && line.charAt(er) != ' ') {
                er++;
            }
            String err = line.substring(q, er).trim();
            if (err.length() > 0 && !err.equals("-")) {
                errIdx = 0;   // the err text is carried in the snapshot below via a side table
            }
            return new int[]{t, srcIdx, st, errIdx};
        }

        private String simName(String line) {
            // the optional name is everything after the 4th field ("t_ms src stage err [name...]")
            int sp = 0;
            for (int f = 0; f < 4; f++) {
                while (sp < line.length() && line.charAt(sp) == ' ') {
                    sp++;
                }
                while (sp < line.length() && line.charAt(sp) != ' ') {
                    sp++;
                }
            }
            while (sp < line.length() && line.charAt(sp) == ' ') {
                sp++;
            }
            return line.substring(sp).trim();
        }

        private int[][] builtIn(String which) {
            if (which.equals("B")) {
                return new int[][]{{0, 0, 1, -1}, {5000, 1, 2, -1}, {9000, 1, 3, 0}};
            }
            if (which.equals("C")) {
                return new int[][]{{0, 0, 1, -1}, {5000, 1, 2, -1}, {9000, 1, 3, -1}, {13000, 1, 4, -1}};
            }
            if (which.equals("D")) {
                return new int[][]{{0, 0, 1, -1}, {5000, 1, 2, -1}, {9000, 1, 3, -1}, {13000, 1, 4, -1},
                        {20000, 0, 5, -1}, {24000, 2, 6, -1}, {30000, 2, 7, -1}, {45000, 2, 1, -1}, {45000, 1, 1, -1}};
            }
            return new int[][]{{0, 0, 1, -1}, {5000, 1, 2, -1}, {9000, 1, 3, -1}, {13000, 1, 4, -1},
                    {20000, 0, 5, -1}, {24000, 2, 6, -1}, {30000, 2, 7, -1}};
        }

        String name() {
            return this.label;
        }

        /** The three producer snapshots as of 'now' (script times are ms since sim start, scaled by SIM2_SCALE). */
        StatusV2[] at(long now) {
            long dt = (now - this.t0) * SIM2_SCALE;
            if (dt < 0) {
                dt = 0;
            }
            long sec = dt / 1000L;
            if (sec != this.lastSec) {
                this.lastSec = sec;
                this.hb++;
            }
            StatusV2[] out = new StatusV2[3];
            int[] stage = new int[]{1, 0, 1};
            String[] err = new String[]{"", "", ""};
            String[] name = new String[]{"", "", ""};
            int[] evSeq = new int[]{0, 0, 0};
            for (int i = 0; i < this.events.length; i++) {
                int[] e = this.events[i];
                if (e[0] > dt) {
                    break;
                }
                int s = e[1];
                stage[s] = e[2];
                if (e[3] >= 0) {
                    err[s] = e[3] == 0 ? "auth_failed" : "session_lost";
                }
                if (this.names[i] != null && this.names[i].length() > 0) {
                    name[s] = this.names[i];
                }
                evSeq[s]++;
            }
            for (int s = 0; s < 3; s++) {
                out[s] = StatusV2.parse(this.line(s, stage[s], err[s], name[s], evSeq[s]));
                // the first simulated snapshot of each producer must still baseline cleanly
            }
            return out;
        }

        private String line(int s, int stage, String err, String name, int evSeq) {
            StringBuffer b = new StringBuffer(128);
            b.append("proto=2\nsrc=").append(s == 0 ? "arm" : s == 1 ? "bt" : "air").append("\nrun=SIM\n");
            int seq = 1 + evSeq;   // arm's base 1; events add
            b.append("seq=").append(seq).append("\nhb=").append(this.hb).append("\nstage=").append(stage).append("\nerr=").append(err).append("\n");
            if (s == 0) {
                b.append("wired=0\n");
            }
            if (s == 2 && name.length() > 0) {
                b.append("name=").append(name).append("\n");
            }
            if (s == 2 && stage >= StatusV2.STREAMING) {
                b.append("media=0\n");
            }
            b.append("version=sim2\n");
            return b.toString();
        }
    }
}
