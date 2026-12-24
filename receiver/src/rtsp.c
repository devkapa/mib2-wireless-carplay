#include "rtsp.h"

#define CLOG(c, ...) do { if ((c)->env->logf) (c)->env->logf(__VA_ARGS__); } while (0)
static long cnow(rtsp_conn *c) { return c->env->clock_ms ? c->env->clock_ms() : 0; }

static int ieq_n(const u8 *a, const char *b, u32 n)
{
    for (u32 i = 0; i < n; i++) {
        u8 x = a[i], y = (u8)b[i];
        if (x >= 'A' && x <= 'Z') x = (u8)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (u8)(y + 32);
        if (x != y) return 0;
    }
    return 1;
}

static u32 slen(const char *s) { u32 n = 0; while (s[n]) n++; return n; }

/* find header value (trimmed) in the header block; returns length or -1 */
static int hdr_find(const u8 *h, u32 hlen, const char *name, const u8 **val)
{
    u32 nl = slen(name), i = 0;
    while (i < hlen) {
        u32 e = i;
        while (e < hlen && h[e] != '\n') e++;
        u32 le = e;
        if (le > i && h[le - 1] == '\r') le--;
        if (le - i > nl && h[i + nl] == ':' && ieq_n(h + i, name, nl)) {
            u32 v = i + nl + 1;
            while (v < le && (h[v] == ' ' || h[v] == '\t')) v++;
            *val = h + v;
            return (int)(le - v);
        }
        i = e + 1;
    }
    return -1;
}

static int parse_uint(const u8 *s, u32 n, u32 *out)
{
    u32 v = 0;
    if (n == 0 || n > 9) return -1;
    for (u32 i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + (u32)(s[i] - '0');
    }
    *out = v;
    return 0;
}

static u32 put_str(u8 *o, u32 n, const char *s) { while (*s) o[n++] = (u8)*s++; return n; }
static u32 put_dec(u8 *o, u32 n, u32 v)
{
    char t[11]; int k = 0;
    if (!v) t[k++] = '0';
    while (v) { t[k++] = (char)('0' + v % 10); v /= 10; }
    while (k) o[n++] = (u8)t[--k];
    return n;
}

/* one log line with the request line and all headers ("|"-joined, CR/LF stripped) */
static void log_request(rtsp_conn *c, const u8 *r, u32 hdr_end, u32 body_len, int enc)
{
    static char line[640];
    u32 k = 0;
    for (u32 i = 0; i < hdr_end && k + 4 < sizeof(line); i++) {
        u8 ch = r[i];
        if (ch == '\r') continue;
        if (ch == '\n') {
            if (i + 2 >= hdr_end) break;          /* final blank line */
            line[k++] = ' '; line[k++] = '|'; line[k++] = ' ';
            continue;
        }
        line[k++] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '.';
    }
    line[k] = 0;
    CLOG(c, "conn %d > %s [%s, body %u]\n", c->id, line, enc ? "enc" : "clear", body_len);
}

static void hexdump(rtsp_conn *c, const char *tag, const u8 *b, u32 n)
{
    static const char hx[] = "0123456789abcdef";
    char buf[3 * 48 + 1];
    u32 shown = n < 48 ? n : 48, p = 0;
    for (u32 i = 0; i < shown; i++) { buf[p++] = hx[b[i] >> 4]; buf[p++] = hx[b[i] & 15]; if ((i & 3) == 3) buf[p++] = ' '; }
    buf[p] = 0;
    CLOG(c, "conn %d %s %s%s\n", c->id, tag, buf, n > shown ? "..." : "");
}

/* transmit plaintext reply bytes: in the clear before verify, framed after */
static int emit(rtsp_conn *c, const u8 *d, u32 n, int encrypt, rtsp_send_fn send, void *sctx)
{
    if (!encrypt) return send(sctx, d, n);
    u8 fr[PAIR_FRAME_MAX + 18];
    while (n) {
        u32 chunk = n > PAIR_FRAME_MAX ? PAIR_FRAME_MAX : n;
        int fl = pair_frame_seal(&c->sess, d, chunk, fr, sizeof(fr));
        if (fl < 0 || send(sctx, fr, (u32)fl)) return -1;
        d += chunk; n -= chunk;
    }
    return 0;
}

static int respond_ex(rtsp_conn *c, int rtsp, const u8 *cseq, int cseql, int code, const char *reason,
                      const char *ctype, const char *extra, const u8 *body, u32 blen, int encrypt,
                      rtsp_send_fn send, void *sctx, long t0)
{
    static u8 msg[RTSP_OUT_BUF];
    u32 n = 0;
    n = put_str(msg, n, rtsp ? "RTSP/1.0 " : "HTTP/1.1 ");
    n = put_dec(msg, n, (u32)code);
    msg[n++] = ' ';
    n = put_str(msg, n, reason);
    /* D-083: the Server header names the version the rest of the session announces (srcvers in Bonjour, /info and iAP2
     * 0x4301), as Apple's receivers do; 2.11-2.23 sent a fixed AirTunes/320.17.3 next to srcvers 950.7.1 (-u legacy) */
    const wcar_cfg *cf = c->env && c->env->sess ? c->env->sess->cfg : 0;
    n = put_str(msg, n, "\r\nServer: AirTunes/");
    n = put_str(msg, n, cf && !cf->legacy_wire && cf->srcvers[0] ? cf->srcvers : "320.17.3");
    n = put_str(msg, n, "\r\n");
    if (cseql > 0) {
        n = put_str(msg, n, "CSeq: ");
        for (int i = 0; i < cseql && i < 32; i++) msg[n++] = cseq[i];
        n = put_str(msg, n, "\r\n");
    }
    if (extra && extra[0]) n = put_str(msg, n, extra);
    if (blen) {
        n = put_str(msg, n, "Content-Type: ");
        n = put_str(msg, n, ctype ? ctype : "application/octet-stream");
        n = put_str(msg, n, "\r\n");
    }
    n = put_str(msg, n, "Content-Length: ");
    n = put_dec(msg, n, blen);
    n = put_str(msg, n, "\r\n\r\n");           /* deliberately no Connection: close */
    if (n + blen > sizeof(msg)) { CLOG(c, "conn %d response too large (%u)\n", c->id, n + blen); return -1; }
    for (u32 i = 0; i < blen; i++) msg[n + i] = body[i];
    CLOG(c, "conn %d < %d %s (body %u%s%s) %ld ms\n", c->id, code, reason, blen, blen ? ", " : "",
         blen ? (ctype ? ctype : "application/octet-stream") : "", cnow(c) - t0);
    return emit(c, msg, n + blen, encrypt, send, sctx);
}

static int respond(rtsp_conn *c, int rtsp, const u8 *cseq, int cseql, int code, const char *reason,
                   const u8 *body, u32 blen, int encrypt, rtsp_send_fn send, void *sctx, long t0)
{
    return respond_ex(c, rtsp, cseq, cseql, code, reason, 0, 0, body, blen, encrypt, send, sctx, t0);
}

void rtsp_init(rtsp_conn *c, rtsp_env *env)
{
    volatile u8 *p = (volatile u8 *)c;
    for (u32 i = 0; i < sizeof(*c); i++) p[i] = 0;
    c->env = env;
    session_init(&c->ss, 0);
}

void rtsp_set_id(rtsp_conn *c, int id) { c->id = id; c->ss.conn_id = id; }

void rtsp_close(rtsp_conn *c)
{
    if (c->env && c->env->sess) session_close(&c->ss, c->env->sess);
}

static void state_event(rtsp_conn *c, const char *state, const char *detail)
{
    const sess_env *e = c->env->sess;
    if (e && e->event) e->event(e->ctx, c->id, state, detail);
}

/* handle one complete request in c->req[0..total); returns 0/-1 */
static int handle(rtsp_conn *c, u32 hdr_end, u32 body_len, rtsp_send_fn send, void *sctx)
{
    const u8 *r = c->req;
    long t0 = cnow(c);
    u32 le = 0;
    while (le < hdr_end && r[le] != '\r' && r[le] != '\n') le++;
    /* METHOD SP URI SP PROTO */
    u32 m_end = 0;
    while (m_end < le && r[m_end] != ' ') m_end++;
    u32 u_beg = m_end + 1, u_end = u_beg;
    while (u_end < le && r[u_end] != ' ') u_end++;
    if (m_end == 0 || u_beg >= le || u_end >= le) { CLOG(c, "conn %d malformed request line (%u bytes) - dropping\n", c->id, le); return -1; }
    int rtsp = (le - u_end - 1 >= 4 && ieq_n(r + u_end + 1, "RTSP", 4));
    const u8 *cseq = 0;
    int cseql = hdr_find(r + le, hdr_end - le, "CSeq", &cseq);
    const u8 *body = r + hdr_end;
    int enc = c->encrypted;
    int post = (m_end == 4 && ieq_n(r, "POST", 4));
    u32 ul = u_end - u_beg;
    const u8 *uri = r + u_beg;
    int is_feedback = post && ul == 9 && ieq_n(uri, "/feedback", 9);
    c->requests++;
    if (!is_feedback) log_request(c, r, hdr_end, body_len, enc);
    if (c->env->verbose && body_len && !is_feedback) hexdump(c, "  body", body, body_len);

    if (post && ul == 11 && ieq_n(uri, "/pair-setup", 11) && !enc) {
        static u8 out[PAIR_MAX_MSG];
        u32 on = 0;
        u8 st = 0;
        tlv8_get(body, body_len, TLV_STATE, &st, 1);
        if (st == 1) state_event(c, "PAIRING", "pair-setup M1");
        if (pair_setup_step(&c->ps, c->env->id, c->env->grp, body, body_len, out, sizeof(out), &on) != 0) {
            CLOG(c, "conn %d pair-setup: unparseable request - closing\n", c->id);
            return -1;
        }
        int done = c->ps.done, tdone = c->ps.transient_done;
        int rc = respond(c, rtsp, cseq, cseql, 200, "OK", out, on, 0, send, sctx, t0);
        if (done) {
            CLOG(c, "conn %d pair-setup complete (M6 sent) in %ld ms\n", c->id, cnow(c) - t0);
            if (c->env->on_paired) c->env->on_paired(c->env->id);
            c->ps.done = 0;
            state_event(c, "PAIRED", "pair-setup M6");
        }
        if (rc == 0 && tdone) {
            pair_session_start_secret(&c->sess, c->ps.session_key, 64);
            session_attach_keys(&c->ss, &c->sess, 0);   /* transient: no pv shared secret */
            c->encrypted = 1; c->transient = 1;
            c->ps.transient_done = 0;
            CLOG(c, "conn %d transient pair-setup complete; connection now encrypted (Control-* keys from SRP K)\n", c->id);
            state_event(c, "VERIFIED", "transient pair-setup");
        }
        return rc;
    }
    if (post && ul == 12 && ieq_n(uri, "/pair-verify", 12) && !enc) {
        static u8 out[PAIR_MAX_MSG];
        u32 on = 0;
        if (pair_verify_step(&c->pv, c->env->id, body, body_len, out, sizeof(out), &on) != 0) {
            CLOG(c, "conn %d pair-verify: unparseable request - closing\n", c->id);
            return -1;
        }
        int rc = respond(c, rtsp, cseq, cseql, 200, "OK", out, on, 0, send, sctx, t0);
        if (rc == 0 && c->pv.verified) {
            pair_session_start(&c->sess, &c->pv);
            session_attach_keys(&c->ss, &c->sess, c->pv.shared);
            c->encrypted = 1;                       /* everything after M4 is framed */
            CLOG(c, "conn %d pair-verify complete; connection now encrypted\n", c->id);
            state_event(c, "VERIFIED", "pair-verify");
        }
        return rc;
    }
    if (post && ul == 15 && ieq_n(uri, "/pair-pin-start", 15))
        return respond(c, rtsp, cseq, cseql, 200, "OK", 0, 0, enc, send, sctx, t0);
    if (post && ul >= 11 && ieq_n(uri, "/pair-", 6) && enc) {
        CLOG(c, "conn %d %.*s on an already encrypted connection -> 400\n", c->id, (int)ul, (const char *)uri);
        return respond(c, rtsp, cseq, cseql, 400, "Bad Request", 0, 0, enc, send, sctx, t0);
    }

    if (c->env->sess) {
        static wresp rs;
        wreq rq;
        rq.method = r; rq.mlen = m_end; rq.uri = uri; rq.ulen = ul; rq.rtsp = rtsp;
        rq.hdr = r + le; rq.hlen = hdr_end - le; rq.body = body; rq.blen = body_len; rq.encrypted = enc;
        if (session_handle(&c->ss, c->env->sess, &rq, &rs))
            return respond_ex(c, rtsp, cseq, cseql, rs.code, rs.reason, rs.ctype, rs.extra, rs.body, rs.blen, enc, send, sctx, t0);
        CLOG(c, "conn %d unhandled %.*s %.*s\n", c->id, (int)m_end, (const char *)r, (int)ul, (const char *)uri);
    }
    return respond(c, rtsp, cseq, cseql, enc ? 501 : 404, enc ? "Not Implemented" : "Not Found", 0, 0, enc, send, sctx, t0);
}

/* drain complete requests out of c->req; returns 0 / -1 */
static int drain_requests(rtsp_conn *c, rtsp_send_fn send, void *sctx)
{
    for (;;) {
        u32 he = 0; int found = 0;
        for (u32 i = 0; i + 3 < c->reqlen; i++)
            if (c->req[i] == '\r' && c->req[i+1] == '\n' && c->req[i+2] == '\r' && c->req[i+3] == '\n') { he = i + 4; found = 1; break; }
        if (!found) {
            if (c->reqlen >= RTSP_BUF) { CLOG(c, "conn %d header block exceeds %u bytes - dropping\n", c->id, (u32)RTSP_BUF); return -1; }
            return 0;
        }
        u32 clen = 0;
        const u8 *cl;
        int cll = hdr_find(c->req, he, "Content-Length", &cl);
        if (cll >= 0 && parse_uint(cl, (u32)cll, &clen) != 0) { CLOG(c, "conn %d bad Content-Length - dropping\n", c->id); return -1; }
        if (he + clen > RTSP_BUF) { CLOG(c, "conn %d Content-Length %u exceeds buffer - dropping\n", c->id, clen); return -1; }
        if (c->reqlen < he + clen) return 0;
        int was_enc = c->encrypted;
        if (handle(c, he, clen, send, sctx) != 0) return -1;
        u32 used = he + clen;
        u32 rest = c->reqlen - used;
        for (u32 i = 0; i < rest; i++) c->req[i] = c->req[used + i];
        c->reqlen = rest;
        if (!was_enc && c->encrypted && rest) {
            CLOG(c, "conn %d %u plaintext bytes pipelined after the switch to encryption - protocol error\n", c->id, rest);
            return -1;
        }
    }
}

int rtsp_feed(rtsp_conn *c, const u8 *data, u32 len, rtsp_send_fn send, void *sctx)
{
    if (c->inlen + len > RTSP_BUF) { CLOG(c, "conn %d input buffer overflow\n", c->id); return -1; }
    for (u32 i = 0; i < len; i++) c->in[c->inlen + i] = data[i];
    c->inlen += len;
    if (!c->encrypted) {
        if (c->reqlen + c->inlen > RTSP_BUF) return -1;
        for (u32 i = 0; i < c->inlen; i++) c->req[c->reqlen + i] = c->in[i];
        c->reqlen += c->inlen; c->inlen = 0;
        int r = drain_requests(c, send, sctx);
        if (r != 0) return -1;
        return 0;
    }
    for (;;) {
        u8 pt[PAIR_FRAME_MAX]; u32 ptl = 0, used = 0;
        int r = pair_frame_open(&c->sess, c->in, c->inlen, pt, sizeof(pt), &ptl, &used);
        if (r < 0) {
            CLOG(c, "conn %d encrypted frame failed authentication (first bytes %02x %02x %02x %02x)\n", c->id,
                 c->in[0], c->inlen > 1 ? c->in[1] : 0, c->inlen > 2 ? c->in[2] : 0, c->inlen > 3 ? c->in[3] : 0);
            return -1;
        }
        if (r == 0) break;
        for (u32 i = 0; i < c->inlen - used; i++) c->in[i] = c->in[used + i];
        c->inlen -= used;
        if (c->reqlen + ptl > RTSP_BUF) return -1;
        for (u32 i = 0; i < ptl; i++) c->req[c->reqlen + i] = pt[i];
        c->reqlen += ptl;
        if (drain_requests(c, send, sctx) != 0) return -1;
    }
    return 0;
}
