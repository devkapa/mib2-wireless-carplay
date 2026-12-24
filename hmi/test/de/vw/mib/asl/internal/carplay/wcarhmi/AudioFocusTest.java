package de.vw.mib.asl.internal.carplay.wcarhmi;

/** D-069: status audio=/atype= parsing and the audio-focus policy (desire on the poll thread, decide on the CarPlay thread). */
public class AudioFocusTest {
    static int fails;

    static void check(boolean ok, String what) {
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) fails++;
    }

    static AudioFocusPolicy.Stock stock(boolean connected, int st, boolean active, int prev) {
        AudioFocusPolicy.Stock s = new AudioFocusPolicy.Stock();
        s.connected = connected;
        s.status162 = st;
        s.activeEnt = active;
        s.prevContext = prev;
        return s;
    }

    public static void main(String[] a) {
        // ---- status contract
        StatusV2 s = StatusV2.parse("proto=2\nsrc=air\nrun=R\nseq=1\nhb=3\nstage=8\nerr=\nmedia=1\naudio=1\natype=media\nversion=2.14\n");
        check(s != null && s.audio && "media".equals(s.atype), "audio=1 atype=media parsed");
        s = StatusV2.parse("proto=2\nsrc=air\nrun=R\nseq=1\nhb=3\nstage=8\nerr=\nmedia=1\nversion=2.12\n");
        check(s != null && !s.audio && "-".equals(s.atype), "absent audio/atype = 0 / -");
        s = StatusV2.parse("proto=2\nsrc=air\nrun=R\nseq=1\nhb=3\nstage=8\nerr=\naudio=0\natype=-\nfuture=x\nversion=2.14\n");
        check(s != null && !s.audio && "-".equals(s.atype), "audio=0, unknown keys ignored");
        check(!StatusV2.ABSENT.audio && "-".equals(StatusV2.ABSENT.atype), "ABSENT carries no audio");
        check(AudioFocusPolicy.isMedia("media") && AudioFocusPolicy.isMedia("default") && !AudioFocusPolicy.isMedia("telephony")
                && !AudioFocusPolicy.isMedia("-") && !AudioFocusPolicy.isMedia(null), "media/default map to channel 162");

        // ---- desire (poll thread)
        AudioFocusPolicy p = new AudioFocusPolicy();
        long t = 1000000L;
        check(p.desire(true, 1, false, "-", true, t) == AudioFocusPolicy.RELEASE, "no session: RELEASE (inert)");
        check(p.desire(false, 8, true, "media", true, t) == AudioFocusPolicy.RELEASE, "wcarhmi.on absent / noaudio: RELEASE");
        check(p.desire(true, 6, true, "media", true, t) == AudioFocusPolicy.RELEASE, "stage < 7: RELEASE");
        check(p.desire(true, 8, true, "media", false, t) == AudioFocusPolicy.RELEASE, "gate closed (wired/call): RELEASE");
        check(p.desire(true, 8, true, "media", true, t) == AudioFocusPolicy.REQUEST, "media PCM playing: REQUEST");
        check(p.desire(true, 8, true, "alert", true, t + 100) == AudioFocusPolicy.HOLD, "non-media main audio: HOLD only");
        check(p.desire(true, 8, false, "-", true, t + 1500) == AudioFocusPolicy.HOLD, "audio=0 for 1.4 s: HOLD");
        check(p.desire(true, 8, false, "-", true, t + 2200) == AudioFocusPolicy.RELEASE, "audio=0 for > 2 s: RELEASE");
        AudioFocusPolicy p2 = new AudioFocusPolicy();
        check(p2.desire(true, 7, false, "-", true, t) == AudioFocusPolicy.RELEASE, "connected but never played: RELEASE");
        // D-104: music before a call: the route is kept 15 s after it
        AudioFocusPolicy pc = new AudioFocusPolicy();
        pc.desire(true, 8, true, "media", true, t);
        pc.desire(true, 8, false, "-", true, t + 1000);
        check(pc.desire(true, 8, true, "telephony", true, t + 3000) == AudioFocusPolicy.HOLD, "call after music: HOLD");
        pc.desire(true, 8, true, "telephony", true, t + 300000);
        check(pc.desire(true, 8, false, "-", true, t + 310000) == AudioFocusPolicy.HOLD, "10 s after the call: still HOLD");
        check(pc.desire(true, 8, true, "media", true, t + 311000) == AudioFocusPolicy.REQUEST, "the phone plays again: REQUEST");
        check(pc.desire(true, 8, false, "-", true, t + 313500) == AudioFocusPolicy.RELEASE, "then a normal stop: RELEASE after 2 s");
        pc.desire(true, 8, true, "telephony", true, t + 314000);
        check(pc.desire(true, 8, false, "-", true, t + 330000) == AudioFocusPolicy.RELEASE, "the phone stays silent: RELEASE after 15 s");
        pc.desire(true, 8, true, "telephony", true, t + 400000);
        check(pc.desire(true, 8, false, "-", true, t + 403000) == AudioFocusPolicy.RELEASE, "call without music before it: RELEASE after 2 s");
        pc = new AudioFocusPolicy();
        pc.desire(true, 8, true, "media", true, t);
        pc.desire(true, 8, true, "telephony", true, t + 100);
        check(pc.desire(true, 8, false, "-", false, t + 1000) == AudioFocusPolicy.RELEASE, "cable phone or car call after the call: RELEASE at once");

        // ---- decide (CarPlay thread): happy path
        AudioFocusPolicy d = new AudioFocusPolicy();
        check(d.decide(AudioFocusPolicy.RELEASE, stock(false, 0, false, 1), t) == AudioFocusPolicy.A_NONE, "idle: nothing");
        check(d.decide(AudioFocusPolicy.HOLD, stock(false, 0, false, 1), t) == AudioFocusPolicy.A_NONE, "HOLD never starts a request");
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 0, false, 1), t) == AudioFocusPolicy.A_REQUEST, "REQUEST -> stock request");
        check(d.isOwned(), "owned after request");
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 1, false, 1), t + 1000) == AudioFocusPolicy.A_NONE, "pending: wait");
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 3, true, 1), t + 2000) == AudioFocusPolicy.A_UNLOCK, "granted -> volume unlock");
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 3, true, 1), t + 3000) == AudioFocusPolicy.A_NONE, "unlock once");
        check(d.decide(AudioFocusPolicy.HOLD, stock(false, 3, true, 1), t + 4000) == AudioFocusPolicy.A_NONE, "HOLD keeps it");
        check(d.decide(AudioFocusPolicy.RELEASE, stock(false, 3, true, 1), t + 5000) == AudioFocusPolicy.A_GIVE_BACK, "RELEASE -> give back");
        check(d.giveBackContext() == 1 && AudioFocusPolicy.validGiveBack(1), "give back to the context saved before CarPlay");
        check(!d.isOwned(), "not owned after give back");
        check(d.decide(AudioFocusPolicy.RELEASE, stock(false, 0, false, 1), t + 6000) == AudioFocusPolicy.A_NONE, "released: inert");
        check(!AudioFocusPolicy.validGiveBack(-1) && !AudioFocusPolicy.validGiveBack(7), "no previous context / CarPlay itself: no ACTIVATE_CONTEXT");

        // ---- release while the activation is in flight: deferred, then given back
        d = new AudioFocusPolicy();
        d.decide(AudioFocusPolicy.REQUEST, stock(false, 0, false, 2), t);
        check(d.decide(AudioFocusPolicy.RELEASE, stock(false, 2, true, 2), t + 500) == AudioFocusPolicy.A_NONE, "release deferred while 162 connecting");
        check(d.decide(AudioFocusPolicy.RELEASE, stock(false, 3, true, 2), t + 900) == AudioFocusPolicy.A_GIVE_BACK, "then give back");

        // ---- wired CarPlay appears: forget, never touch
        d = new AudioFocusPolicy();
        d.decide(AudioFocusPolicy.REQUEST, stock(false, 0, false, 1), t);
        check(d.decide(AudioFocusPolicy.REQUEST, stock(true, 3, true, 1), t + 1000) == AudioFocusPolicy.A_FORGET, "wired connected: forget");
        check(d.decide(AudioFocusPolicy.REQUEST, stock(true, 3, true, 1), t + 2000) == AudioFocusPolicy.A_NONE, "wired connected: never request");

        // ---- user picks radio while we play: respect it until audio stops
        d = new AudioFocusPolicy();
        d.decide(AudioFocusPolicy.REQUEST, stock(false, 0, false, 1), t);
        d.decide(AudioFocusPolicy.REQUEST, stock(false, 3, true, 1), t + 1000);
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 0, false, 1), t + 2000) == AudioFocusPolicy.A_FORGET, "source taken by the user: forget");
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 0, false, 1), t + 3000) == AudioFocusPolicy.A_NONE, "no re-request while audio continues");
        check(d.decide(AudioFocusPolicy.RELEASE, stock(false, 0, false, 1), t + 4000) == AudioFocusPolicy.A_NONE, "audio stopped");
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 0, false, 1), t + 5000) == AudioFocusPolicy.A_REQUEST, "next play requests again");

        // ---- D-089 (trial 39): the user picks radio -> one main-audio take; the phone pauses (maud 2) and, on a play in
        //      CarPlay, takes the main audio back (maud 1) while its stream never stopped -> request the source again
        d = new AudioFocusPolicy();
        check(d.takes() == 0, "take: none before a source change");
        d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 0, false, 1), t);
        d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 3, true, 1), t + 1000);
        check(d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 0, false, 1), t + 2000) == AudioFocusPolicy.A_FORGET && d.takes() == 1
                && d.why().indexOf("main audio take #1") >= 0, "take: radio picked -> forget + take #1");
        check(d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 0, false, 1), t + 2500) == AudioFocusPolicy.A_NONE,
                "take: the phone still owns the audio (take in flight) -> no request");
        check(d.decide(AudioFocusPolicy.REQUEST, 2, stock(false, 0, false, 1), t + 3000) == AudioFocusPolicy.A_NONE,
                "take: the car owns the main audio (maud 2) -> no request");
        check(d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 0, false, 1), t + 4000) == AudioFocusPolicy.A_REQUEST
                && d.why().startsWith("the phone took the main audio back"), "take: maud 2 -> 1 (play in CarPlay) -> request again");
        check(d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 3, true, 1), t + 5000) == AudioFocusPolicy.A_UNLOCK && d.takes() == 1,
                "take: granted again, no second take");
        check(d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 0, false, 1), t + 6000) == AudioFocusPolicy.A_FORGET && d.takes() == 2,
                "take: a second source change -> take #2");
        // the phone never confirms the take (maud stays 1): the trial-38/39 behaviour, re-request after the audio stops
        check(d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 0, false, 1), t + 7000) == AudioFocusPolicy.A_NONE,
                "take: unconfirmed, audio continues -> no request");
        check(d.decide(AudioFocusPolicy.RELEASE, 1, stock(false, 0, false, 1), t + 8000) == AudioFocusPolicy.A_NONE
                && d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 0, false, 1), t + 9000) == AudioFocusPolicy.A_REQUEST,
                "take: audio stopped, then a play -> request");
        // maud 1 without an earlier 2 is not a take-back (it is the phone's ownership before the take)
        d = new AudioFocusPolicy();
        d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 0, false, 1), t);
        d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 3, true, 1), t + 1000);
        d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 0, false, 1), t + 2000);
        check(d.decide(AudioFocusPolicy.REQUEST, 1, stock(false, 0, false, 1), t + 3000) == AudioFocusPolicy.A_NONE
                && d.decide(AudioFocusPolicy.REQUEST, -1, stock(false, 0, false, 1), t + 4000) == AudioFocusPolicy.A_NONE,
                "take: no 2 -> 1 transition (or maud unknown) -> still suppressed");

        // ---- never granted: forget, retry later
        d = new AudioFocusPolicy();
        d.decide(AudioFocusPolicy.REQUEST, stock(false, 0, false, 1), t);
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 0, false, 1), t + AudioFocusPolicy.GRANT_TIMEOUT_MS) == AudioFocusPolicy.A_FORGET, "no grant: forget");
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 0, false, 1), t + AudioFocusPolicy.GRANT_TIMEOUT_MS + 1000) == AudioFocusPolicy.A_NONE, "retry back-off");
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 0, false, 1), t + AudioFocusPolicy.GRANT_TIMEOUT_MS + AudioFocusPolicy.RETRY_MS) == AudioFocusPolicy.A_REQUEST, "retry after back-off");

        // ---- stock state not clean: wait; CarPlay already the granted source (EM last mode 7): adopt
        d = new AudioFocusPolicy();
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 1, false, 1), t) == AudioFocusPolicy.A_NONE, "stock status162=1: wait");
        check(d.decide(AudioFocusPolicy.REQUEST, stock(false, 3, true, -1), t) == AudioFocusPolicy.A_UNLOCK, "already granted CarPlay route adopted");
        check(d.decide(AudioFocusPolicy.RELEASE, stock(false, 3, true, -1), t + 1000) == AudioFocusPolicy.A_GIVE_BACK
                && !AudioFocusPolicy.validGiveBack(d.giveBackContext()), "adopted + no previous context: lock only, stays stock");

        // ---- alt + non-media main types (AudioChannelPolicy)
        s = StatusV2.parse("proto=2\nsrc=air\nrun=R\nseq=1\nhb=3\nstage=8\nerr=\naudio=0\natype=-\nalt=1\nalttype=default\nversion=2.14\n");
        check(s != null && s.alt && "default".equals(s.alttype) && !s.audio, "alt=1 alttype=default parsed");
        AudioChannelPolicy alt = new AudioChannelPolicy("ALT", new int[]{155}, true, 500L);
        check(alt.step(false, true, false, false, t) == AudioChannelPolicy.NONE, "alt: disabled -> nothing (inert)");
        check(alt.step(true, true, false, true, t) == AudioChannelPolicy.NONE, "alt: stock channel busy -> not ours to set");
        check(alt.step(true, true, false, false, t) == AudioChannelPolicy.SET, "alt PCM -> set 155 (stock duck)");
        check(alt.step(true, true, false, true, t + 1000) == AudioChannelPolicy.NONE, "alt held");
        check(alt.step(true, false, false, true, t + 1400) == AudioChannelPolicy.NONE, "alt gap < 500 ms: held");
        check(alt.step(true, false, false, true, t + 1600) == AudioChannelPolicy.RELEASE, "alt idle > 500 ms -> release (stock unduck)");
        check(alt.step(true, false, false, false, t + 2000) == AudioChannelPolicy.NONE, "alt released once");
        AudioChannelPolicy tel = new AudioChannelPolicy("TEL", new int[]{151, 163}, false, 2000L);
        check(tel.step(true, true, false, false, t) == AudioChannelPolicy.SET, "telephony -> set 151+163 (own events)");
        check(tel.step(false, true, false, false, t + 100) == AudioChannelPolicy.RELEASE, "gate closed (internal call) -> release at once");
        tel.step(true, true, false, false, t + 200);
        check(tel.step(true, true, true, true, t + 300) == AudioChannelPolicy.RELEASE, "wired CarPlay connects -> own channels released");
        AudioChannelPolicy alert = new AudioChannelPolicy("ALERT", new int[]{157}, true, 2000L);
        alert.step(true, true, false, false, t);
        check(alert.step(true, true, true, true, t + 100) == AudioChannelPolicy.FORGET, "wired connects -> stock-managed set forgotten (stock owns it)");
        check(alert.step(true, true, true, true, t + 200) == AudioChannelPolicy.NONE, "wired: never set");

        System.out.println((fails == 0 ? "ALL PASS" : fails + " FAILED") + " (audio focus)");
        System.exit(fails == 0 ? 0 : 1);
    }
}
