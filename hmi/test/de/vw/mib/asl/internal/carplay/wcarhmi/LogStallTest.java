package de.vw.mib.asl.internal.carplay.wcarhmi;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import de.vw.mib.asl.internal.carplay.metalog.MetaLogSink;

/** D-112: an HMI thread never waits for our log file. args: work folder [starve]. "starve" (on the unit's own Java, where priorities count):
 *  a lowest-priority thread logs without pause while a normal one keeps the processor busy; a priority-8 thread logs and measures its wait. */
public class LogStallTest {
    static int bad;
    static volatile boolean stop;
    static volatile int hogs;

    static void check(boolean ok, String what) {
        System.out.println((ok ? "  ok   " : "  FAIL ") + what);
        if (!ok) bad++;
    }

    static Thread start(Runnable r, int prio) {
        Thread t = new Thread(r);
        t.setDaemon(true);
        t.setPriority(prio);
        t.start();
        return t;
    }

    static int count(File f, String what) throws Exception {
        BufferedReader r = new BufferedReader(new FileReader(f));
        int n = 0;
        String s;
        while ((s = r.readLine()) != null) if (s.indexOf(what) >= 0) n++;
        r.close();
        return n;
    }

    static void low(final Runnable r) throws Exception {
        start(r, Thread.MIN_PRIORITY).join(20000L);
    }

    public static void main(String[] a) throws Exception {
        File dir = new File(a[0]);
        dir.mkdirs();
        final File log = new File(dir, "stall.log");
        log.delete();
        WcarHmiBridge.RAMLOG = log.getPath();
        final boolean starve = a.length > 1 && a[1].equals("starve");
        if (starve) {
            final long[] worst = new long[2];
            final int[] calls = new int[1];
            for (int k = 0; k < 2; k++) {
                start(new Runnable() { public void run() { while (!stop) WcarHmiBridge.log("poll thread's line"); } }, Thread.MIN_PRIORITY);
            }
            Thread.sleep(1500L);
            Thread hsm = start(new Runnable() { public void run() {
                try {
                    while (!stop) {
                        Thread.sleep(20L);
                        long t = System.currentTimeMillis();
                        WcarHmiBridge.log("HMI thread's line");
                        t = System.currentTimeMillis() - t;
                        calls[0]++;
                        if (t > worst[0]) worst[0] = t;
                    }
                } catch (Throwable t) { worst[0] = 999999L; }
            } }, 8);
            start(new Runnable() { public void run() {
                for (int i = 0; i < 6; i++) {                       // six busy spells of 2 s
                    long e = System.currentTimeMillis() + 2000L;
                    while (System.currentTimeMillis() < e) hogs++;
                    try { Thread.sleep(120L); } catch (Throwable t) { return; }
                }
                stop = true;
            } }, 6).join(60000L);
            hsm.join(20000L);
            System.out.println("  longest wait of the HMI thread: " + worst[0] + " ms in " + calls[0] + " calls");
            check(worst[0] < 500L && calls[0] > 20, "HMI thread not held up by the busy processor");
            System.out.println(bad == 0 ? "LogStallTest: ALL PASS" : "LogStallTest: " + bad + " FAILED");
            System.exit(bad);
        }

        // 1. the file blocks for good (a pipe nobody reads) while a low thread writes it: an HMI thread's call returns at once
        final File pipe = new File(dir, "stall.pipe");
        pipe.delete();
        check(Runtime.getRuntime().exec(new String[]{"mkfifo", pipe.getPath()}).waitFor() == 0, "pipe made");
        WcarHmiBridge.RAMLOG = pipe.getPath();
        start(new Runnable() { public void run() { WcarHmiBridge.log("stuck in the file"); } }, Thread.MIN_PRIORITY);
        Thread.sleep(300L);
        Thread hmi = start(new Runnable() { public void run() { WcarHmiBridge.log("from the HMI, file stuck"); } }, 8);
        hmi.join(2000L);
        check(!hmi.isAlive(), "HMI thread returns while the file write hangs");
        WcarHmiBridge.RAMLOG = log.getPath();
        new FileReader(pipe).close();                             // lets the stuck writer go
        Thread.sleep(300L);

        // 2. nothing lost or mixed up from several HMI threads while a low thread writes
        final int[] done = new int[1];
        Thread w = start(new Runnable() { public void run() {
            while (done[0] == 0) { WcarHmiBridge.writeLog(null); Thread.yield(); }
        } }, Thread.MIN_PRIORITY);
        Thread[] p = new Thread[4];
        for (int k = 0; k < p.length; k++) {
            final int id = k;
            p[k] = start(new Runnable() { public void run() {
                for (int i = 0; i < 100; i++) {
                    WcarHmiBridge.log("<" + id + ":" + i + ">");
                    try { Thread.sleep(2L); } catch (Throwable t) { return; }
                }
            } }, 5 + k);
        }
        for (int k = 0; k < p.length; k++) p[k].join(20000L);
        done[0] = 1;
        w.join(5000L);
        low(new Runnable() { public void run() { WcarHmiBridge.log("last line"); } });
        int once = 0;
        for (int k = 0; k < 4; k++) for (int i = 0; i < 100; i++) if (count(log, "<" + k + ":" + i + ">") == 1) once++;
        check(once == 400, "400 lines of 4 threads each written once (" + once + ")");
        check(count(log, "dropped") == 0 && count(log, "last line") == 1, "none dropped, own line written directly");

        // 3. nobody writes: the queue fills, the HMI thread still never waits, the number of dropped lines is told
        long t = System.currentTimeMillis();
        for (int i = 0; i < 5000; i++) WcarHmiBridge.log("flood");
        t = System.currentTimeMillis() - t;
        low(new Runnable() { public void run() { WcarHmiBridge.writeLog(null); } });
        check(t < 1000L && count(log, "flood") == 256 && count(log, "(4744 log lines dropped") == 1, "full queue: 256 kept, 4744 counted, " + t + " ms");

        // 4. the older logger (goes to standard output here, no card)
        final java.io.PrintStream out = System.out;
        final java.io.ByteArrayOutputStream mem = new java.io.ByteArrayOutputStream();
        final boolean[] hang = new boolean[]{true};
        System.setOut(new java.io.PrintStream(mem) { public void println(String s) {
            while (hang[0] && Thread.currentThread().getPriority() == 1) try { Thread.sleep(10L); } catch (Throwable e) { return; }
            super.println(s);
        } });
        start(new Runnable() { public void run() { MetaLogSink.log("low stuck"); } }, Thread.MIN_PRIORITY);
        Thread.sleep(200L);
        hmi = start(new Runnable() { public void run() { MetaLogSink.log("from the HMI"); } }, 8);
        hmi.join(2000L);
        boolean back = !hmi.isAlive();
        hang[0] = false;
        Thread.sleep(100L);
        low(new Runnable() { public void run() { MetaLogSink.log("low again"); } });
        System.setOut(out);
        String s = mem.toString();
        check(back, "older logger: HMI thread returns while the output hangs");
        check(s.indexOf("low stuck") >= 0 && s.indexOf("from the HMI") > s.indexOf("low stuck") && s.indexOf("low again") > s.indexOf("from the HMI"), "older logger: all lines, in order");
        System.out.println(bad == 0 ? "LogStallTest: ALL PASS" : "LogStallTest: " + bad + " FAILED");
        System.exit(bad == 0 ? 0 : 1);
    }
}
