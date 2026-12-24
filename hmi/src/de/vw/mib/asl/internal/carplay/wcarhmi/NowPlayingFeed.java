package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.internal.carplay.metalog.CarPlayMetaLog;

/**
 * D-073: the phone's Now Playing for the cluster during wireless CarPlay. The tunnel iAP2 engine (iap2btd --tunnel
 * --nowplaying) subscribes 0x5000 StartNowPlayingUpdates after authentication (LIVI bringup.rs) and writes each merged
 * 0x5001 NowPlayingUpdate to /dev/shmem/wcar_np.txt (key=value lines, version= last). This class reads it on the
 * bridge poll and hands title/artist/album to CarPlayMetaLog's wireless cache, which the CurrentStationInfo shadow
 * shows in its no-wired-connection branch (the same three rows as wired CarPlay).
 * Only while a wireless session is CONNECTED, the stock (wired) flow is idle and stage H is on; otherwise the cache is
 * cleared. Song text never reaches the log (lengths only).
 */
public final class NowPlayingFeed {
    static String PATH = "/dev/shmem/wcar_np.txt";   // overridden by the host test
    private static String lastText;
    private static boolean live;

    /** parsed snapshot; null fields mean "not a complete file" */
    static final class Np {
        boolean live;
        String status = "-";
        String title = "";
        String artist = "";
        String album = "";
    }

    private NowPlayingFeed() {
    }

    /** pure: parse the engine's file; null when incomplete (no version= last line) */
    static Np parse(String text) {
        if (text == null || text.length() == 0) {
            return null;
        }
        Np n = new Np();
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
                n.live = v.equals("1");
            } else if (k.equals("status")) {
                n.status = v;
            } else if (k.equals("title")) {
                n.title = v;
            } else if (k.equals("artist")) {
                n.artist = v;
            } else if (k.equals("album")) {
                n.album = v;
            } else if (k.equals("version")) {
                complete = v.length() > 0;
            }
        }
        return complete ? n : null;
    }

    /** bridge poll (1 s): enabled = stage H on, wireless session CONNECTED, stock flow idle */
    static void tick(boolean enabled, AslHmiSink.Log log) {
        if (!enabled) {
            if (live) {
                live = false;
                lastText = null;
                CarPlayMetaLog.clearWireless();
                say(log, "nowplaying: cleared (session over or stage H off)");
            }
            return;
        }
        String text = WcarHmiBridge.readSmall(PATH);
        Np n = parse(text);
        if (n == null) {
            return;                            // absent or mid-write: keep what is shown
        }
        String key = n.status + "\u0001" + n.title + "\u0001" + n.artist + "\u0001" + n.album;
        boolean changed = !key.equals(lastText);   // the elapsed time changes the file every update: not a change here
        lastText = key;
        if (!n.live) {
            if (live) {
                live = false;
                CarPlayMetaLog.clearWireless();
                say(log, "nowplaying: cleared by the engine (link down)");
            }
            return;
        }
        // every poll: CarPlayMetaLog pushes the rows once CarPlay becomes the audio source (it may lag the metadata)
        CarPlayMetaLog.setWireless(n.title, n.artist, n.album);
        if (changed || !live) {
            say(log, "nowplaying: " + n.status + " title len=" + n.title.length() + " artist len=" + n.artist.length()
                    + " album len=" + n.album.length());
        }
        live = true;
    }

    private static void say(AslHmiSink.Log log, String s) {
        if (log != null) {
            log.log(s);
        } else {
            WcarHmiBridge.log(s);
        }
    }
}
