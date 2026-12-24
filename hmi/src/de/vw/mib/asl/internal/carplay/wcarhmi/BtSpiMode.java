package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.esolutions.fw.comm.agent.Agent;
import de.esolutions.fw.comm.asi.connectivity.bluetooth.BluetoothSmartphoneIntegrationReply;
import de.esolutions.fw.comm.asi.connectivity.bluetooth.impl.BluetoothSmartphoneIntegrationProxy;
import de.esolutions.fw.comm.core.IProxyListener;
import de.esolutions.fw.comm.core.Proxy;
import java.io.File;
import java.io.FileOutputStream;

/**
 * D-074: the car's Bluetooth in CarPlay mode for the duration of a wireless session, exactly as stock dio_manager does
 * for wired CarPlay. The phone sends disableBluetooth {deviceID} (wcard_v2 status cpbt=); dio_manager answers with
 * ASI asi.connectivity.bluetooth.BluetoothSmartphoneIntegration.updateSmartphoneMode(CARPLAY, {deviceID}) (instance 0,
 * the string as received; CDIOManager::handleSessionControl 0x15c190 -> updateMode 0x163278) and with NOTHING at
 * teardown (0x15ecf0). In that mode the bluetooth app disconnects and stops reconnecting phones and refuses HFP and
 * pairing (CBT_CTRL::updateSmartphoneMode 0x1f1a4c). Trial 28: without it iOS kept "VW BT 1464" (A2DP) as its audio
 * route and never opened a CarPlay audio stream.
 *
 * One worker thread drives the service to the wanted state (connectAsync, waitUntilAlive, then the one-way call), so
 * the bridge poll never blocks. NOTHING is only sent for a mode we set; a RAM marker (/dev/shmem) remembers that
 * across a stage-H restart so a crashed run still gives Bluetooth back. While stock (wired) CarPlay owns the HMI the
 * bridge does not ask for anything: dio_manager manages the mode then.
 *
 * D-075 (trial 29): the proxy stayed "unborn" for 12 s and the worker then stood down (the gate closed on our own
 * 2910018 = 2). The proxy now registers with the comm Agent before connectAsync, exactly as the stock
 * AsiBTDeviceEnummerator does, logs its state changes, and keeps trying for the whole session. While it is not alive
 * after FALLBACK_MS, BtDsi drops the phone's A2DP over DSI every FALLBACK_EVERY_MS (HFP stays for calls).
 *
 * D-077 (trial 30): the proxy stayed "unborn" for the whole 5-minute session again, and the fallback found nothing to
 * drop (wrong service bit, see BtDsi). The fallback now starts after the first failed ASI wait (FALLBACK_MS 3 s instead
 * of 9 s): stock dio_manager and LIVI both drop Bluetooth right after disableBluetooth.
 */
public final class BtSpiMode implements BluetoothSmartphoneIntegrationReply, IProxyListener, Runnable {
    static final int NOTHING = 0;        // de.esolutions.fw.comm.asi.connectivity.bluetooth.BluetoothSmartphoneMode
    static final int CARPLAY = 2;
    static final int INSTANCE = 0;       // dio_manager createProxy(0) (0x162870)
    static String MARKER = "/dev/shmem/wcar_btspi.on";
    static final long RETRY_MS = 3000L;
    static final long FALLBACK_MS = 3000L;         // D-077 (was 9 s): ASI not alive after one wait -> DSI drop
    static final long FALLBACK_EVERY_MS = 10000L;  // D-075: re-check (the stock phone ASL may reconnect A2DP)
    static boolean WORKER_ENABLED = true;          // host tests switch the worker thread (ASI proxy) off

    private static BtSpiMode inst;
    private BluetoothSmartphoneIntegrationProxy proxy;
    private Thread worker;
    private String want;                 // MAC to hold CARPLAY for, null = NOTHING wanted
    private String applied;              // MAC we set CARPLAY for (null = none of ours)
    private boolean dirty;
    private boolean recovered;
    private boolean markerChecked;
    private long wantSince = -1L;        // D-075: when the current CARPLAY target was first wanted
    private long lastFallback = -1L;
    private int lastProxyState = -1;
    private AslHmiSink.Log log;

    private BtSpiMode() {
    }

    static synchronized BtSpiMode get() {
        if (inst == null) {
            inst = new BtSpiMode();
        }
        return inst;
    }

    /** bridge poll: mac = the phone address to hold CarPlay mode for, null = give Bluetooth back (if we took it) */
    synchronized void want(String mac, AslHmiSink.Log l) {
        this.log = l;
        if (mac != null && mac.length() == 0) {
            mac = null;
        }
        if (this.worker == null) {
            // nothing to do and nothing left over: no thread, no proxy (checked once per HMI run)
            if (mac == null) {
                if (this.markerChecked) {
                    return;
                }
                this.markerChecked = true;
                if (readMarker() == null) {
                    return;
                }
            }
            if (WORKER_ENABLED) {
                this.worker = new Thread(this, "WcarHmi-btspi");
                this.worker.setDaemon(true);
                this.worker.start();
            }
        }
        if (same(mac, this.want)) {
            // D-078: the same target again (every 1 s bridge poll). The worker already has it; touching wantSince here
            // restarted the fallback clock each poll while the ASI call kept failing (dirty stays true), so the DSI
            // fallback never fired in trials 30 and 31
            return;
        }
        this.want = mac;
        this.dirty = true;
        this.wantSince = mac != null ? System.currentTimeMillis() : -1L;
        this.lastFallback = -1L;
        BtDsi.reset();
        this.notifyAll();
    }

    /** host test: when the current CARPLAY target was first wanted (-1 = none) */
    synchronized long wantSince() {
        return this.wantSince;
    }

    /** the stock (wired) flow took over: forget our mode without sending anything (dio_manager manages it now) */
    synchronized void yieldToStock() {
        if (this.applied != null) {
            say("btspi: wired CarPlay owns Bluetooth now - our CarPlay mode is left to dio_manager");
        }
        this.applied = null;
        this.want = null;
        this.dirty = false;
        marker(null);
    }

    public void run() {
        while (true) {
            String target;
            boolean recover;
            synchronized (this) {
                while (!this.dirty && this.recovered) {
                    try {
                        this.wait();
                    } catch (InterruptedException e) {
                        return;
                    }
                }
                target = this.want;
                recover = !this.recovered;
            }
            try {
                if (recover) {
                    String old = readMarker();
                    if (old != null && (target == null || !old.equals(target))) {
                        say("btspi: a previous stage-H run left CarPlay mode for " + WcarHmiBridge.red(old) + " - giving Bluetooth back");
                        if (call(NOTHING, old)) {
                            marker(null);
                        }
                    }
                    synchronized (this) {
                        this.recovered = true;
                    }
                }
                boolean done;
                String applied0;
                synchronized (this) {
                    applied0 = this.applied;
                }
                if (target != null && !target.equals(applied0)) {
                    marker(target);
                    done = call(CARPLAY, target);
                    if (done) {
                        synchronized (this) {
                            this.applied = target;
                        }
                        say("btspi: Bluetooth in CarPlay mode for " + WcarHmiBridge.red(target)
                                + " (updateSmartphoneMode CARPLAY: phone disconnected, no reconnect/HFP/pairing until NOTHING)");
                    }
                } else if (target == null && applied0 != null) {
                    done = call(NOTHING, applied0);
                    if (done) {
                        synchronized (this) {
                            this.applied = null;
                        }
                        marker(null);
                        say("btspi: Bluetooth given back (updateSmartphoneMode NOTHING)");
                    }
                } else {
                    done = true;
                }
                synchronized (this) {
                    if (done && same(target, this.want)) {
                        this.dirty = false;
                    }
                    if (!done) {
                        this.fallback(target);
                        this.wait(RETRY_MS);
                    }
                }
            } catch (Throwable t) {
                say("btspi: " + t);
                try {
                    Thread.sleep(RETRY_MS);
                } catch (InterruptedException e) {
                    return;
                }
            }
        }
    }

    /** worker thread only: connect (once) and send one one-way updateSmartphoneMode */
    private boolean call(int mode, String mac) {
        try {
            if (this.proxy == null) {
                this.proxy = new BluetoothSmartphoneIntegrationProxy(INSTANCE, this);
                try {
                    // D-075: the stock order (AsiBTDeviceEnummerator): Agent listener first, then connectAsync
                    Agent.getAgent().registerProxyListener(this.proxy.getProxy(), this);
                } catch (Throwable t) {
                    say("btspi: registerProxyListener failed: " + t);
                }
                this.proxy.getProxy().connectAsync();
                say("btspi: ASI BluetoothSmartphoneIntegration proxy (instance " + INSTANCE + ") connecting");
            }
            Proxy c = this.proxy.getProxy();
            if (!c.isAlive() && !c.waitUntilAlive(3000L)) {
                say("btspi: service not reachable yet (" + c.getStateString() + " " + c.getErrorString() + ") - retrying");
                return false;
            }
            this.proxy.updateSmartphoneMode(mode, new String[]{mac});
            return true;
        } catch (Throwable t) {
            say("btspi: updateSmartphoneMode(" + mode + ") failed: " + t);
            return false;
        }
    }

    /** D-075, worker thread inside the monitor: CARPLAY wanted but the ASI service is not alive - drop A2DP over DSI */
    private void fallback(String target) {
        long now = System.currentTimeMillis();
        if (target == null || this.wantSince < 0L || now - this.wantSince < FALLBACK_MS
                || (this.lastFallback >= 0L && now - this.lastFallback < FALLBACK_EVERY_MS && now >= this.lastFallback)) {
            return;
        }
        this.lastFallback = now;
        final AslHmiSink.Log l = this.log;
        BtDsi.check(target, l != null ? l : new AslHmiSink.Log() {
            public void log(String s) {
                WcarHmiBridge.log(s);
            }
        });
    }

    /** D-075: IProxyListener - the comm Agent's view of the proxy (change-only log) */
    public void proxyStateChanged(Proxy p, int state) {
        synchronized (this) {
            if (state == this.lastProxyState) {
                return;
            }
            this.lastProxyState = state;
            this.dirty = true;               // a service that just came alive gets the pending call at once
            this.notifyAll();
        }
        try {
            say("btspi: proxy state " + state + " (" + p.getStateString() + " " + p.getErrorString() + ")");
        } catch (Throwable t) {
            say("btspi: proxy state " + state);
        }
    }

    private static boolean same(String a, String b) {
        return a == null ? b == null : a.equals(b);
    }

    static String readMarker() {
        String s = WcarHmiBridge.readSmall(MARKER);
        if (s == null) {
            return null;
        }
        s = s.trim();
        return StatusV2.macOrEmpty(s).length() == 0 ? null : s;
    }

    static void marker(String mac) {
        try {
            File f = new File(MARKER);
            if (mac == null) {
                f.delete();
                return;
            }
            FileOutputStream out = new FileOutputStream(f);
            out.write((mac + "\n").getBytes("UTF-8"));
            out.close();
        } catch (Throwable t) {
            // RAM marker only: losing it costs the crash recovery, never the session
        }
    }

    private void say(String s) {
        AslHmiSink.Log l = this.log;
        if (l != null) {
            l.log(s);
        } else {
            WcarHmiBridge.log(s);
        }
    }

    // ---- BluetoothSmartphoneIntegrationReply: nothing we ask for has a reply; the stock indications are ignored
    public void responseLocalBluetoothAddress(String a) {
    }

    public void updateSpiBtState(int s) {
    }

    public void responsePrepareConnect(String a, boolean p1, boolean p2) {
    }

    public void reportSharedSecret(String a, String s) {
    }

    public void reportParingSuccess(String a, boolean ok) {
    }

    public void reportConnectionEstablished(String a, boolean ok) {
    }
}
