package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * D-069 audio focus for the non-entertainment CarPlay sound connections (pure, host-tested in AudioFocusTest).
 * One instance per connection set; AudioFocus steps them on the CarPlay task thread.
 *
 * Stock mapping (K = work/decompiled/k4525-exact/src, CarPlayAudiohandling.handleAudioSourceChange :86-189 and
 * DSIHandler :83-89), and how stage H mirrors it while no dio_manager session exists:
 *   ALT  (AirPlay stream 101, nav prompts)  stock duckAudio/unduckAudio -> setAudioConnection(155, true) /
 *        releaseAudioConnection(155, true). Answer path for 155 has no DSI call (ASLHandler.java:108,133: 154/155
 *        excluded; release answer -> takeMainAudio returns while !isConnected). Mirrored with the SAME stock calls.
 *   ALERT (main type alert)  setAudioConnection(ringtoneConnection) / release. Non-pair channel: its answer calls
 *        DSI only when isConnected() (ASLHandler.java:108-116). Mirrored with the same stock calls, unless the
 *        ringtone connection is 151 (then it pairs with 163 -> handled like TEL).
 *   TEL  (main type telephony) 151 + 163, SPEECH (speechRecognition) 152 + 153: stock sets both connections of the
 *        pair through setAudioConnection, but the pair-completion answer calls DSICarplay.responseUpdateMainAudioType
 *        WITHOUT an isConnected() guard (ASLHandler.java:93-104, 118-131) - a DSI call into the idle dio_manager.
 *        Stock speech also forces the speech applicant ACTIVE (SDS state). So stage H sends the identical sound
 *        events itself from its own target (ev 4000002 / 4000004 with the channel in int 0, as
 *        CarPlayAudiohandling.java:53-84) and keeps the stock CarPlay bookkeeping untouched: no DSI, no SDS state.
 * Release: when the daemon reports the type gone for longer than releaseAfterMs, when the session/gate goes away,
 * or immediately when a wired CarPlay session connects (stock-managed sets are then forgotten - the stock target
 * owns them; our directly-set sets are released so stock can set them cleanly).
 */
public final class AudioChannelPolicy {
    public static final int NONE = 0;
    public static final int SET = 1;
    public static final int RELEASE = 2;
    public static final int FORGET = 3;

    public final String name;
    public final int[] channels;
    public final boolean viaStock;     // true: CarPlayAudiohandling set/release; false: own ev 4000002/4000004
    private final long releaseAfterMs;
    private long lastWantAt = -1L;
    private boolean held;

    public AudioChannelPolicy(String name, int[] channels, boolean viaStock, long releaseAfterMs) {
        this.name = name;
        this.channels = channels;
        this.viaStock = viaStock;
        this.releaseAfterMs = releaseAfterMs;
    }

    /**
     * @param enabled        wcarhmi.on, no wcarhmi.noaudio, stage >= 7, gate idle
     * @param want           the daemon reports PCM of this kind now
     * @param stockConnected a wired CarPlay session is up (stock owns every CarPlay connection)
     * @param stockBusy      stock-managed set only: the stock status of the channel is not 0 (not ours to set)
     */
    public int step(boolean enabled, boolean want, boolean stockConnected, boolean stockBusy, long now) {
        if (stockConnected) {
            if (this.held) {
                this.held = false;
                this.lastWantAt = -1L;
                return this.viaStock ? FORGET : RELEASE;
            }
            return NONE;
        }
        if (enabled && want) {
            this.lastWantAt = now;
            if (!this.held && !(this.viaStock && stockBusy)) {
                this.held = true;
                return SET;
            }
            return NONE;
        }
        if (this.held && (!enabled || this.lastWantAt < 0L || now - this.lastWantAt > this.releaseAfterMs
                || now < this.lastWantAt)) {
            this.held = false;
            this.lastWantAt = -1L;
            return RELEASE;
        }
        return NONE;
    }

    public boolean isHeld() {
        return this.held;
    }

    public static String actionName(int a) {
        return a == SET ? "SET" : a == RELEASE ? "RELEASE" : a == FORGET ? "FORGET" : "NONE";
    }
}
