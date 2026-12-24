package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * D-100: whether the cluster is told which radio list its arrow keys should use (PreferredList). On with wcarhmi.on;
 * opt-out marker wcarhmi.nopresets = the car's own answer ("no list preferred").
 */
public final class RadioKeys {
    static String[] NOPRESETS = new String[]{"/fs/sda0/wcarhmi.nopresets", WcarHmiBridge.APP + "wcarhmi.nopresets"};
    public static final int NONE = 0, STATIONS = 1, PRESETS = 2;

    private RadioKeys() {
    }

    /** component 1 = the radio is playing; scope = the car's radio setting for the arrow keys, 0 presets, 1 station list */
    public static int list(int component, int scope) {
        if (component != 1 || !WcarHmiBridge.anyExists(WcarHmiBridge.ON) || WcarHmiBridge.anyExists(WcarHmiBridge.OFF)
                || WcarHmiBridge.anyExists(NOPRESETS)) {
            return NONE;
        }
        return scope == 0 ? PRESETS : scope == 1 ? STATIONS : NONE;
    }
}
