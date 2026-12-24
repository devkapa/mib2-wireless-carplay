/* v2.1 pairing + session layer, offline:
 *  1. SRP A sent WITHOUT its zero top byte (1 in 256 controllers): accepted, M4 byte-identical
 *  2. transient pair-setup (Flags 0x10) through rtsp_conn: M2/M4 byte-identical to python,
 *     connection encrypted with Control-* keys from SRP K, encrypted GET /info answered
 *  3. session layer on that connection: SETUP (session) -> eventPort/timingPort, SETUP (streams)
 *     -> data/control ports, type 130 skipped, RECORD, GET_PARAMETER, OPTIONS, TEARDOWN,
 *     /auth-setup without MFi -> 501; status events in order. */
#include "t.h"
#include "vectors_gen.h"
#include "rtsp.h"
#include "bplist.h"
#include "timing.h"

static u8 ts_r_buf[128]; static u32 ts_r_len, ts_r_pos;
static int ts_fixed_rng(u8 *out, u32 n) { if (ts_r_pos + n > ts_r_len) return -1; memcpy(out, ts_r_buf + ts_r_pos, n); ts_r_pos += n; return 0; }
static void ts_rng_set(const u8 *a, u32 al, const u8 *b, u32 bl) { memcpy(ts_r_buf, a, al); memcpy(ts_r_buf + al, b, bl); ts_r_len = al + bl; ts_r_pos = 0; }

static u8 ts_g_tx[16384]; static u32 ts_g_txlen;
static int ts_tx(void *ctx, const u8 *d, u32 n) { (void)ctx; if (ts_g_txlen + n > sizeof(ts_g_tx)) return -1; memcpy(ts_g_tx + ts_g_txlen, d, n); ts_g_txlen += n; return 0; }

/* fake socket allocator */
static int ts_n_open, ts_n_close_last_type = -99, ts_n_close_calls;
static int ts_f_open(void *ctx, int conn, int proto, const char *purpose, int stype, u16 *port)
{ (void)ctx; (void)conn; (void)proto; (void)purpose; (void)stype; *port = (u16)(40000 + ts_n_open++); return 0; }
static void ts_f_close(void *ctx, int conn, int stype) { (void)ctx; (void)conn; ts_n_close_last_type = stype; ts_n_close_calls++; }
static char ts_ev[512]; static u32 ts_evn;
static void ts_f_event(void *ctx, int conn, const char *state, const char *detail)
{
    (void)ctx; (void)conn; (void)detail;
    while (*state && ts_evn + 2 < sizeof(ts_ev)) ts_ev[ts_evn++] = *state++;
    ts_ev[ts_evn++] = ' '; ts_ev[ts_evn] = 0;
}

static u32 ts_mkreq(u8 *o, const char *method, const char *uri, const u8 *body, u32 blen, int cseq, const char *ctype)
{
    int n = snprintf((char *)o, 600, "%s %s RTSP/1.0\r\nCSeq: %d\r\n%s%s%sContent-Length: %u\r\n\r\n", method, uri, cseq,
                     ctype ? "Content-Type: " : "", ctype ? ctype : "", ctype ? "\r\n" : "", blen);
    if (blen) memcpy(o + n, body, blen);
    return (u32)n + blen;
}
static const u8 *ts_body_of(const u8 *m, u32 len, u32 *blen)
{
    for (u32 i = 0; i + 3 < len; i++)
        if (m[i] == '\r' && m[i+1] == '\n' && m[i+2] == '\r' && m[i+3] == '\n') { *blen = len - i - 4; return m + i + 4; }
    *blen = 0; return 0;
}
static int ts_has(const u8 *m, u32 len, const char *needle)
{
    u32 n = (u32)strlen(needle);
    for (u32 i = 0; i + n <= len; i++) if (!memcmp(m + i, needle, n)) return 1;
    return 0;
}

/* controller side of the encrypted channel */
static pair_session ts_peer;
static u8 ts_rx_plain[8192]; static u32 ts_rx_len;
static int ts_enc_send(rtsp_conn *c, const u8 *pt, u32 n)
{
    static u8 fr[PAIR_FRAME_MAX + 18];
    ts_g_txlen = 0;
    while (n) {
        u32 k = n > PAIR_FRAME_MAX ? PAIR_FRAME_MAX : n;
        int fl = pair_frame_seal(&ts_peer, pt, k, fr, sizeof(fr));
        if (fl < 0 || rtsp_feed(c, fr, (u32)fl, ts_tx, 0) != 0) return -1;
        pt += k; n -= k;
    }
    /* decrypt everything the accessory sent */
    ts_rx_len = 0;
    u32 off = 0;
    while (off < ts_g_txlen) {
        u32 pl, used;
        if (pair_frame_open(&ts_peer, ts_g_tx + off, ts_g_txlen - off, ts_rx_plain + ts_rx_len, sizeof(ts_rx_plain) - ts_rx_len, &pl, &used) != 1) return -2;
        ts_rx_len += pl; off += used;
    }
    return 0;
}

int main(void)
{
    static srp_group grp; static pair_identity id; static rtsp_env env; static rtsp_conn conn;
    static sess_env se; static wcar_cfg cfg; static bp_doc d;
    static u8 req[4096];
    u8 out[PAIR_MAX_MSG]; u32 on, bl; const u8 *b;

    srp_group_init(&grp);
    pair_set_rng(ts_fixed_rng);
    pair_identity_init(&id, PAIR_ACC_SEED, PAIR_ACC_ID, sizeof(PAIR_ACC_ID), SRP_CODE);

    /* 1. short A */
    {
        static pair_setup_ctx ps;
        ts_rng_set(SA_SALT, 16, SA_B_PRIV, 32);
        T_OK(pair_setup_step(&ps, &id, &grp, PS_M1, sizeof(PS_M1), out, sizeof(out), &on) == 0, "short-A M1");
        T_OK(pair_setup_step(&ps, &id, &grp, SA_M3, sizeof(SA_M3), out, sizeof(out), &on) == 0, "short-A M3");
        T_OK(on == sizeof(SA_M4) && !memcmp(out, SA_M4, on), "short-A (%d-byte A) M4 not byte-identical (len %u)", SA_A_LEN, on);
    }

    /* 2. transient pair-setup through a connection with the session layer attached */
    memcpy(cfg.name, "Test Car", 9); memcpy(cfg.devid, "02:00:5E:00:B3:01", 18); memcpy(cfg.devid_dec, "2200600359681", 14);
    memcpy(cfg.model, "AirPlayGeneric1,1", 18); memcpy(cfg.srcvers, "320.17.3", 9); memcpy(cfg.pi, "pi-test", 8);
    cfg.features_lo = 0x44540380u; cfg.features_hi = 0x61; cfg.disp_w = 800; cfg.disp_h = 480; cfg.port = 5100;
    cfg.info_features_lo = 0x5653AEE2u; cfg.info_features_hi = 0x61; cfg.status_flags = 4;   /* D-067 LIVI profile */
    memcpy(cfg.pk, PAIR_ACC_PK, 32);
    se.cfg = &cfg; se.open_port = ts_f_open; se.close_ports = ts_f_close; se.event = ts_f_event;
    env.grp = &grp; env.id = &id; env.sess = &se;
    rtsp_init(&conn, &env); rtsp_set_id(&conn, 0);
    ts_rng_set(TR_SALT, 16, TR_B_PRIV, 32);
    u32 n = ts_mkreq(req, "POST", "/pair-setup", TR_M1, sizeof(TR_M1), 1, "application/octet-stream");
    ts_g_txlen = 0; T_OK(rtsp_feed(&conn, req, n, ts_tx, 0) == 0, "transient M1 dropped");
    b = ts_body_of(ts_g_tx, ts_g_txlen, &bl);
    T_OK(b && bl == sizeof(TR_M2) && !memcmp(b, TR_M2, bl), "transient M2 not byte-identical");
    T_OK(conn.ps.transient && conn.ps.flags == 0x10, "flags 0x10 not recorded");
    n = ts_mkreq(req, "POST", "/pair-setup", TR_M3, sizeof(TR_M3), 2, "application/octet-stream");
    ts_g_txlen = 0; T_OK(rtsp_feed(&conn, req, n, ts_tx, 0) == 0, "transient M3 dropped");
    b = ts_body_of(ts_g_tx, ts_g_txlen, &bl);
    T_OK(b && bl == sizeof(TR_M4) && !memcmp(b, TR_M4, bl), "transient M4 not byte-identical");
    T_OK(conn.encrypted && conn.transient, "connection not encrypted after transient M4");
    T_OK(!id.peer_valid, "transient pairing must not store a controller");
    memcpy(ts_peer.wr_key, TR_C2A, 32); memcpy(ts_peer.rd_key, TR_A2C, 32); ts_peer.wr_ctr = ts_peer.rd_ctr = 0;
    /* python-sealed GET /info (frame counter 0) */
    ts_g_txlen = 0;
    T_OK(rtsp_feed(&conn, TR_REQ_FRAME, sizeof(TR_REQ_FRAME), ts_tx, 0) == 0, "encrypted GET /info dropped");
    ts_peer.wr_ctr = 1;
    {
        u32 off = 0; ts_rx_len = 0;
        while (off < ts_g_txlen) { u32 pl, used; if (pair_frame_open(&ts_peer, ts_g_tx + off, ts_g_txlen - off, ts_rx_plain + ts_rx_len, sizeof(ts_rx_plain) - ts_rx_len, &pl, &used) != 1) break; ts_rx_len += pl; off += used; }
        T_OK(off == ts_g_txlen && ts_has(ts_rx_plain, ts_rx_len, "RTSP/1.0 200 OK") && ts_has(ts_rx_plain, ts_rx_len, "CSeq: 3"), "GET /info reply");
        T_OK(ts_has(ts_rx_plain, ts_rx_len, "Content-Type: application/x-apple-binary-plist"), "info content type");
        b = ts_body_of(ts_rx_plain, ts_rx_len, &bl);
        int r = b ? bp_parse(&d, b, bl) : -1;
        char s[64];
        T_OK(r >= 0 && bp_dict_str(&d, r, "deviceID", s, sizeof(s)) == 0 && !strcmp(s, "02:00:5E:00:B3:01"), "info deviceID");
        T_OK(bp_dict_int(&d, r, "features", 0) == 0x615653AEE2ull && bp_dict_int(&d, r, "statusFlags", 0) == 4, "info features/statusFlags (LIVI)");
        T_OK(bp_array_count(&d, bp_dict_get(&d, r, "displays")) == 1, "info displays");
        {   /* D-067: initial modes, view area, audioFormats per audioType */
            int md = bp_dict_get(&d, r, "modes");
            int rsrc = bp_dict_get(&d, md, "resources"), as = bp_dict_get(&d, md, "appStates");
            T_OK(bp_array_count(&d, rsrc) == 2 && bp_dict_int(&d, bp_array_item(&d, rsrc, 0), "transferType", 0) == 1 &&
                 bp_dict_int(&d, bp_array_item(&d, rsrc, 1), "takeConstraint", 0) == 100 && bp_array_count(&d, as) == 3, "info modes");
            int dd = bp_array_item(&d, bp_dict_get(&d, r, "displays"), 0);
            T_OK(bp_dict_int(&d, dd, "type", 0) == 110 && bp_array_count(&d, bp_dict_get(&d, dd, "viewAreas")) == 1, "display type + viewAreas");
            T_OK(bp_array_count(&d, bp_dict_get(&d, r, "audioFormats")) == 9 && bp_array_count(&d, bp_dict_get(&d, r, "extendedFeatures")) == 2,
                 "audioFormats per audioType (8 + D-081 102) + extendedFeatures");
            int af8 = bp_array_item(&d, bp_dict_get(&d, r, "audioFormats"), 8);
            char at8[16];
            T_OK(bp_dict_int(&d, af8, "type", 0) == 102 && bp_dict_str(&d, af8, "audioType", at8, sizeof(at8)) == 0 && !strcmp(at8, "media") &&
                 bp_dict_int(&d, af8, "audioOutputFormats", 0) == 0x800000 && bp_dict_get(&d, af8, "audioInputFormats") < 0,
                 "D-081: audioFormats 102 media AAC-LC/48000/2 (0x800000), output only");
        }
        T_OK(bp_array_count(&d, bp_dict_get(&d, r, "audioLatencies")) == 9, "info audioLatencies (D-080: LIVI's 8 + D-081 102)");
        {
            int l8 = bp_array_item(&d, bp_dict_get(&d, r, "audioLatencies"), 8);
            char a8[16];
            T_OK(bp_dict_int(&d, l8, "type", 0) == 102 && bp_dict_str(&d, l8, "audioType", a8, sizeof(a8)) == 0 && !strcmp(a8, "default"),
                 "D-083: audioLatencies 102 default (LIVI/DiPlay)");
            int lat = bp_dict_get(&d, r, "audioLatencies"), allzero = 1;
            for (int i = 0; i < bp_array_count(&d, lat); i++) {
                int li = bp_array_item(&d, lat, i);
                if (bp_dict_int(&d, li, "inputLatencyMicros", 1) != 0 || bp_dict_int(&d, li, "outputLatencyMicros", 1) != 0) allzero = 0;
            }
            int l0 = bp_array_item(&d, lat, 0), l1 = bp_array_item(&d, lat, 1);
            char a1[16];
            T_OK(allzero && bp_dict_int(&d, l0, "type", 0) == 100 && bp_dict_get(&d, l0, "audioType") < 0 &&
                 bp_dict_str(&d, l1, "audioType", a1, sizeof(a1)) == 0 && !strcmp(a1, "default"),
                 "D-083: latencies in LIVI's order, every value 0 us");
            /* D-083: the eight keys LIVI does not publish are gone by default */
            static const char *gone[] = {"macAddress", "pi", "pk", "firmwareRevision", "hardwareRevision", "nightMode", "limitedUI", "txtAirPlay"};
            int none = 1;
            for (u32 i = 0; i < sizeof(gone) / sizeof(gone[0]); i++) if (bp_dict_get(&d, r, gone[i]) >= 0) none = 0;
            T_OK(none && bp_dict_get(&d, r, "deviceID") >= 0 && bp_dict_get(&d, r, "manufacturer") >= 0,
                 "D-083: no macAddress/pi/pk/firmwareRevision/hardwareRevision/nightMode/limitedUI/txtAirPlay (LIVI key set)");
        }
        {   /* D-080: LIVI's PCM masks; the type-101 plain latency entry has no audioType */
            int af0 = bp_array_item(&d, bp_dict_get(&d, r, "audioFormats"), 0);
            T_OK(bp_dict_int(&d, af0, "audioOutputFormats", 0) == 0xC3FC && bp_dict_int(&d, af0, "audioInputFormats", 0) == 0x4154,
                 "audioFormats compatibility = LIVI PCM masks (no Opus, as LIVI/DiPlay)");
            /* D-082: Opus on the voice/alert outputs, media PCM only; D-084: Opus on the default/telephony/speech inputs */
            int a2 = bp_array_item(&d, bp_dict_get(&d, r, "audioFormats"), 2), a4 = bp_array_item(&d, bp_dict_get(&d, r, "audioFormats"), 4);
            int a5 = bp_array_item(&d, bp_dict_get(&d, r, "audioFormats"), 5), a7 = bp_array_item(&d, bp_dict_get(&d, r, "audioFormats"), 7);
            T_OK(bp_dict_int(&d, a2, "audioOutputFormats", 0) == 0x7000C3FC && bp_dict_int(&d, a2, "audioInputFormats", 0) == 0x70004154,
                 "D-082/D-084: 100 default out PCM + Opus, in PCM mono + Opus (LIVI/DiPlay wirelessInput)");
            T_OK(bp_dict_int(&d, a4, "audioOutputFormats", 0) == 0x8000, "100 media stays PCM 48 kHz stereo");
            int a6 = bp_array_item(&d, bp_dict_get(&d, r, "audioFormats"), 6);
            T_OK(bp_dict_int(&d, a5, "audioOutputFormats", 0) == 0x70004154 && bp_dict_int(&d, a5, "audioInputFormats", 0) == 0x70004154 &&
                 bp_dict_int(&d, a6, "audioInputFormats", 0) == 0x70004154 &&
                 bp_dict_int(&d, a7, "audioOutputFormats", 0) == 0x7000C3FC && bp_dict_get(&d, a7, "audioInputFormats") < 0,
                 "telephony and speechRecognition carry Opus both ways, 101 default Opus out (no input)");
            int l6 = bp_array_item(&d, bp_dict_get(&d, r, "audioLatencies"), 6);
            T_OK(bp_dict_int(&d, l6, "type", 0) == 101 && bp_dict_get(&d, l6, "audioType") < 0, "audioLatencies plain type-101 entry");
        }
        /* D-081: LIVI's keepalive flags by default (false/false); -e mib3 brings back the 2.11-2.21 pair */
        T_OK(bp_dict_get(&d, r, "keepAliveLowPower") >= 0 && bp_dict_int(&d, r, "keepAliveLowPower", 1) == 0 &&
             bp_dict_get(&d, r, "keepAliveSendStatsAsBody") >= 0 && bp_dict_int(&d, r, "keepAliveSendStatsAsBody", 1) == 0,
             "info keepAliveLowPower/keepAliveSendStatsAsBody false (LIVI)");
    }
    {
        static u8 kb[20000];
        cfg.keepalive_mib3 = 1;
        int kn = session_build_info(&se, kb, sizeof(kb));
        int kr = kn > 0 ? bp_parse(&d, kb, (u32)kn) : -1;
        T_OK(kr >= 0 && bp_dict_int(&d, kr, "keepAliveLowPower", 0) == 1 && bp_dict_int(&d, kr, "keepAliveSendStatsAsBody", 0) == 1,
             "info keepalive flags true/true with -e mib3");
        cfg.keepalive_mib3 = 0;
        cfg.noopus = 1;                   /* D-082 -o off: the 2.22 PCM-only outputs */
        kn = session_build_info(&se, kb, sizeof(kb));
        kr = kn > 0 ? bp_parse(&d, kb, (u32)kn) : -1;
        T_OK(kr >= 0 && bp_dict_int(&d, bp_array_item(&d, bp_dict_get(&d, kr, "audioFormats"), 2), "audioOutputFormats", 0) == 0xC3FC,
             "-o off: no Opus bits");
        cfg.noopus = 0;
        cfg.noopusin = 1;                 /* D-084 -q off: the 2.24 PCM-only microphone inputs */
        kn = session_build_info(&se, kb, sizeof(kb));
        kr = kn > 0 ? bp_parse(&d, kb, (u32)kn) : -1;
        T_OK(kr >= 0 && bp_dict_int(&d, bp_array_item(&d, bp_dict_get(&d, kr, "audioFormats"), 2), "audioInputFormats", 0) == 0x4154 &&
             bp_dict_int(&d, bp_array_item(&d, bp_dict_get(&d, kr, "audioFormats"), 5), "audioInputFormats", 0) == 0x4154 &&
             bp_dict_int(&d, bp_array_item(&d, bp_dict_get(&d, kr, "audioFormats"), 2), "audioOutputFormats", 0) == 0x7000C3FC,
             "-q off: PCM-only inputs, Opus outputs kept");
        cfg.noopusin = 0;
        cfg.no102 = 1;                    /* D-081 -f off: the 2.21 entries */
        kn = session_build_info(&se, kb, sizeof(kb));
        kr = kn > 0 ? bp_parse(&d, kb, (u32)kn) : -1;
        T_OK(kr >= 0 && bp_array_count(&d, bp_dict_get(&d, kr, "audioFormats")) == 8 &&
             bp_array_count(&d, bp_dict_get(&d, kr, "audioLatencies")) == 8, "-f off: no 102 entries (8 formats, 8 latencies)");
        cfg.no102 = 0;
        cfg.legacy_wire = 1;              /* D-083 -u legacy: the 2.23 /info */
        kn = session_build_info(&se, kb, sizeof(kb));
        kr = kn > 0 ? bp_parse(&d, kb, (u32)kn) : -1;
        {
            int l8 = kr >= 0 ? bp_array_item(&d, bp_dict_get(&d, kr, "audioLatencies"), 8) : -1;
            int l0 = kr >= 0 ? bp_array_item(&d, bp_dict_get(&d, kr, "audioLatencies"), 0) : -1;
            char a8[16];
            T_OK(kr >= 0 && bp_dict_get(&d, kr, "macAddress") >= 0 && bp_dict_get(&d, kr, "pk") >= 0 && bp_dict_get(&d, kr, "nightMode") >= 0 &&
                 bp_dict_get(&d, kr, "firmwareRevision") >= 0 && bp_dict_str(&d, l8, "audioType", a8, sizeof(a8)) == 0 && !strcmp(a8, "media") &&
                 bp_dict_int(&d, l0, "inputLatencyMicros", 0) == 95000,
                 "-u legacy: the 2.23 keys and latency values (102 media, 95 ms)");
        }
        cfg.legacy_wire = 0;
    }

    /* 3. session layer */
    n = ts_mkreq(req, "SETUP", "rtsp://10.173.189.1/1", BPL_SETUP1, sizeof(BPL_SETUP1), 4, "application/x-apple-binary-plist");
    T_OK(ts_enc_send(&conn, req, n) == 0, "SETUP#1 transport");
    b = ts_body_of(ts_rx_plain, ts_rx_len, &bl);
    {
        int r = b ? bp_parse(&d, b, bl) : -1;
        T_OK(ts_has(ts_rx_plain, ts_rx_len, "RTSP/1.0 200 OK") && r >= 0, "SETUP#1 reply");
        T_OK(bp_dict_int(&d, r, "eventPort", 0) == 40000 && bp_dict_int(&d, r, "timingPort", 0) == 40001, "event/timing ports");
        T_OK(bp_array_count(&d, bp_dict_get(&d, r, "enabledFeatures")) == 1, "SETUP#1 enabledFeatures [viewAreas]");
        T_OK(conn.ss.setup_done && conn.ss.peer_timing_port == 50123, "peer timing port");
        T_OK(!strcmp(conn.ss.peer_model, "iPhone15,2"), "peer model '%s'", conn.ss.peer_model);
    }
    n = ts_mkreq(req, "SETUP", "rtsp://10.173.189.1/1", BPL_SETUP2, sizeof(BPL_SETUP2), 5, "application/x-apple-binary-plist");
    T_OK(ts_enc_send(&conn, req, n) == 0, "SETUP#2 transport");
    b = ts_body_of(ts_rx_plain, ts_rx_len, &bl);
    {
        int r = b ? bp_parse(&d, b, bl) : -1;
        int st = bp_dict_get(&d, r, "streams");
        T_OK(bp_array_count(&d, st) == 2, "2 supported streams (130 skipped), got %d", bp_array_count(&d, st));
        int s0 = bp_array_item(&d, st, 0), s1 = bp_array_item(&d, st, 1);
        T_OK(bp_dict_int(&d, s0, "type", 0) == 110 && bp_dict_int(&d, s0, "dataPort", 0) == 40002, "screen dataPort");
        T_OK(bp_dict_get(&d, s0, "streamConnectionID") < 0, "screen reply is {type, dataPort} only (MIB3/LIVI)");
        T_OK(bp_dict_int(&d, s1, "type", 0) == 100 && bp_dict_int(&d, s1, "dataPort", 0) == 40003 &&
             bp_dict_int(&d, s1, "controlPort", 0) == 40004 && bp_dict_int(&d, s1, "streamConnectionID", 0) == 77, "audio ports");
        T_OK(bp_dict_get(&d, r, "eventPort") < 0, "event port only in the first SETUP");
    }
    {   /* D-081: a stream-102 SETUP (AAC-LC 48 kHz, as wireless CarPlay sends music) straight into session_handle (the
         * encrypted request count above stays 12); then the /feedback body names it */
        static bpw sw;
        static u8 sb[512], fb[1024];
        bpw_init(&sw);
        int sr = bpw_dict(&sw), sa = bpw_add(&sw, sr, "streams", bpw_array(&sw)), sd = bpw_add(&sw, sa, 0, bpw_dict(&sw));
        bpw_kint(&sw, sd, "type", 102);
        bpw_kstr(&sw, sd, "audioType", "media");
        bpw_kint(&sw, sd, "audioFormat", 0x800000);
        bpw_kint(&sw, sd, "streamConnectionID", 88);
        bpw_kint(&sw, sd, "audioLatencyMs", 350);
        int sl = bpw_write(&sw, sr, sb, sizeof(sb));
        static const char m[] = "SETUP", u[] = "rtsp://10.173.189.1/1";
        wreq q; wresp a;
        memset(&q, 0, sizeof(q)); memset(&a, 0, sizeof(a));
        q.method = (const u8 *)m; q.mlen = 5; q.uri = (const u8 *)u; q.ulen = (u32)strlen(u); q.rtsp = 1;
        q.body = sb; q.blen = sl > 0 ? (u32)sl : 0; q.encrypted = 1;
        T_OK(sl > 0 && session_handle(&conn.ss, &se, &q, &a) == 1 && a.code == 200 && a.body, "SETUP 102 handled");
        int r = a.body ? bp_parse(&d, a.body, a.blen) : -1;
        int s0 = bp_array_item(&d, bp_dict_get(&d, r, "streams"), 0);
        T_OK(bp_dict_int(&d, s0, "type", 0) == 102 && bp_dict_int(&d, s0, "dataPort", 0) && bp_dict_int(&d, s0, "controlPort", 0) &&
             bp_dict_int(&d, s0, "streamConnectionID", 0) == 88, "SETUP 102 reply: type, data/control ports, streamConnectionID");
        cp_stream *k = session_stream_keys(&conn.ss, 102);
        T_OK(k && k->aac == 1 && k->rate == 48000 && k->ch == 2 && k->lat_ms == 350, "stream 102: AAC-LC 48000 x2, latency 350 ms (transient pairing: counted-only key)");
        int fl = session_build_feedback(&conn.ss, fb, sizeof(fb));
        r = fl > 0 ? bp_parse(&d, fb, (u32)fl) : -1;
        int fa = bp_dict_get(&d, r, "streams"), f102 = -1;
        for (int i = 0; i < bp_array_count(&d, fa); i++)
            if (bp_dict_int(&d, bp_array_item(&d, fa, i), "type", 0) == 102) f102 = bp_array_item(&d, fa, i);
        T_OK(f102 >= 0 && bp_dict_int(&d, f102, "sampleRate", 0) == 48000 && bp_dict_get(&d, f102, "sampleTime") < 0,
             "feedback: 102 listed with sampleRate, no timing before its first packet");
        if (k) { k->fb_started = 1; k->fb_first_ts = 1000; k->fb_first_us = timing_local_us() - 2000000LL; }
        fl = session_build_feedback(&conn.ss, fb, sizeof(fb));
        r = fl > 0 ? bp_parse(&d, fb, (u32)fl) : -1;
        fa = bp_dict_get(&d, r, "streams"); f102 = -1;
        for (int i = 0; i < bp_array_count(&d, fa); i++)
            if (bp_dict_int(&d, bp_array_item(&d, fa, i), "type", 0) == 102) f102 = bp_array_item(&d, fa, i);
        u64 stt = f102 >= 0 ? bp_dict_int(&d, f102, "sampleTime", 0) : 0;
        /* 2 s since the first packet - 350 ms latency - 80 ms output = 1.57 s = 75360 samples after timestamp 1000 */
        T_OK(f102 >= 0 && bp_dict_int(&d, f102, "streamConnectionID", 0) == 88 && bp_dict_get(&d, f102, "timestamp") >= 0 &&
             stt >= 1000 + 75360 - 960 && stt <= 1000 + 75360 + 960, "feedback: 102 streamConnectionID + timestamp + sampleTime %llu", (unsigned long long)stt);
    }
    n = ts_mkreq(req, "RECORD", "rtsp://10.173.189.1/1", 0, 0, 6, 0);
    T_OK(ts_enc_send(&conn, req, n) == 0 && ts_has(ts_rx_plain, ts_rx_len, "RTSP/1.0 200 OK") && conn.ss.recording, "RECORD");
    T_OK(!ts_has(ts_rx_plain, ts_rx_len, "Audio-Latency") && ts_has(ts_rx_plain, ts_rx_len, "Server: AirTunes/320.17.3\r\n"),
         "D-083: RECORD is a plain 200 (no Audio-Latency); Server names cfg srcvers (320.17.3 in this test)");
    n = ts_mkreq(req, "GET_PARAMETER", "rtsp://10.173.189.1/1", (const u8 *)"volume\r\n", 8, 7, "text/parameters");
    T_OK(ts_enc_send(&conn, req, n) == 0 && ts_has(ts_rx_plain, ts_rx_len, "volume: "), "GET_PARAMETER");
    n = ts_mkreq(req, "OPTIONS", "*", 0, 0, 8, 0);
    T_OK(ts_enc_send(&conn, req, n) == 0 && ts_has(ts_rx_plain, ts_rx_len, "Public: ANNOUNCE, SETUP"), "OPTIONS");
    n = ts_mkreq(req, "POST", "/auth-setup", (const u8 *)"\x01", 1, 9, "application/octet-stream");
    T_OK(ts_enc_send(&conn, req, n) == 0 && ts_has(ts_rx_plain, ts_rx_len, "RTSP/1.0 501"), "auth-setup without MFi -> 501");
    n = ts_mkreq(req, "TEARDOWN", "rtsp://10.173.189.1/1", BPL_TEARDOWN, sizeof(BPL_TEARDOWN), 10, "application/x-apple-binary-plist");
    T_OK(ts_enc_send(&conn, req, n) == 0 && ts_has(ts_rx_plain, ts_rx_len, "RTSP/1.0 200 OK") && ts_n_close_last_type == 100, "TEARDOWN stream 100");
    n = ts_mkreq(req, "TEARDOWN", "rtsp://10.173.189.1/1", 0, 0, 11, 0);
    T_OK(ts_enc_send(&conn, req, n) == 0 && ts_n_close_last_type == -1 && !conn.ss.setup_done, "TEARDOWN session");
    n = ts_mkreq(req, "FOO", "/bar", 0, 0, 12, 0);
    T_OK(ts_enc_send(&conn, req, n) == 0 && ts_has(ts_rx_plain, ts_rx_len, "RTSP/1.0 501"), "unknown -> 501");
    T_OK(conn.requests == 12, "12 requests on one connection, got %u", conn.requests);
    T_OK(strstr(ts_ev, "PAIRING") && strstr(ts_ev, "VERIFIED") && strstr(ts_ev, "INFO") && strstr(ts_ev, "SESSION ") &&
         strstr(ts_ev, "STREAM_SETUP") && strstr(ts_ev, "STREAMING") && strstr(ts_ev, "SESSION_ENDED"), "events: %s", ts_ev);
    printf("session: short-A + transient pair-setup + SETUP/RECORD/TEARDOWN on one encrypted connection\n");
    return t_done("test_session");
}
