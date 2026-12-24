package de.vw.mib.asl.internal.carplay.wcarhmi;

import de.vw.mib.bap.mqbab2.audiosd.functions.PreferredList;
import de.vw.mib.bap.mqbab2.common.api.radio.RadioService;
import de.vw.mib.bap.mqbab2.common.api.sound.SoundService;
import de.vw.mib.bap.mqbab2.common.api.stages.BAPStageContext;
import de.vw.mib.bap.mqbab2.common.api.tvtuner.TvTunerService;
import de.vw.mib.bap.mqbab2.generated.audiosd.serializer.PreferredList_Status;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;

/** Drives the PreferredList found on its class path (ours or the stock one) and writes down everything it does. */
public class PresetProbe extends PreferredList implements InvocationHandler {
    final StringBuffer t = new StringBuffer();
    int component, scope;

    Object fake(Class c) {
        return Proxy.newProxyInstance(PresetProbe.class.getClassLoader(), new Class[]{c}, this);
    }

    public Object invoke(Object p, Method m, Object[] a) throws Throwable {
        String n = m.getName();
        if (n.equals("getCurrentAudioComponent")) return new Integer(component);
        if (n.equals("getScopeOfArrowKeyMode")) return new Integer(scope);
        if (n.equals("dequeueBAPEntity")) return ((Class) a[1]).newInstance();
        if (n.equals("getPropertyListener") || n.equals("getArrayListener")) return fake(m.getReturnType());
        t.append(n);
        for (int i = 0; a != null && i < a.length; i++) {
            Object x = a[i];
            t.append(' ');
            if (x instanceof int[]) for (int k = 0; k < ((int[]) x).length; k++) t.append(((int[]) x)[k]).append(',');
            else if (x instanceof PreferredList_Status) t.append("list=").append(((PreferredList_Status) x).list);
            else t.append(x == this ? "this" : String.valueOf(x));
        }
        t.append('\n');
        return m.getReturnType() == Boolean.TYPE ? Boolean.TRUE : null;
    }

    protected RadioService getRadioService() { return (RadioService) fake(RadioService.class); }
    protected SoundService getSoundService() { return (SoundService) fake(SoundService.class); }
    protected TvTunerService getTvTunerService() { return (TvTunerService) fake(TvTunerService.class); }

    public static String run(int component, int scope) throws Exception {
        PresetProbe p = new PresetProbe();
        p.component = component;
        p.scope = scope;
        p.setDelegate((BAPStageContext) p.fake(BAPStageContext.class));
        int list = ((PreferredList_Status) p.init(null)).list;
        p.t.append("id ").append(p.getFunctionId()).append(" init list=").append(list).append('\n');
        p.process(-1);
        p.updateRadioData(null, 1412);
        p.updateSoundData(null, 1470);
        p.updateTvTunerData(null, 2662);
        Method[] m = de.vw.mib.bap.functions.Property.class.getMethods();
        java.util.Arrays.sort(m, new java.util.Comparator() {
            public int compare(Object a, Object b) { return a.toString().compareTo(b.toString()); }
        });
        for (int i = 0; i < m.length; i++) {
            Class[] c = m[i].getParameterTypes();
            if (m[i].getName().equals("setDelegate")) continue;
            Object[] a = new Object[c.length];
            for (int k = 0; k < c.length; k++) a[k] = c[k] == Integer.TYPE ? (Object) new Integer(1) : c[k] == Boolean.TYPE ? (Object) Boolean.TRUE : c[k].isInterface() ? p.fake(c[k]) : null;
            p.t.append("> ").append(m[i].getName()).append('\n');
            m[i].invoke(p, a);
        }
        return p.t.toString();
    }
}
