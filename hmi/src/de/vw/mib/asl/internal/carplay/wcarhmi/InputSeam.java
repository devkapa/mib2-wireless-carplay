package de.vw.mib.asl.internal.carplay.wcarhmi;

import java.io.File;
import java.io.FileOutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;

/**
 * Route-B input seam (2026-10-14). The HMI capture half writes normalized input lines here; the owner's
 * daemon forward-path reads them and turns them into CarPlay control/HID/Siri messages to the phone (the
 * proprietary wire format is owner-side, the twin of the media decode seam in content.h). This class is
 * pure formatting + an atomic single-line publish, so the contract is fixed and host-testable.
 *
 * Line grammar (one event per line, ASCII, newline-terminated):
 *   K <keyId> <edge>        hard key   (edge: 0 released, 1 pressed, 2 long-pressed, 3 long-released)
 *   T <x> <y> <phase>       touch      (x,y canvas-local pixels; phase: 0 down, 1 move, 2 up)
 *   R <dir>                 rotary     (dir: -1 left, +1 right, 0 select)
 * The file is /dev/shmem/wcar_input.txt (RAM, tmp+rename so a reader never sees a half-written line).
 * Touch x,y are canvas-local: the HMI reports screen pixels, the canvas sits at CANVAS_X,0, so the
 * capture maps canvasX = clamp(screenX - CANVAS_X, 0, w), canvasY = clamp(screenY, 0, h).
 *
 * D-073 event stream: every line goes to wcard_v2 as one localhost UDP datagram, "<line> <seq> <hmi-ms>", sent at
 * once (the file seam's 50 ms poll + change-only filter gave iOS ~10-16 points per drag and no timing; trial 27).
 * java.net.DatagramSocket is in the exact K4525 lsd.jxe class set (base.jar). The file is the fallback only when
 * the socket cannot be created; the receiver ignores the file once a datagram arrived.
 */
public final class InputSeam {
    public static String PATH = "/dev/shmem/wcar_input.txt";   // overridden by the host test
    public static final int CANVAS_X = 8;                      // skin Layout.Carplay.Canvas.Offset.x (K4525)
    public static int UDP_PORT = 47090;                        // wcard_v2 carplay_input.h CPIN_UDP_PORT; 0 = file only
    private static DatagramSocket sock;
    private static InetAddress loopback;
    private static boolean udpFailed;
    private static int seq;
    static volatile long sent, sendErrors;

    private InputSeam() {
    }

    public static String keyLine(int keyId, int edge) {
        return "K " + keyId + " " + edge + "\n";
    }

    public static String rotaryLine(int dir) {
        return "R " + dir + "\n";
    }

    /** map an HMI screen-pixel touch to a canvas-local touch line, clamped to the canvas rectangle */
    public static String touchLine(int screenX, int screenY, int w, int h, int phase) {
        int x = screenX - CANVAS_X;
        if (x < 0) {
            x = 0;
        }
        if (x > w) {
            x = w;
        }
        int y = screenY;
        if (y < 0) {
            y = 0;
        }
        if (y > h) {
            y = h;
        }
        return "T " + x + " " + y + " " + phase + "\n";
    }

    /** HMI clock for the datagram tail: only differences matter (gesture timing); kept positive for the C reader */
    public static int nowMs() {
        return (int) (System.currentTimeMillis() % 1000000000L);
    }

    /** publish one line (newline-terminated) stamped now */
    public static void publish(String line) {
        if (line == null) {
            return;
        }
        String base = line.endsWith("\n") ? line.substring(0, line.length() - 1) : line;
        publishAt(base, nowMs());
    }

    /** publish one event line (no newline) stamped with the time the HMI saw it; UDP first, the file as fallback */
    public static void publishAt(String base, int ms) {
        if (base == null) {
            return;
        }
        if (sendUdp(base, ms)) {
            return;
        }
        writeFile(base + "\n");
    }

    private static synchronized boolean sendUdp(String base, int ms) {
        if (UDP_PORT <= 0 || udpFailed) {
            return false;
        }
        try {
            if (sock == null) {
                loopback = InetAddress.getByName("127.0.0.1");
                sock = new DatagramSocket();
            }
            seq++;
            byte[] b = (base + " " + seq + " " + ms + "\n").getBytes("UTF-8");
            sock.send(new DatagramPacket(b, b.length, loopback, UDP_PORT));
            sent++;
            return true;
        } catch (Throwable t) {
            sendErrors++;
            if (sock == null) {
                udpFailed = true;              // no socket on this VM: the file seam for the rest of this HMI run
            }
            return sock != null;               // a send error on a live socket: drop the event, do not double-deliver
        }
    }

    /** test hook: forget the socket (a test changes UDP_PORT) */
    static synchronized void resetUdp() {
        try {
            if (sock != null) {
                sock.close();
            }
        } catch (Throwable t) {
            // ignore
        }
        sock = null;
        udpFailed = false;
        seq = 0;
    }

    /** the D-068 file seam: one line atomically (tmp + rename); where the rename is refused (/dev/shmem on the unit)
     *  the line is written in place - wcard_v2 2.13 ignores a line until its newline is there. Never throws into the
     *  caller (an absent reader is fine). */
    static void writeFile(String line) {
        if (line == null) {
            return;
        }
        FileOutputStream out = null;
        try {
            byte[] b = line.getBytes("UTF-8");
            File tmp = new File(PATH + ".tmp");
            out = new FileOutputStream(tmp);
            out.write(b);
            out.close();
            out = null;
            File dst = new File(PATH);
            dst.delete();
            if (!tmp.renameTo(dst)) {
                tmp.delete();
                out = new FileOutputStream(dst);
                out.write(b);
                out.close();
                out = null;
            }
        } catch (Throwable t) {
            // the forward path may not be present; dropping an input line must never disturb the HMI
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
}
