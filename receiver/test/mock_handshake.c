/* mock_handshake - drives ONE persistent rtsp_conn through pair-setup M1-M6,
 * pair-verify M1-M4 and encrypted follow-up requests, using the python-built
 * controller messages (no iPhone, no sockets). Input is deliberately fed in
 * odd-sized chunks to exercise partial reads, and every reply is checked for
 * the persistence rules (no "Connection: close", connection still usable). */
#include "t.h"
#include "vectors_gen.h"
#include "rtsp.h"

static u8 m_rng[128]; static u32 m_rng_len, m_rng_pos;
static int mock_rng(u8 *out, u32 n)
{
    if (m_rng_pos + n > m_rng_len) return -1;
    memcpy(out, m_rng + m_rng_pos, n); m_rng_pos += n; return 0;
}

static u8 g_tx[16384]; static u32 g_txlen;
static int tx(void *ctx, const u8 *d, u32 n) { (void)ctx; if (g_txlen + n > sizeof(g_tx)) return -1; memcpy(g_tx + g_txlen, d, n); g_txlen += n; return 0; }

static int g_paired_calls;
static void on_paired(pair_identity *id) { (void)id; g_paired_calls++; }

/* wrap a TLV body in an HTTP POST */
static u32 mkpost(u8 *o, const char *path, const u8 *body, u32 blen, int cseq)
{
    int n = snprintf((char *)o, 512, "POST %s RTSP/1.0\r\nCSeq: %d\r\nContent-Type: application/octet-stream\r\nContent-Length: %u\r\n\r\n", path, cseq, blen);
    memcpy(o + n, body, blen);
    return (u32)n + blen;
}

/* feed in chunks of `step` bytes */
static int feed_chunked(rtsp_conn *c, const u8 *d, u32 n, u32 step)
{
    for (u32 i = 0; i < n; i += step) {
        u32 k = n - i < step ? n - i : step;
        if (rtsp_feed(c, d + i, k, tx, 0) != 0) return -1;
    }
    return 0;
}

/* locate body of the response currently in g_tx */
static const u8 *resp_body(u32 *blen)
{
    for (u32 i = 0; i + 3 < g_txlen; i++)
        if (g_tx[i] == '\r' && g_tx[i+1] == '\n' && g_tx[i+2] == '\r' && g_tx[i+3] == '\n') {
            *blen = g_txlen - (i + 4);
            return g_tx + i + 4;
        }
    *blen = 0; return 0;
}
static int has(const char *needle)
{
    u32 n = (u32)strlen(needle);
    for (u32 i = 0; i + n <= g_txlen; i++) if (!memcmp(g_tx + i, needle, n)) return 1;
    return 0;
}

int main(void)
{
    static srp_group grp; static pair_identity id; static rtsp_env env; static rtsp_conn conn;
    static u8 req[4096];
    u32 bl; const u8 *body;

    srp_group_init(&grp);
    memcpy(m_rng, PAIR_PS_SALT, 16); memcpy(m_rng + 16, PAIR_PS_B, 32); memcpy(m_rng + 48, PV_ACC_EPH_SK, 32);
    m_rng_len = 80; m_rng_pos = 0;
    pair_set_rng(mock_rng);
    pair_identity_init(&id, PAIR_ACC_SEED, PAIR_ACC_ID, sizeof(PAIR_ACC_ID), SRP_CODE);
    env.grp = &grp; env.id = &id; env.on_paired = on_paired;
    rtsp_init(&conn, &env);

    static const struct { const char *path; const u8 *in; u32 inl; const u8 *want; u32 wl; } flow[] = {
        {"/pair-setup",  PS_M1, sizeof(PS_M1), PS_M2, sizeof(PS_M2)},
        {"/pair-setup",  PS_M3, sizeof(PS_M3), PS_M4, sizeof(PS_M4)},
        {"/pair-setup",  PS_M5, sizeof(PS_M5), PS_M6, sizeof(PS_M6)},
        {"/pair-verify", PV_M1, sizeof(PV_M1), PV_M2, sizeof(PV_M2)},
        {"/pair-verify", PV_M3, sizeof(PV_M3), PV_M4, sizeof(PV_M4)},
    };
    u32 steps[] = {1, 7, 64, 1000};
    for (unsigned i = 0; i < 5; i++) {
        u32 n = mkpost(req, flow[i].path, flow[i].in, flow[i].inl, (int)i + 1);
        g_txlen = 0;
        T_OK(feed_chunked(&conn, req, n, steps[i % 4]) == 0, "step %u: connection dropped", i);
        body = resp_body(&bl);
        T_OK(body && bl == flow[i].wl, "step %u: reply length %u want %u", i, bl, flow[i].wl);
        if (body && bl == flow[i].wl) T_EQ(body, flow[i].want, bl, "step %u: reply bytes", i);
        T_OK(has("RTSP/1.0 200 OK"), "step %u: not 200", i);
        T_OK(!has("Connection: close") && !has("connection: close"), "step %u: server asked to close", i);
        char cs[16]; snprintf(cs, sizeof(cs), "CSeq: %u\r\n", i + 1);
        T_OK(has(cs), "step %u: CSeq not echoed", i);
    }
    T_OK(g_paired_calls == 1, "on_paired called %d times", g_paired_calls);
    T_OK(conn.encrypted, "connection should be encrypted after pair-verify M4");
    T_OK(conn.requests == 5, "five requests expected on one connection, got %u", conn.requests);

    /* encrypted follow-up requests on the same connection (python-built frames) */
    {
        static pair_session peer;           /* controller's view: swapped keys */
        memcpy(peer.rd_key, SESS_A2C, 32); memcpy(peer.wr_key, SESS_C2A, 32);
        peer.rd_ctr = 0; peer.wr_ctr = 0;
        static const u8 *frames[2] = {SESS_REQ_FRAME, SESS_REQ_FRAME2};
        static const u32 flens[2] = {sizeof(SESS_REQ_FRAME), sizeof(SESS_REQ_FRAME2)};
        for (int k = 0; k < 2; k++) {
            g_txlen = 0;
            T_OK(feed_chunked(&conn, frames[k], flens[k], 5) == 0, "encrypted request %d dropped", k);
            u8 pt[PAIR_FRAME_MAX]; u32 ptl, used;
            int r = pair_frame_open(&peer, g_tx, g_txlen, pt, sizeof(pt), &ptl, &used);
            T_OK(r == 1 && used == g_txlen, "encrypted reply %d did not decrypt (r=%d)", k, r);
            if (r == 1) {
                pt[ptl] = 0;
                T_OK(strstr((char *)pt, "RTSP/1.0 501") != 0, "reply %d: expected 501 for /info", k);
                T_OK(strstr((char *)pt, "CSeq: 1") != 0, "reply %d: CSeq echo", k);
            }
        }
        T_OK(conn.requests == 7, "connection should have handled 7 requests, got %u", conn.requests);
        /* a corrupted frame must drop the connection */
        u8 bad[sizeof(SESS_REQ_FRAME)]; memcpy(bad, SESS_REQ_FRAME, sizeof(bad)); bad[10] ^= 1;
        T_OK(rtsp_feed(&conn, bad, sizeof(bad), tx, 0) != 0, "corrupted encrypted frame was accepted");
    }
    /* reconnect: the stored controller key lets a NEW connection go straight to pair-verify */
    {
        static rtsp_conn c2;
        m_rng_pos = 48;
        rtsp_init(&c2, &env);
        u32 n = mkpost(req, "/pair-verify", PV_M1, sizeof(PV_M1), 1);
        g_txlen = 0; T_OK(rtsp_feed(&c2, req, n, tx, 0) == 0, "reconnect verify M1");
        body = resp_body(&bl); T_OK(body && bl == sizeof(PV_M2) && !memcmp(body, PV_M2, bl), "reconnect M2");
        n = mkpost(req, "/pair-verify", PV_M3, sizeof(PV_M3), 2);
        g_txlen = 0; T_OK(rtsp_feed(&c2, req, n, tx, 0) == 0, "reconnect verify M3");
        T_OK(c2.encrypted, "reconnect not encrypted");
    }
    /* unauthenticated unknown path on a fresh connection: 404, stays open */
    {
        static rtsp_conn c3;
        rtsp_init(&c3, &env);
        const char *g = "GET /nope HTTP/1.1\r\nHost: x\r\n\r\n";
        g_txlen = 0;
        T_OK(rtsp_feed(&c3, (const u8 *)g, (u32)strlen(g), tx, 0) == 0, "404 request dropped");
        T_OK(has("HTTP/1.1 404"), "expected 404");
        /* garbage start line */
        rtsp_init(&c3, &env);
        const char *junk = "\r\n\r\n";
        T_OK(rtsp_feed(&c3, (const u8 *)junk, 4, tx, 0) != 0, "junk request not rejected");
        /* oversize body claim */
        rtsp_init(&c3, &env);
        const char *big = "POST /pair-setup RTSP/1.0\r\nContent-Length: 999999\r\n\r\n";
        T_OK(rtsp_feed(&c3, (const u8 *)big, (u32)strlen(big), tx, 0) != 0, "oversize Content-Length not rejected");
    }
    printf("mock_handshake: pair-setup M1-M6 + pair-verify M1-M4 + encrypted requests on one persistent connection\n");
    return t_done("mock_handshake");
}
