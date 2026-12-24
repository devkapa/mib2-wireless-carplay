/* cpstream.c - see cpstream.h for the wire formats and their evidence. */
#include "cpstream.h"
#include "crypto_wcar.h"

void cps_stream_key(const u8 shared[32], u64 scid, const char *info, u8 key[32])
{
    char salt[48];
    /* "DataStream-Salt" + the streamConnectionID in decimal, unsigned (LIVI id_text: the bplist integer as u64;
     * MIB3 libairplay formats the same salt with "DataStream-Salt%llu", 0x252bb) */
    char dec[24];
    int n = 0;
    u64 v = scid;
    if (!v) dec[n++] = '0';
    while (v) { dec[n++] = (char)('0' + (int)(v % 10)); v /= 10; }
    const char *p = "DataStream-Salt";
    u32 k = 0;
    while (*p) salt[k++] = *p++;
    while (n) salt[k++] = dec[--n];
    salt[k] = 0;
    u32 il = 0;
    while (info[il]) il++;
    hkdf_sha512(shared, 32, (const u8 *)salt, k, (const u8 *)info, il, key, 32);
}

void cps_stream_key_str(const u8 shared[32], const char *seed, const char *info, u8 key[32])
{
    char salt[96];
    const char *p = "DataStream-Salt";
    u32 k = 0;
    while (*p) salt[k++] = *p++;
    while (*seed && k + 1 < sizeof(salt)) salt[k++] = *seed++;
    salt[k] = 0;
    u32 il = 0;
    while (info[il]) il++;
    hkdf_sha512(shared, 32, (const u8 *)salt, k, (const u8 *)info, il, key, 32);
}

/* ------------------------------------------------------------------ screen */

static u32 rd32le(const u8 *b) { return (u32)b[0] | ((u32)b[1] << 8) | ((u32)b[2] << 16) | ((u32)b[3] << 24); }

static void nonce_le(u8 nonce[12], u64 ctr)
{
    for (int i = 0; i < 4; i++) nonce[i] = 0;
    for (int i = 0; i < 8; i++) nonce[4 + i] = (u8)(ctr >> (8 * i));
}

void cps_screen_init(cps_screen *s, u8 *buf, u32 cap, const u8 *key)
{
    u8 *b = buf; u32 c = cap;
    volatile u8 *p = (volatile u8 *)s;
    for (u32 i = 0; i < sizeof(*s); i++) p[i] = 0;
    s->buf = b; s->cap = c;
    if (key) { for (int i = 0; i < 32; i++) s->key[i] = key[i]; s->have_key = 1; }
}

/* one complete message at s->buf[0 .. 128+body) */
static void handle(cps_screen *s, u32 body, cps_screen_fn fn, void *ctx)
{
    u8 *hdr = s->buf, *b = s->buf + CPS_SCR_HDR;
    int op = hdr[4];
    if (op == CPS_OP_CONFIG) {
        s->configs++;
        if (fn) fn(ctx, CPS_OP_CONFIG, hdr, b, body);
        return;
    }
    if (op != CPS_OP_FRAME) {
        s->other++;
        if (op == CPS_OP_STATS && body >= 40 && memcmp(b, "bplist00", 8) == 0 && fn) fn(ctx, CPS_OP_STATS, hdr, b, body);
        return;
    }
    if (body < 16) {                                  /* LIVI: too short for a tag -> sent in the clear */
        s->clear++; s->frames++;
        if (fn) fn(ctx, CPS_OP_FRAME, hdr, b, body);
        return;
    }
    if (!s->have_key) { s->ctr++; s->auth_fail++; return; }   /* counted only */
    u8 nonce[12];
    nonce_le(nonce, s->ctr);
    /* open in place: crypto_wcar authenticates the ciphertext before it XORs, block by block, same index */
    if (chacha20poly1305_open(s->key, nonce, hdr, CPS_SCR_HDR, b, body - 16, b + body - 16, b) != 0) {
        /* the phone advances its counter per frame it sends; a frame we could not open would leave us one behind
         * for ever, so try the next counter once before giving up on this frame (LIVI keeps the counter) */
        nonce_le(nonce, s->ctr + 1);
        if (chacha20poly1305_open(s->key, nonce, hdr, CPS_SCR_HDR, b, body - 16, b + body - 16, b) != 0) {
            s->auth_fail++;
            return;
        }
        s->resync++;
        s->ctr++;
    }
    s->ctr++;
    s->frames++;
    if (fn) fn(ctx, CPS_OP_FRAME, hdr, b, body - 16);
}

int cps_screen_push(cps_screen *s, const u8 *data, u32 n, cps_screen_fn fn, void *ctx)
{
    if (s->dead) return -1;
    s->bytes += n;
    while (n) {
        if (s->skip) {                                  /* discarding an oversized frame */
            u32 t = n < s->skip ? n : s->skip;
            s->skip -= t; data += t; n -= t;
            continue;
        }
        u32 room = s->cap - s->len;
        u32 t = n < room ? n : room;
        for (u32 i = 0; i < t; i++) s->buf[s->len + i] = data[i];
        s->len += t; data += t; n -= t;
        for (;;) {
            if (s->len < CPS_SCR_HDR) break;
            u32 body = rd32le(s->buf);
            if (body > CPS_SCR_MAXBODY) { s->dead = 1; return -1; }
            if (CPS_SCR_HDR + body > s->cap) {
                /* will never fit: drop the header and whatever of the body is buffered, skip the rest; a sealed
                 * frame still consumed one nonce on the phone side */
                if (s->buf[4] == CPS_OP_FRAME && body >= 16) s->ctr++;
                s->skipped++;
                u32 have = s->len - CPS_SCR_HDR;
                s->skip = body - have;
                s->len = 0;
                break;
            }
            if (s->len < CPS_SCR_HDR + body) break;
            handle(s, body, fn, ctx);
            u32 used = CPS_SCR_HDR + body, rest = s->len - used;
            for (u32 i = 0; i < rest; i++) s->buf[i] = s->buf[used + i];
            s->len = rest;
        }
        if (s->len == s->cap && !s->skip) { s->dead = 1; return -1; }   /* cannot happen: every header resolves */
    }
    return 0;
}

u32 cps_avcc_locate(const u8 *body, u32 len, const u8 **out)
{
    /* LIVI detect_codec: search for an 'avcC' tag from offset 4 on; without one the body itself is the record */
    for (u32 i = 4; i + 4 <= len; i++) {
        if (body[i] == 'a' && body[i + 1] == 'v' && body[i + 2] == 'c' && body[i + 3] == 'C') {
            *out = body + i + 4;
            return len - i - 4;
        }
    }
    *out = body;
    return len;
}

u32 cps_f32_to_u32(const u8 b[4])
{
    u32 v = rd32le(b);
    if (v >> 31) return 0;                          /* negative */
    int e = (int)((v >> 23) & 0xff);
    u32 m = v & 0x7fffff;
    if (e == 0xff || e < 126) return 0;             /* NaN/inf, or < 0.5 */
    if (e > 126 + 24) return 0;                     /* > 2^24: implausible for a screen */
    m |= 0x800000;                                  /* value = m * 2^(e-150) */
    int sh = 150 - e;
    if (sh <= 0) return m << (-sh);
    return (m + (1u << (sh - 1))) >> sh;            /* round half up */
}

/* ------------------------------------------------------------------- audio */

int cps_audio_open(const u8 key[32], const u8 *pkt, u32 n, u8 *out, u32 cap)
{
    if (n < CPS_RTP_HDR + CPS_RTP_TAIL) return -1;
    u32 ct = n - CPS_RTP_HDR - CPS_RTP_TAIL;
    if (CPS_RTP_HDR + ct > cap) return -1;
    u8 nonce[12];
    for (int i = 0; i < 4; i++) nonce[i] = 0;
    for (int i = 0; i < 8; i++) nonce[4 + i] = pkt[n - 8 + i];
    if (chacha20poly1305_open(key, nonce, pkt + 4, 8, pkt + CPS_RTP_HDR, ct, pkt + n - CPS_RTP_TAIL, out + CPS_RTP_HDR) != 0)
        return -1;
    for (int i = 0; i < CPS_RTP_HDR; i++) out[i] = pkt[i];
    return (int)(CPS_RTP_HDR + ct);
}

int cps_audio_seal(const u8 key[32], const u8 rtp_hdr[12], u64 ctr, const u8 *pt, u32 n, u8 *out, u32 cap)
{
    if (CPS_RTP_HDR + n + CPS_RTP_TAIL > cap) return -1;
    u8 nonce[12];
    nonce_le(nonce, ctr);
    for (int i = 0; i < CPS_RTP_HDR; i++) out[i] = rtp_hdr[i];
    if (chacha20poly1305_seal(key, nonce, rtp_hdr + 4, 8, pt, n, out + CPS_RTP_HDR, out + CPS_RTP_HDR + n) != 0) return -1;
    for (int i = 0; i < 8; i++) out[CPS_RTP_HDR + n + 16 + i] = nonce[4 + i];
    return (int)(CPS_RTP_HDR + n + CPS_RTP_TAIL);
}

void cps_pcm16_swap(u8 *p, u32 n)
{
    for (u32 i = 0; i + 1 < n; i += 2) { u8 t = p[i]; p[i] = p[i + 1]; p[i + 1] = t; }
}

int cps_opus_format(u64 fmt, u32 *rate, u32 *ch)
{
    if (fmt == 0x10000000ULL) { *rate = 16000; *ch = 1; return 0; }
    if (fmt == 0x20000000ULL) { *rate = 24000; *ch = 1; return 0; }
    if (fmt == 0x40000000ULL) { *rate = 48000; *ch = 1; return 0; }
    return -1;
}

int cps_aac_format(u64 fmt, u32 *rate, u32 *ch)
{
    if (fmt == 0x800000ULL) { *rate = 48000; *ch = 2; return 0; }
    if (fmt == 0x400000ULL) { *rate = 44100; *ch = 2; return 0; }
    return -1;
}

int cps_pcm_format(u64 fmt, u32 *rate, u32 *ch)
{
    static const struct { u32 bit, rate, ch; } T[] = {
        {0x4, 8000, 1}, {0x8, 8000, 2}, {0x10, 16000, 1}, {0x20, 16000, 2}, {0x40, 24000, 1}, {0x80, 24000, 2},
        {0x100, 32000, 1}, {0x200, 32000, 2}, {0x400, 44100, 1}, {0x800, 44100, 2}, {0x4000, 48000, 1}, {0x8000, 48000, 2},
    };
    for (u32 i = 0; i < sizeof(T) / sizeof(T[0]); i++)
        if (fmt == T[i].bit) { *rate = T[i].rate; *ch = T[i].ch; return 0; }
    return -1;
}
