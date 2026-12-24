package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.desktop.DesktopInformationReceiver;
import de.vw.mib.desktop.internal.common.ServiceManager;
import de.vw.mib.hmi.internal.ServiceManagerCommon;
import de.vw.mib.view.internal.CloneData;
import de.vw.mib.widgets.Button;
import de.vw.mib.widgets.ListItem;
import de.vw.mib.widgets.TextArea;
import de.vw.mib.widgets.controller.WidgetController;
import de.vw.mib.widgets.event.OutEventListener;
import java.lang.reflect.Field;
import java.util.List;

/**
 * D-107: the tick box "Safety message at start" on MENU > Settings > Screen (view Ssd_35BF, SYSTEM_SETUP_DISPLAY).
 *
 * The page already carries a complete tick-box row "Show clock when infotainment off" that only a unit coded as Skoda
 * shows (model 75566 = ASL 345 = isSkoda). On every other brand it stays hidden, so while the page is open this class
 * shows that row with its own text, tick and tap. The tap goes to our listener only: the stock event of the row is
 * taken off, so no stock setting changes. The page's own code is untouched; nothing is stored except SafetyNotice.FILE.
 * All widget work runs on the HMI thread.
 */
final class SafetyNoticeRow implements DesktopInformationReceiver, OutEventListener {
    static final String PAGE = "SYSTEM_SETUP_DISPLAY";
    static final String PAGE_CLASS = ".Ssd_35BF";
    static final String ROW = "containerWidgetListDisplayOffClockCloneMaster";
    static final int IS_SKODA = 5;         // the page's own condition for showing the row
    static final String TAP = "buttonReleased";
    static final String TEXT = "Safety message at start";
    private static SafetyNoticeRow me;
    private static volatile boolean pageOpen, enabled;
    private static String lastNote = "";
    private boolean shown;

    private SafetyNoticeRow() {
    }

    /** Poller, once a second: registers for "which page is open" once, and repeats the row while the page is open. */
    static void tick(boolean on) {
        enabled = on;
        if (me == null) {
            if (!on || ServiceManager.bundleContext == null || ServiceManagerCommon.hmiThreadInvoker == null) {
                return;
            }
            me = new SafetyNoticeRow();
            ServiceManager.bundleContext.registerService("de.vw.mib.desktop.DesktopInformationReceiver", me, null);
            note("safety message row: ready (message at start " + (SafetyNotice.off() ? "off)" : "on)"));
        }
        if (on && pageOpen) {
            me.later();
        }
    }

    public void receiveViewNameList(List names) {
        pageOpen = names != null && names.size() > 0 && PAGE.equals(names.get(0));
        if (pageOpen && enabled) {
            this.later();
        }
    }

    private void later() {
        ServiceManagerCommon.hmiThreadInvoker.invoke(new Runnable() {
            public void run() {
                SafetyNoticeRow.this.apply();
            }
        });
    }

    private void apply() {
        try {
            Object page = ServiceManager.desktopManager.getCurrentViewHandler();
            if (!pageOpen || page == null || !page.getClass().getName().endsWith(PAGE_CLASS)) {
                return;
            }
            Object used = page.getClass().getMethod("getInternBoolean", new Class[]{Integer.TYPE, CloneData.class})
                    .invoke(page, new Object[]{new Integer(IS_SKODA), null});
            if (!Boolean.FALSE.equals(used)) {
                note("safety message row: this unit uses the row itself - left alone");
                return;
            }
            Field f = page.getClass().getDeclaredField(ROW);
            f.setAccessible(true);
            for (CloneData c = (CloneData) f.get(page); c != null; c = c.next) {
                ListItem row = (ListItem) c.widgets[0];
                TextArea text = (TextArea) c.widgets[3];
                if (!TEXT.equals(text.get_text())) {
                    text.set_text(TEXT);
                }
                WidgetController k = row.getController();
                k.setOutEventMapping(TAP, -1);
                k.addOutEventListener(this);
                this.showChoice(c);
                if (!row.is_visible()) {
                    row.set_visible(true);
                }
                this.shown = true;
            }
            note(this.shown ? "safety message row: shown" : "safety message row: the page has no such row");
        } catch (Throwable t) {
            note("safety message row: " + t);
        }
    }

    private void showChoice(CloneData c) {
        Button b = (Button) c.widgets[1];
        b.set_enabled(true);
        boolean tick = !SafetyNotice.off();
        if (b.is_activated() != tick) {
            b.set_activated(tick);
        }
    }

    private void tapped(String event) {
        if (TAP.equals(event) && pageOpen) {
            boolean off = SafetyNotice.setOff(!SafetyNotice.off());
            WcarHmiBridge.log("safety message at start: " + (off ? "off" : "on") + " (from the next start)");
            this.later();
        }
    }

    public void outHMIEventFired(String event) {
        this.tapped(event);
    }

    public void outListItemEventFired(String event, int a, int b, int c, int d, String s, long l) {
        this.tapped(event);
    }

    public void outIntegerEventFired(String event, int v) {
        this.tapped(event);
    }

    public void outBooleanEventFired(String event, boolean v) {
    }

    public void outStringEventFired(String event, String v) {
    }

    public void outPointEventFired(String event, int a, int b, int c, int d) {
    }

    public void outSpellerEventFired(String event, String s, int a, int b, int c) {
    }

    private static void note(String s) {
        if (!s.equals(lastNote)) {
            lastNote = s;
            WcarHmiBridge.log(s);
        }
    }
}
