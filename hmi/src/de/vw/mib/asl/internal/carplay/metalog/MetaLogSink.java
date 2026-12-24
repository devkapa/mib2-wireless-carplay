package de.vw.mib.asl.internal.carplay.metalog;

import java.io.FileWriter;
import java.io.PrintWriter;

/**
 * Minimal append-only log sink for the WS1 stage-F logging bridge.
 * Writes to the SD card (/fs/sda0/carplaymeta.log) when present, otherwise to stdout (HMI trace).
 * Java 1.3 language level; no StringBuilder, no generics (target J9 CDC runtime).
 */
public final class MetaLogSink {
    private static final String LOG_PATH = "/fs/sda0/carplaymeta.log";
    private static PrintWriter writer;
    private static boolean tried;
    private static long lines;

    private MetaLogSink() {
    }

    public static synchronized void log(String message) {
        String line = "[CPML " + System.currentTimeMillis() + "] " + message;
        try {
            if (!tried) {
                tried = true;
                try {
                    writer = new PrintWriter(new FileWriter(LOG_PATH, true));
                } catch (Throwable t) {
                    writer = null;
                }
            }
            if (writer != null) {
                writer.println(line);
                writer.flush();
            } else {
                System.out.println(line);
            }
            lines++;
        } catch (Throwable t) {
            // logging must never throw into the HMI
        }
    }

    /** Redact user metadata: only length and a short prefix are recorded. */
    public static String red(String s) {
        if (s == null) {
            return "<null>";
        }
        int n = s.length();
        String head = n > 12 ? s.substring(0, 12) + "~" : s;
        return "len=" + n + " '" + head + "'";
    }

    public static long lines() {
        return lines;
    }
}
