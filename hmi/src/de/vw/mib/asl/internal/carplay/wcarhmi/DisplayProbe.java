package de.vw.mib.asl.internal.carplay.wcarhmi;

import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * D-072 (2026-10-21, trial 26 "CarPlay screen entirely black"): READ-ONLY probe of the HMI display-context state, so
 * the next on-car run proves each step of the stock visibility chain instead of guessing.
 *
 * Stock chain (research/notes/2026-10-21_WCAR_VIDEO_LAYER_VISIBILITY.md, FACT-ARTIFACT, exact base.jar 7d85b8d5):
 *   Cm_0409 Canvas (displayable 59) visible -> ASLDisplayManager.DisplayState batch -> ASLDisplayManagementTarget
 *   .enableDisplayable(59) / endDisplayContextSwitch -> checkForSwitchContext -> exact-set lookup {16,59} = context 71
 *   DC_HMI_EXTERNAL_SMARTPHONE -> DSIDisplayManagement.switchContext(71,0,0) -> displaymanager answers
 *   activeContext(71) -> currentContextId := 71 and DisplayableService "4" (= DSI 59) shown.
 *   libairplay NvssVideoImpl::start opens the NvSS decoder with layerID 59 (0x80ae4), so the decoded picture IS
 *   displayable 59; nothing else on the Java side gates it (the only switchContext caller is that target).
 *
 * What it reads (never writes, never calls DSI, never registers a listener - DisplayableServiceImpl.notifyListeners
 * iterates an unsynchronised ArrayList on the display thread, so a late addListener could throw there):
 *   - ASLDisplaymanagementAPIImpl.displayManagementTarget (public static) private fields currentContextId,
 *     pendingContextId, queuedContextId, isSwitchContextSequenceActive, displayableSet (IntSet.toArray, a racy read
 *     on a different thread: a torn set only produces one odd log line), displayContextNames;
 *   - the static extents cache displayableExtents[59] (filled by the displaymanager's getExtents answer: present =
 *     the native side knows displayable 59);
 *   - DisplayManagementServicesProvider.services (static, never created here) -> DisplayableService.isDisplayableShown(4)
 *     (the list reference is swapped atomically in updateDisplayables, so contains() is safe from any thread);
 *   - the stock CarPlay CarPlayGlobalProperies getters isCanvasVisible / isCanvasDimed / getCurrentScreenSource /
 *     getConnectionState (pure getters).
 * Every read is inside catch Throwable; a failing read shows as "?" (or "-1") and never stops the poller.
 * The pure parts (format, verdict) take no framework types and are host-tested (DisplayProbeTest).
 */
public final class DisplayProbe {
    public static final int CTX_EXTERNAL_SMARTPHONE = 71;   // configurationmanager.res: {16 HMI, 59 EXTERNAL_SMARTPHONE}
    public static final int DISPLAYABLE_SMARTPHONE = 59;    // org.dsi.ifc.displaymanagement.Constants.DISPLAYABLE_EXTERNAL_SMARTPHONE
    public static final int SERVICE_SMARTPHONE = 4;         // DisplayableServiceImpl mapping 59 -> 4
    static final int MAX_LINES = 120;                       // per boot, protects the 64 KB RAM log

    /** One sample. -1 / "?" = not readable. */
    public static final class Snap {
        public int ctx = -1;
        public String ctxName = "?";
        public int pending = -1;
        public int queued = -1;
        public int seq = -1;          // 1 = a switch sequence is in flight (10.5 s fallback timer 100104)
        public int[] set;             // HMI-enabled displayables (null = unknown)
        public int shown59 = -1;      // 1 = displaymanager confirmed a context containing 59 (activeContext)
        public String ext59 = "?";    // displaymanager extents of 59, "none" = never answered
        public int cpCanvas = -1;     // CarPlay ASL canvasVisible (ENTER_CAR_PLAY_CANVAS seen)
        public int dimmed = -1;       // CarPlay ASL canvasDimed (Carplay_Blackscreen image on)
        public int screen = -1;       // CarPlay ASL main screen source (stock: 2 = the phone); stays 0 with no wired session
        public int cpConn = -1;       // CarPlay ASL connection state
        public String err;            // first read error, for the log
    }

    /** "[16,59]" or "?" */
    public static String setText(int[] s) {
        if (s == null) {
            return "?";
        }
        StringBuffer b = new StringBuffer("[");
        for (int i = 0; i < s.length; i++) {
            if (i > 0) {
                b.append(',');
            }
            b.append(s[i]);
        }
        return b.append(']').toString();
    }

    static boolean has(int[] s, int v) {
        if (s == null) {
            return false;
        }
        for (int i = 0; i < s.length; i++) {
            if (s[i] == v) {
                return true;
            }
        }
        return false;
    }

    /** the change-detection key and the log line body */
    public static String format(Snap s) {
        return "ctx=" + s.ctx + "(" + s.ctxName + ") pending=" + s.pending + " queued=" + s.queued + " seq=" + s.seq
                + " set=" + setText(s.set) + " shown59=" + s.shown59 + " ext59=" + s.ext59
                + " cpCanvas=" + s.cpCanvas + " dimmed=" + s.dimmed + " screen=" + s.screen + " cpConn=" + s.cpConn;
    }

    /**
     * What the sample says about "decoded video not visible", for a canvas we entered (stage H) while media=1.
     * The order follows the stock chain from the HMI widget down to the native confirmation.
     */
    public static String verdict(Snap s, boolean entered) {
        if (!entered) {
            return "canvas not entered by stage H";
        }
        if (s.set == null || s.ctx < 0) {
            return "display state unreadable (" + (s.err == null ? "?" : s.err) + ")";
        }
        if (s.dimmed == 1) {
            return "Carplay_Blackscreen on (CANVAS_DIMED: a button popup or speech) - it covers the canvas, stock behaviour";
        }
        if (!has(s.set, DISPLAYABLE_SMARTPHONE)) {
            return "displayable 59 not enabled - the Cm_0409 canvas is not on screen (HMI view did not enter / was left)";
        }
        if (s.seq == 1 || s.pending >= 0 || s.queued >= 0) {
            return "context switch in flight (pending=" + s.pending + " queued=" + s.queued + ")";
        }
        if (s.ctx != CTX_EXTERNAL_SMARTPHONE) {
            return "59 enabled but active context " + s.ctx + " - set " + setText(s.set)
                    + " has no exact context (an extra displayable keeps the default)";
        }
        if (s.shown59 == 0) {
            return "context 71 requested but the displayable service does not list 59 as shown";
        }
        return "context 71 ACTIVE and confirmed by displaymanager (activeContext) - HMI side complete;"
                + " a black canvas now means layer 59 has no picture (native producer)";
    }

    // ---------------------------------------------------------------- car side (reflection, read-only)

    private static Object field(Object o, Class c, String name) throws Exception {
        Field f = c.getDeclaredField(name);
        f.setAccessible(true);
        return f.get(o);
    }

    private static Object call(Object o, String name, Class[] types, Object[] args) throws Exception {
        Method m = o.getClass().getMethod(name, types);
        m.setAccessible(true);
        return m.invoke(o, args);
    }

    private static void fail(Snap s, String where, Throwable t) {
        if (s.err == null) {
            s.err = where + ": " + t;
        }
    }

    /** One sample from the running HMI. Never throws. */
    public static Snap read() {
        Snap s = new Snap();
        Object t = null;
        try {
            Class api = Class.forName("de.vw.mib.asl.framework.internal.displaymanagement.api.impl.ASLDisplaymanagementAPIImpl");
            t = api.getField("displayManagementTarget").get(null);
            if (t == null) {
                fail(s, "target", new IllegalStateException("display target not created"));
            }
        } catch (Throwable e) {
            fail(s, "target", e);
        }
        if (t != null) {
            Class tc = t.getClass();
            try {
                s.ctx = ((Integer) field(t, tc, "currentContextId")).intValue();
                s.pending = ((Integer) field(t, tc, "pendingContextId")).intValue();
                s.queued = ((Integer) field(t, tc, "queuedContextId")).intValue();
                s.seq = ((Boolean) field(t, tc, "isSwitchContextSequenceActive")).booleanValue() ? 1 : 0;
            } catch (Throwable e) {
                fail(s, "ids", e);
            }
            try {
                Object set = field(t, tc, "displayableSet");
                int[] a = (int[]) call(set, "toArray", new Class[0], new Object[0]);
                sort(a);
                s.set = a;
            } catch (Throwable e) {
                fail(s, "set", e);
            }
            try {
                Object names = field(t, tc, "displayContextNames");
                Object n = call(names, "get", new Class[]{Integer.TYPE}, new Object[]{new Integer(s.ctx)});
                s.ctxName = n == null ? "-" : String.valueOf(n);
            } catch (Throwable e) {
                fail(s, "names", e);
            }
            try {
                Object ext = field(null, tc, "displayableExtents");
                Object[] key = new Object[]{new Integer(DISPLAYABLE_SMARTPHONE)};
                Class[] kt = new Class[]{Integer.TYPE};
                if (((Boolean) call(ext, "containsKey", kt, key)).booleanValue()) {
                    Object d = call(ext, "get", kt, key);
                    s.ext59 = d.getClass().getField("width").getInt(d) + "x" + d.getClass().getField("height").getInt(d);
                } else {
                    s.ext59 = "none";
                }
            } catch (Throwable e) {
                fail(s, "extents", e);
            }
        }
        try {
            Class p = Class.forName("de.vw.mib.asl.framework.internal.impl.displaymanagement.DisplayManagementServicesProvider");
            Object services = field(null, p, "services");   // never created here (getServices() would create it)
            if (services != null) {
                Object ds = call(services, "getDisplayableService", new Class[0], new Object[0]);
                Object shown = call(ds, "isDisplayableShown", new Class[]{Integer.TYPE}, new Object[]{new Integer(SERVICE_SMARTPHONE)});
                s.shown59 = ((Boolean) shown).booleanValue() ? 1 : 0;
            }
        } catch (Throwable e) {
            fail(s, "displayable service", e);
        }
        try {
            Object hsm = AudioFocus.carPlayTarget();
            if (hsm != null) {
                Object pr = field(hsm, hsm.getClass(), "properties");
                if (pr != null) {
                    s.cpCanvas = ((Boolean) call(pr, "isCanvasVisible", new Class[0], new Object[0])).booleanValue() ? 1 : 0;
                    s.dimmed = ((Boolean) call(pr, "isCanvasDimed", new Class[0], new Object[0])).booleanValue() ? 1 : 0;
                    s.screen = ((Integer) call(pr, "getCurrentScreenSource", new Class[0], new Object[0])).intValue();
                    s.cpConn = ((Integer) call(pr, "getConnectionState", new Class[0], new Object[0])).intValue();
                }
            }
        } catch (Throwable e) {
            fail(s, "carplay", e);
        }
        return s;
    }

    static void sort(int[] a) {
        for (int i = 1; i < a.length; i++) {
            int v = a[i];
            int j = i - 1;
            while (j >= 0 && a[j] > v) {
                a[j + 1] = a[j];
                j--;
            }
            a[j + 1] = v;
        }
    }

    // ---------------------------------------------------------------- poller glue (change-only logging)

    /** Source of samples; the car uses read(), the host test a script. */
    public interface Source {
        Snap sample();
    }

    static final Source CAR = new Source() {
        public Snap sample() {
            return read();
        }
    };

    private final Source src;
    private final AslHmiSink.Log log;
    private String last = "";
    private String lastVerdict = "";
    private boolean lastEntered;
    private int lines;

    public DisplayProbe(Source src, AslHmiSink.Log log) {
        this.src = src;
        this.log = log;
    }

    /**
     * Poll thread, once per second, only while the canvas option is on and the session is CONNECTED/STREAMING or our
     * canvas is entered (so it is inert without a streaming wcard_v2). Logs the sample and the verdict on change, plus a
     * "before"/"after" pair at our own enter/leave edges.
     */
    /** D-074: 1 = context 71 active with displayable 59 enabled (the CarPlay screen is on), 0 = readable and not, -1 = unknown */
    private volatile int shown = -1;

    public int canvasShown() {
        return this.shown;
    }

    static int shownOf(Snap s) {
        if (s.set == null || s.ctx < 0) {
            return -1;
        }
        return s.ctx == CTX_EXTERNAL_SMARTPHONE && has(s.set, DISPLAYABLE_SMARTPHONE) ? 1 : 0;
    }

    public void tick(boolean active, boolean entered) {
        if (!active && !entered && !this.lastEntered) {
            this.shown = -1;
            return;
        }
        Snap s = this.src.sample();
        this.shown = shownOf(s);                 // D-074: sampled every poll, also past the log line cap
        if (this.lines >= MAX_LINES) {
            return;
        }
        String f = format(s);
        boolean edge = entered != this.lastEntered;
        if (edge || !f.equals(this.last)) {
            this.say("display" + (edge ? (entered ? " (canvas entered)" : " (canvas left)") : "") + ": " + f
                    + (s.err != null && !f.equals(this.last) ? " err=" + s.err : ""));
            this.last = f;
        }
        String v = verdict(s, entered);
        if (!v.equals(this.lastVerdict)) {
            this.say("display verdict: " + v);
            this.lastVerdict = v;
        }
        this.lastEntered = entered;
    }

    private void say(String msg) {
        this.lines++;
        this.log.log(this.lines == MAX_LINES ? msg + " (display probe: line cap reached, quiet until reboot)" : msg);
    }
}
