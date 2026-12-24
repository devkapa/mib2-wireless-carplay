#include "session.h"
#include "pairing.h"       /* pair_session layout for session_attach_keys */
#include "timing.h"        /* timing_set_peer_port: the NTP client starts as soon as SETUP names the port */
#include "bplist.h"

#define SLOG(e, ...) do { if ((e)->log) (e)->log(__VA_ARGS__); } while (0)

static u32 cslen(const char *s) { u32 n = 0; while (s[n]) n++; return n; }
static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

int wreq_is(const wreq *rq, const char *method, const char *uri_prefix)
{
    u32 ml = cslen(method);
    if (rq->mlen != ml) return 0;
    for (u32 i = 0; i < ml; i++) if (rq->method[i] != (u8)method[i]) return 0;
    if (!uri_prefix) return 1;
    u32 ul = cslen(uri_prefix);
    if (rq->ulen < ul) return 0;
    for (u32 i = 0; i < ul; i++) if (rq->uri[i] != (u8)uri_prefix[i]) return 0;
    return rq->ulen == ul || rq->uri[ul] == '?' || rq->uri[ul] == '/';
}

int wreq_header(const wreq *rq, const char *name, char *out, u32 cap)
{
    u32 nl = cslen(name), i = 0;
    const u8 *h = rq->hdr;
    while (i < rq->hlen) {
        u32 e = i;
        while (e < rq->hlen && h[e] != '\n') e++;
        u32 le = e;
        if (le > i && h[le - 1] == '\r') le--;
        if (le - i > nl && h[i + nl] == ':') {
            u32 k = 0;
            while (k < nl && lower(h[i + k]) == lower((u8)name[k])) k++;
            if (k == nl) {
                u32 v = i + nl + 1;
                while (v < le && (h[v] == ' ' || h[v] == '\t')) v++;
                u32 n = 0;
                while (v < le && n + 1 < cap) out[n++] = (char)h[v++];
                out[n] = 0;
                return 0;
            }
        }
        i = e + 1;
    }
    if (cap) out[0] = 0;
    return -1;
}

void session_init(sess_state *s, int conn_id)
{
    memset(s, 0, sizeof(*s));
    s->conn_id = conn_id;
    for (int i = 0; i < SESS_STREAMS_MAX; i++) s->sc[i].stype = -1;   /* free slots */
}

void session_attach_keys(sess_state *s, const void *pair_sess, const u8 shared[32])
{
    const pair_session *ps = pair_sess;
    memcpy(s->ctl_rd_key, ps->rd_key, 32);
    memcpy(s->ctl_wr_key, ps->wr_key, 32);
    if (shared) { memcpy(s->pv_shared, shared, 32); s->pv_have = 1; }
    s->keys_have = 1;
}

cp_stream *session_stream_keys(sess_state *s, int stype)
{
    for (int i = 0; i < SESS_STREAMS_MAX; i++)
        if (s->sc[i].stype == stype) return &s->sc[i];
    return 0;
}

void session_close(sess_state *s, const sess_env *e)
{
    if (e->close_ports) e->close_ports(e->ctx, s->conn_id, -1);
    if (s->setup_done && e->event) e->event(e->ctx, s->conn_id, "SESSION_ENDED", s->peer_name);
    s->setup_done = 0; s->recording = 0; s->nstreams = 0; s->event_port = s->timing_port = 0;
    for (int i = 0; i < SESS_STREAMS_MAX; i++) s->sc[i].stype = -1;   /* the streams' keys die with the session */
}

static void reply(wresp *rs, int code, const char *reason)
{
    rs->code = code; rs->reason = reason; rs->ctype = 0; rs->body = 0; rs->blen = 0; rs->extra[0] = 0;
}

static void extra_add(wresp *rs, const char *line)
{
    u32 n = cslen(rs->extra), l = cslen(line);
    if (n + l + 1 > WRESP_EXTRA) return;
    for (u32 i = 0; i <= l; i++) rs->extra[n + i] = line[i];
}

/* log a plist body in full (it is the main diagnostic for every phone request) */
/* D-079: a modes value - an integer, or a string (libairplay 0x1ff38 falls back from string to CFDictionaryGetInt64):
 * a decimal number, or the names "controller" (1) / "accessory" (2) / "none" (0); dflt when absent or unknown */
static int mode_val(const bp_doc *d, int dict, const char *key, int dflt)
{
    int n = dict >= 0 ? bp_dict_get(d, dict, key) : -1;
    if (n < 0) return dflt;
    u64 v;
    if (bp_get_int(d, n, &v) == 0) return (int)(s64)v;
    char t[24];
    if (bp_get_str(d, n, t, sizeof(t)) != 0 || !t[0]) return dflt;
    if (!strcmp(t, "controller")) return 1;
    if (!strcmp(t, "accessory")) return 2;
    if (!strcmp(t, "none")) return 0;
    int neg = t[0] == '-', k = neg, r = 0;
    if (!t[k]) return dflt;
    for (; t[k]; k++) { if (t[k] < '0' || t[k] > '9') return dflt; r = r * 10 + (t[k] - '0'); }
    return neg ? -r : r;
}

static int parse_and_log(const sess_env *e, const char *what, const u8 *body, u32 blen, bp_doc *d)
{
    static char txt[3072];
    if (!blen) { SLOG(e, "%s: empty body\n", what); return -1; }
    if (!bp_is_bplist(body, blen)) {
        u32 n = blen < 200 ? blen : 200, k = 0;
        for (u32 i = 0; i < n && k + 1 < sizeof(txt); i++) txt[k++] = (body[i] >= 0x20 && body[i] < 0x7f) ? (char)body[i] : '.';
        txt[k] = 0;
        SLOG(e, "%s: body %u bytes, not a binary plist: %s\n", what, blen, txt);
        return -1;
    }
    int root = bp_parse(d, body, blen);
    if (root < 0) { SLOG(e, "%s: bplist %u bytes FAILED to parse (malformed or > %d objects)\n", what, blen, BP_MAX_NODES); return -1; }
    bp_to_text(d, root, txt, sizeof(txt));
    SLOG(e, "%s: plist %s\n", what, txt);
    return root;
}

static void make_uuid(char out[37], const u8 *seed)
{
    static const char hx[] = "0123456789ABCDEF";
    int k = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[k++] = '-';
        u8 b = seed[i];
        if (i == 6) b = (u8)((b & 0x0f) | 0x40);
        if (i == 8) b = (u8)((b & 0x3f) | 0x80);
        out[k++] = hx[b >> 4]; out[k++] = hx[b & 15];
    }
    out[k] = 0;
}

static int (*g_hidp)(cphid_dev *out, int max);
void session_set_hid_provider(int (*fn)(cphid_dev *out, int max)) { g_hidp = fn; }

/* the main display's uuid as /info announces it (forceKeyFrame and the like address the screen by it) */
void session_display_uuid(const wcar_cfg *c, char out[37])
{
    make_uuid(out, c->pk + 16);
}

int session_build_info(const sess_env *e, u8 *out, u32 cap)
{
    static bpw w;
    const wcar_cfg *c = e->cfg;
    bpw_init(&w);
    int root = bpw_dict(&w);
    /* D-083: keys LIVI does not publish (macAddress, pi, pk, firmwareRevision, hardwareRevision, nightMode, limitedUI,
     * txtAirPlay) only with -u legacy. Trials 27-35 sent them and never got an audio stream; LIVI and DiPlay, whose audio
     * works with the same iOS 27, send none of them. The car's day/night still reaches the phone (setNightMode, display
     * appearance keys). */
    const int lw = c->legacy_wire;
    bpw_kstr(&w, root, "deviceID", c->devid);
    if (lw) bpw_kstr(&w, root, "macAddress", c->devid);
    bpw_kint(&w, root, "features", ((u64)c->info_features_hi << 32) | c->info_features_lo);   /* D-067 */
    bpw_kstr(&w, root, "model", c->model);
    bpw_kstr(&w, root, "name", c->name);
    bpw_kstr(&w, root, "sourceVersion", c->srcvers);
    bpw_kint(&w, root, "statusFlags", c->status_flags);
    if (lw) {
        bpw_kstr(&w, root, "pi", c->pi);
        bpw_kdata(&w, root, "pk", c->pk, 32);
    }
    bpw_kstr(&w, root, "manufacturer", "Volkswagen");
    if (lw) {
        bpw_kstr(&w, root, "firmwareRevision", "wcard-2.1");
        bpw_kstr(&w, root, "hardwareRevision", "MHI2 H50 K4525");
    }
    /* D-081: LIVI (whose audio works) publishes both keepalive flags false; MIB3 (D-066, 2.11-2.21) true. The SETUP
     * still answers keepAlivePort whenever the phone asks for keepAliveLowPower, as both do. -e mib3 = the old pair */
    bpw_kbool(&w, root, "keepAliveSendStatsAsBody", c->keepalive_mib3 != 0);
    /* D-066: keys the MIB3 320.17.3 receiver always publishes (AirPlayCopyServerInfo): low-power keepalive support
     * (SETUP then answers keepAlivePort), the car's Bluetooth MAC so the phone can tie this AirPlay receiver to the
     * Bluetooth car it paired with, and the HMI state flags */
    bpw_kbool(&w, root, "keepAliveLowPower", c->keepalive_mib3 == 1);
    if (c->btmac[0]) {
        int bt = bpw_add(&w, root, "bluetoothIDs", bpw_array(&w));
        bpw_add(&w, bt, 0, bpw_str(&w, c->btmac));
    }
    if (lw) {
        bpw_kbool(&w, root, "nightMode", c->night ? 1 : 0);   /* D-079: the car's day/night (was a fixed 0) */
        bpw_kbool(&w, root, "limitedUI", 0);
    }
    /* D-067: the accessory's initial modes, exactly as the LIVI receiver publishes them (livi-cp info.rs modes()):
     * screen + main audio: take / niceToHave / anytime constraints; app states phoneCall(2) false, speech(1) mode -1
     * (sent as a REAL), turnByTurn(3) false. The stock K4525 wired session shows the same start ("Modes changed:
     * screen accessory, mainAudio accessory") before the phone takes the screen. */
    {
        int md = bpw_add(&w, root, "modes", bpw_dict(&w));
        int rs = bpw_add(&w, md, "resources", bpw_array(&w));
        for (u32 rid = 1; rid <= 2; rid++) {
            int rd = bpw_add(&w, rs, 0, bpw_dict(&w));
            bpw_kint(&w, rd, "resourceID", rid);
            bpw_kint(&w, rd, "transferType", 1);          /* take */
            bpw_kint(&w, rd, "transferPriority", 100);    /* niceToHave */
            bpw_kint(&w, rd, "takeConstraint", 100);      /* anytime */
            bpw_kint(&w, rd, "borrowConstraint", 100);
            bpw_kint(&w, rd, "unborrowConstraint", 100);
        }
        int as = bpw_add(&w, md, "appStates", bpw_array(&w));
        int a1 = bpw_add(&w, as, 0, bpw_dict(&w));
        bpw_kint(&w, a1, "appStateID", 2);
        bpw_kbool(&w, a1, "state", 0);
        int a2 = bpw_add(&w, as, 0, bpw_dict(&w));
        bpw_kint(&w, a2, "appStateID", 1);
        bpw_add(&w, a2, "speechMode", bpw_real_bits(&w, 0xBFF0000000000000ULL));   /* -1.0 */
        int a3 = bpw_add(&w, as, 0, bpw_dict(&w));
        bpw_kint(&w, a3, "appStateID", 3);
        bpw_kbool(&w, a3, "state", c->car_nav ? 1 : 0);   /* D-079: the car guides at session start (stock startService) */
    }
    {
        int xf = bpw_add(&w, root, "extendedFeatures", bpw_array(&w));
        bpw_add(&w, xf, 0, bpw_str(&w, "vocoderInfo"));
        bpw_add(&w, xf, 0, bpw_str(&w, "enhancedRequestCarUI"));
    }
    bpw_kbool(&w, root, "rightHandDrive", 1);               /* AU vehicle */
    if (lw && e->txt && e->txtlen) bpw_kdata(&w, root, "txtAirPlay", e->txt, e->txtlen);
    /* audio latencies: values from the unit's own dio_manager.json (FACT-VEHICLE config,
       default in 95 / out 80 ms, telephony and speech 85 / 80); mapping to these keys is INFERENCE.
       D-080: trials 27-32 the phone took main audio (modesChanged audio=1) and never SETUP a stream 100/101 - it played
       on its own speaker and listed no CarPlay route. LIVI (whose audio works) announces latencies for every stream type
       and audioType it offers formats for, plus the plain per-type entries; ours had 3 of its 8. Same entry set now,
       our measured values kept (default for the types dio_manager.json does not name). */
    int lat = bpw_add(&w, root, "audioLatencies", bpw_array(&w));
    static const struct { u32 type; const char *t; u32 in, outl; } L[] = {
        {100, "default", 95000, 80000}, {100, "telephony", 85000, 80000}, {100, "speechRecognition", 85000, 80000},
        {100, 0, 95000, 80000}, {100, "media", 95000, 80000}, {100, "alert", 95000, 80000},
        {101, 0, 95000, 80000}, {101, "default", 95000, 80000},
    };
    /* D-083: LIVI info.rs audio_latencies / DiPlay audioLatencies() exactly - the same nine (type, audioType) pairs in
     * their order, every value 0 us, and the type-102 entry under "default". -u legacy (and -a stock) keep 2.23's table. */
    static const struct { u32 type; const char *t; } LL[] = {
        {100, 0}, {100, "default"}, {100, "media"}, {100, "telephony"}, {100, "speechRecognition"}, {100, "alert"},
        {101, 0}, {101, "default"},
    };
    const int livi_lat = !lw && !c->audio_stock;
    u32 nlat = livi_lat ? (u32)(sizeof(LL) / sizeof(LL[0])) : c->audio_stock ? 3u : (u32)(sizeof(L) / sizeof(L[0]));
    for (u32 i = 0; i < nlat; i++) {
        int d = bpw_add(&w, lat, 0, bpw_dict(&w));
        bpw_kint(&w, d, "type", livi_lat ? LL[i].type : L[i].type);
        const char *t = livi_lat ? LL[i].t : L[i].t;
        if (t) bpw_kstr(&w, d, "audioType", t);
        bpw_kint(&w, d, "inputLatencyMicros", livi_lat ? 0 : L[i].in);
        bpw_kint(&w, d, "outputLatencyMicros", livi_lat ? 0 : L[i].outl);
    }
    /* D-081: stream 102 - the AAC-LC main audio both working wireless receivers announce (MIB3 P33000P
     * tsd.sal.app 0x566194: latency (102, "media"); LIVI info.rs / DiPlay: (102, "default")) and wireless CarPlay plays
     * music on (aacdec_wcar.h). -f off removes it. */
    if (!c->no102) {
        int d = bpw_add(&w, lat, 0, bpw_dict(&w));
        bpw_kint(&w, d, "type", 102);
        bpw_kstr(&w, d, "audioType", livi_lat ? "default" : "media");
        bpw_kint(&w, d, "inputLatencyMicros", 0);
        bpw_kint(&w, d, "outputLatencyMicros", livi_lat ? 0 : 80000);
    }
    /* one display; pixel size is UNKNOWN for the retrofit screen (-W/-H), maxFPS 30 from dio_manager.json (D-075: -V 60) */
    int disps = bpw_add(&w, root, "displays", bpw_array(&w));
    int dd = bpw_add(&w, disps, 0, bpw_dict(&w));
    char uuid[37];
    make_uuid(uuid, c->pk + 16);
    bpw_kstr(&w, dd, "uuid", uuid);
    bpw_kint(&w, dd, "type", 110);                         /* D-067: main screen (LIVI display()) */
    bpw_kint(&w, dd, "widthPixels", c->disp_w);
    bpw_kint(&w, dd, "heightPixels", c->disp_h);
    /* D-065: physical size is always announced, like the stock ServiceConfiguration (ASLHandler.sendStartService):
     * the stage-H2 mm when the HMI published them, else pixels x 0.177 mm - the stock SMI pixel pitch default
     * (ASLSmartphoneIntegrationAPIImpl.getPixelDimensionWidth/Height: `d > 0.0 ? d : 0.177`). Trials 20/22: the phone
     * ended every session around the screen set-up while we sent 800x480 with no size at all. */
    u32 mmw = c->disp_mm_w, mmh = c->disp_mm_h;
    if (!mmw || !mmh) { mmw = (c->disp_w * 177 + 500) / 1000; mmh = (c->disp_h * 177 + 500) / 1000; }
    bpw_kint(&w, dd, "widthPhysical", mmw);
    bpw_kint(&w, dd, "heightPhysical", mmh);
    bpw_kint(&w, dd, "maxFPS", c->max_fps ? c->max_fps : 30);
    bpw_kint(&w, dd, "primaryInputDevice", 1);
    /* D-066: display features like MIB3 (AirPlayInfoArrayAddScreenDisplay sets "features"): knob (1<<1) + high-fidelity
     * touch (1<<3). Bit layout: the stock K4525 host's DSI HID mask is knob 1 / low-fi 2 / high-fi 4 / touchpad 8
     * (CDSICarplayImpl log) = the AirPlay bits shifted down by one. */
    bpw_kint(&w, dd, "features", 0xA);
    /* D-067: the rest of LIVI's display entry - appearance (dark, automatic), no corner masks, one full-screen view
     * area with its safe area (LIVI always sends them and enables "viewAreas" in the SETUP reply) */
    bpw_kbool(&w, dd, "cornerMasks", 0);
    bpw_add(&w, dd, "adjacentViewAreas", bpw_array(&w));
    bpw_kint(&w, dd, "uiAppearanceMode", c->night ? 1 : 0);   /* D-079: 1 = dark at night, 0 = light by day (LIVI) */
    bpw_kint(&w, dd, "uiAppearanceSetting", 0);
    bpw_kint(&w, dd, "mapAppearanceMode", c->night ? 1 : 0);
    bpw_kint(&w, dd, "mapAppearanceSetting", 0);
    {
        int vas = bpw_add(&w, dd, "viewAreas", bpw_array(&w));
        int va = bpw_add(&w, vas, 0, bpw_dict(&w));
        bpw_kint(&w, va, "widthPixels", c->disp_w);
        bpw_kint(&w, va, "heightPixels", c->disp_h);
        bpw_kint(&w, va, "originXPixels", 0);
        bpw_kint(&w, va, "originYPixels", 0);
        int sa = bpw_add(&w, va, "safeArea", bpw_dict(&w));
        bpw_kint(&w, sa, "widthPixels", c->disp_w);
        bpw_kint(&w, sa, "heightPixels", c->disp_h);
        bpw_kint(&w, sa, "originXPixels", 0);
        bpw_kint(&w, sa, "originYPixels", 0);
        bpw_kbool(&w, va, "viewAreaTransitionControl", 0);
        bpw_kbool(&w, va, "viewAreaSupportsFocusTransfer", 0);
        bpw_kint(&w, dd, "initialViewArea", 0);
    }
    /* Route-B: announce our virtual HID devices (touch/media/knob) so the phone registers them
     * before hidSendReport commands keyed on their uuid; top-level key per the hidDevices RE. */
    if (g_hidp) {
        cphid_dev dv[8];
        int nd = g_hidp(dv, 8);
        if (nd > 0) {
            int ha = bpw_add(&w, root, "hidDevices", bpw_array(&w));
            for (int i = 0; i < nd; i++) {
                int hd = bpw_add(&w, ha, 0, bpw_dict(&w));
                bpw_kstr(&w, hd, "uuid", dv[i].uuid);
                bpw_kdata(&w, hd, "hidDescriptor", dv[i].desc, dv[i].desclen);
                if (dv[i].name) bpw_kstr(&w, hd, "name", dv[i].name);
                /* D-065: the unit's own CarPlay HID identity (dio_manager.json "hid": VW 0x1A96/0x201A, country 9) */
                bpw_kint(&w, hd, "hidCountryCode", 9);
                bpw_kint(&w, hd, "hidProductID", 0x201A);
                bpw_kint(&w, hd, "hidVendorID", 0x1A96);
                if (dv[i].link_display) bpw_kstr(&w, hd, "displayUUID", uuid);
            }
        }
    }
    /* D-067: audioFormats in the LIVI shape (one entry per stream type + audioType, livi-cp info.rs audio_formats) with
     * the PCM masks the stock K4525 receiver supports (in 0x10 = PCM/16000/16/1, out 0x8010 adds PCM/48000/16/2;
     * AudioSessionGetSupported*Formats, trial-19 wired log "AudioOutputFormats = 0X8010"). No AAC/Opus (no decoder). */
    {
        static const struct { u32 type; const char *at; u32 outf; u32 in; } F[] = {
            {100, "compatibility", 0x8010, 0x10}, {101, "compatibility", 0x10, 0},
            {100, "default", 0x8010, 0x10}, {100, "alert", 0x8010, 0}, {100, "media", 0x8000, 0},
            {100, "telephony", 0x10, 0x10}, {100, "speechRecognition", 0x10, 0x10}, {101, "default", 0x10, 0},
        };
        /* D-080: LIVI's PCM masks at 48 kHz (info.rs audio_formats: voice 0x3fc = 8/16/24/32 kHz mono+stereo, + 48 kHz
         * 0xc000; mono 0x154|0x4000; media 0x8000), without its Opus/AAC bits (no decoder here). Every bit is one
         * cps_pcm_format entry, and the output takes the negotiated rate/channels (media_audio_start ASBD). */
        static const struct { u32 type; const char *at; u32 outf; u32 in; } FL[] = {
            {100, "compatibility", 0xC3FC, 0x4154}, {101, "compatibility", 0xC3FC, 0},
            {100, "default", 0xC3FC, 0x4154}, {100, "alert", 0xC3FC, 0}, {100, "media", 0x8000, 0},
            {100, "telephony", 0x4154, 0x4154}, {100, "speechRecognition", 0x4154, 0x4154}, {101, "default", 0xC3FC, 0},
        };
        int af = bpw_add(&w, root, "audioFormats", bpw_array(&w));
        for (u32 i = 0; i < sizeof(F) / sizeof(F[0]); i++) {
            int t = bpw_add(&w, af, 0, bpw_dict(&w));
            u32 outf = c->audio_stock ? F[i].outf : FL[i].outf, in = c->audio_stock ? F[i].in : FL[i].in;
            /* D-082: Opus 16/24/48 kHz (0x70000000) on the voice and alert types' OUTPUTS, exactly where MIB3 P33000P,
             * LIVI and DiPlay offer it (default, alert, telephony, speechRecognition, 101 default; not compatibility, not
             * media). Decoded by libopus here. Inputs stayed PCM in 2.23/2.24 (DiPlay PR 483, which PR 468 then showed
             * fails over Wi-Fi - see D-084 below). Trial 34: with PCM-only outputs and 102 offered, still no audio stream. */
            if (!c->noopus && !c->audio_stock && i >= 2 && strcmp(F[i].at, "media") != 0) outf |= 0x70000000u;
            /* D-084: Opus on the microphone INPUTS of default, telephony and speechRecognition (compatibility stays PCM),
             * exactly as LIVI 187730f9 info.rs, DiPlay AirPlayInfoPlist.kt (wirelessInput) and MIB3 P33000P (0x30000050 /
             * 0x30000054 / 0x20000040). DiPlay PR 468 (iOS 27.0): PCM-only microphone formats over Wi-Fi -> only the
             * screen and iAP streams, no audio stream, while wired accepted PCM = trials 27-35. Encoded by
             * opusenc_wcar.c (CELT-only). -q off = the 2.24 PCM-only inputs */
            if (!c->noopusin && !c->audio_stock && in && i >= 2) in |= 0x70000000u;
            bpw_kint(&w, t, "type", F[i].type);
            bpw_kstr(&w, t, "audioType", F[i].at);
            bpw_kint(&w, t, "audioOutputFormats", outf);
            if (in) bpw_kint(&w, t, "audioInputFormats", in);
        }
        /* D-081: 102 media AAC-LC/48000/2 (0x800000; LIVI is48 aac_lc, MIB3 0xC00000 adds 44.1 kHz) - decoded here by
         * the Helix fixed-point decoder (aacdec_wcar.c) into the same stock PCM output as stream 100 */
        if (!c->no102) {
            int t = bpw_add(&w, af, 0, bpw_dict(&w));
            bpw_kint(&w, t, "type", 102);
            bpw_kstr(&w, t, "audioType", "media");
            bpw_kint(&w, t, "audioOutputFormats", 0x800000);
        }
    }
    /* D-073: the OEM app tile. Trial 27 announced enhancedRequestCarUI without its keys: iOS drew a blank, unlabelled
     * tile, and its tap sent requestUI. D-074: by default the stock form - the K4525 libairplay (210.81) knows only
     * oemIcon / oemIconLabel / oemIconVisible and puts the unit's PNG (CFDataCreateWithFilePath of the platform's icon
     * path, AirPlayCopyServerInfo 0x1f9c8) under "oemIcon" as raw data. Trial 28's LIVI form (oemIcons[{imageData,
     * widthPixels, heightPixels, prerendered: true}], livi-cp info.rs) showed the same file edge-to-edge on a black
     * square (owner: stock CarPlay's logo looks nicer); -Z livi keeps it selectable. */
    if (c->oem_label[0]) {
        bpw_kbool(&w, root, "oemIconVisible", 1);
        bpw_kstr(&w, root, "oemIconLabel", c->oem_label);
        if (c->oem_png && c->oem_png_len && !c->oem_livi) {
            bpw_add(&w, root, "oemIcon", bpw_data_ref(&w, c->oem_png, c->oem_png_len));
        } else if (c->oem_png && c->oem_png_len && c->oem_w && c->oem_h) {
            int oi = bpw_add(&w, root, "oemIcons", bpw_array(&w));
            int od = bpw_add(&w, oi, 0, bpw_dict(&w));
            bpw_add(&w, od, "imageData", bpw_data_ref(&w, c->oem_png, c->oem_png_len));
            bpw_kint(&w, od, "widthPixels", c->oem_w);
            bpw_kint(&w, od, "heightPixels", c->oem_h);
            bpw_kbool(&w, od, "prerendered", 1);
        }
    }
    return bpw_write(&w, root, out, cap);
}

static const char *stream_name(u64 t)
{
    switch (t) {
    case 96: return "generalAudio(96)";
    case 100: return "mainAudio(100)";
    case 101: return "altAudio(101)";
    case 102: return "mainHighAudio(102)";
    case 110: return "screen(110)";
    case 111: return "altScreen(111)";
    case 130: return "dataStream/iAP2(130)";
    default: return "unknown";
    }
}

static int handle_setup(sess_state *s, const sess_env *e, const wreq *rq, wresp *rs, u8 *out, u32 cap)
{
    static bp_doc d;
    static bpw w;
    int root = parse_and_log(e, "SETUP", rq->body, rq->blen, &d);
    bpw_init(&w);
    int r = bpw_dict(&w);
    if (root >= 0) {
        if (!s->peer_name[0]) bp_dict_str(&d, root, "name", s->peer_name, sizeof(s->peer_name));
        if (!s->peer_model[0]) bp_dict_str(&d, root, "model", s->peer_model, sizeof(s->peer_model));
        if (!s->peer_os[0]) bp_dict_str(&d, root, "osBuildVersion", s->peer_os, sizeof(s->peer_os));
        if (!s->peer_srcvers[0]) bp_dict_str(&d, root, "sourceVersion", s->peer_srcvers, sizeof(s->peer_srcvers));
        if (!s->peer_devid[0]) bp_dict_str(&d, root, "deviceID", s->peer_devid, sizeof(s->peer_devid));
        u64 tp = bp_dict_int(&d, root, "timingPort", 0);
        if (tp) s->peer_timing_port = (u16)tp;
        /* the timing client needs the phone's port the moment SETUP carries it (timing.h);
         * the address side is learned from the phone's incoming timing requests */
        timing_set_peer_port(s->peer_timing_port);
        const u8 *kp; u32 kl;
        if (bp_get_data(&d, bp_dict_get(&d, root, "ekey"), &kp, &kl) == 0)
            SLOG(e, "SETUP: ekey present (%u bytes, et=%u)\n", kl, (u32)bp_dict_int(&d, root, "et", 0));
    }
    int streams = root >= 0 ? bp_dict_get(&d, root, "streams") : -1;
    if (!s->setup_done) {
        /* session-level SETUP: event channel (TCP) + timing (UDP) */
        if (e->open_port(e->ctx, s->conn_id, SP_TCP, "event", 0, &s->event_port) != 0 ||
            e->open_port(e->ctx, s->conn_id, SP_UDP, "timing", 0, &s->timing_port) != 0) {
            SLOG(e, "SETUP: could not open event/timing sockets\n");
            reply(rs, 500, "Internal Server Error");
            return 1;
        }
        bpw_kint(&w, r, "eventPort", s->event_port);
        bpw_kint(&w, r, "timingPort", s->timing_port);
        /* D-066: MIB3 (AirPlayReceiverSessionSetup, _IdleStateKeepAliveInitialize) opens a UDP keepalive socket and
         * answers keepAlivePort whenever the phone asks for keepAliveLowPower - every trial-20..23 SETUP did */
        s->keepalive_port = 0;
        if (root >= 0 && bp_dict_int(&d, root, "keepAliveLowPower", 0)) {
            if (e->open_port(e->ctx, s->conn_id, SP_UDP, "keepalive", 1, &s->keepalive_port) == 0) {
                bpw_kint(&w, r, "keepAlivePort", s->keepalive_port);
                SLOG(e, "SETUP: keepAliveLowPower requested -> keepAlivePort=%u (UDP)\n", s->keepalive_port);
            } else {
                SLOG(e, "SETUP: keepAliveLowPower requested but no keepalive socket - not announced\n");
            }
        }
        {   /* D-067: LIVI answers the phone's offered features with the ones it enables (stack.rs handle_setup).
             * iAPChannel stays off: our iAP2 runs over Bluetooth (iap2btd), there is no type-130 iAP tunnel. */
            int ef = bpw_add(&w, r, "enabledFeatures", bpw_array(&w));
            /* D-071: with the tunnel engine configured, iAP2 moves from Bluetooth into the session like LIVI
             * ("iAPChannel" + the type-130 iAP DataStream; the phone sends disableBluetooth right after) */
            if (e->cfg->iapchan) bpw_add(&w, ef, 0, bpw_str(&w, "iAPChannel"));
            bpw_add(&w, ef, 0, bpw_str(&w, "viewAreas"));
        }
        s->setup_done = 1;
        SLOG(e, "SETUP: session from \"%s\" model=%s os=%s srcvers=%s peerTimingPort=%u -> eventPort=%u timingPort=%u\n",
             s->peer_name, s->peer_model, s->peer_os, s->peer_srcvers, s->peer_timing_port, s->event_port, s->timing_port);
        if (e->event) e->event(e->ctx, s->conn_id, "SESSION", s->peer_name[0] ? s->peer_name : "phone");
    }
    int n = bp_array_count(&d, streams);
    if (n > 0) {
        int arr = bpw_add(&w, r, "streams", bpw_array(&w));
        for (int i = 0; i < n; i++) {
            int sd = bp_array_item(&d, streams, i);
            u64 type = bp_dict_int(&d, sd, "type", 0);
            u64 scid = bp_dict_int(&d, sd, "streamConnectionID", 0);
            char atype[24]; bp_dict_str(&d, sd, "audioType", atype, sizeof(atype));
            u16 dport = 0, cport = 0;
            if (type == 100 || type == 101 || type == 102 || type == 96) {
                /* D-082: a SETUP of a type that is already open replaces that stream (one stream per type), so its old
                 * sockets go first - repeated SETUPs (call, Siri, a new app) no longer use up the socket table */
                if (session_stream_keys(s, (int)type) && e->close_ports) {
                    SLOG(e, "SETUP: stream %s set up again - its previous sockets closed\n", stream_name(type));
                    e->close_ports(e->ctx, s->conn_id, (int)type);
                }
                if (e->open_port(e->ctx, s->conn_id, SP_UDP, "audio-data", (int)type, &dport) != 0 ||
                    e->open_port(e->ctx, s->conn_id, SP_UDP, "audio-control", (int)type, &cport) != 0) {
                    SLOG(e, "SETUP: stream %s: socket open failed\n", stream_name(type)); continue;
                }
                int o = bpw_add(&w, arr, 0, bpw_dict(&w));
                bpw_kint(&w, o, "type", type);
                bpw_kint(&w, o, "dataPort", dport);
                bpw_kint(&w, o, "controlPort", cport);
                if (scid) bpw_kint(&w, o, "streamConnectionID", scid);
                u32 pr = 0, pc = 0;
                int aac = 0;
                u64 afmt = bp_dict_int(&d, sd, "audioFormat", 0);
                int opus = 0;
                if (cps_pcm_format(afmt, &pr, &pc) != 0) {
                    pr = pc = 0;
                    if (cps_aac_format(afmt, &pr, &pc) == 0) aac = 1;   /* D-081: AAC-LC, decoded before the output */
                    else if (cps_opus_format(afmt, &pr, &pc) == 0) opus = 1;   /* D-082: Opus, decoded by libopus */
                }
                SLOG(e, "SETUP: stream %s audioType=%s format=0x%x spf=%u audioLatencyMs=%u -> dataPort=%u controlPort=%u (%s %u Hz x%u%s)\n",
                     stream_name(type), atype[0] ? atype : "-", (u32)afmt, (u32)bp_dict_int(&d, sd, "spf", 0),
                     (u32)bp_dict_int(&d, sd, "audioLatencyMs", 0), dport, cport, aac ? "AAC-LC" : opus ? "Opus" : "PCM", pr, pc,
                     pr ? (aac ? ": Helix-decoded to PCM" : opus ? ": libopus-decoded to PCM" : "") : ": not PCM, AAC-LC or Opus - counted only");
            } else if (type == 110) {
                if (e->open_port(e->ctx, s->conn_id, SP_TCP, "screen-data", (int)type, &dport) != 0) {
                    SLOG(e, "SETUP: stream screen: socket open failed\n"); continue;
                }
                int o = bpw_add(&w, arr, 0, bpw_dict(&w));
                bpw_kint(&w, o, "type", type);
                bpw_kint(&w, o, "dataPort", dport);   /* D-067: {type, dataPort} only, like MIB3 and LIVI */
                /* geometry/avcc for the media module (media note 5): spellings are tried,
                 * absence logged - whether iOS sends them per-stream is an on-car unknown */
                s->scr_w = (u32)bp_dict_int(&d, sd, "width", bp_dict_int(&d, sd, "widthPixels", 0));
                s->scr_h = (u32)bp_dict_int(&d, sd, "height", bp_dict_int(&d, sd, "heightPixels", 0));
                s->scr_latency_ms = (u32)bp_dict_int(&d, sd, "latencyMs", 0);
                const u8 *av; u32 avl;
                if (bp_get_data(&d, bp_dict_get(&d, sd, "avcc"), &av, &avl) == 0 && avl && avl <= sizeof(s->avcc)) {
                    memcpy(s->avcc, av, avl);
                    s->avcc_len = avl;
                }
                SLOG(e, "SETUP: stream screen(110) -> dataPort=%u geometry=%ux%u%s avcc=%u bytes latencyMs=%u (H.264 %s)\n",
                     dport, s->scr_w, s->scr_h, (s->scr_w && s->scr_h) ? "" : "(not sent)",
                     s->avcc_len, s->scr_latency_ms, e->cfg && ((wcar_cfg *)e->cfg)->media ? "decoded when -X" : "counted, not decoded");
            } else if (type == 130) {
                /* D-071: DataStreams. Only the iAP one (LIVI IAP_DATASTREAM_UUID) is ours: a TCP tunnel whose
                 * 'comm' packages carry the phone's iAP2 link bytes; the key is salted with the stream's "seed".
                 * D-073: the phone names the stream kind in "clientTypeUUID" (LIVI stack.rs setup_data_stream; trial 27
                 * sent it 12 times while we read "uuid" and refused each one); "uuid" stays as a fallback. */
                char uuid[48];
                bp_dict_str(&d, sd, "clientTypeUUID", uuid, sizeof(uuid));
                if (!uuid[0]) bp_dict_str(&d, sd, "uuid", uuid, sizeof(uuid));
                char seed[40];
                seed[0] = 0;
                int sn = bp_dict_get(&d, sd, "seed");
                u64 sv;
                if (sn >= 0 && bp_get_int(&d, sn, &sv) == 0) {
                    char dec[24]; int dn = 0;
                    if (!sv) dec[dn++] = '0';
                    while (sv) { dec[dn++] = (char)('0' + (int)(sv % 10)); sv /= 10; }
                    int k = 0; while (dn) seed[k++] = dec[--dn]; seed[k] = 0;
                } else if (sn >= 0) {
                    bp_get_str(&d, sn, seed, sizeof(seed));
                }
                if (strncasecmp(uuid, "E9459FD0-BCAD-4C45-820F-1E72447EF2F2", 36) != 0 || !e->cfg->iapchan || !s->pv_have) {
                    SLOG(e, "SETUP: DataStream (130) uuid=%s - not handled (%s)\n", uuid[0] ? uuid : "-",
                         !e->cfg->iapchan ? "no tunnel engine" : !s->pv_have ? "no pair-verify secret" : "not the iAP stream");
                    continue;
                }
                if (e->open_port(e->ctx, s->conn_id, SP_TCP, "iap-data", 130, &dport) != 0) {
                    SLOG(e, "SETUP: iAP DataStream: socket open failed\n"); continue;
                }
                int o = bpw_add(&w, arr, 0, bpw_dict(&w));
                bpw_kint(&w, o, "type", 130);
                bpw_kint(&w, o, "streamID", 1);
                bpw_kint(&w, o, "dataPort", dport);
                cp_stream *slot = 0;
                for (int q = 0; q < SESS_STREAMS_MAX && !slot; q++) if (s->sc[q].stype == 130) slot = &s->sc[q];
                for (int q = 0; q < SESS_STREAMS_MAX && !slot; q++) if (s->sc[q].stype < 0) slot = &s->sc[q];
                if (slot) {
                    memset(slot, 0, sizeof(*slot));
                    slot->stype = 130;
                    cps_stream_key_str(s->pv_shared, seed, CPS_INFO_OUT, slot->key);
                    slot->have = 1;
                }
                SLOG(e, "SETUP: iAP DataStream (130) -> dataPort=%u seed=%s - iAP2 moves into the session (tunnel)\n", dport, seed);
                s->nstreams++;
                if (e->event) e->event(e->ctx, s->conn_id, "STREAM_SETUP", "iAP tunnel(130)");
                continue;
            } else {
                SLOG(e, "SETUP: Unsupported stream type %u %s - skipped (MH2p behaviour)\n", (u32)type, stream_name(type));
                continue;
            }
            /* D-068: the stream key (cpstream.h, LIVI stack.rs stream_key): HKDF of the pair-verify secret, salted
             * with this stream's streamConnectionID. Without pair-verify (transient pair-setup) LIVI refuses the
             * stream; we keep it and count its bytes. A repeated SETUP of the same type replaces its entry. */
            {
                cp_stream *slot = 0;
                for (int q = 0; q < SESS_STREAMS_MAX && !slot; q++) if (s->sc[q].stype == (int)type) slot = &s->sc[q];
                for (int q = 0; q < SESS_STREAMS_MAX && !slot; q++) if (s->sc[q].stype < 0) slot = &s->sc[q];
                if (slot) {
                    memset(slot, 0, sizeof(*slot));
                    slot->stype = (int)type;
                    slot->scid = scid;
                    if (type != 110) {
                        slot->fmt = bp_dict_int(&d, sd, "audioFormat", 0);
                        if (cps_pcm_format(slot->fmt, &slot->rate, &slot->ch) != 0) {
                            slot->rate = slot->ch = 0;
                            if (cps_aac_format(slot->fmt, &slot->rate, &slot->ch) == 0) slot->aac = 1;   /* D-081 */
                            else if (cps_opus_format(slot->fmt, &slot->rate, &slot->ch) == 0) slot->opus = 1;   /* D-082 */
                        }
                        slot->lat_ms = (u32)bp_dict_int(&d, sd, "audioLatencyMs", 0);
                        memcpy(slot->atype, atype, sizeof(slot->atype));
                        /* D-068: the phone names its own dataPort when it wants our microphone (LIVI setup_audio
                         * mic_plan: telephony / Siri); PCM, or Opus since D-084 (opusenc_wcar.c) */
                        slot->mic_port = (u16)bp_dict_int(&d, sd, "dataPort", 0);
                        u32 fpp = (u32)bp_dict_int(&d, sd, "framesPerPacket", 0);
                        slot->mic_spp = fpp ? fpp : (slot->rate ? slot->rate / 50 : 0);
                    }
                    if (s->pv_have) {
                        cps_stream_key(s->pv_shared, scid, CPS_INFO_OUT, slot->key);
                        slot->have = 1;
                        if (slot->mic_port) {
                            cps_stream_key(s->pv_shared, scid, CPS_INFO_IN, slot->mic_key);
                            SLOG(e, "SETUP: stream %s: the phone takes our microphone at its port %u (%u samples/packet, %s)\n",
                                 stream_name(type), slot->mic_port, slot->mic_spp,
                                 slot->opus ? "Opus" : slot->aac ? "AAC-LC - no uplink" : slot->rate ? "PCM" : "not PCM - no uplink");
                        }
                        SLOG(e, "SETUP: stream %s key derived (DataStream-Salt%llu, Output key)%s - payload will be DECRYPTED\n",
                             stream_name(type), (unsigned long long)scid, scid ? "" : " [no streamConnectionID: salt id 0]");
                    } else {
                        SLOG(e, "SETUP: stream %s stays counted-only (no pair-verify secret%s)\n", stream_name(type),
                             s->keys_have ? ": transient pairing" : ", no control keys");
                    }
                }
            }
            s->nstreams++;
            if (e->event) e->event(e->ctx, s->conn_id, "STREAM_SETUP", stream_name(type));
        }
    }
    int len = bpw_write(&w, r, out, cap);
    if (len < 0) { reply(rs, 500, "Internal Server Error"); return 1; }
    reply(rs, 200, "OK");
    rs->ctype = "application/x-apple-binary-plist"; rs->body = out; rs->blen = (u32)len;
    return 1;
}

/* D-081: the /feedback reply, as LIVI's build_feedback (stack.rs): while the session has audio streams, one entry per
 * stream with type and sampleRate and, once its first packet arrived, streamConnectionID, timestamp (now on the phone's
 * clock: our NTP + the measured offset), timestampRawNs and sampleTime (the RTP sample sounding now: first packet's
 * timestamp + elapsed * rate - the stream's audioLatencyMs - our 80 ms output). 0 = no audio stream: a plain 200. */
int session_build_feedback(const sess_state *s, u8 *out, u32 cap)
{
    static bpw w;
    int n = 0;
    for (int i = 0; i < SESS_STREAMS_MAX; i++)
        if (s->sc[i].stype >= 96 && s->sc[i].stype <= 102) n++;
    if (!n) return 0;
    bpw_init(&w);
    int r = bpw_dict(&w);
    int arr = bpw_add(&w, r, "streams", bpw_array(&w));
    s64 now_us = timing_local_us();
    for (int i = 0; i < SESS_STREAMS_MAX; i++) {
        const cp_stream *k = &s->sc[i];
        if (k->stype < 96 || k->stype > 102) continue;
        int d = bpw_add(&w, arr, 0, bpw_dict(&w));
        bpw_kint(&w, d, "type", (u64)k->stype);
        bpw_kint(&w, d, "sampleRate", k->rate ? k->rate : 48000);
        if (k->fb_started && k->rate) {
            s64 played_us = now_us - k->fb_first_us - (s64)(k->lat_ms + 80) * 1000LL;
            if (played_us < 0) played_us = 0;
            u32 st = k->fb_first_ts + (u32)((u64)played_us * k->rate / 1000000ULL);
            bpw_kint(&w, d, "streamConnectionID", k->scid);
            bpw_kint(&w, d, "timestamp", timing_local_ntp_now() + (u64)timing_offset_ntp());
            bpw_kint(&w, d, "timestampRawNs", (u64)now_us * 1000ULL);
            bpw_kint(&w, d, "sampleTime", st);
        }
    }
    int len = bpw_write(&w, r, out, cap);
    return len > 0 ? len : 0;
}

int session_handle(sess_state *s, const sess_env *e, const wreq *rq, wresp *rs)
{
    static u8 out[16384 + OEM_PNG_MAX];   /* D-067: /info grew (modes, viewAreas, audioFormats per audioType); D-073 + icon */
    static bp_doc d;
    static u32 feedback_n;

    if (wreq_is(rq, "OPTIONS", 0)) {
        reply(rs, 200, "OK");
        extra_add(rs, "Public: ANNOUNCE, SETUP, RECORD, PAUSE, FLUSH, TEARDOWN, OPTIONS, GET_PARAMETER, SET_PARAMETER, POST, GET\r\n");
        return 1;
    }
    if (wreq_is(rq, "GET", "/info")) {
        if (rq->blen) parse_and_log(e, "GET /info request", rq->body, rq->blen, &d);
        int n = session_build_info(e, out, sizeof(out));
        if (n < 0) { reply(rs, 500, "Internal Server Error"); return 1; }
        SLOG(e, "GET /info: replying %d-byte plist (features 0x%x,0x%x, %s)\n", n, e->cfg->features_hi, e->cfg->features_lo,
             rq->encrypted ? "encrypted" : "in the clear");
        {   /* D-065: what the phone is told about the screen and audio (the trial-20/22 suspects) */
            u32 mw = e->cfg->disp_mm_w, mh = e->cfg->disp_mm_h;
            if (!mw || !mh) { mw = (e->cfg->disp_w * 177 + 500) / 1000; mh = (e->cfg->disp_h * 177 + 500) / 1000; }
            SLOG(e, "GET /info: profile %s srcvers %s features 0x%X_%08X statusFlags %u; display %ux%u px, %ux%u mm (%s), features 0xA, viewAreas; modes; audioFormats %u (%s%s%s); bluetoothIDs %s; keepAlive %s; wire %s\n",
                 e->cfg->profile, e->cfg->srcvers, e->cfg->info_features_hi, e->cfg->info_features_lo, e->cfg->status_flags,
                 e->cfg->disp_w, e->cfg->disp_h, mw, mh, e->cfg->disp_mm_w ? "from the HMI" : "0.177 mm/px default",
                 e->cfg->no102 ? 8u : 9u,
                 e->cfg->audio_stock ? "stock PCM 0x8010/0x10, 3 latencies" :
                 e->cfg->noopus ? "LIVI PCM 0xC3FC/0x4154, 8 latencies" : "LIVI PCM 0xC3FC/0x4154 + Opus 0x70000000 out, 8 latencies",
                 e->cfg->no102 ? "" : " + 102 media AAC-LC 0x800000 and its latency",
                 e->cfg->audio_stock ? "" : e->cfg->noopusin ? "; mic in PCM only (-q off)"
                                                             : "; mic in Opus 0x70004154 on default/telephony/speechRecognition",
                 e->cfg->btmac[0] ? "[1]" : "(none)",
                 e->cfg->keepalive_mib3 == 2 ? "false/true (stats)" : e->cfg->keepalive_mib3 ? "true/true (mib3)" : "false/false (LIVI)",
                 e->cfg->legacy_wire ? "legacy (2.23: Server 320.17.3, Audio-Latency, extra keys, our latencies)"
                                     : e->cfg->audio_stock ? "parity (LIVI keys; stock latencies)" : "parity (LIVI keys, latencies all 0, 102 default)");
            if (e->cfg->oem_label[0])
                SLOG(e, "GET /info: OEM app tile \"%s\" (%s%u x %u, %u B PNG%s)\n", e->cfg->oem_label,
                     e->cfg->oem_png ? "icon " : "NO icon: label only, ", e->cfg->oem_w, e->cfg->oem_h, e->cfg->oem_png_len,
                     !e->cfg->oem_png ? "" : e->cfg->oem_livi ? ", LIVI oemIcons form" : ", stock oemIcon form");
        }
        reply(rs, 200, "OK"); rs->ctype = "application/x-apple-binary-plist"; rs->body = out; rs->blen = (u32)n;
        if (e->event) e->event(e->ctx, s->conn_id, "INFO", rq->encrypted ? "after verify" : "before pairing");
        return 1;
    }
    if (wreq_is(rq, "POST", "/auth-setup")) {
        u32 on = 0;
        SLOG(e, "/auth-setup: %u-byte MFi SAP request (first byte %u)\n", rq->blen, rq->blen ? rq->body[0] : 0);
        if (!e->mfi) {
            SLOG(e, "/auth-setup: MFi SAP unavailable in this build/run (-m not given or libairplay APSMFiSAP_* missing) -> 501\n");
            reply(rs, 501, "Not Implemented");
            return 1;
        }
        if (e->mfi(e->ctx, rq->body, rq->blen, out, sizeof(out), &on) != 0) {
            SLOG(e, "/auth-setup: MFi SAP exchange failed -> 500\n");
            if (e->event) e->event(e->ctx, s->conn_id, "MFI_FAIL", "auth-setup exchange failed");
            reply(rs, 500, "Internal Server Error");
            return 1;
        }
        s->mfi_ok = 1;
        SLOG(e, "/auth-setup: MFi SAP reply %u bytes\n", on);
        reply(rs, 200, "OK"); rs->ctype = "application/octet-stream"; rs->body = out; rs->blen = on;
        if (e->event) e->event(e->ctx, s->conn_id, "MFI_AUTH", "auth-setup answered");
        return 1;
    }
    if (wreq_is(rq, "SETUP", 0)) {
        if (!rq->encrypted) SLOG(e, "SETUP arrived before pair-verify (unencrypted) - answering anyway for diagnosis\n");
        return handle_setup(s, e, rq, rs, out, sizeof(out));
    }
    if (wreq_is(rq, "RECORD", 0)) {
        s->recording = 1;
        SLOG(e, "RECORD: session active (%u streams)\n", s->nstreams);
        reply(rs, 200, "OK");
        if (e->cfg->legacy_wire) extra_add(rs, "Audio-Latency: 0\r\n");   /* D-083: LIVI and DiPlay answer RECORD with a plain 200 */
        if (e->event) e->event(e->ctx, s->conn_id, "STREAMING", s->peer_name);
        return 1;
    }
    if (wreq_is(rq, "FLUSH", 0)) {
        char ri[64]; wreq_header(rq, "RTP-Info", ri, sizeof(ri));
        SLOG(e, "FLUSH: RTP-Info=%s\n", ri);
        reply(rs, 200, "OK");
        return 1;
    }
    if (wreq_is(rq, "TEARDOWN", 0)) {
        int root = rq->blen ? parse_and_log(e, "TEARDOWN", rq->body, rq->blen, &d) : -1;
        int streams = root >= 0 ? bp_dict_get(&d, root, "streams") : -1;
        int n = bp_array_count(&d, streams);
        if (n > 0) {
            for (int i = 0; i < n; i++) {
                u64 t = bp_dict_int(&d, bp_array_item(&d, streams, i), "type", 0);
                SLOG(e, "TEARDOWN: stream %s\n", stream_name(t));
                if (e->close_ports) e->close_ports(e->ctx, s->conn_id, (int)t);
                if (s->nstreams) s->nstreams--;
            }
        } else {
            SLOG(e, "TEARDOWN: whole session\n");
            s->teardown_seen = 1;   /* SESSION_ENDED without this = err=session_lost (design 3.3) */
            session_close(s, e);
        }
        reply(rs, 200, "OK");
        return 1;
    }
    if (wreq_is(rq, "GET_PARAMETER", 0)) {
        static const char vol[] = "volume: 0.000000\r\n";
        SLOG(e, "GET_PARAMETER: %.*s\n", (int)(rq->blen < 64 ? rq->blen : 64), (const char *)rq->body);
        reply(rs, 200, "OK"); rs->ctype = "text/parameters"; rs->body = (const u8 *)vol; rs->blen = sizeof(vol) - 1;
        return 1;
    }
    if (wreq_is(rq, "SET_PARAMETER", 0)) {
        char ct[64]; wreq_header(rq, "Content-Type", ct, sizeof(ct));
        if (bp_is_bplist(rq->body, rq->blen)) parse_and_log(e, "SET_PARAMETER", rq->body, rq->blen, &d);
        else SLOG(e, "SET_PARAMETER (%s, %u bytes): %.*s\n", ct, rq->blen, (int)(rq->blen < 120 ? rq->blen : 120), (const char *)rq->body);
        reply(rs, 200, "OK");
        return 1;
    }
    if (wreq_is(rq, "POST", "/command")) {
        int root = parse_and_log(e, "POST /command", rq->body, rq->blen, &d);
        char type[48] = {0};
        if (root >= 0) bp_dict_str(&d, root, "type", type, sizeof(type));
        if (e->event) e->event(e->ctx, s->conn_id, "COMMAND", type[0] ? type : "?");
        if (root >= 0 && !strcmp(type, "modesChanged")) {
            /* D-079: who owns what, for stage H (navigation hand-over, calls, Siri). AirPlay encoding (libairplay
             * AirPlayReceiverSessionMakeModeStateFromDictionary 0x1ff38, LIVI stack.rs): appStateID 1 speech
             * (speechMode -1 none / 1 speaking / 2 recognizing), 2 phoneCall, 3 turnByTurn; entity 0 none,
             * 1 controller (phone), 2 accessory (car); resourceID 1 main screen, 2 main audio. Nothing names the app,
             * so any CarPlay navigation app (Apple Maps, Waze, ...) shows up the same way. */
            int pa = bp_dict_get(&d, root, "params");
            int nav = 0, call = 0, speech = -1, scr = 0, aud = 0;
            int as = pa >= 0 ? bp_dict_get(&d, pa, "appStates") : -1;
            for (int i = 0; i < bp_array_count(&d, as); i++) {
                int it = bp_array_item(&d, as, i);
                int id = mode_val(&d, it, "appStateID", 0), en = mode_val(&d, it, "entity", 0);
                if (id == 1) speech = mode_val(&d, it, "speechMode", -1);
                else if (id == 2) call = en;
                else if (id == 3) nav = en;
            }
            int rs = pa >= 0 ? bp_dict_get(&d, pa, "resources") : -1;
            for (int i = 0; i < bp_array_count(&d, rs); i++) {
                int it = bp_array_item(&d, rs, i);
                int id = mode_val(&d, it, "resourceID", 0), en = mode_val(&d, it, "entity", 0);
                if (id == 1) scr = en;
                else if (id == 2) aud = en;
            }
            char md[48];
            snprintf(md, sizeof(md), "%d %d %d %d %d", nav, call, speech, scr, aud);
            if (e->event) e->event(e->ctx, s->conn_id, "MODES", md);
        }
        if (root >= 0 && !strcmp(type, "disableBluetooth")) {
            /* D-074: stock dio_manager answers with BluetoothSmartphoneIntegration.updateSmartphoneMode(CARPLAY,
             * {deviceID}); stage H does that for us, so the phone's Bluetooth address goes to the status file */
            char dev[24] = {0};
            int pa = bp_dict_get(&d, root, "params");
            if (pa >= 0) bp_dict_str(&d, pa, "deviceID", dev, sizeof(dev));
            if (e->event) e->event(e->ctx, s->conn_id, "BT_DISABLE", dev);
        }
        reply(rs, 200, "OK");
        return 1;
    }
    if (wreq_is(rq, "POST", "/feedback")) {
        int fl = session_build_feedback(s, out, sizeof(out));   /* D-081: audio stream timing, as LIVI */
        if ((feedback_n++ % 30) == 0)
            SLOG(e, "POST /feedback #%u (%u bytes; logged every 30th) -> %s\n", feedback_n, rq->blen,
                 fl > 0 ? "audio stream timing" : "200 (no audio stream)");
        reply(rs, 200, "OK");
        if (fl > 0) { rs->ctype = "application/x-apple-binary-plist"; rs->body = out; rs->blen = (u32)fl; }
        return 1;
    }
    if (wreq_is(rq, "POST", "/audioMode") || wreq_is(rq, "POST", "/diag-info") || wreq_is(rq, "POST", "/logs")) {
        if (rq->blen) parse_and_log(e, "POST (misc)", rq->body, rq->blen, &d);
        reply(rs, 200, "OK");
        return 1;
    }
    return 0;
}
