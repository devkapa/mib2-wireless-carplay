import de.vw.mib.asl.ASLPropertyManager;
import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.asl.internal.carplay.wcarhmi.AslFeedbackSink;
import de.vw.mib.asl.internal.carplay.wcarhmi.AslHmiSink;
import de.vw.mib.asl.internal.carplay.wcarhmi.Gate;
import de.vw.mib.asl.internal.carplay.wcarhmi.StockGate;
import de.vw.mib.event.dispatcher.SystemEventDispatcher;
import de.vw.mib.genericevents.ThreadSwitchingTarget;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.List;

/**
 * Host harness (JDK 8 runtime, base.jar on the classpath): the adapter behaviours that are unique to the
 * real framework plumbing - the not-ready skip, the ASL-thread queue, the gate re-check - plus StockGate
 * fail-closed on a host with no framework singletons. The v2 policy/merge/parser behaviours live in
 * FeedbackTest; the poller thread in BridgeTest.
 */
public class HostHarness {
    static int fails;
    static void check(boolean ok, String what) {
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) fails++;
    }

    static class FlagGate implements Gate {
        boolean idle = true;
        public boolean wiredIdle() { return idle; }
    }

    public static void main(String[] a) throws Exception {
        // ---- adapter: services not ready -> skipped, no exception, nothing enqueued
        final List<String> rec = new ArrayList<String>();
        final List<Runnable> aslQueue = new ArrayList<Runnable>();
        AslHmiSink.Log log = new AslHmiSink.Log() { public void log(String x) { System.out.println("  log: " + x); } };
        FlagGate g3 = new FlagGate();
        AslFeedbackSink sink = new AslFeedbackSink(g3, log);
        ServiceManager.aslPropertyManager = null;
        ServiceManager.eventDispatcher = null;
        ServiceManager.aslThreadSwitch = null;
        sink.showConnecting("x");
        sink.showFailed();
        check(rec.isEmpty() && aslQueue.isEmpty(), "ServiceManager not ready -> skipped, no exception");

        InvocationHandler h = new InvocationHandler() {
            public Object invoke(Object proxy, Method m, Object[] args) {
                if (m.getName().equals("enqueue")) { aslQueue.add((Runnable) args[0]); return null; }
                StringBuilder b = new StringBuilder(m.getName());
                if (args != null) for (Object o : args) b.append(':').append(o);
                rec.add(b.toString());
                Class<?> r = m.getReturnType();
                if (r == boolean.class) return Boolean.FALSE;
                if (r == int.class) return Integer.valueOf(0);
                return null;
            }
        };
        ServiceManager.aslPropertyManager = (ASLPropertyManager) Proxy.newProxyInstance(HostHarness.class.getClassLoader(), new Class[]{ASLPropertyManager.class}, h);
        ServiceManager.eventDispatcher = (SystemEventDispatcher) Proxy.newProxyInstance(HostHarness.class.getClassLoader(), new Class[]{SystemEventDispatcher.class}, h);
        ServiceManager.aslThreadSwitch = (ThreadSwitchingTarget) Proxy.newProxyInstance(HostHarness.class.getClassLoader(), new Class[]{ThreadSwitchingTarget.class}, h);
        sink.showConnecting("Sam's iPhone (wireless)");
        check(rec.isEmpty() && aslQueue.size() == 1, "nothing written off-thread; one Runnable enqueued");
        aslQueue.remove(0).run();
        check(rec.size() == 3
                && rec.get(0).equals("valueChangedString:2910020:Sam's iPhone (wireless)")
                && rec.get(1).equals("valueChangedInteger:2910019:2")
                && rec.get(2).equals("createAndSubmitHMIEvent:2910004"), "stock order: 2910020, 2910019=2, event 2910004  " + rec);
        rec.clear(); sink.closeConnecting(); aslQueue.remove(0).run();
        check(rec.size() == 1 && rec.get(0).equals("createAndSubmitHMIEvent:2910020"), "close = event 2910020 only  " + rec);
        rec.clear(); g3.idle = false; sink.closeConnecting(); aslQueue.remove(0).run();
        check(rec.isEmpty(), "close re-checks the gate on the ASL thread (wired owns popup)");

        // ---- StockGate: no framework singletons on the host -> fail closed, reason recorded, no throw
        StockGate sg = new StockGate();
        boolean closed = false;
        try {
            closed = !sg.wiredIdle();
        } catch (Throwable t) {
            closed = true;
        }
        check(closed, "StockGate fails closed on a bare host (" + sg.reason() + ")");
        boolean ctxFalse = false;
        try {
            ctxFalse = !sg.smiContextActive();
        } catch (Throwable t) {
            ctxFalse = true;
        }
        check(ctxFalse, "StockGate.smiContextActive fails closed on a bare host (" + sg.smiContextReason() + ")");
        System.out.println(fails == 0 ? "ALL PASS" : (fails + " FAILED"));
        System.exit(fails == 0 ? 0 : 1);
    }
}
