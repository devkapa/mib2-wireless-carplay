package de.vw.mib.asl.internal.carplay.metalog;

/** WS1: thread-safe cache of the CarPlay now-playing text, written by CarPlayMetaLog, read by the BAP shadow. */
public final class CarPlayNowPlaying {
    private static String title = "";
    private static String artist = "";
    private static String album = "";
    private static boolean valid;

    private CarPlayNowPlaying() {
    }

    public static synchronized void set(String t, String a, String al) {
        title = t == null ? "" : t;
        artist = a == null ? "" : a;
        album = al == null ? "" : al;
        valid = title.length() != 0 || artist.length() != 0;
    }

    public static synchronized void clear() {
        title = "";
        artist = "";
        album = "";
        valid = false;
    }

    public static synchronized boolean isValid() { return valid && ClusterTextSwitch.isOn(); }
    public static synchronized String getTitle() { return title; }
    public static synchronized String getArtist() { return artist; }
    public static synchronized String getAlbum() { return album; }
}
