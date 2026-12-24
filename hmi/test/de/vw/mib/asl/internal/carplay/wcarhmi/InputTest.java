package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.api.system.KeyListener;
import java.io.File;
import java.io.FileInputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;

/** Route-B: input seam formatting, canvas-gated key mirroring, and the App-Connect re-entry latch. */
public class InputTest {
    static int fails;
    static void check(boolean ok, String what) {
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) fails++;
    }

    static String read(String path) throws Exception {
        File f = new File(path);
        if (!f.exists()) return "";
        FileInputStream in = new FileInputStream(f);
        byte[] b = new byte[256];
        int n = in.read(b);
        in.close();
        return n <= 0 ? "" : new String(b, 0, n, "UTF-8");
    }

    public static void main(String[] a) throws Exception {
        // ---- formatting
        check(InputSeam.keyLine(5, 1).equals("K 5 1\n"), "keyLine format");
        check(InputSeam.rotaryLine(-1).equals("R -1\n"), "rotaryLine format");
        // touch: screenX-8 canvas offset, clamped to 0..w and 0..h
        check(InputSeam.touchLine(108, 40, 1264, 640, 0).equals("T 100 40 0\n"), "touch maps screen->canvas (x-8)");
        check(InputSeam.touchLine(4, -3, 1264, 640, 1).equals("T 0 0 1\n"), "touch clamps low");
        check(InputSeam.touchLine(5000, 5000, 1264, 640, 2).equals("T 1264 640 2\n"), "touch clamps high");

        // ---- publish round-trip (the D-068 file seam: UDP off)
        InputSeam.UDP_PORT = 0;
        InputSeam.resetUdp();
        File tmp = File.createTempFile("wcar_input", ".txt");
        InputSeam.PATH = tmp.getAbsolutePath();
        InputSeam.publish(InputSeam.keyLine(KeyListener.KEY_NEXT, 1));
        check(read(InputSeam.PATH).equals("K " + KeyListener.KEY_NEXT + " 1\n"), "publish writes the line atomically");

        // ---- App-Connect key: sets the re-entry latch (one-shot), never written to the seam
        new File(InputSeam.PATH).delete();
        CanvasReentry.consume();                 // drain any prior state
        KeyCapture.onKey(KeyListener.KEY_SMARTPHONE, KeyCapture.EDGE_PRESSED);
        check(read(InputSeam.PATH).equals(""), "App-Connect key not mirrored to the seam");
        check(CanvasReentry.consume(), "App-Connect key set the re-entry latch");
        check(!CanvasReentry.consume(), "re-entry latch is one-shot");

        // ---- media key: mirrored only while the canvas is the shown screen
        CanvasReentry.setActive(false);
        new File(InputSeam.PATH).delete();
        KeyCapture.onKey(KeyListener.KEY_NEXT, KeyCapture.EDGE_PRESSED);
        check(read(InputSeam.PATH).equals(""), "media key ignored while canvas inactive (stays with stock)");
        CanvasReentry.setActive(true);
        KeyCapture.onKey(KeyListener.KEY_NEXT, KeyCapture.EDGE_PRESSED);
        check(read(InputSeam.PATH).equals("K " + KeyListener.KEY_NEXT + " 1\n"), "media key mirrored while canvas active");
        CanvasReentry.setActive(false);
        new File(InputSeam.PATH).delete();
        // ---- D-076: while our CarPlay music is the car's audio, wheel prev/next reach the phone on any screen
        KeyCapture.mediaActive = true;
        KeyCapture.onKey(KeyListener.KEY_PREVIOUS, KeyCapture.EDGE_PRESSED);
        check(read(InputSeam.PATH).equals("K " + KeyListener.KEY_PREVIOUS + " 1\n"), "prev forwarded off-canvas while our music plays");
        new File(InputSeam.PATH).delete();
        // D-087: the steering wheel's previous/next arrive as the MFW arrow A keys - they skip tracks off-canvas too
        KeyCapture.onKey(KeyListener.KEY_MFW_ARROW_A_UP, KeyCapture.EDGE_PRESSED);
        check(read(InputSeam.PATH).equals("K " + KeyListener.KEY_MFW_ARROW_A_UP + " 1\n"), "wheel next (arrow A up) forwarded off-canvas while our music plays");
        new File(InputSeam.PATH).delete();
        KeyCapture.onKey(KeyListener.KEY_MFW_ARROW_B_UP, KeyCapture.EDGE_PRESSED);
        check(read(InputSeam.PATH).equals(""), "arrow B (the cluster menu keys) stays with the car");
        // D-087: no speech applicant (no session of ours) -> the voice key stays the car's, nothing on the seam
        SiriApplicant.clearForTest();
        KeyCapture.onKey(KeyListener.KEY_MFW_PTT_ON, KeyCapture.EDGE_PRESSED);
        KeyCapture.onKey(KeyListener.KEY_MFW_PTT_ON, KeyCapture.EDGE_LONG_PRESSED);
        check(read(InputSeam.PATH).equals(""), "PTT without our session stays with the car");
        KeyCapture.mediaActive = false;
        KeyCapture.onKey(KeyListener.KEY_NEXT, KeyCapture.EDGE_PRESSED);
        check(read(InputSeam.PATH).equals(""), "no music of ours: next stays with the car");
        new File(InputSeam.PATH).delete();

        // ---- D-087: PTT through our speech applicant (fake admin = the stock modal admin's decisions) ----
        final boolean[] other = {false};
        final int[] calls = {0};
        de.vw.mib.dialogactivation.SpeechDialogActivationAdmin admin = new de.vw.mib.dialogactivation.SpeechDialogActivationAdmin() {
            public void changeActivationState(de.vw.mib.dialogactivation.ActivationState st, de.vw.mib.dialogactivation.SpeechDialogActivationApplicant ap) {
                calls[0]++;
                if (other[0]) {
                    ap.resultChangeActivationState(false, de.vw.mib.dialogactivation.ActivationState.INACTIVE);
                } else {
                    ap.resultChangeActivationState(true, st);
                }
            }
            public void readActivationState(de.vw.mib.dialogactivation.SpeechDialogActivationApplicant ap) {
            }
            public void forceActivationStateChange(de.vw.mib.dialogactivation.ActivationState st, de.vw.mib.dialogactivation.SpeechDialogActivationApplicant ap) {
            }
        };
        SiriApplicant sa = SiriApplicant.forTest(admin);
        new File(InputSeam.PATH).delete();
        KeyCapture.onKey(KeyListener.KEY_MFW_PTT_ON, KeyCapture.EDGE_PRESSED);
        check(read(InputSeam.PATH).equals(""), "a short press does nothing of ours (the car's voice control decides on release)");
        KeyCapture.onKey(KeyListener.KEY_MFW_PTT_ON, KeyCapture.EDGE_RELEASED);
        check(read(InputSeam.PATH).equals("") && calls[0] == 0, "short press + release: no lock asked, no Siri");
        KeyCapture.onKey(KeyListener.KEY_MFW_PTT_ON, KeyCapture.EDGE_LONG_PRESSED);
        check(calls[0] == 1 && read(InputSeam.PATH).equals("K 15 2\n"), "long press: lock asked and granted -> Siri button down (K 15 2)");
        KeyCapture.onKey(KeyListener.KEY_MFW_PTT_ON, KeyCapture.EDGE_LONG_RELEASED);
        check(read(InputSeam.PATH).equals("K 15 3\n"), "release after the long press -> Siri button up (K 15 3)");
        new File(InputSeam.PATH).delete();
        KeyCapture.onKey(KeyListener.KEY_MFW_PTT_ON, KeyCapture.EDGE_PRESSED);
        check(read(InputSeam.PATH).equals("K 15 2\n"), "a press while Siri holds the lock = button down again (stock KeyHandler)");
        KeyCapture.onKey(KeyListener.KEY_MFW_PTT_ON, KeyCapture.EDGE_RELEASED);
        check(read(InputSeam.PATH).equals("K 15 3\n"), "... and its release = button up");
        SiriApplicant.tick(true, 2, System.currentTimeMillis(), null);   // the phone's Siri is speaking
        SiriApplicant.tick(true, -1, System.currentTimeMillis(), null);  // Siri finished -> the lock goes back
        new File(InputSeam.PATH).delete();
        KeyCapture.onKey(KeyListener.KEY_MFW_PTT_ON, KeyCapture.EDGE_PRESSED);
        check(read(InputSeam.PATH).equals("") && calls[0] == 2, "after Siri finished the lock was given back (no barge-in press)");
        other[0] = true;                       // the car's voice control holds the lock now
        KeyCapture.onKey(KeyListener.KEY_MFW_PTT_ON, KeyCapture.EDGE_LONG_PRESSED);
        check(read(InputSeam.PATH).equals("") && calls[0] == 3, "another voice dialog holds the lock: no Siri");
        KeyCapture.onKey(KeyListener.KEY_MFW_PTT_ON, KeyCapture.EDGE_LONG_RELEASED);
        check(read(InputSeam.PATH).equals(""), "... and no button up either");
        SiriApplicant.clearForTest();
        check(sa != null, "applicant built against the stock adapter");

        // ---- touch/rotary observer mapping (CanvasInput static helpers) ----
        new File(InputSeam.PATH).delete();
        CanvasInput.onTouch(100, 40, 0);   // canvas-local -> T 100 40 1 (down)
        check(read(InputSeam.PATH).equals("T 100 40 1\n"), "touch obs maps canvas-local x/y, down");
        CanvasInput.onTouch(5, 6, 1);       // released -> phase 2
        check(read(InputSeam.PATH).equals("T 5 6 2\n"), "touch obs released -> up");
        CanvasInput.onRotary(0);
        check(read(InputSeam.PATH).equals("R -1\n"), "rotary left -> -1");
        CanvasInput.onRotary(1);
        check(read(InputSeam.PATH).equals("R 1\n"), "rotary right -> 1");
        new File(InputSeam.PATH).delete();

        // ---- D-069 canvas touch via the DefaultCanvasController shadow (CanvasTouch) ----
        check(CanvasTouch.phaseOf(1) == 0 && CanvasTouch.phaseOf(3) == 1 && CanvasTouch.phaseOf(0) == 2
                && CanvasTouch.phaseOf(2) == 2 && CanvasTouch.phaseOf(11) == 2, "touch types map to down/move/up");
        check(CanvasTouch.phaseOf(6) == -1 && CanvasTouch.phaseOf(9) == -1 && CanvasTouch.phaseOf(7) == -1,
                "two-finger / zoom dropped (as the stock ASL)");
        check(CanvasTouch.phaseOf(4) == 1, "D-073: FLICK is a move (the stock drag accumulator takes it too)");
        check(CanvasTouch.clamp(-5, 1264) == 0 && CanvasTouch.clamp(2000, 1264) == 1264 && CanvasTouch.clamp(7, 0) == 7,
                "clamp to 0..W like DefaultTouchAreaController");
        CanvasTouch.reset();
        CanvasReentry.setActive(false);
        CanvasTouch.onCanvasTouch(1, 10, 20, 1264, 640);
        check(CanvasTouch.poll() == null, "shadow touch ignored while our canvas is not shown");
        check(CanvasTouch.shadowLive, "shadow marks itself live (observer path then stays quiet)");
        CanvasReentry.setActive(true);
        CanvasTouch.disabled = true;
        CanvasTouch.onCanvasTouch(1, 10, 20, 1264, 640);
        check(CanvasTouch.poll() == null, "wcarhmi.notouch disables the shadow path");
        CanvasTouch.disabled = false;
        CanvasTouch.reset();
        check(!CanvasTouch.offer(1, 5, 5), "move without a press dropped");
        check(!CanvasTouch.offer(2, 5, 5), "up without a press dropped");
        check(CanvasTouch.offer(0, 100, 40), "press queued");
        CanvasTouch.offer(1, 101, 41);
        CanvasTouch.offer(1, 102, 42);
        CanvasTouch.offer(1, 103, 43);
        check(CanvasTouch.offer(2, 104, 44), "release queued");
        check(!CanvasTouch.offer(2, 104, 44), "clicked after released: one up only");
        check("T 100 40 0\n".equals(CanvasTouch.poll()), "queue: down first");
        check("T 101 41 1\n".equals(CanvasTouch.poll()) && "T 102 42 1\n".equals(CanvasTouch.poll())
                && "T 103 43 1\n".equals(CanvasTouch.poll()), "D-073: every drag point kept, in order (no coalescing)");
        check("T 104 44 2\n".equals(CanvasTouch.poll()), "queue: up last");
        check(CanvasTouch.poll() == null, "queue empty");
        CanvasTouch.reset();
        for (int i = 0; i < CanvasTouch.CAP; i++) {
            CanvasTouch.offer(0, i, i);
            CanvasTouch.offer(2, i, i);
        }
        int n = 0;
        while (CanvasTouch.poll() != null) n++;
        check(n == CanvasTouch.CAP && CanvasTouch.dropped > 0, "bounded queue: overflow dropped, never blocks the HMI thread");
        // end-to-end through the worker thread into the seam file (pace 0 on the host)
        CanvasTouch.reset();
        new File(InputSeam.PATH).delete();
        CanvasTouch.onCanvasTouch(1, 300, 200, 1264, 640);
        String got = "";
        for (int i = 0; i < 100 && !got.equals("T 300 200 0\n"); i++) { Thread.sleep(10); got = read(InputSeam.PATH); }
        check(got.equals("T 300 200 0\n"), "worker publishes the canvas-local down to the seam");
        // canvas left mid-press -> an up is sent
        CanvasReentry.setActive(false);
        CanvasTouch.releaseIfLeft();
        got = "";
        for (int i = 0; i < 100 && !got.equals("T 300 200 2\n"); i++) { Thread.sleep(10); got = read(InputSeam.PATH); }
        check(got.equals("T 300 200 2\n"), "leaving the canvas mid-press releases the finger");
        CanvasTouch.releaseIfLeft();
        check(CanvasTouch.poll() == null, "release-on-leave is sent once");
        new File(InputSeam.PATH).delete();

        // ---- D-074: the gate is "our session owns the canvas" (the stock tile may have entered it without us)
        CanvasTouch.reset();
        CanvasReentry.setActive(false);
        CanvasTouch.sessionUp = true;
        new File(InputSeam.PATH).delete();
        boolean took = CanvasTouch.onCanvasTouch(1, 30, 40, 1264, 640);
        String pub = "";
        for (int i = 0; i < 100 && !pub.equals("T 30 40 0\n"); i++) { Thread.sleep(10); pub = read(InputSeam.PATH); }
        check(took && pub.equals("T 30 40 0\n"), "session up: a canvas touch is ours and forwarded (the shadow keeps it from the stock path)");
        check(CanvasTouch.onCanvasTouch(0, 30, 40, 1264, 640), "session up: the release is ours too");
        Thread.sleep(50);
        new File(InputSeam.PATH).delete();
        CanvasTouch.disabled = true;
        check(!CanvasTouch.onCanvasTouch(2, 30, 40, 1264, 640), "wcarhmi.notouch: the stock path keeps the touch");
        CanvasTouch.disabled = false;
        CanvasTouch.sessionUp = false;
        check(!CanvasTouch.onCanvasTouch(0, 30, 40, 1264, 640), "no session: the touch stays with the stock handler");
        CanvasTouch.reset();

        // ---- D-073 event stream: one localhost datagram per event, "<line> <seq> <ms>", sent at once, file untouched
        DatagramSocket rx = new DatagramSocket(0, InetAddress.getByName("127.0.0.1"));
        rx.setSoTimeout(2000);
        InputSeam.UDP_PORT = rx.getLocalPort();
        InputSeam.resetUdp();
        CanvasTouch.reset();
        CanvasReentry.setActive(true);
        CanvasTouch.onCanvasTouch(1, 50, 60, 1264, 640);
        CanvasTouch.onCanvasTouch(3, 70, 60, 1264, 640);
        CanvasTouch.onCanvasTouch(4, 140, 61, 1264, 640);
        CanvasTouch.onCanvasTouch(4, 140, 61, 1264, 640);     // an identical point is still an event
        CanvasTouch.onCanvasTouch(0, 300, 62, 1264, 640);
        CanvasTouch.onCanvasTouch(2, 300, 62, 1264, 640);     // clicked after released: no second up
        String[] want = {"T 50 60 0 1 ", "T 70 60 1 2 ", "T 140 61 1 3 ", "T 140 61 1 4 ", "T 300 62 2 5 "};
        boolean all = true;
        for (int i = 0; i < want.length; i++) {
            byte[] b = new byte[128];
            DatagramPacket dp = new DatagramPacket(b, b.length);
            try {
                rx.receive(dp);
            } catch (Exception e) {
                all = false;
                break;
            }
            String line = new String(b, 0, dp.getLength(), "UTF-8");
            if (!line.startsWith(want[i]) || !line.endsWith("\n")) {
                System.out.println("  got " + line.trim() + " want " + want[i] + "<ms>");
                all = false;
            }
        }
        check(all, "touch events reach the receiver socket one by one with seq + HMI ms (press, drag, 2 flicks, release)");
        InputSeam.publish(InputSeam.keyLine(KeyListener.KEY_NEXT, 1));
        byte[] kb = new byte[128];
        DatagramPacket kp = new DatagramPacket(kb, kb.length);
        rx.receive(kp);
        check(new String(kb, 0, kp.getLength(), "UTF-8").startsWith("K " + KeyListener.KEY_NEXT + " 1 6 "), "key lines go over UDP too");
        check(read(InputSeam.PATH).equals(""), "the file seam stays untouched while UDP works");
        check(CanvasTouch.summary().indexOf("press=") >= 0 && CanvasTouch.rawTypes[4] >= 2, "raw type counters (flick counted)");
        rx.close();
        CanvasReentry.setActive(false);
        InputSeam.UDP_PORT = 0;
        InputSeam.resetUdp();

        System.out.println((fails == 0 ? "ALL PASS" : fails + " FAILED") + " (input)");
        System.exit(fails == 0 ? 0 : 1);
    }
}
