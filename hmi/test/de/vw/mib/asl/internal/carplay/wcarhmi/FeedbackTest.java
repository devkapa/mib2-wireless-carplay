package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.ASLPropertyManager;
import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.event.dispatcher.SystemEventDispatcher;
import de.vw.mib.genericevents.ThreadSwitchingTarget;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/** Stage H v2 host test (ported from the 2026-10-13 prototype): StatusV2 parser, ChainState merge, FeedbackPolicy traces, AslFeedbackSink calls. */
public class FeedbackTest {
    static int fails, checks;
    static void check(boolean ok, String what) {
        checks++;
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) fails++;
    }

    static class Rec implements FeedbackSink {
        final List<String> calls = new ArrayList<String>();
        final List<Long> at = new ArrayList<Long>();
        long now;
        void add(String s) { calls.add(s); at.add(now); }
        public void showConnecting(String l) { add("show:" + l); }
        public void closeConnecting() { add("close"); }
        public void showFailed() { add("failed"); }
        public void showDisconnected() { add("disconnected"); }
        public void requestSmiContext() { add("ctx"); }
        public void enterCanvas() { add("enter"); }
        public void leaveCanvas() { add("leave"); }
        public void leaveToMenu() { add("leave-menu"); }
        public void setCanvasSize() { add("size"); }
        public void publishGeometry() { add("geom"); }
        public void setActiveCarPlay(boolean on, int row) { add(on ? "cp-on:" + row : "cp-off"); }
    }

    static String f(String src, String run, int seq, int hb, int stage, String err, String extra) {
        return "proto=2\nsrc=" + src + "\nrun=" + run + "\nseq=" + seq + "\nhb=" + hb + "\nstage=" + stage + "\nerr=" + err
                + "\n" + extra + "version=test\n";
    }

    /** A tiny scripted world: three producers with heartbeats, a gate and the policy, polled at 1 s. */
    static class World {
        final Rec rec = new Rec();
        final ChainState chain = new ChainState();
        final FeedbackPolicy pol;
        final FeedbackPolicy.Markers mk = new FeedbackPolicy.Markers();
        boolean gate = true;
        int armStage = 1, btStage = 0, airStage = 1, seqA, seqB, seqC, hb, ui, shown = -1, row = -1, mscr;
        String btErr = "", airErr = "", name = "", run = "R1";
        boolean wired, media, btAlive = true, smi = true;
        long t;
        final String[] btn = new String[1];       // mutable: the stock BT phone name can change mid-run
        World(String btName) {
            btn[0] = btName;
            pol = new FeedbackPolicy(rec, new PeerNameSource() { public String bluetoothPhoneName() { return btn[0]; } });
            mk.on = true;
        }
        void tick() {
            hb++;
            StatusV2 a = StatusV2.parse(f("arm", run, seqA, hb, armStage, "", "wired=" + (wired ? 1 : 0) + "\n"));
            StatusV2 b = btAlive ? StatusV2.parse(f("bt", run, seqB, hb, btStage, btErr, "")) : StatusV2.ABSENT;
            StatusV2 c = StatusV2.parse(f("air", run, seqC, hb, airStage, airErr, "name=" + name + "\nmedia=" + (media ? 1 : 0) + "\nui=" + ui + "\nmscr=" + mscr + "\n"));
            ChainState.View v = chain.update(a, b, c, t);
            rec.now = t;
            pol.setSmiContext(smi);
            pol.setCanvasShown(shown);
            pol.setOurRow(row);
            pol.step(v, gate, mk, t);
            t += 1000;
        }
        void run(int seconds) { for (int i = 0; i < seconds; i++) tick(); }
    }

    public static void main(String[] args) throws Exception {
        // ---------------- StatusV2 parser
        StatusV2 s = StatusV2.parse(f("bt", "R1", 4, 9, 3, "", "name=Sam’s iPhone\u0007\n"));
        check(s != null && s.stage == 3 && s.seq == 4 && s.hb == 9 && s.name.equals("Sam’s iPhone"), "v2 parse complete, U+2019 kept, control dropped");
        check(StatusV2.parse("proto=2\nsrc=bt\nstage=3\n") == null, "v2 without version= -> null (keep previous)");
        check(StatusV2.parse("proto=2\nversion=x\nstage=3\n") == null, "version= not last -> null");
        check(StatusV2.parse("proto=2\nstage=9\nversion=x\n") == null, "stage out of range -> null");
        check(StatusV2.parse("proto=2\r\nstage=5\r\nversion=x\r\n").stage == 5, "CRLF tolerated");
        StatusV2 lg = StatusV2.parse("hmi=CONNECTING\nstate=PAIRING\ndetail=\npeer=Phone\nt=5\nversion=wcard-2.4\n");
        check(lg != null && lg.legacy && lg.stage == StatusV2.SESSION_SETUP && lg.name.equals("Phone"), "legacy wcard_v2 2.4 file mapped (CONNECTING -> 6)");
        check(StatusV2.parse("hmi=OFF\nstate=STOPPED\n") == null, "today's uninstall.sh write (no version=) is rejected -> design fix");

        // ---------------- ChainState
        ChainState cs = new ChainState();
        ChainState.View v = cs.update(StatusV2.parse(f("arm", "R1", 1, 1, 1, "", "")), StatusV2.parse(f("bt", "R1", 1, 1, 4, "", "")),
                StatusV2.parse(f("air", "R1", 1, 1, 1, "", "")), 0);
        check(v.stage == 4 && v.anyFresh, "stage = max over fresh producers");
        v = cs.update(StatusV2.parse(f("arm", "R1", 1, 2, 0, "", "")), null, null, 1000);
        check(v.stage == 0, "arm fresh and OFF forces OFF (uninstalled)");
        ChainState c2 = new ChainState();
        c2.update(null, StatusV2.parse(f("bt", "", 1, 7, 3, "", "")), null, 0);
        v = c2.update(null, StatusV2.parse(f("bt", "", 1, 7, 3, "", "")), null, ChainState.STALE_MS + 1);
        check(v.stage == 0 && !v.anyFresh, "producer with a frozen heartbeat goes stale after 15 s");
        ChainState c3 = new ChainState();
        v = c3.update(StatusV2.parse(f("arm", "R2", 1, 1, 1, "", "")), StatusV2.parse(f("bt", "R1", 1, 1, 4, "", "")), null, 0);
        check(v.stage == 1, "bt file from another run (R1) ignored while arm says R2");
        ChainState c4 = new ChainState();
        v = c4.update(null, StatusV2.parse(f("bt", "", 5, 1, 3, "auth_failed", "")), null, 0);
        check(v.error == null, "first snapshot is a baseline: old error not replayed");
        v = c4.update(null, StatusV2.parse(f("bt", "", 6, 2, 3, "auth_failed", "")), null, 1000);
        check("auth_failed".equals(v.error), "new error (seq advanced) reported");
        v = c4.update(null, StatusV2.parse(f("bt", "", 6, 3, 3, "auth_failed", "")), null, 2000);
        check(v.error == null, "same error seq reported once");
        ChainState c5 = new ChainState();
        String jt = null;
        for (int i = 0; i <= 50; i++) {
            v = c5.update(null, StatusV2.parse(f("bt", "", 1, i, i < 2 ? 1 : 4, "", "")), null, i * 1000L);
            if (v.error != null) jt = v.error + "@" + i;
        }
        check("join_timeout@47".equals(jt), "derived join_timeout 45 s after WIFI_SENT (got " + jt + ")");

        // ---------------- policy: fast happy path (verbose trial label)
        World w = new World("Sam's iPhone");
        w.mk.verbose = true;
        w.run(3);
        w.btStage = 2; w.run(3); w.btStage = 3; w.run(3); w.btStage = 4; w.run(3);
        w.armStage = 5; w.run(3); w.airStage = 6; w.run(3); w.airStage = 7; w.run(5);
        System.out.println("  trace fast: " + w.rec.calls);
        check(w.rec.calls.size() > 0 && w.rec.calls.get(0).equals("show:Sam's iPhone - Bluetooth"), "BT link opens Psisc with the BT phone name and step");
        check(w.rec.calls.contains("show:Sam's iPhone - on Wi-Fi") && w.rec.calls.contains("show:Sam's iPhone - pairing"), "stage advances update the ${0} line");
        check(w.rec.calls.get(w.rec.calls.size() - 1).equals("close"), "CONNECTED closes Psisc");
        check(gapOk(w.rec), "never two HMI actions within 2 s");
        // ---------------- slow path: popup expires (20 s) between stages, re-open on the next stage
        World sw = new World("");
        sw.btStage = 2; sw.run(25); sw.btStage = 3; sw.run(5);
        System.out.println("  trace slow: " + sw.rec.calls);
        check(sw.rec.calls.size() == 2 && sw.rec.calls.get(0).equals("show:iPhone (wireless)") && sw.rec.calls.get(1).equals("show:iPhone (wireless)"),
                "expired popup re-opened on the next stage, default name, normal label");
        // ---------------- auth failure -> Psicf, quiet afterwards
        World fw = new World("P");
        fw.btStage = 2; fw.run(4); fw.seqB++; fw.btErr = "auth_failed"; fw.run(15);
        System.out.println("  trace fail: " + fw.rec.calls);
        check(fw.rec.calls.contains("failed") && fw.rec.calls.lastIndexOf("failed") == fw.rec.calls.size() - 1, "auth failure -> Psicf once, nothing after it");
        // ---------------- failure outside App-Connect: Psicf is not global -> global Psid with our label
        World ow = new World("P");
        ow.smi = false; ow.btStage = 2; ow.run(4); ow.seqB++; ow.btErr = "auth_failed"; ow.run(5);
        check(ow.rec.calls.get(ow.rec.calls.size() - 1).equals("disconnected") && ow.pol.lastAction().startsWith("failed-as-disconnected"),
                "failure outside the App-Connect context uses the global Psid carrier");
        // ---------------- join timeout derived -> Psicf
        World jw = new World("P");
        jw.btStage = 4; jw.run(60);
        System.out.println("  trace join: " + jw.rec.calls);
        check(jw.rec.calls.contains("failed"), "45 s at WIFI_SENT without a join -> Psicf");
        // ---------------- session drop -> Psid
        World dw = new World("P");
        dw.btStage = 2; dw.run(3); dw.airStage = 7; dw.run(5); dw.airStage = 1; dw.btStage = 1; dw.run(4);
        System.out.println("  trace drop: " + dw.rec.calls);
        check(dw.rec.calls.get(dw.rec.calls.size() - 1).equals("disconnected"), "CONNECTED -> idle shows Psid (label still ours)");
        // ---------------- D-078: a CONNECTED session lost (phone Wi-Fi off) -> Psid "disconnected", not Psicf "failed"
        World sl = new World("P");
        sl.btStage = 2; sl.run(3); sl.airStage = 7; sl.run(5); int nsl = sl.rec.calls.size();
        sl.airStage = 4; sl.airErr = "session_lost"; sl.seqC++; sl.run(1);
        sl.airErr = "attempt_timeout"; sl.seqC++; sl.run(15);
        System.out.println("  trace session-lost: " + sl.rec.calls);
        List<String> slc = sl.rec.calls.subList(nsl, sl.rec.calls.size());
        check(slc.contains("disconnected") && !slc.contains("failed") && slc.indexOf("disconnected") == slc.lastIndexOf("disconnected"),
                "session_lost after CONNECTED -> one Psid, no 'connection failed' (also not for the attempt's timeout)");
        check(!slc.get(slc.size() - 1).startsWith("show:"), "after the Psid the leftover stage does not re-open 'connecting'");
        sl.airErr = ""; sl.airStage = 6; sl.seqC++; sl.run(3);
        check(sl.rec.calls.get(sl.rec.calls.size() - 1).startsWith("show:"), "the phone rejoining (stage rises) shows 'connecting' again");
        // ---------------- wired mid-attempt: yield, never close; 2 idle polls needed afterwards
        World ww = new World("P");
        ww.btStage = 2; ww.run(3); int n0 = ww.rec.calls.size(); ww.gate = false; ww.run(5); ww.btStage = 0; ww.airStage = 1; ww.run(3);
        check(ww.rec.calls.size() == n0 && "yield-to-wired".equals(ww.pol.lastAction()), "gate closed: yield, no close, no new popup");
        ww.gate = true; ww.wired = true; ww.btStage = 2; ww.run(3);
        check(ww.rec.calls.size() == n0, "USB iPhone (wired=1 from install.sh) also blocks the popup");
        ww.wired = false; ww.run(1); int n1 = ww.rec.calls.size(); ww.run(1);
        check(n1 == n0 && ww.rec.calls.size() == n0 + 1, "two idle polls before the first action after the gate re-opens");
        // ---------------- 2026-10-17 owner report: "iPhone (wireless)" with nothing connecting
        // (a) trial 18: attempt failed at WIFI_SENT (join timeout), stage stays 4; the phone's HFP drops -> BT name ""
        World lw = new World("Sam's iPhone");
        lw.btStage = 4; lw.run(130);                     // join_timeout + attempt_timeout, all handled
        int nl = lw.rec.calls.size();
        lw.btn[0] = ""; lw.run(10); lw.btn[0] = "Sam's iPhone"; lw.run(10);
        System.out.println("  trace stale-name: " + lw.rec.calls);
        check(lw.rec.calls.size() == nl, "stale stage + BT name change -> no popup (was: 'iPhone (wireless)' re-opened)");
        int nfail = 0; for (int i = 0; i < lw.rec.calls.size(); i++) if (lw.rec.calls.get(i).equals("failed") || lw.rec.calls.get(i).equals("disconnected")) nfail++;
        check(nfail == 1, "one failure message per attempt (join_timeout + attempt_timeout -> 1, got " + nfail + ")");
        // (b) trial 17: a call much later closes the gate; when it reopens the leftover stage is NOT re-shown
        World cw2 = new World("Sam's iPhone");
        cw2.btStage = 4; cw2.run(130); int nc2 = cw2.rec.calls.size();
        cw2.gate = false; cw2.run(20); cw2.gate = true; cw2.run(10);
        check(cw2.rec.calls.size() == nc2, "stale stage + gate idle again after a call -> no popup");
        // (c) a SHORT call during a live attempt still brings the popup back
        World lc = new World("P");
        lc.btStage = 2; lc.run(3); int nlc = lc.rec.calls.size(); lc.gate = false; lc.run(5); lc.gate = true; lc.run(4);
        check(lc.rec.calls.size() == nlc + 1 && lc.rec.calls.get(nlc).equals("show:P (wireless)"),
                "live attempt + short call -> popup shown again once idle");
        // (d) a name change still refreshes an OPEN popup in place
        World rw = new World("");
        rw.btStage = 2; rw.run(3); rw.btn[0] = "Sam's iPhone"; rw.run(3);
        check(rw.rec.calls.contains("show:iPhone (wireless)") && rw.rec.calls.contains("show:Sam's iPhone (wireless)"),
                "open popup: BT name arrives -> label refreshed in place");
        // (e) real progress after a failure in the same attempt (the phone finally joins) re-opens
        World pw = new World("P");
        pw.btStage = 4; pw.run(60); int np = pw.rec.calls.size(); pw.airStage = 5; pw.run(4);
        check(pw.rec.calls.size() > np && pw.rec.calls.get(np).equals("show:P (wireless)"), "stage rises after a join timeout -> popup again");
        // ---------------- D-062: tap on the remembered phone in the App-Connect list
        // (a) the phone is not on the car's Wi-Fi: popup at once on the idle chain, one failure after the popup's life
        World tw = new World("Sam's iPhone");
        tw.run(5); int nt = tw.rec.calls.size();
        tw.pol.tap("Sam's iPhone (wireless)", tw.t); tw.run(1);
        check(tw.rec.calls.size() == nt + 1 && tw.rec.calls.get(nt).equals("show:Sam's iPhone (wireless)"),
                "tap, idle chain -> connecting popup with the row's label at once");
        tw.run(25);
        System.out.println("  trace tap-no-phone: " + tw.rec.calls);
        int ntf = 0; for (int i = nt; i < tw.rec.calls.size(); i++) if (tw.rec.calls.get(i).equals("failed")) ntf++;
        check(ntf == 1 && tw.rec.calls.size() == nt + 2, "nothing moved within the popup's life -> one failure, no re-open");
        tw.run(30);
        check(tw.rec.calls.size() == nt + 2, "after the tap failure: quiet");
        // (b) the phone is on the Wi-Fi: the chain moves -> the stage logic owns the popup, no tap failure
        World tp = new World("Sam's iPhone");
        tp.run(5); int ntp = tp.rec.calls.size();
        tp.pol.tap("Sam's iPhone (wireless)", tp.t); tp.run(2);
        tp.airStage = 5; tp.run(3); tp.airStage = 6; tp.run(3); tp.airStage = 7; tp.run(30);
        System.out.println("  trace tap-connect: " + tp.rec.calls);
        List<String> tpc = tp.rec.calls.subList(ntp, tp.rec.calls.size());
        check(!tpc.contains("failed") && tpc.get(0).equals("show:Sam's iPhone (wireless)") && tpc.get(tpc.size() - 1).equals("close"),
                "tap + chain moves -> popup kept/updated, closed on CONNECTED, no failure");
        // (c) SMI's brief state-1 lock right after the tap closes the gate: the popup follows once idle again
        World tg = new World("P");
        tg.run(5); int ntg = tg.rec.calls.size();
        tg.pol.tap("P (wireless)", tg.t); tg.gate = false; tg.run(1); tg.gate = true; tg.run(3);
        check(tg.rec.calls.size() == ntg + 1 && tg.rec.calls.get(ntg).equals("show:P (wireless)"), "tap during the SMI lock -> popup after 2 idle polls");
        // (e) the tapped attempt moves, then fails inside the tap window: the producer's failure only, no tap re-open
        World te = new World("P");
        te.run(5); int nte = te.rec.calls.size();
        te.pol.tap("P (wireless)", te.t); te.run(2);
        te.airStage = 6; te.seqC++; te.run(3); te.airStage = 1; te.airErr = "session_lost"; te.seqC++; te.run(25);
        System.out.println("  trace tap-then-fail: " + te.rec.calls);
        List<String> tec = te.rec.calls.subList(nte, te.rec.calls.size());
        int tef = 0, afterFail = 0;
        for (int i = 0; i < tec.size(); i++) {
            if (tec.get(i).equals("failed") || tec.get(i).equals("disconnected")) tef++;
            else if (tef > 0 && tec.get(i).startsWith("show:")) afterFail++;
        }
        check(tef == 1 && afterFail == 0, "tap, attempt moves then fails -> one failure, the tap does not re-open the popup");
        // (f) tap while already connected (wcard_v2: "session already up"), then the session drops: no tap popup
        World tc = new World("P");
        tc.btStage = 2; tc.run(3); tc.airStage = 7; tc.run(5); int ntc = tc.rec.calls.size();
        tc.pol.tap("P (wireless)", tc.t); tc.run(3); tc.airStage = 1; tc.btStage = 1; tc.run(25);
        System.out.println("  trace tap-while-connected: " + tc.rec.calls);
        boolean tcShow = false; for (int i = ntc; i < tc.rec.calls.size(); i++) if (tc.rec.calls.get(i).startsWith("show:")) tcShow = true;
        check(!tcShow, "tap while connected -> nothing to do; a later drop does not open a tap popup");
        // (d) stage H off: a tap does nothing
        World to = new World("P");
        to.mk.on = false; to.run(3); int nto = to.rec.calls.size();
        to.pol.tap("P (wireless)", to.t); to.run(25);
        check(to.rec.calls.size() == nto, "stage H off -> tap ignored");
        // ---------------- marker off while open
        World mw = new World("P");
        mw.btStage = 3; mw.run(3); mw.mk.on = false; mw.run(1);
        check(mw.rec.calls.get(mw.rec.calls.size() - 1).equals("close") && !mw.pol.isPopupOurs(), "marker removed -> close our popup");
        // ---------------- canvas option (media path + marker): context, bridge, leave, Psid
        World cw = new World("P");
        cw.mk.canvas = true; cw.btStage = 2; cw.run(3); cw.airStage = 7; cw.run(3); cw.media = true; cw.run(5);
        cw.airStage = 1; cw.btStage = 1; cw.media = false; cw.run(6);
        System.out.println("  trace canvas: " + cw.rec.calls);
        check(cw.rec.calls.containsAll(Arrays.asList("size", "ctx", "enter", "leave", "disconnected"))
                && cw.rec.calls.indexOf("size") < cw.rec.calls.indexOf("enter")
                && cw.rec.calls.indexOf("enter") < cw.rec.calls.indexOf("ctx") && cw.rec.calls.indexOf("leave") < cw.rec.calls.indexOf("disconnected"),
                "canvas (D-079 stock order): 2910002 then 2910012; on end 2910013 then Psid");
        // D-078: "connecting" stays up through the context request and closes in the enter step (owner: no bare
        // App-Connect screen before CarPlay), and the enter follows the context one poll later
        World hw = new World("P");
        hw.mk.canvas = true; hw.btStage = 2; hw.run(3); hw.airStage = 7; hw.media = true;
        long hw0 = hw.t; int hwc = -1, hwe = -1; long hwct = -1, hwet = -1;
        for (int i = 0; i < 8; i++) {
            hw.run(1);
            if (hwc < 0 && hw.rec.calls.contains("ctx")) { hwc = hw.rec.calls.indexOf("ctx"); hwct = hw.t; }
            if (hwe < 0 && hw.rec.calls.contains("enter")) { hwe = hw.rec.calls.indexOf("enter"); hwet = hw.t; }
        }
        System.out.println("  trace popup-hold: " + hw.rec.calls);
        int hcl = hw.rec.calls.indexOf("close");
        check(hwe >= 0 && hwc > hwe && hcl == hwe - 1, "popup held until the entry, closed right before 2910002");
        check(hwct - hwet <= 1000L && hwct - hw0 <= 4000L, "2910012 one poll after 2910002 (" + (hwct - hwet) + " ms), within 4 s of CONNECTED");
        // ---------------- D-079: entry on the phone's screen hand-over (mscr=1), before the first frame (launch animation)
        World ew = new World("P");
        ew.mk.canvas = true; ew.mk.cptile = true; ew.row = 0;
        ew.btStage = 2; ew.run(3); ew.airStage = 7; ew.run(1); ew.mscr = 1; ew.run(3);
        System.out.println("  trace screen-handover: " + ew.rec.calls);
        check(ew.rec.calls.contains("enter") && ew.rec.calls.contains("ctx") && ew.rec.calls.contains("cp-on:0"),
                "entry starts when the phone takes the screen, with no frame decoded yet");
        ew.run(5);
        System.out.println("  trace no-picture: " + ew.rec.calls);
        check(ew.rec.calls.contains("leave") && "leave-canvas-no-picture".equals(ew.pol.lastAction()) || ew.rec.calls.lastIndexOf("leave") > ew.rec.calls.lastIndexOf("ctx"),
                "no frame within 6 s of the entry: the canvas is left (no black screen)");
        int nlw = ew.rec.calls.size();
        ew.run(3);
        check(ew.rec.calls.lastIndexOf("enter") < nlw, "after a no-picture leave the screen hand-over alone does not re-enter");
        ew.media = true; ew.run(3);
        check(ew.rec.calls.lastIndexOf("enter") >= nlw, "the first decoded frame re-enters");
        World rtw = new World("P");
        rtw.mk.canvas = true; rtw.btStage = 2; rtw.run(3); rtw.airStage = 7; rtw.media = true; rtw.shown = 0; rtw.run(6);
        int ne = 0; for (int i = 0; i < rtw.rec.calls.size(); i++) if (rtw.rec.calls.get(i).equals("enter")) ne++;
        check(ne == 2, "canvas still not shown 1.5 s after 2910012: exactly one 2910002 retry (got " + ne + ")");
        ew.airStage = 1; ew.btStage = 1; ew.media = false; ew.mscr = 0; ew.run(6);     // sessions end: stock state given back
        rtw.airStage = 1; rtw.btStage = 1; rtw.media = false; rtw.run(6);
        check(!CanvasReentry.stockRoutes, "session end gives the stock routes back (cpOff)");
        CanvasReentry.setActive(false);
        // ---------------- D-073: the phone's requestUI ("car" icon) leaves the canvas and keeps it left until CarPlay is
        // asked for again (App-Connect key, or a tap on our row while connected)
        World uw = new World("P");
        uw.ui = 3;                                    // a count from earlier sessions: never acted on
        uw.mk.canvas = true; uw.btStage = 2; uw.run(3); uw.airStage = 7; uw.run(3); uw.media = true; uw.run(5);
        check(uw.rec.calls.contains("enter") && !uw.rec.calls.contains("leave"), "requestUI: a stale count does not leave the canvas");
        int ub = uw.rec.calls.size();
        uw.ui = 4; uw.run(8);
        List<String> ua = new ArrayList<String>(uw.rec.calls.subList(ub, uw.rec.calls.size()));
        check(ua.contains("leave") && !ua.contains("enter") && !ua.contains("disconnected"), "requestUI: canvas left (2910013), not re-entered by itself, no Psid");
        check(!CanvasReentry.isActive(), "requestUI: touches/keys stop going to the phone");
        uw.pol.tap("P (wireless)", uw.t); uw.run(6);
        System.out.println("  trace requestUI-reenter: " + uw.rec.calls.subList(ub, uw.rec.calls.size()) + " last=" + uw.pol.lastAction()
                + " active=" + CanvasReentry.isActive());
        check(uw.rec.calls.lastIndexOf("enter") > uw.rec.calls.lastIndexOf("leave") && CanvasReentry.isActive(),
                "requestUI: a tap on our row while connected re-enters CarPlay");
        uw.airStage = 1; uw.btStage = 1; uw.media = false; uw.run(6);
        CanvasReentry.setActive(false);
        // ---------------- D-074: stock "CarPlay active" (2910018/2910017) + following the stock display
        World d74c = new World("P");
        d74c.mk.canvas = true; d74c.mk.cptile = true; d74c.row = 0;
        d74c.btStage = 2; d74c.run(3); d74c.airStage = 7; d74c.run(3); d74c.media = true; d74c.run(6);
        check(d74c.rec.calls.contains("cp-on:0") && d74c.rec.calls.indexOf("cp-on:0") < d74c.rec.calls.indexOf("enter") && d74c.pol.isCpActive(),
                "cptile: 2910018 = 2 (row 0) before HMI 2910002, as the stock wired STARTED (D-079)");
        check(CanvasReentry.stockRoutes, "cptile: the App-Connect key / tile now enter through stock (no double entry)");
        d74c.shown = 1; d74c.run(2);                      // the probe confirms our screen
        int d74b = d74c.rec.calls.size();
        d74c.shown = 0; d74c.run(3);                      // HOME / MENU: the HMI left the CarPlay screen by itself
        check(!CanvasReentry.isActive() && d74c.rec.calls.size() == d74b && d74c.pol.lastAction().equals("canvas-left-by-hmi"),
                "stock leave followed: canvas inactive, no HMI action, no automatic return");
        d74c.run(3);
        check(d74c.rec.calls.size() == d74b, "stock leave: stays left (heldOut)");
        d74c.shown = 1; d74c.run(2);                      // the menu tile "Apple CarPlay" went straight back in
        check(CanvasReentry.isActive() && d74c.rec.calls.size() == d74b && d74c.pol.lastAction().equals("canvas-entered-by-hmi"),
                "stock entry followed: canvas active again without any HMI action of ours");
        d74c.airStage = 1; d74c.btStage = 1; d74c.media = false; d74c.run(8);
        int d74off = d74c.rec.calls.indexOf("cp-off"), d74lv = d74c.rec.calls.lastIndexOf("leave");
        check(d74off >= 0 && d74lv > d74off && !d74c.pol.isCpActive() && !CanvasReentry.stockRoutes,
                "session end: 2910017 = -1 / 2910018 = 0 first, then the canvas leave (stock order)");
        World d74g = new World("P");
        d74g.mk.canvas = true; d74g.mk.cptile = true; d74g.row = 0;
        d74g.btStage = 2; d74g.run(3); d74g.airStage = 7; d74g.run(3); d74g.media = true; d74g.run(6);
        d74g.gate = false; d74g.run(3);                 // a cable phone: stock SMI owns 2910018 now
        check(!d74g.rec.calls.contains("cp-off") && !d74g.pol.isCpActive(), "gate closed: our 2910018 is forgotten, never written back");
        // ---------------- D-075: the OEM tile (requestUI) with 2910018 = 2 leaves like stock (6100007 -> main menu);
        // every canvas entry is counted for the key-frame request; a wired takeover clears our 2910018 mark
        World d75 = new World("P");
        d75.mk.canvas = true; d75.mk.cptile = true; d75.row = 0;
        d75.btStage = 2; d75.run(3); d75.airStage = 7; d75.run(3); d75.media = true; d75.run(6);
        d75.shown = 1; d75.run(2);
        int e75 = d75.pol.canvasEntries();
        check(e75 == 1, "canvas entries: the first entry is counted once (" + e75 + ")");
        int b75 = d75.rec.calls.size();
        d75.ui = 1; d75.run(1); d75.ui = 2; d75.run(4);
        List<String> a75 = new ArrayList<String>(d75.rec.calls.subList(b75, d75.rec.calls.size()));
        check(a75.indexOf("leave-menu") >= 0 && a75.indexOf("leave-menu") == a75.lastIndexOf("leave-menu") && !a75.contains("leave")
                && !CanvasReentry.isActive() && d75.pol.canvasEntries() == e75,
                "requestUI with 2910018 = 2: one stock OEM-button leave (6100007), not 2910013; a stale probe 'shown' is no re-entry");
        d75.shown = 0; d75.run(3); d75.shown = 1; d75.run(2);    // the "Apple CarPlay" tile went back in
        check(d75.pol.canvasEntries() == e75 + 1 && CanvasReentry.isActive(), "canvas entries: a stock re-entry is counted (key frame)");
        StockGate.ownCarPlay = true;
        d75.gate = false; d75.run(2);
        check(!StockGate.ownCarPlay, "gate closed by a wired flow: our 2910018 mark is cleared");
        CanvasReentry.setActive(false);
        World d74n = new World("P");
        d74n.mk.canvas = true; d74n.btStage = 2; d74n.run(3); d74n.airStage = 7; d74n.run(3); d74n.media = true; d74n.run(6);
        check(!d74n.rec.calls.contains("cp-on:-1") && !d74n.rec.calls.contains("cp-on:0"), "no 2910018 write without the wcarhmi.cptile marker");
        d74n.airStage = 1; d74n.btStage = 1; d74n.media = false; d74n.run(6);
        CanvasReentry.setActive(false);
        // ---------------- D-075: DSI Bluetooth helper - address and name matching
        check(BtDsi.norm("02:00:5e:0e:1a:38").equals(BtDsi.norm("02005E0E1A38")) && BtDsi.norm("02-00-5e-0e-1a-38").length() == 12,
                "BtDsi: addresses match in any case/separator");
        check(BtDsi.normName("Sam\u2019s iPhone ").equals(BtDsi.normName("sam's iphone")), "BtDsi: names match without case, either apostrophe");
        check(BtDsi.find("a0:52", null) == null && BtDsi.find(null, "") == null, "BtDsi: malformed address / empty name -> no lookup");
        // ---------------- D-079: the car's position for the phone (GpsFeed.text): units, fix quality, range
        {
            // 360/2^32 degree units: -35.25 deg = -420548881, 149.125 deg = 1779130550 (floor to 1e-7 deg: 1 cm)
            org.dsi.ifc.navigation.PosPosition gp = new org.dsi.ifc.navigation.PosPosition(2, 1.2, 0.95, 1.5, 1779130550, -420548881,
                    0, 0, 0, 0, 0, (short) 9, (short) 7, 0);
            String gt = GpsFeed.text(gp, 5);
            check(gt != null && gt.indexOf("\nfix=1\n") > 0 && gt.indexOf("\nlat_e7=-352500000\n") > 0 && gt.indexOf("\nlon_e7=1491249999\n") > 0
                    && gt.indexOf("\nsats=7\n") > 0 && gt.indexOf("\nhdop_x10=10\n") > 0 && gt.startsWith("proto=1\nseq=5\n") && gt.endsWith("version=1\n"),
                    "gps: 3D fix -> fix 1, lat/lon in 1e-7 degrees, sats, hdop x10 (" + gt + ")");
            gp.state = 0; gp.reliability = 3;
            check(GpsFeed.text(gp, 6).indexOf("\nfix=6\n") > 0, "gps: no GPS fix but dead reckoning (reliability) -> fix 6");
            gp.reliability = 0;
            check(GpsFeed.text(gp, 7) == null, "gps: no fix at all -> nothing written");
            {   // D-082: speed from successive fixes, course from the car's heading (degrees)
                long lat = -352500000L, lon = 1491250000L;
                int vn = GpsFeed.speedCms(lat, lon, 1000L, lat + 1249L, lon, 2000L);   // 1249e-7 deg north in 1 s = 13.89 m/s
                check(vn >= 1385 && vn <= 1393, "gps: 13.9 m/s north from two fixes 1 s apart (" + vn + " cm/s)");
                int ve = GpsFeed.speedCms(lat, lon, 1000L, lat, lon + 1529L, 2000L);  // east at -35.25: cos factor 0.8166
                check(ve >= 1383 && ve <= 1395, "gps: 13.9 m/s east, longitude scaled by cos(latitude) (" + ve + " cm/s)");
                check(GpsFeed.speedCms(lat, lon, 1000L, lat + 10L, lon, 1200L) == -1 && GpsFeed.speedCms(lat, lon, 1000L, lat, lon, 9000L) == -1,
                        "gps: no speed from fixes < 0.5 s or > 5 s apart");
                check(GpsFeed.speedCms(lat, lon, 1000L, lat + 20000000L, lon, 2000L) == -1, "gps: a 200 km jump is not a speed");
                gp.state = 2; gp.reliability = 0;
                String gs = GpsFeed.text(gp, 9, 1389, 27050), gn = GpsFeed.text(gp, 10, -1, 36000);
                check(gs != null && gs.indexOf("\nspeed_cms=1389\n") > 0 && gs.indexOf("\ncourse_cdeg=27050\n") > 0 && gs.endsWith("version=1\n"),
                        "gps: speed and course in the file (" + gs + ")");
                check(gn != null && gn.indexOf("speed_cms") < 0 && gn.indexOf("course_cdeg") < 0, "gps: unknown speed / out-of-range course left out");
                // D-083: the car's own speed field (cm/s; trial 35 field 972 = 35 km/h while positions said 37)
                check(GpsFeed.chooseSpeed(972, true, 1028) == 972 && GpsFeed.chooseSpeed(2777, false, -1) == 2777,
                        "gps: the car's speed field wins over the differenced speed");
                check(GpsFeed.chooseSpeed(0, true, 450) == 0, "gps: field 0 after the car reported a speed = stopped (position jitter ignored)");
                check(GpsFeed.chooseSpeed(0, false, 120) == 0 && GpsFeed.chooseSpeed(0, false, -1) == 0,
                        "gps: field 0 with no movement from positions = stopped");
                check(GpsFeed.chooseSpeed(0, false, 1389) == 1389, "gps: field never non-zero but positions moving -> differenced fallback");
                check(GpsFeed.chooseSpeed(-5, false, 1389) == 1389 && GpsFeed.chooseSpeed(20000, true, 1389) == 1389
                        && GpsFeed.chooseSpeed(-5, false, -1) == -1, "gps: an implausible field -> differenced speed or unknown");
            }
            gp.state = 2; gp.latitude = Integer.MAX_VALUE;
            check(GpsFeed.text(gp, 8) == null, "gps: latitude outside +-90 -> nothing written");
        }
        // ---------------- D-079: navigation hand-over (ASL side off on the host) and night mode files
        {
            java.io.File nf = java.io.File.createTempFile("wcar_nav", ".req");
            NavHandover.REQ = nf.getPath();
            NavHandover.ENABLED = false;
            NavHandover nh = NavHandover.get();
            AslHmiSink.Log q2 = new AslHmiSink.Log() {
                public void log(String s) {
                }
            };
            nh.tick(true, 1, q2);
            check(nh.applied(), "nav: the phone guides (nav=1) while our session is up -> hand-over applied");
            nh.tick(true, 2, q2);
            check(!nh.applied(), "nav: turn-by-turn owned by the car -> 2910009 released");
            nh.tick(true, 1, q2);
            nh.tick(false, 1, q2);
            check(!nh.applied(), "nav: session over -> released");
            nh.tick(true, 0, q2);
            nh.updateGuidanceActive(true);
            String nr = WcarHmiBridge.readSmall(NavHandover.REQ);
            check(nr != null && nr.startsWith("tbt=1\nseq=1\n"), "nav: the car starts guiding during our session -> tbt=1, seq 1 (" + nr + ")");
            nh.updateGuidanceActive(false);
            nr = WcarHmiBridge.readSmall(NavHandover.REQ);
            check(nr != null && nr.startsWith("tbt=-1\nseq=2\n"), "nav: the car stops -> tbt=-1, seq 2 (turn-by-turn given back)");
            nh.tick(false, 0, q2);
            nh.updateGuidanceActive(true);
            nr = WcarHmiBridge.readSmall(NavHandover.REQ);
            check(nr != null && nr.startsWith("tbt=1\nseq=2\n"), "nav: outside our session the state is kept, no new request (seq stays 2)");
            nf.delete();
            java.io.File mf = java.io.File.createTempFile("wcar_night", ".txt");
            NightMode.PATH = mf.getPath();
            NightMode.set(1, q2);
            String nm = WcarHmiBridge.readSmall(NightMode.PATH);
            check(nm != null && nm.startsWith("night=1\n") && nm.endsWith("version=1\n"), "night: datapool 1583 != 0 -> night=1 for wcard_v2");
            NightMode.set(0, q2);
            check(WcarHmiBridge.readSmall(NightMode.PATH).startsWith("night=0\n"), "night: back to day -> night=0");
            mf.delete();
        }
        // ---------------- D-078: the 1 s bridge poll must not restart the fallback clock (trials 30/31: it never fired)
        BtSpiMode.WORKER_ENABLED = false;
        BtSpiMode bsm = BtSpiMode.get();
        AslHmiSink.Log quiet = new AslHmiSink.Log() {
            public void log(String s) {
            }
        };
        bsm.want("02:00:5e:0e:1a:38", quiet);
        long ws0 = bsm.wantSince();
        try {
            Thread.sleep(30L);
        } catch (InterruptedException e) {
            // fine
        }
        bsm.want("02:00:5e:0e:1a:38", quiet);
        bsm.want("02:00:5e:0e:1a:38", quiet);
        check(ws0 > 0L && bsm.wantSince() == ws0, "BtSpiMode: repeating the same target keeps the fallback clock (D-078)");
        try {
            Thread.sleep(30L);
        } catch (InterruptedException e) {
            // fine
        }
        bsm.want("02:00:5e:0e:1a:39", quiet);
        check(bsm.wantSince() > ws0, "BtSpiMode: a different phone starts a new fallback clock");
        // ---------------- D-077: the phone's media link is 65536 (stock disconnectBT), not the car-side 32768
        check(BtDsi.MEDIA == 65536 && BtDsi.dropMask(0x10002, false) == 0x10000, "BtDsi: A2DP fallback drops the phone's media link (65536) only");
        check(BtDsi.dropMask(0x8002, false) == 0, "BtDsi: the car-side sink bit 32768 is not the phone's media link (trial-30 case)");
        check(BtDsi.dropMask(0x10006, true) == 0x10006 && BtDsi.dropMask(0, true) == 0, "BtDsi: btfull drops every active service");
        {   // D-081: one requestDisconnectService per service, stock order (StateBluetoothServiceConnectInit.disconnectBT)
            int[] s1 = BtDsi.split(0x10022), s2 = BtDsi.split(0x10000), s3 = BtDsi.split(0x26), s4 = BtDsi.split(0);
            check(s1.length == 3 && s1[0] == 65536 && s1[1] == 2 && s1[2] == 32, "BtDsi: 0x10022 -> media, HFP, ADRDL (trial-32 mask)");
            check(s2.length == 1 && s2[0] == 65536 && s4.length == 0, "BtDsi: media alone / nothing");
            check(s3.length == 3 && s3[0] == 2 && s3[1] == 4 && s3[2] == 32, "BtDsi: HFP, SIMAP, then the remaining bits");
            check(BtDsiListener.result(17).equals("NOT_APPLICABLE") && BtDsiListener.result(0).equals("OK")
                    && BtDsiListener.result(22).equals("CARPLAY_ACTIVE") && BtDsiListener.result(99).equals("result 99"), "BtDsiListener: result names");
        }
        check(BtDsi.services(0, new int[]{65536, 2, 0, 0}) == 0x10002 && BtDsi.services(0x4, null) == 0x4
                && BtDsi.services(0, new int[]{0, -1}) == 0, "BtDsi: services = activeServiceTypes | connectedServices[] (empty slots ignored)");
        // ---------------- D-085: bt-watch formatting (read-only reconnect facts)
        check("role 1 class 0x7a020c security 1 linkMode 0 linkkeyStrength 2 lastConnected 0x10002 active 0x0 offered 0x10036"
                .equals(BtDsi.describe(1, 0x7a020c, 1, 0, 2, 0x10002, 0, 0x10036)), "BtDsi: bt-watch TrustedDevice line");
        check("reconnectIndicator 1 (2 device(s): len=12 'Sam~' 0x2, len=5 'Pix~')"
                        .equals(BtDsiListener.reconnectText(1, new String[]{"Sam's iPhone", "Pixel"}, new int[]{2}))
                && "reconnectIndicator 0 (0 device(s))".equals(BtDsiListener.reconnectText(0, null, null)),
                "BtDsiListener: reconnect indicator line, names redacted, missing service entries tolerated");
        // ---------------- D-088: libbtiap connect_out requests (OI-1: the car opens iAP2 to the phone)
        {
            long settle = BtDsi.AUTO_SETTLE_MS;
            BtDsi.autoReset();
            check(BtDsi.autoStep(0, true, false, 1000L) == BtDsi.AUTO_NONE, "btout: phone not connected -> no request");
            check(BtDsi.autoStep(0x10022, true, false, 2000L) == BtDsi.AUTO_NONE
                    && BtDsi.autoStep(0x10022, true, false, 2000L + settle - 1L) == BtDsi.AUTO_NONE,
                    "btout: just connected -> the phone gets the settle time to open iAP2 itself");
            check(BtDsi.autoStep(0x10022, true, false, 2000L + settle) == BtDsi.AUTO_REQUEST, "btout: up the settle time, no link -> one request");
            check(BtDsi.autoStep(0x10022, true, false, 60000L) == BtDsi.AUTO_NONE, "btout: once per Bluetooth connection");
            check(BtDsi.autoStep(0, true, false, 61000L) == BtDsi.AUTO_NONE && BtDsi.autoStep(0x2, true, false, 62000L) == BtDsi.AUTO_NONE
                    && BtDsi.autoStep(0x2, true, false, 62000L + settle) == BtDsi.AUTO_REQUEST, "btout: a new connection asks again");
            BtDsi.autoReset();
            check(BtDsi.autoStep(0x2, true, false, 0L) == BtDsi.AUTO_NONE && BtDsi.autoStep(0x2, true, true, 1000L) == BtDsi.AUTO_NONE
                    && BtDsi.autoStep(0x2, true, false, 30000L) == BtDsi.AUTO_NONE,
                    "btout: an iAP2 link during the connection settles it (the phone opened it, or a session ran)");
            BtDsi.autoReset();
            check(BtDsi.autoStep(0x2, false, false, 0L) == BtDsi.AUTO_NONE && BtDsi.autoStep(0x2, false, false, 9000L) == BtDsi.AUTO_NONE
                    && BtDsi.autoStep(0x2, true, false, 9500L) == BtDsi.AUTO_REQUEST, "btout: not allowed (cable, wcarhmi off) waits, then asks");
            BtDsi.autoReset();
            String saved = BtDsi.CONNECT_REQ;
            java.io.File rf = java.io.File.createTempFile("wcar_btconnect", ".req");
            rf.delete();
            BtDsi.CONNECT_REQ = rf.getPath();
            check(BtDsi.requestIap("02:00:5e:0e:1a:38", "test", quiet) && "02005E0E1A38\n".equals(WcarHmiBridge.readSmall(rf.getPath())),
                    "btout: the request is the BD_ADDR as 12 hex digits, display order (libbtiap co_read_request)");
            rf.delete();
            check(!BtDsi.requestIap("a0:52", "test", quiet) && !rf.exists(), "btout: a malformed address writes nothing");
            BtDsi.noout = true;
            check(!BtDsi.requestIap("02:00:5e:0e:1a:38", "test", quiet) && !rf.exists(), "btout: marker wcarhmi.nobtout writes nothing");
            BtDsi.noout = false;
            BtDsi.CONNECT_REQ = saved;
        }
        // ---------------- D-090: the phone's carrier for the cluster (iap2btd --comms file)
        {
            CommFeed.Comm cm1 = CommFeed.parse("proto=1\nseq=2\nlive=1\ncarrier=Circles\nsignal=4\nreg=4\nairplane=0\nversion=iap2btd-comm-1\n");
            check(cm1 != null && cm1.live && "Circles".equals(cm1.carrier) && cm1.signal == 4 && cm1.reg == 4 && !cm1.airplane
                    && CommFeed.signal(cm1) == 4, "comm: full snapshot parsed");
            check(CommFeed.parse("proto=1\nseq=2\nlive=1\ncarrier=Circles\nsignal=4\n") == null, "comm: no version line -> incomplete");
            CommFeed.Comm cm0 = CommFeed.parse("proto=1\nseq=1\nlive=0\ncarrier=\nsignal=-1\nreg=-1\nairplane=-1\nversion=iap2btd-comm-1\n");
            check(cm0 != null && !cm0.live && cm0.key().length() == 0, "comm: cleared snapshot -> no key (the stock state is cleared)");
            CommFeed.Comm cmS = CommFeed.parse("live=1\ncarrier=\nsignal=-1\nreg=4\nversion=x\n");
            check(cmS != null && !cmS.live, "comm: neither a name nor a signal yet -> not live");
            CommFeed.Comm cm2 = CommFeed.parse("live=1\ncarrier=Circles\nsignal=9\nreg=4\nairplane=1\nversion=x\n");
            check(cm2 != null && CommFeed.signal(cm2) == 0 && cm2.airplane && !cm1.key().equals(cm2.key()),
                    "comm: out-of-range signal -> 0; a changed field changes the key");
            check(CommFeed.parse(null) == null && CommFeed.parse("") == null, "comm: no file");
        }
        // ---------------- D-076: App-Connect tile song text
        check("Song \u2013 Band".equals(NowPlayingTile.text(" Song ", "Band")) && "Band".equals(NowPlayingTile.text("", "Band"))
                && "Song".equals(NowPlayingTile.text("Song", null)) && NowPlayingTile.text(" ", "") == null, "nptile: text forms");
        // ---------------- D-074 status cpbt=
        StatusV2 sb = StatusV2.parse(f("air", "R", 1, 1, 8, "", "cpbt=02:00:5e:0e:1a:38\n"));
        check(sb != null && sb.cpbt.equals("02:00:5e:0e:1a:38"), "StatusV2 parses cpbt=");
        StatusV2 sb2 = StatusV2.parse(f("air", "R", 1, 1, 8, "", "cpbt=a0:52;rm -rf\n"));
        check(sb2 != null && sb2.cpbt.length() == 0, "StatusV2: a malformed cpbt is dropped (only xx:xx:xx:xx:xx:xx goes on)");
        // ---------------- D-073 status ui= + the Now Playing file
        StatusV2 su = StatusV2.parse(f("air", "R", 1, 1, 8, "", "ui=7\n"));
        check(su != null && su.ui == 7, "StatusV2 parses ui=");
        NowPlayingFeed.Np npf = NowPlayingFeed.parse("proto=1\nseq=3\nlive=1\nstatus=play\nduration=1\nelapsed=2\napp=Music\n"
                + "title=Night Drive\nartist=Artist Y\nalbum=Album X\nversion=iap2btd-np-1\n");
        check(npf != null && npf.live && npf.title.equals("Night Drive") && npf.artist.equals("Artist Y") && npf.album.equals("Album X")
                && npf.status.equals("play"), "NowPlayingFeed parses the engine file");
        check(NowPlayingFeed.parse("proto=1\nlive=1\ntitle=half") == null, "NowPlayingFeed: a half-written file is ignored");
        NowPlayingFeed.Np nc0 = NowPlayingFeed.parse("proto=1\nseq=4\nlive=0\nstatus=-\ntitle=\nartist=\nalbum=\nversion=iap2btd-np-1\n");
        check(nc0 != null && !nc0.live, "NowPlayingFeed: live=0 = cleared");
        World nc = new World("P");
        nc.btStage = 2; nc.run(3); nc.airStage = 7; nc.media = true; nc.run(6);
        check(!nc.rec.calls.contains("ctx") && !nc.rec.calls.contains("enter") && !nc.rec.calls.contains("size"),
                "no canvas (and no canvas-size write) without the wcarhmi.canvas marker");
        // ---------------- producers vanish (uninstall / crash): close ours
        World gw = new World("P");
        gw.btStage = 3; gw.run(3); gw.btAlive = false; gw.armStage = 0; gw.run(3);
        check(gw.rec.calls.get(gw.rec.calls.size() - 1).equals("close"), "arm OFF + bt gone -> close");

        // ---------------- AslFeedbackSink: exact calls, allowed set only, gate re-check on the ASL thread
        final List<String> rec = new ArrayList<String>();
        final List<Runnable> q = new ArrayList<Runnable>();
        InvocationHandler h = new InvocationHandler() {
            public Object invoke(Object p, Method m, Object[] a) {
                if (m.getName().equals("enqueue")) { q.add((Runnable) a[0]); return null; }
                StringBuilder b = new StringBuilder(m.getName());
                if (a != null) for (Object o : a) b.append(':').append(o);
                rec.add(b.toString());
                Class<?> r = m.getReturnType();
                if (r == boolean.class) return Boolean.FALSE;
                if (r == int.class) return Integer.valueOf(0);
                return null;
            }
        };
        ServiceManager.aslPropertyManager = (ASLPropertyManager) Proxy.newProxyInstance(FeedbackTest.class.getClassLoader(), new Class[]{ASLPropertyManager.class}, h);
        ServiceManager.eventDispatcher = (SystemEventDispatcher) Proxy.newProxyInstance(FeedbackTest.class.getClassLoader(), new Class[]{SystemEventDispatcher.class}, h);
        ServiceManager.aslThreadSwitch = (ThreadSwitchingTarget) Proxy.newProxyInstance(FeedbackTest.class.getClassLoader(), new Class[]{ThreadSwitchingTarget.class}, h);
        final boolean[] idle = new boolean[]{true};
        AslFeedbackSink sink = new AslFeedbackSink(new Gate() { public boolean wiredIdle() { return idle[0]; } },
                new AslHmiSink.Log() { public void log(String x) { System.out.println("  log: " + x); } });
        sink.showConnecting("P - pairing"); sink.closeConnecting(); sink.showFailed(); sink.showDisconnected();
        sink.requestSmiContext(); sink.enterCanvas(); sink.leaveCanvas();
        check(rec.isEmpty() && q.size() == 7, "nothing written off the ASL thread (7 Runnables queued)");
        while (!q.isEmpty()) q.remove(0).run();
        List<String> want = Arrays.asList("valueChangedString:2910020:P - pairing", "valueChangedInteger:2910019:2",
                "createAndSubmitHMIEvent:2910004", "createAndSubmitHMIEvent:2910020", "createAndSubmitHMIEvent:2910007",
                "createAndSubmitHMIEvent:2910006", "createAndSubmitHMIEvent:2910012", "createAndSubmitHMIEvent:2910002",
                "createAndSubmitHMIEvent:2910013");
        check(rec.equals(want), "exact call list " + rec);
        Set<String> allowed = new HashSet<String>(want);
        allowed.remove("valueChangedString:2910020:P - pairing");
        boolean onlyAllowed = true;
        for (String c : rec) {
            if (c.startsWith("valueChangedString:2910020:")) continue;
            if (!allowed.contains(c)) onlyAllowed = false;
            if (c.contains(":2910018") || c.contains(":2910017") || c.contains(":2910016") || c.contains(":2910024")) onlyAllowed = false;
        }
        check(onlyAllowed, "NEVER list respected (no 2910016/17/18/24, no other events)");
        // D-074: 2910018/2910017 only through setActiveCarPlay, stock order, gate re-checked on the ASL thread
        rec.clear(); q.clear();
        sink.setActiveCarPlay(true, 0); sink.setActiveCarPlay(false, -1);
        check(rec.isEmpty() && q.size() == 2, "cp-active: queued for the ASL thread");
        while (!q.isEmpty()) q.remove(0).run();
        check(rec.equals(Arrays.asList("valueChangedInteger:2910018:2", "valueChangedInteger:2910017:0",
                "valueChangedInteger:2910017:-1", "valueChangedInteger:2910018:0")), "cp-active exact writes " + rec);
        rec.clear();
        idle[0] = false;
        sink.setActiveCarPlay(false, -1);
        while (!q.isEmpty()) q.remove(0).run();
        check(rec.isEmpty(), "cp-active: nothing written while the stock flow owns SMI");
        idle[0] = true;
        rec.clear(); idle[0] = false; sink.showFailed(); sink.closeConnecting(); while (!q.isEmpty()) q.remove(0).run();
        check(rec.isEmpty(), "gate re-checked on the ASL thread: wired -> nothing fired");
        // stage H2: the canvas-size list write and the geometry publish run on the ASL thread and never
        // touch an ASL property or fire an HMI event (on the host the stock services are absent: the
        // Runnables fail inside catch Throwable and log, which is the on-car failure mode too)
        rec.clear(); idle[0] = true;
        sink.setCanvasSize(); sink.publishGeometry();
        check(rec.isEmpty() && q.size() == 2, "H2: canvas size + geometry queued for the ASL thread, nothing off it");
        while (!q.isEmpty()) q.remove(0).run();
        check(rec.isEmpty(), "H2: no ASL property / HMI event from the canvas-size write or the geometry publish");

        System.out.println((fails == 0 ? "ALL PASS" : fails + " FAILED") + " (" + checks + " checks)");
        System.exit(fails == 0 ? 0 : 1);
    }

    static boolean gapOk(Rec r) {
        for (int i = 1; i < r.at.size(); i++) if (r.at.get(i) - r.at.get(i - 1) < FeedbackPolicy.MIN_ACTION_GAP_MS) return false;
        return true;
    }
}
