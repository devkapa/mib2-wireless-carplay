import java.io.*;
import java.lang.reflect.*;
import java.net.*;
import java.util.*;

/** D-107: the shadow AccessImpl answers like the stock class for every coding/adaptation id on random data; coding id 101
 *  alone follows the owner's choice. usage: AccessCompare <base.jar> <our classes> <scratch dir> */
public class AccessCompare {
    static final String PKG = "de.vw.mib.asl.framework.internal.diagnosis.variant.high2.";
    static String call(Object o, Method m, int id) {
        try {
            Object r = m.invoke(o, new Object[]{new Integer(id)});
            return r instanceof byte[] ? Arrays.toString((byte[]) r) : String.valueOf(r);
        } catch (InvocationTargetException e) {
            Throwable t = e.getTargetException();
            return t instanceof NullPointerException ? "logger" : t.getClass().getName() + t.getMessage();
        } catch (Exception e) {
            return "" + e;
        }
    }
    public static void main(String[] a) throws Exception {
        URL base = new File(a[0]).toURI().toURL(), ours = new File(a[1]).toURI().toURL();
        ClassLoader boot = ClassLoader.getSystemClassLoader().getParent();
        ClassLoader stock = new URLClassLoader(new URL[]{base}, boot), mine = new URLClassLoader(new URL[]{ours, base}, boot);
        File choice = new File(a[2], "wcar_nonotice");
        choice.delete();
        Field f = mine.loadClass("de.vw.mib.asl.internal.carplay.wcarhmi.SafetyNotice").getDeclaredField("FILE");
        f.setAccessible(true);
        f.set(null, choice.getPath());
        String[] cls = {"CodingImpl", "AdaptationImpl", "CarFuncAdapImpl"};
        int[] len = {25, 0, 0};
        String[] get = {"getBoolean", "getValue", "getByteArray"};
        Random r = new Random(107);
        long n = 0, answers = 0;
        for (int c = 0; c < cls.length; c++) {
            Constructor cs = stock.loadClass(PKG + cls[c]).getConstructors()[0], cm = mine.loadClass(PKG + cls[c]).getConstructors()[0];
            for (int round = 0; round < 60; round++) {
                byte[] d = new byte[len[c] > 0 ? len[c] : 1 + r.nextInt(64)];
                r.nextBytes(d);
                Object s, m;
                try {
                    s = cs.newInstance(new Object[]{d}); m = cm.newInstance(new Object[]{d});
                } catch (Exception e) {
                    continue;                     // a length this class refuses through the (absent) logger
                }
                for (int g = 0; g < get.length; g++) {
                    Method ms = s.getClass().getMethod(get[g], new Class[]{int.class}), mm = m.getClass().getMethod(get[g], new Class[]{int.class});
                    for (int id = 0; id < 1400; id++) {
                        String x = call(s, ms, id), y = call(m, mm, id);
                        n++;
                        if (!x.equals("logger")) answers++;
                        if (!x.equals(y)) {
                            System.out.println("FAIL " + cls[c] + "." + get[g] + "(" + id + "): stock " + x + ", ours " + y);
                            System.exit(1);
                        }
                    }
                }
            }
        }
        // the owner's choice: only coding id 101, only when the file is there
        byte[] d = new byte[25];
        Arrays.fill(d, (byte) 0xff);
        Object m = mine.loadClass(PKG + "CodingImpl").getConstructors()[0].newInstance(new Object[]{d});
        Method b = m.getClass().getMethod("getBoolean", new Class[]{int.class});
        String on = call(m, b, 101), other = call(m, b, 100);
        new FileOutputStream(choice).close();
        String off = call(m, b, 101), other2 = call(m, b, 100);
        choice.delete();
        if (!on.equals("true") || !off.equals("false") || !other.equals(other2)) {
            System.out.println("FAIL choice: on " + on + " off " + off + " other " + other + "/" + other2);
            System.exit(1);
        }
        System.out.println("AccessCompare: ALL PASS (" + n + " reads, " + answers + " with a value, stock = ours; id 101 follows the choice)");
    }
}
