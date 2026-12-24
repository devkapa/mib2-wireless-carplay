package de.vw.mib.asl.internal.carplay.wcarhmi;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.util.ArrayList;
import java.util.List;

/**
 * Host test of the stage-H v2 bridge end to end (poller thread, three producer files, markers, sim2,
 * RAM log) with the paths pointed at a temp dir, the delays shortened, and a recording FeedbackSink +
 * switchable gate instead of the ASL framework. The policy's own 2 s action spacing is real time, so the
 * live-file scenarios sleep accordingly; the sim2 scenario is time-scaled instead. Run on the host JDK
 * with base.jar on the classpath (see build.sh).
 */
public class BridgeTest {
    static int fails;
    static final List calls = new ArrayList();

    static void check(boolean ok, String what) {
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) fails++;
    }

    static volatile int geomCalls;

    static final class RecSink implements FeedbackSink {
        public void showConnecting(String label) { synchronized (calls) { calls.add("show:" + label); } }
        public void closeConnecting() { synchronized (calls) { calls.add("close"); } }
        public void showFailed() { synchronized (calls) { calls.add("failed"); } }
        public void showDisconnected() { synchronized (calls) { calls.add("disconnected"); } }
        public void requestSmiContext() { synchronized (calls) { calls.add("ctx"); } }
        public void enterCanvas() { synchronized (calls) { calls.add("enter"); } }
        public void leaveCanvas() { synchronized (calls) { calls.add("leave"); } }
        public void leaveToMenu() { synchronized (calls) { calls.add("leave-menu"); } }
        public void setCanvasSize() { synchronized (calls) { calls.add("size"); } }
        public void publishGeometry() { synchronized (calls) { geomCalls++; } }   // counted apart from the popup calls
        public void setActiveCarPlay(boolean on, int row) { synchronized (calls) { calls.add(on ? "cp-on:" + row : "cp-off"); } }
    }

    /** D-072: scripted display probe source; counts samples (inertness) and returns ctx 71 once the canvas is entered */
    static final class ProbeSrc implements DisplayProbe.Source {
        volatile int calls;
        public DisplayProbe.Snap sample() {
            calls++;
            DisplayProbe.Snap s = new DisplayProbe.Snap();
            boolean in = false;
            synchronized (calls_()) { in = calls_().contains("enter") && !calls_().contains("leave"); }
            s.ctx = in ? 71 : 0;
            s.ctxName = in ? "DC_HMI_EXTERNAL_SMARTPHONE" : "DC_HMI";
            s.set = in ? new int[]{16, 59} : new int[]{16};
            s.shown59 = in ? 1 : 0;
            s.dimmed = 0;
            s.seq = 0;
            return s;
        }
    }

    static List calls_() { return calls; }

    static final class FlagGate implements Gate {
        volatile boolean idle = true;
        public boolean wiredIdle() { return idle; }
    }

    static void write(File f, String s) throws Exception {
        File tmp = new File(f.getPath() + ".tmp");
        FileOutputStream o = new FileOutputStream(tmp);
        o.write(s.getBytes("UTF-8"));
        o.close();
        if (!tmp.renameTo(f)) { f.delete(); tmp.renameTo(f); }
    }

    static void touch(File f) throws Exception { new FileOutputStream(f).close(); }

    static String read(File f) throws Exception {
        if (!f.exists()) return "";
        FileInputStream in = new FileInputStream(f);
        byte[] b = new byte[(int) f.length()];
        int n = 0, r;
        while (n < b.length && (r = in.read(b, n, b.length - n)) > 0) n += r;
        in.close();
        return new String(b, 0, n, "UTF-8");
    }

    static int count() { synchronized (calls) { return calls.size(); } }
    static String call(int i) { synchronized (calls) { return (String) calls.get(i); } }
    static String lastCall() { synchronized (calls) { return calls.isEmpty() ? "" : (String) calls.get(calls.size() - 1); } }
    static void sleep(long ms) { try { Thread.sleep(ms); } catch (InterruptedException e) { } }

    static int seq;
    /** one complete v2 producer snapshot (version= last, hb advancing per write) */
    static String v2(String src, int stage, String err, String extra) {
        StringBuffer b = new StringBuffer(160);
        b.append("proto=2\nsrc=").append(src).append("\nrun=R1\nseq=").append(++seq).append("\nhb=").append(seq)
                .append("\nstage=").append(stage).append("\nerr=").append(err).append("\n").append(extra)
                .append("version=test\n");
        return b.toString();
    }

    public static void main(String[] a) throws Exception {
        File dir = new File(a.length > 0 ? a[0] : "out/bridgetest");
        dir.mkdirs();
        File arm = new File(dir, "wcar_arm.txt");
        File bt = new File(dir, "wcar_bt.txt");
        File status = new File(dir, "wcar_status.txt");
        File on = new File(dir, "wcarhmi.on");
        File off = new File(dir, "wcarhmi.off");
        File verbose = new File(dir, "wcarhmi.verbose");
        File sim2 = new File(dir, "wcarhmi.sim2");
        File sim2script = new File(dir, "wcar_sim2.txt");
        File log = new File(dir, "wcarhmi.log");
        File[] all = new File[]{arm, bt, status, on, off, verbose, sim2, sim2script, log};
        for (int i = 0; i < all.length; i++) all[i].delete();

        WcarHmiBridge.ARM = arm.getPath();
        WcarHmiBridge.BT = bt.getPath();
        WcarHmiBridge.STATUS = status.getPath();
        WcarHmiBridge.SIM2_SCRIPT = sim2script.getPath();
        WcarHmiBridge.ON = new String[]{on.getPath()};
        WcarHmiBridge.OFF = new String[]{off.getPath()};
        WcarHmiBridge.VERBOSE = new String[]{verbose.getPath()};
        WcarHmiBridge.STICKY = new String[]{new File(dir, "wcarhmi.sticky").getPath()};
        WcarHmiBridge.CANVAS = new String[]{new File(dir, "wcarhmi.canvas").getPath()};
        WcarHmiBridge.SIM2 = new String[]{sim2.getPath()};
        WcarHmiBridge.RAMLOG = log.getPath();
        WcarHmiBridge.PHONES = new File(dir, "wcar_phones.txt").getPath();   // D-062: absent here (no SMI on the host anyway)
        WcarHmiBridge.KF_REQ = new File(dir, "wcar_kf.req").getPath();      // D-075: the canvas-entry key-frame request
        WcarHmiBridge.NOLIST = new String[]{new File(dir, "wcarhmi.nolist").getPath()};
        WcarHmiBridge.START_DELAY_MS = 100;
        WcarHmiBridge.POLL_MS = 20;
        WcarHmiBridge.MARKER_RECHECK_MS = 50;
        WcarHmiBridge.SIM2_SCALE = 4;   // scenario time runs 4x faster (the policy's 2 s spacing stays real)
        FlagGate gate = new FlagGate();
        WcarHmiBridge.GATE_OVERRIDE = gate;
        WcarHmiBridge.SINK_OVERRIDE = new RecSink();
        ProbeSrc probe = new ProbeSrc();
        WcarHmiBridge.PROBE_SOURCE = probe;   // D-072

        // 1. logging only (no marker): bt reaches stage 2 -> no sink calls, dry-run logged
        write(arm, v2("arm", 1, "", "wired=0\n"));
        write(bt, v2("bt", 2, "", ""));
        new WcarHmiBridge().run();
        new WcarHmiBridge().run();                                   // second start is ignored
        sleep(400);
        check(read(log).indexOf("v2 started") >= 0, "bridge started, logging-only");
        check(geomCalls == 1, "H2: geometry published once at bridge start (" + geomCalls + ")");
        check(count() == 0, "no marker: no popup calls");
        check(read(log).indexOf("DRY-RUN would open connecting popup") >= 0, "no marker: dry-run open logged");
        check(read(log).indexOf("stage 2 (BT_LINK)") >= 0, "merged stage logged");

        // 2. marker on: BT_LINK opens with the BT label, CONNECTED closes (real-time pacing for the 2 s spacing)
        touch(on);
        sleep(2200);
        check(count() == 1 && call(0).equals("show:iPhone (wireless)"), "marker on: stage 2 opens 'iPhone (wireless)'");
        write(bt, v2("bt", 3, "", ""));
        sleep(2200);
        check(count() == 2 && call(1).startsWith("show:"), "stage advance refreshes the label");
        write(arm, v2("arm", 0, "", "wired=0\n"));                   // arm OFF forces OFF
        write(bt, v2("bt", 1, "", ""));
        sleep(2200);
        check(lastCall().equals("close"), "arm OFF -> close our popup");

        // 3. truncated write ignored; producer file gone -> close
        write(arm, v2("arm", 1, "", "wired=0\n"));                   // arm back up (step 2 ended with arm OFF)
        write(bt, v2("bt", 2, "", ""));
        sleep(2200);
        check(lastCall().startsWith("show:"), "stage 2 re-opens after idle");
        int n0 = count();
        write(bt, "proto=2\nsrc=bt\nstage=3\n");                     // truncated: no version=
        sleep(300);
        check(count() == n0, "truncated bt write ignored (no action)");
        bt.delete();
        write(arm, v2("arm", 0, "", "wired=0\n"));
        sleep(2200);
        check(lastCall().equals("close"), "bt gone + arm OFF -> close");

        // 4. wired=1 from the arm file: no popup (yield), nothing closed
        gate.idle = true;
        int nw = count();
        write(arm, v2("arm", 1, "", "wired=1\n"));
        write(bt, v2("bt", 2, "", ""));
        sleep(400);
        int n1 = count();
        check(n1 == nw, "wired=1 (USB iPhone) blocks the popup");
        write(arm, v2("arm", 1, "", "wired=0\n"));
        sleep(2600);                                                  // 2 idle polls (marker recheck 50 ms) + spacing
        check(count() == n1 + 1 && call(n1).startsWith("show:"), "gate re-opens after wired=0 (2-poll hysteresis)");

        // 5. kill switch while open: closes within a marker recheck
        touch(off);
        sleep(2600);
        check(lastCall().equals("close"), "wcarhmi.off closes our popup");
        off.delete();
        sleep(2200);
        check(lastCall().startsWith("show:"), "marker back on: stage 2 shown again");

        // 6. verbose marker: step word in the label
        touch(verbose);
        write(bt, v2("bt", 4, "", ""));
        sleep(2400);
        check(lastCall().equals("show:iPhone - Wi-Fi sent"), "verbose: '<name> - <step>' label");

        // 7. sim2 built-in A (scaled 4x): scripted open ... close, no live producers needed
        verbose.delete();
        write(bt, v2("bt", 1, "", ""));                               // live producers fall back to idle
        sleep(300);
        write(sim2script, "A\n");
        touch(sim2);
        sleep(2600);                                                  // 30 s scenario at 4x + spacing
        boolean simOpen = false;
        for (int i = 0; i < count(); i++) {
            if (call(i).equals("show:iPhone (wireless)")) simOpen = true;
        }
        check(simOpen, "sim2 scenario A: popup opened from the script");
        sim2.delete();
        sleep(2600);
        check(lastCall().equals("close"), "sim2 off: closed");

        // 8. D-072 display probe: inert through every step above (no canvas marker, no media), then a streaming
        //    session with the canvas marker: smi-context -> enter, probe logs before/after + the verdict; session end -> leave
        check(probe.calls == 0, "display probe inert without the canvas marker / media=1 (" + probe.calls + " samples)");
        File canvasM = new File(dir, "wcarhmi.canvas");
        touch(canvasM);
        write(bt, v2("bt", 6, "", ""));
        write(status, v2("air", 8, "", "media=1\n"));
        sleep(5200);                                                  // ctx request, 2 s spacing, enter, probe ticks
        boolean entered = false;
        for (int i = 0; i < count(); i++) if (call(i).equals("enter")) entered = true;
        String lg = read(log);
        check(entered, "streaming + canvas marker: canvas entered");
        check(lg.indexOf("display: ctx=0(DC_HMI)") >= 0, "probe: before-enter sample logged");
        check(lg.indexOf("display (canvas entered): ctx=71(DC_HMI_EXTERNAL_SMARTPHONE)") >= 0, "probe: enter edge with ctx 71");
        check(lg.indexOf("display verdict: context 71 ACTIVE and confirmed") >= 0, "probe: verdict logged");
        write(status, v2("air", 1, "", ""));
        write(bt, v2("bt", 1, "", ""));
        sleep(2600);
        check(lastCall().equals("leave") || lastCall().equals("disconnected"), "session end: canvas left (" + lastCall() + ")");
        check(read(log).indexOf("display (canvas left)") >= 0, "probe: leave edge logged");
        int pc = probe.calls;
        sleep(600);
        check(probe.calls == pc, "probe inert again after the session (" + pc + " -> " + probe.calls + ")");
        canvasM.delete();
        status.delete();

        check(read(log).indexOf("poll error") < 0, "no poll errors");
        System.out.println("BridgeTest: " + (fails == 0 ? "ALL PASS" : fails + " FAILED"));
        System.exit(fails == 0 ? 0 : 1);
    }
}
