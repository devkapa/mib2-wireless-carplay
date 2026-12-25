package de.vw.mib.asl.internal.carplay.metalog;

/**
 * D-112: log lines on their way from the HMI's threads to a file written by our own lowest-priority threads.
 * An HMI thread that waits for a lock held by a lowest-priority thread waits as long as anything else keeps the processor busy; after
 * 10 s the HMI's watchdog stops it. So: put() takes a lock that only threads of normal priority or above use, for a few instructions, and
 * take() uses no lock at all. A full queue drops the new line and counts it. Never blocks on a file, never throws.
 */
public final class LogQueue {
    private static final int SIZE = 256;                  // a power of two
    private final String[] ring = new String[SIZE];
    private final Object producers = new Object();
    private volatile int head;                            // written by put() only
    private volatile int tail;                            // written by take() only
    private volatile int lost;
    private int lostTold;

    /** true = this thread is one of ours that may write files itself; false = it must only queue. */
    public static boolean mayWrite() {
        return Thread.currentThread().getPriority() < Thread.NORM_PRIORITY;
    }

    public void put(String line) {
        synchronized (this.producers) {
            int h = this.head;
            if (h - this.tail >= SIZE) {
                this.lost++;
                return;
            }
            this.ring[h & (SIZE - 1)] = line;
            this.head = h + 1;
        }
    }

    public boolean isEmpty() {
        return this.tail == this.head && this.lost == this.lostTold;
    }

    /** The next line or null. One caller at a time (the callers hold their file lock). */
    public String take() {
        int t = this.tail;
        if (t == this.head) {
            int l = this.lost;
            if (l == this.lostTold) {
                return null;
            }
            int n = l - this.lostTold;
            this.lostTold = l;
            return "(" + n + " log lines dropped: queue full)";
        }
        String s = this.ring[t & (SIZE - 1)];
        this.tail = t + 1;
        return s == null ? "" : s;
    }
}
