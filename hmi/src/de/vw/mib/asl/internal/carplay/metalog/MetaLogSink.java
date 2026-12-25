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
    private static final LogQueue QUEUE = new LogQueue();
    private static final Object FILE = new Object();   // D-112: taken by our lowest-priority threads only
    private static PrintWriter writer;
    private static boolean tried;
    private static long lines;

    private MetaLogSink() {
    }

    /** D-112: an HMI thread only queues its line; the scroll thread writes it (LogQueue says why). */
    public static void log(String message) {
        try {
            String line = "[CPML " + System.currentTimeMillis() + "] " + message;
            if (LogQueue.mayWrite()) {
                synchronized (FILE) {
                    drain();
                    write(line);
                }
            } else {
                QUEUE.put(line);
            }
        } catch (Throwable t) {
            // logging must never throw into the HMI
        }
    }

    /** Writes the queued lines. Lowest-priority threads only. */
    public static void writeQueued() {
        if (QUEUE.isEmpty()) {
            return;
        }
        synchronized (FILE) {
            drain();
        }
    }

    private static void drain() {
        String s;
        while ((s = QUEUE.take()) != null) {
            write(s);
        }
    }

    private static void write(String line) {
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
