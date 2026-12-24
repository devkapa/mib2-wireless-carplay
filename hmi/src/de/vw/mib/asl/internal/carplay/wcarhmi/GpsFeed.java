package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.asl.framework.api.dsiproxy.DSIProxy;
import de.vw.mib.asl.framework.api.dsiproxy.DSIProxyFactory;
import de.vw.mib.asl.framework.internal.framework.ServiceManager;
import de.vw.mib.genericevents.Target;
import de.vw.mib.genericevents.ThreadSwitchingTarget;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import org.dsi.ifc.base.DSIListener;
import org.dsi.ifc.navigation.DSINavigation;
import org.dsi.ifc.navigation.DSINavigationListener;
import org.dsi.ifc.navigation.PosPosition;

/**
 * D-079: the car's position for the phone (better Apple Maps / Waze fixes in tunnels and poor reception), as stock
 * wired CarPlay sends NMEA over iAP2. Stage H listens passively to DSINavigation attribute 28 SoPosPosition (the same
 * positioner the stock map uses; nothing is requested or changed) and, while our wireless session is up, writes the raw
 * fix to /dev/shmem/wcar_gps.txt (proto=1, seq, fix, lat_e7, lon_e7, sats, hdop_x10, version); the tunnel iap2btd turns
 * it into $GPGGA/$GPRMC with the phone's own UTC time (DeviceTimeUpdate) when the phone subscribes (FFFA). The file is
 * deleted when the session ends. Positions are never logged (counts only).
 * FACT-ARTIFACT: PosPosition.latitude/longitude in units of 360/2^32 degrees (NaviHelper.dsiToDegMinSec divides by
 * 1.1930464E7); state GPSSTATE_* 0 no fix, 1 2D, 2 3D. INFERENCE: reliability != 0 without a GPS fix = dead reckoning
 * (sent as fix quality 6, as the stock wired NMEA does in tunnels). The DSINavigationListener has ~175 methods: a
 * java.lang.reflect.Proxy (in the exact lsd.jxe class set) handles the one we need. Opt-out marker wcarhmi.nogps.
 *
 * D-082 (trial 34): the phone used this position (the map was right) but Waze showed no speed, because the NMEA
 * carried none. Now speed_cms (cm/s) comes from successive fixes - distance over time, so no unit of
 * PosPosition.speed is assumed (no stock Java reads that field) - and course_cdeg from PosPosition.directionAngle,
 * which is in degrees (FACT-ARTIFACT: NaviHelper.calculateHeadingValue(directionAngle, 11.25) rounds it to 11.25-degree
 * compass sectors for the BAP compass). The raw speed field is logged next to the computed speed once a minute so its
 * unit can be pinned later. Speeds below 0.5 m/s are reported as 0 (fix jitter when stopped).
 *
 * D-083 (trial 35): Waze showed a speed that jumped by up to 20 km/h. The differenced speed times each fix by its arrival
 * on the HMI (delivery jitter on a ~1 s interval goes straight into the speed). PosPosition.speed is cm/s
 * (FACT-ARTIFACT, trial 35: 19 moving samples, field = 27.73 x our km/h vs 27.78 for cm/s, each one a whole km/h), the
 * steady navigation speed stock CarPlay sends. speed_cms is now that field; the differenced speed is only a fallback
 * while the car has never reported a non-zero speed and the positions show movement, and is logged next to it.
 */
final class GpsFeed implements InvocationHandler {
    static String PATH = "/dev/shmem/wcar_gps.txt";
    static final int ATTR_SOPOSPOSITION = 28;
    static final long MIN_GAP_MS = 900L;
    static final int CAR_SPEED_MAX_CMS = 10000;      // D-083: 360 km/h; above = not a speed
    static final int FALLBACK_MOVING_CMS = 200;      // D-083: 7.2 km/h from positions = moving while the field says 0

    private static GpsFeed inst;
    private volatile boolean active;
    private boolean subscribed, triedSubscribe;
    private long lastWrite = -1000000L, lastLog = -1000000L;
    private int seq, writes, nofix;
    private long prevLat, prevLon, prevT = -1L;    // D-082: the previous written fix (1e-7 degrees, ms)
    private int lastSpeed = -1;                      // cm/s, -1 = unknown
    private int rawSpeed;
    private int calcSpeed = -1;                      // D-083: the differenced speed (cm/s), logged next to the car's
    private boolean carSpeedSeen, fallbackSaid;      // D-083: the car reported a non-zero speed / fallback logged once
    private AslHmiSink.Log log;

    private GpsFeed() {
    }

    static synchronized GpsFeed get() {
        if (inst == null) {
            inst = new GpsFeed();
        }
        return inst;
    }

    /** poller: on = our session up and the feature on; the first on subscribes (ASL thread), off deletes the file */
    void tick(boolean on, AslHmiSink.Log l) {
        this.log = l;
        if (on == this.active) {
            return;
        }
        this.active = on;
        if (!on) {
            WcarHmiBridge.deleteQuietly(PATH);
            this.say("gps: session over - position file removed (" + this.writes + " fixes written, " + this.nofix + " without a fix)");
            return;
        }
        if (!this.triedSubscribe) {
            this.triedSubscribe = true;
            ThreadSwitchingTarget ts = ServiceManager.aslThreadSwitch;
            if (ts == null) {
                return;
            }
            try {
                ts.enqueue(new Runnable() {
                    public void run() {
                        GpsFeed.this.subscribe();
                    }
                });
            } catch (Throwable t) {
                // never into the poller
            }
        }
    }

    private void subscribe() {
        try {
            Object t = StockGate.smiTarget();
            if (!(t instanceof Target)) {
                this.say("gps: no SMI target yet - position not available");
                this.triedSubscribe = false;
                return;
            }
            DSIProxy proxy = DSIProxyFactory.getDSIProxyAPI().getDSIProxy();
            DSINavigation dsi = (DSINavigation) proxy.getService((Target) t, DSINavigation.class);
            if (dsi == null) {
                this.say("gps: DSINavigation not available");
                return;
            }
            DSIListener l = (DSIListener) Proxy.newProxyInstance(DSINavigationListener.class.getClassLoader(),
                    new Class[]{DSINavigationListener.class}, this);
            proxy.addResponseListener((Target) t, DSINavigationListener.class, l);
            dsi.setNotification(new int[]{ATTR_SOPOSPOSITION}, l);
            this.subscribed = true;
            this.say("gps: listening to the car's position (DSINavigation SoPosPosition, read-only)");
        } catch (Throwable e) {
            this.say("gps: subscribe failed: " + e);
        }
    }

    /** the DSINavigationListener proxy: only updateSoPosPosition(PosPosition, int) is used */
    public Object invoke(Object proxy, Method m, Object[] args) {
        String n = m.getName();
        if (n.equals("hashCode")) {
            return new Integer(System.identityHashCode(proxy));
        }
        if (n.equals("equals")) {
            return args != null && args.length == 1 && args[0] == proxy ? Boolean.TRUE : Boolean.FALSE;
        }
        if (n.equals("toString")) {
            return "WcarHmi-GpsFeed";
        }
        if (n.equals("updateSoPosPosition") && args != null && args.length == 2 && args[0] instanceof PosPosition
                && args[1] instanceof Integer) {
            try {
                this.position((PosPosition) args[0], ((Integer) args[1]).intValue(), System.currentTimeMillis());
            } catch (Throwable t) {
                // a position must never disturb the stock dispatcher
            }
        }
        return null;
    }

    /** one position update (DSI thread, or a host test) */
    void position(PosPosition p, int valid, long now) {
        if (!this.active || p == null || valid != 1) {
            return;
        }
        if (now - this.lastWrite < MIN_GAP_MS && now >= this.lastWrite) {
            return;
        }
        long lat = latE7(p), lon = lonE7(p);
        int calc = -1;
        if (this.prevT >= 0L) {
            calc = speedCms(this.prevLat, this.prevLon, this.prevT, lat, lon, now);
            if (calc >= 0 && this.calcSpeed >= 0) {
                calc = (calc + this.calcSpeed + 1) / 2;  // two-fix average against GPS jitter
            }
            if (calc >= 0 && calc < 50) {
                calc = 0;
            }
        }
        if (p.speed > 0 && p.speed <= CAR_SPEED_MAX_CMS) {
            this.carSpeedSeen = true;
        }
        int spd = chooseSpeed(p.speed, this.carSpeedSeen, calc);
        if (spd >= 0 && spd == calc && !this.carSpeedSeen && calc >= FALLBACK_MOVING_CMS && !this.fallbackSaid) {
            this.fallbackSaid = true;
            this.say("gps: the car's speed field stays " + p.speed + " while moving - speed from successive fixes instead");
        }
        int crs = p.directionAngle >= 0 && p.directionAngle < 360 ? p.directionAngle * 100 : -1;
        String text = text(p, this.seq + 1, spd, crs);
        if (text == null) {
            this.nofix++;
            return;
        }
        this.prevLat = lat;
        this.prevLon = lon;
        this.prevT = now;
        this.lastSpeed = spd;
        this.calcSpeed = calc;
        this.rawSpeed = p.speed;
        this.lastWrite = now;
        if (WcarHmiBridge.writeSmall(PATH, text)) {
            this.seq++;
            this.writes++;
        }
        if (now - this.lastLog >= 60000L || now < this.lastLog) {
            this.lastLog = now;
            this.say("gps: " + this.writes + " fixes written (" + this.nofix + " without a fix) - positions are never logged; speed "
                    + (this.lastSpeed >= 0 ? (this.lastSpeed * 36 / 1000) + " km/h" : "unknown") + " (car speed field " + this.rawSpeed
                    + " cm/s; from positions " + (this.calcSpeed >= 0 ? (this.calcSpeed * 36 / 1000) + " km/h" : "unknown") + ")");
        }
    }

    static long latE7(PosPosition p) {
        return ((long) p.latitude * 3600000000L) >> 32;          // 360/2^32 degree units -> 1e-7 degrees
    }

    static long lonE7(PosPosition p) {
        return ((long) p.longitude * 3600000000L) >> 32;
    }

    /**
     * D-083: the speed sent to the phone (cm/s, -1 = unknown): the car's own field when plausible; 0 from the car means
     * stopped once it has reported a speed, or while the positions show no movement; otherwise the differenced speed
     * (pure, host-tested)
     */
    static int chooseSpeed(int carField, boolean carSeen, int computed) {
        if (carField > 0 && carField <= CAR_SPEED_MAX_CMS) {
            return carField;
        }
        if (carField == 0 && (carSeen || computed < FALLBACK_MOVING_CMS)) {
            return 0;
        }
        return computed;
    }

    /** D-082: ground speed in cm/s between two fixes (1e-7 degrees, ms), or -1 without a usable interval (pure) */
    static int speedCms(long lat0, long lon0, long t0, long lat1, long lon1, long t1) {
        long dt = t1 - t0;
        if (dt < 500L || dt > 5000L) {
            return -1;
        }
        double mPerE7 = 6371000.0 * Math.PI / 180.0 / 1.0e7;         // metres per 1e-7 degree of latitude
        double dy = (lat1 - lat0) * mPerE7;
        double dx = (lon1 - lon0) * mPerE7 * Math.cos((lat0 + lat1) / 2.0 * 1.0e-7 * Math.PI / 180.0);
        double v = Math.sqrt(dx * dx + dy * dy) / (dt / 1000.0);    // m/s
        if (v > 100.0) {
            return -1;                                               // a jump, not driving
        }
        return (int) (v * 100.0 + 0.5);
    }

    /** the file text for a position, or null without a usable fix (pure, host-tested) */
    static String text(PosPosition p, int seq) {
        return text(p, seq, -1, -1);
    }

    /** D-082: with speed (cm/s) and course (0.01 degree); -1 = unknown, left out (pure, host-tested) */
    static String text(PosPosition p, int seq, int speedCms, int courseCdeg) {
        int fix = p.state == 1 || p.state == 2 ? 1 : p.reliability != 0 ? 6 : 0;
        if (fix == 0) {
            return null;
        }
        long lat = latE7(p);
        long lon = lonE7(p);
        if (lat < -900000000L || lat > 900000000L || lon < -1800000000L || lon > 1800000000L) {
            return null;
        }
        int hdop = p.hdop > 0.0 && p.hdop < 99.0 ? (int) (p.hdop * 10.0 + 0.5) : 0;
        int sats = p.usedSatellites >= 0 && p.usedSatellites < 100 ? p.usedSatellites : 0;
        return "proto=1\nseq=" + seq + "\nfix=" + fix + "\nlat_e7=" + lat + "\nlon_e7=" + lon + "\nsats=" + sats
                + "\nhdop_x10=" + hdop + (speedCms >= 0 ? "\nspeed_cms=" + speedCms : "")
                + (courseCdeg >= 0 && courseCdeg < 36000 ? "\ncourse_cdeg=" + courseCdeg : "") + "\nversion=1\n";
    }

    boolean isSubscribed() {
        return this.subscribed;
    }

    private void say(String s) {
        AslHmiSink.Log l = this.log;
        if (l != null) {
            l.log(s);
        } else {
            WcarHmiBridge.log(s);
        }
    }
}
