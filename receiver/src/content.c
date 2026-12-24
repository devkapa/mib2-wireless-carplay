/* content.c - implementation of the content seam (content.h). Pure logic, no sockets, no
 * framework: host-testable from a capture file and on-car from the daemon's select loop.
 *
 * Video framing notes (media note 9.4 + 2.4): the stock 210.81 ProcessFrames reads a
 * fixed header into the screen object, then a body of self[0x48] bytes, opcode in
 * self[0x4c] (0=VideoConfig 1=VideoFrame 2=KeepAlive 3=ForceKeyFrame 4=Ignore
 * 5=KeepAliveWithBody), timestamps u64 at self[0x50]/self[0x58]. The NetSocket wrapper
 * fills the struct straight from the wire, so the on-wire header mirrors the struct:
 * the candidate layout used here is [u32 x0][u32 len @+8][u32 opcode @+12][u64 ts @+16]
 * [u64 ts2 @+24] = 32 bytes, and it is only ACCEPTED when it validates (opcode <= 5,
 * sane length); otherwise the parser falls back to raw Annex-B scanning, which works for
 * a raw elementary stream and never mis-decodes a framed one into the decoder (no start
 * codes at frame boundaries -> undecodable bytes are counted, not emitted). The decision
 * is made once per connection on the first bytes and logged by the caller.
 */
#include "content.h"
#include "timing.h"
#include "cpstream.h"       /* cps_pcm16_swap */

#define SCR_BUF_MAX   (512 * 1024)
#define SCR_QUEUE     6
#define SCR_AU_MAX    (256 * 1024)                 /* one Annex-B access unit (a 1264x640 IDR is well below) */
#define AUD_BUF_MAX   (128 * 1024)

/* ---- screen (stream 110, TCP byte stream) ---- */
static u8  scr_buf[SCR_BUF_MAX];
static u32 scr_len;
static u8  scr_out[SCR_QUEUE][SCR_AU_MAX];
static u32 scr_out_len[SCR_QUEUE], scr_out_ts_valid[SCR_QUEUE];
static u64 scr_out_ts[SCR_QUEUE];
static int scr_out_isconf[SCR_QUEUE];
static u32 scr_q_head, scr_q_count;
static u32 aus, dropped;
static int mode;                                   /* 0 undecided, 1 raw, 2 framed, 3 CarPlay 128-byte (D-068) */
static u32 nal_len_size = 4;                       /* AVCC NAL length field size, from the avcC record */
static u8  avcc_rec[256];                          /* avcC from SETUP (parameter sets live in it) */
static u32 avcc_len;

/* ---- audio (streams 96..102, UDP RTP) ---- */
/* D-068: one PCM channel per stock output (0 = main audio 100/102, 1 = alt audio 101) */
typedef struct {
    u8  buf[AUD_BUF_MAX];
    u32 head, count;                               /* byte ring */
    u32 frames, drop, loss;
    u16 last_seq; int have_seq;
} audch;
static audch ach[CONTENT_AUD_CH];
static int pcm_be;                                 /* payload is S16BE (CarPlay wire, D-068): swap to S16LE */

static void q_push(const u8 *data, u32 len, u64 ts, int isconf)
{
    if (len > sizeof(scr_out[0])) { dropped++; return; }
    if (scr_q_count == SCR_QUEUE) { dropped++; return; }   /* consumer too slow: drop new */
    u32 slot = (scr_q_head + scr_q_count) % SCR_QUEUE;
    memcpy(scr_out[slot], data, len);
    scr_out_len[slot] = len;
    scr_out_ts[slot] = ts;
    scr_out_ts_valid[slot] = 1;
    scr_out_isconf[slot] = isconf;
    scr_q_count++;
}

/** find the next Annex-B start code at/after off; returns the index of the START of its
 *  zero-run (so 00 00 00 01 stays whole) or -1 */
static int find_sc(const u8 *b, u32 len, u32 off)
{
    while (off + 3 <= len) {
        if (b[off] == 0 && b[off + 1] == 0 && b[off + 2] == 1) {
            while (off > 0 && b[off - 1] == 0) off--;   /* keep 00 00 00 01 in one piece */
            return (int)off;
        }
        off++;
    }
    return -1;
}

/** NAL type of the NAL starting at a start code (skips 00 00 01 or 00 00 00 01) */
static int nal_type_at(const u8 *b, u32 sc, u32 blen)
{
    u32 p = sc;
    u32 z = 0;
    while (p < blen && b[p] == 0) { z++; p++; }
    if (p < blen && b[p] == 1 && z >= 2 && p + 1 < blen) return b[p + 1] & 0x1f;
    return -1;
}

/* raw Annex-B AU assembly: an access unit ends where the NEXT VCL NAL (types 1..5)
 * begins after the pending one already holds a VCL NAL. Parameter sets ahead of a
 * frame stay prepended to that frame's AU. */
static void raw_feed(u32 recv_us)
{
    for (;;) {
        int sc = find_sc(scr_buf, scr_len, 0);
        if (sc < 0) { scr_len = 0; return; }           /* no start code: not ours, drop */
        if (sc > 0) { memmove(scr_buf, scr_buf + sc, scr_len - (u32)sc); scr_len -= (u32)sc; }
        u32 au_end = 0;
        int au_has_vcl = 0;
        u32 pos = 0;
        while (pos + 3 <= scr_len) {
            int nsc = find_sc(scr_buf, scr_len, pos);
            if (nsc < 0) break;
            u32 s = (u32)nsc;
            int nt = nal_type_at(scr_buf, s, scr_len);
            if (nt >= 1 && nt <= 5) {
                if (au_has_vcl) { au_end = s; break; } /* the next frame starts here */
                au_has_vcl = 1;
            }
            pos = s + 3;                               /* scan on after this start code */
        }
        if (!au_end) return;                           /* no complete AU yet: wait */
        q_push(scr_buf, au_end, recv_us, 0);
        aus++;
        memmove(scr_buf, scr_buf + au_end, scr_len - au_end);
        scr_len -= au_end;
    }
}

/* framed mode: [u32 x0][u32 len][u32 opcode][u64 ts][u64 ts2] header candidates */
#define FR_HDR 32
static void framed_feed(u32 recv_us)
{
    for (;;) {
        if (scr_len < FR_HDR) return;
        u32 len = ((u32)scr_buf[8] << 24) | ((u32)scr_buf[9] << 16) | ((u32)scr_buf[10] << 8) | scr_buf[11];
        u32 op  = ((u32)scr_buf[12] << 24) | ((u32)scr_buf[13] << 16) | ((u32)scr_buf[14] << 8) | scr_buf[15];
        if (op > 5 || len > SCR_BUF_MAX / 2 || (len == 0 && op != 2 && op != 3)) {
            /* invalid: give up on framed mode for this connection (caller logs) */
            mode = 1;
            return;
        }
        if (scr_len < FR_HDR + len) return;            /* body not complete yet */
        u64 ts = 0;
        for (int i = 0; i < 8; i++) ts = (ts << 8) | scr_buf[16 + i];
        const u8 *body = scr_buf + FR_HDR;
        if (op == 0 || op == 1) {
            /* VideoConfig (0) / VideoFrame (1): both are fed to the decoder by stock */
            int conf = (op == 0) || (len >= 5 && (body[4] & 0x1f) == 7);
            q_push(body, len, ts ? (u64)timing_phone_ntp_to_local_us(ts) : recv_us, conf);
            aus++;
        }
        /* op 2/3/5 keep-alives / key-frame requests: consumed, not decoded */
        memmove(scr_buf, scr_buf + FR_HDR + len, scr_len - FR_HDR - len);
        scr_len -= FR_HDR + len;
    }
}

void content_screen_packet(const u8 *pkt, u32 len, u64 recv_us)
{
    if (scr_len + len > SCR_BUF_MAX) {                 /* overflow: drop the oldest half */
        memmove(scr_buf, scr_buf + scr_len / 2, scr_len - scr_len / 2);
        scr_len -= scr_len / 2;
        dropped++;
    }
    memcpy(scr_buf + scr_len, pkt, len);
    scr_len += len;
    if (mode == 0) {
        /* first bytes decide the framing (media note: log the first header bytes) */
        if (scr_len >= 4 && ((scr_buf[0] == 0 && scr_buf[1] == 0 && scr_buf[2] == 1) ||
                             (scr_buf[0] == 0 && scr_buf[1] == 0 && scr_buf[2] == 0 && scr_buf[3] == 1)))
            mode = 1;
        else if (scr_len >= FR_HDR)
            mode = 2;                                   /* try the opcode framing; falls back to raw */
        else
            return;                                     /* not enough bytes yet */
    }
    if (mode == 1) raw_feed(recv_us);
    else framed_feed(recv_us);
}

void content_screen_flush(void)
{
    if (mode != 1 || !scr_len) return;
    /* does the pending buffer hold a VCL NAL? then it is a complete frame waiting
     * for its successor (which will never come) - emit it now */
    u32 pos = 0;
    while (pos + 3 <= scr_len) {
        int nsc = find_sc(scr_buf, scr_len, pos);
        if (nsc < 0) break;
        if (nal_type_at(scr_buf, (u32)nsc, scr_len) >= 1 && nal_type_at(scr_buf, (u32)nsc, scr_len) <= 5) {
            u64 ts = scr_out_ts_valid[(scr_q_head + SCR_QUEUE - 1) % SCR_QUEUE];
            q_push(scr_buf, scr_len, ts, 0);
            aus++;
            scr_len = 0;
            return;
        }
        pos = (u32)nsc + 3;
    }
}

/* ---- D-068: the CarPlay screen stream (cpstream.h) hands over whole messages: an avcC record (config) or one
 * frame in AVCC form (big-endian NAL lengths). Both are queued AS THEY ARE: the stock ScreenStreamProcessData, once
 * the "avcc" property is set, walks each frame with H264GetNextNALUnit(.., self[0x34] = the avcC NAL length size, ..)
 * and builds the Annex-B buffer itself (start code + NAL per unit, libairplay 0x7f4b0-0x7f4f0, FACT-ARTIFACT) - the
 * stock wired path hands it the phone's frame body unchanged. A config AU carries the avcC record for the decoder
 * setup and is never fed as a frame. */
static int avcc_valid(const u8 *avcc, u32 len)
{
    /* ISO 14496-15 avcC: version 1, profile, compat, level, 0xFC|lengthSizeMinusOne, 0xE0|numSPS, {u16 len, SPS}*,
     * numPPS, {u16 len, PPS}* */
    if (!avcc || len < 7 || avcc[0] != 1) return 0;
    u32 p = 6, nsps = avcc[5] & 0x1f, total = 0;
    for (int pass = 0; pass < 2; pass++) {
        u32 cnt = nsps;
        if (pass) { if (p >= len) return 0; cnt = avcc[p++]; }
        for (u32 k = 0; k < cnt; k++) {
            if (p + 2 > len) return 0;
            u32 n = ((u32)avcc[p] << 8) | avcc[p + 1];
            p += 2;
            if (!n || p + n > len) return 0;
            p += n; total++;
        }
    }
    return total > 0 && (avcc[4] & 3) != 2;              /* a 3-byte length field is not valid */
}

int content_screen_config(const u8 *avcc, u32 len, u64 ts_us)
{
    if (!avcc_valid(avcc, len) || len > sizeof(avcc_rec)) { dropped++; return -1; }
    nal_len_size = (avcc[4] & 3) + 1u;
    mode = 3;
    content_set_avcc(avcc, len);
    q_push(avcc, len, ts_us, 1);
    aus++;
    return 0;
}

int content_screen_avcc_frame(const u8 *au, u32 len, u64 ts_us)
{
    /* validate the AVCC structure (a garbled frame must not reach the hardware decoder); queue it unchanged */
    u32 p = 0, ls = nal_len_size, nals = 0;
    if (ls != 1 && ls != 2 && ls != 4) { dropped++; return -1; }
    while (p < len) {
        if (p + ls > len) { dropped++; return -1; }
        u32 n = 0;
        for (u32 k = 0; k < ls; k++) n = (n << 8) | au[p + k];
        p += ls;
        if (n > len - p) { dropped++; return -1; }
        p += n;
        if (n) nals++;
    }
    if (!nals) { dropped++; return -1; }
    mode = 3;
    q_push(au, len, ts_us, 0);
    aus++;
    return 0;
}

void content_set_avcc(const u8 *avcc, u32 len)
{
    if (!avcc || !len || len > sizeof(avcc_rec)) return;
    memcpy(avcc_rec, avcc, len);
    avcc_len = len;
}

int content_screen_next(content_au *out)
{
    if (!scr_q_count) return 0;
    u32 slot = scr_q_head;
    out->data = scr_out[slot];
    out->len = scr_out_len[slot];
    out->ts_us = scr_out_ts[slot];
    out->is_config = scr_out_isconf[slot];
    scr_q_head = (scr_q_head + 1) % SCR_QUEUE;
    scr_q_count--;
    return 1;
}

/* ---- audio ---- */
static void aud_push(audch *c, const u8 *pcm, u32 len)
{
    if (len > AUD_BUF_MAX) { c->drop++; return; }
    if (c->count + len > AUD_BUF_MAX) {                 /* drop the oldest to make room */
        u32 freeup = c->count + len - AUD_BUF_MAX;
        if (freeup > c->count) freeup = c->count;
        c->head = (c->head + freeup) % AUD_BUF_MAX;
        c->count -= freeup;
        c->drop++;
    }
    u32 tail = (c->head + c->count) % AUD_BUF_MAX;
    u32 first = AUD_BUF_MAX - tail;
    if (first > len) first = len;
    memcpy(c->buf + tail, pcm, first);
    if (len > first) memcpy(c->buf, pcm + first, len - first);
    c->count += len;
    c->frames++;
}

void content_audio_packet_ch(int ch, const u8 *pkt, u32 len, u64 recv_us)
{
    (void)recv_us;
    if (ch < 0 || ch >= CONTENT_AUD_CH) return;
    audch *c = &ach[ch];
    if (len < 12) { c->drop++; return; }
    if ((pkt[0] >> 6) != 2) { c->drop++; return; }     /* RTP v2 */
    u32 cc = pkt[0] & 0x0f;
    u32 hl = 12 + 4 * cc;
    if (len < hl) { c->drop++; return; }
    if (pkt[0] & 0x10) {                                /* header extension */
        if (len < hl + 4) { c->drop++; return; }
        u32 xlen = ((u32)pkt[hl + 2] << 8) | pkt[hl + 3];
        hl += 4 + 4 * xlen;
        if (len < hl) { c->drop++; return; }
    }
    u32 pad = (pkt[0] & 0x20) ? pkt[len - 1] : 0;       /* padding count */
    if (pad >= len - hl) { c->drop++; return; }
    u16 seq = (u16)(((u32)pkt[2] << 8) | pkt[3]);
    if (c->have_seq) {
        u16 d = (u16)(seq - c->last_seq);
        if (d == 0 || d > 0x8000) { c->drop++; return; }   /* duplicate / stale */
        if (d > 1) c->loss += (u32)d - 1;
    }
    c->last_seq = seq; c->have_seq = 1;
    u32 n = len - hl - pad;
    if (pcm_be) {
        static u8 le[AUD_BUF_MAX];
        if (n > sizeof(le)) { c->drop++; return; }
        memcpy(le, pkt + hl, n);
        cps_pcm16_swap(le, n);
        aud_push(c, le, n);
        return;
    }
    aud_push(c, pkt + hl, n);
}

void content_audio_packet(const u8 *pkt, u32 len, u64 recv_us) { content_audio_packet_ch(0, pkt, len, recv_us); }

void content_audio_pcm_be(int on) { pcm_be = on; }

int content_audio_next_ch(int ch, content_au *out)
{
    if (ch < 0 || ch >= CONTENT_AUD_CH) return 0;
    audch *c = &ach[ch];
    if (!c->count) return 0;
    u32 n = c->count;
    if (n > AUD_BUF_MAX / 2) n = AUD_BUF_MAX / 2;       /* hand out at most half the ring */
    static u8 aud_out[AUD_BUF_MAX / 2];
    u32 first = AUD_BUF_MAX - c->head;
    if (first > n) first = n;
    memcpy(aud_out, c->buf + c->head, first);
    if (n > first) memcpy(aud_out + first, c->buf, n - first);
    c->head = (c->head + n) % AUD_BUF_MAX;
    c->count -= n;
    out->data = aud_out;
    out->len = n;
    out->ts_us = 0;
    out->is_config = 0;
    return 1;
}

int content_audio_next(content_au *out) { return content_audio_next_ch(0, out); }

void content_audio_reset_ch(int ch)
{
    if (ch < 0 || ch >= CONTENT_AUD_CH) return;
    audch *c = &ach[ch];
    c->head = c->count = c->frames = c->drop = c->loss = 0;
    c->have_seq = 0;
}

void content_reset(void)
{
    scr_len = 0; scr_q_head = 0; scr_q_count = 0; aus = 0; dropped = 0; mode = 0; nal_len_size = 4;
    for (int c = 0; c < CONTENT_AUD_CH; c++) content_audio_reset_ch(c);
}

u32 content_screen_aus(void) { return aus; }
u32 content_screen_dropped(void) { return dropped; }
u32 content_audio_frames(void) { return ach[0].frames + ach[1].frames; }
u32 content_audio_dropped(void) { return ach[0].drop + ach[0].loss + ach[1].drop + ach[1].loss; }
const char *content_screen_mode(void) { return mode == 1 ? "raw-annexb" : mode == 2 ? "opcode-framed" : mode == 3 ? "carplay-avcc" : "undecided"; }
