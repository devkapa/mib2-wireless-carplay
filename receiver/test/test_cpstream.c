/* test_cpstream.c - host test of src/cpstream.c (D-068) against test/cpstream_vectors.h (python `cryptography`,
 * independent of crypto_wcar.c), plus the screen path into the content seam (AVCC -> Annex-B). */
#include "t.h"
#include "plat.h"
#include "cpstream.h"
#include "content.h"
#include "cpstream_vectors.h"

static u8 acc[CPS_SCR_HDR + 4096];
static int n_cfg, n_frm, n_stats;
static u8 got_cfg[256]; static u32 got_cfg_len, got_w, got_h;
static u8 got_frm[2][128]; static u32 got_frm_len[2];

static void on_msg(void *ctx, int op, const u8 *hdr, u8 *body, u32 len)
{
    (void)ctx;
    if (op == CPS_OP_STATS) { n_stats++; return; }
    if (op == CPS_OP_CONFIG) {
        const u8 *rec;
        got_cfg_len = cps_avcc_locate(body, len, &rec);
        if (got_cfg_len <= sizeof(got_cfg)) memcpy(got_cfg, rec, got_cfg_len);
        got_w = cps_f32_to_u32(hdr + 16); got_h = cps_f32_to_u32(hdr + 20);
        n_cfg++;
        content_screen_config(rec, got_cfg_len, 0);
        return;
    }
    if (n_frm < 2 && len <= sizeof(got_frm[0])) { memcpy(got_frm[n_frm], body, len); got_frm_len[n_frm] = len; }
    n_frm++;
    content_screen_avcc_frame(body, len, 0);
}

static void reset_seen(void) { n_cfg = n_frm = 0; got_cfg_len = got_w = got_h = 0; got_frm_len[0] = got_frm_len[1] = 0; }

/* D-098: the phone's statistics records sit between frames: a bplist is handed over, anything else is only counted,
 * and neither moves the frame counter */
static void stats_records(void)
{
    static u8 m[128 + 48], work[4096];
    cps_screen s;
    n_stats = 0;
    cps_screen_init(&s, work, sizeof(work), 0);
    m[0] = 48; m[4] = CPS_OP_STATS;
    memcpy(m + 128, "bplist00", 8);
    for (u32 i = 0; i < sizeof(m); i++) cps_screen_push(&s, m + i, 1, on_msg, 0);
    T_OK(n_stats == 1 && s.other == 1 && s.ctr == 0 && !s.dead, "screen: statistics record handed over");
    memcpy(m + 128, "whatever", 8);
    cps_screen_push(&s, m, sizeof(m), on_msg, 0);
    T_OK(n_stats == 1 && s.other == 2 && s.ctr == 0 && !s.dead, "screen: a non-bplist record is only counted");
}

int main(void)
{
    stats_records();
    u8 k[32];
    /* key schedule */
    cps_stream_key(cpv_shared, CPV_SCID, CPS_INFO_OUT, k);
    T_EQ(k, cpv_key_out, 32, "DataStream Output key (scid > 2^63 printed unsigned)");
    cps_stream_key(cpv_shared, CPV_SCID, CPS_INFO_IN, k);
    T_EQ(k, cpv_key_in, 32, "DataStream Input key");
    cps_stream_key(cpv_shared, 7, CPS_INFO_OUT, k);
    T_EQ(k, cpv_key_7, 32, "DataStream Output key, scid 7");

    /* screen: the whole capture in every chunk size from 1 byte to all of it */
    static u8 data[sizeof(cpv_screen)];
    int all_ok = 1;
    for (u32 step = 1; step <= sizeof(cpv_screen); step = step < 64 ? step + 1 : step * 2) {
        cps_screen s;
        reset_seen();
        content_reset();
        memcpy(data, cpv_screen, sizeof(data));
        cps_screen_init(&s, acc, sizeof(acc), cpv_key_out);
        int rc = 0;
        for (u32 off = 0; off < sizeof(data) && rc == 0; off += step)
            rc = cps_screen_push(&s, data + off, sizeof(data) - off < step ? (u32)sizeof(data) - off : step, on_msg, 0);
        int ok = rc == 0 && n_cfg == 1 && n_frm == 2 && s.frames == 2 && s.other == 1 && s.auth_fail == 0 && s.resync == 0 &&
                 got_cfg_len == sizeof(cpv_avcc) && memcmp(got_cfg, cpv_avcc, sizeof(cpv_avcc)) == 0 && got_w == 1264 && got_h == 640 &&
                 got_frm_len[0] == sizeof(cpv_f0_pt) && memcmp(got_frm[0], cpv_f0_pt, sizeof(cpv_f0_pt)) == 0 &&
                 got_frm_len[1] == sizeof(cpv_f1_pt) && memcmp(got_frm[1], cpv_f1_pt, sizeof(cpv_f1_pt)) == 0;
        if (!ok) { all_ok = 0; printf("  chunk size %u: rc %d cfg %d frm %d auth_fail %u other %u w %u h %u\n", step, rc, n_cfg, n_frm, s.auth_fail, s.other, got_w, got_h); }
    }
    T_OK(all_ok, "screen: config + 2 sealed frames + keep-alive, any TCP chunking");

    /* the same through the content seam: the avcC record as a config AU, then the two AVCC frames UNCHANGED (the stock
     * ScreenStreamProcessData converts AVCC itself once "avcc" is set) */
    {
        content_au au;
        int c = content_screen_next(&au);
        T_OK(c && au.is_config && au.len == sizeof(cpv_avcc) && memcmp(au.data, cpv_avcc, sizeof(cpv_avcc)) == 0,
             "content: config AU = the avcC record (%u bytes)", c ? au.len : 0);
        c = content_screen_next(&au);
        T_OK(c && !au.is_config && au.len == sizeof(cpv_f0_pt) && memcmp(au.data, cpv_f0_pt, sizeof(cpv_f0_pt)) == 0,
             "content: frame 0 queued as AVCC, unchanged");
        c = content_screen_next(&au);
        T_OK(c && au.len == sizeof(cpv_f1_pt) && memcmp(au.data, cpv_f1_pt, sizeof(cpv_f1_pt)) == 0, "content: frame 1 unchanged");
        T_OK(!content_screen_next(&au), "content: queue drained");
        T_OK(strcmp(content_screen_mode(), "carplay-avcc") == 0, "content: mode carplay-avcc");
        T_OK(content_screen_avcc_frame((const u8 *)"\0\0\0\x09\x65", 5, 0) != 0, "content: truncated AVCC NAL rejected");
        T_OK(content_screen_avcc_frame((const u8 *)"\0\0\0\x01\x65\0\0\0\x01", 9, 0) != 0, "content: Annex-B start code read as AVCC is rejected");
        T_OK(content_screen_config((const u8 *)"\x02\x64\0\x1f\xff\xe1", 6, 0) != 0, "content: bad avcC rejected");
        T_OK(!content_screen_next(&au), "content: nothing malformed queued");
    }

    /* a frame that fails authentication is dropped; the next one (counter + 1) still opens via the resync */
    {
        cps_screen s;
        reset_seen();
        memcpy(data, cpv_screen, sizeof(data));
        data[CPV_F1_OFF - 128 - 1] ^= 1;                 /* last tag byte of frame 0 (just before the keep-alive) */
        cps_screen_init(&s, acc, sizeof(acc), cpv_key_out);
        cps_screen_push(&s, data, sizeof(data), on_msg, 0);
        T_OK(s.auth_fail == 1 && s.frames == 1 && s.resync == 1 && got_frm_len[0] == sizeof(cpv_f1_pt), "screen: tampered frame dropped, next opens with resync");
    }
    /* without a key frames are counted, never handed on */
    {
        cps_screen s;
        reset_seen();
        cps_screen_init(&s, acc, sizeof(acc), 0);
        cps_screen_push(&s, cpv_screen, sizeof(cpv_screen), on_msg, 0);
        T_OK(n_cfg == 1 && n_frm == 0 && s.auth_fail == 2, "screen: no key -> config passes, frames counted sealed");
    }
    /* an implausible size stops the parser; an oversized frame is skipped and costs one nonce */
    {
        cps_screen s;
        static u8 small[CPS_SCR_HDR + 16];
        u8 bad[CPS_SCR_HDR];
        memset(bad, 0, sizeof(bad)); bad[3] = 0x7f;      /* 2 GB body */
        cps_screen_init(&s, acc, sizeof(acc), cpv_key_out);
        T_OK(cps_screen_push(&s, bad, sizeof(bad), on_msg, 0) == -1 && s.dead, "screen: implausible size stops parsing");
        reset_seen();
        cps_screen_init(&s, small, sizeof(small), cpv_key_out);
        /* frame 0 does not fit a 16-byte body buffer: skipped (counter 0 consumed); config too; frame 1 too */
        cps_screen_push(&s, cpv_screen, sizeof(cpv_screen), on_msg, 0);
        T_OK(s.skipped == 3 && s.ctr == 2 && s.other == 1 && !s.dead, "screen: oversized messages skipped, nonces kept in step (skipped %u ctr %llu)",
             s.skipped, (unsigned long long)s.ctr);
    }

    /* trial 25 regression: a 100 KB frame (the AEAD MAC used to go through a static 8 KB buffer). Seal the python
     * vector's plaintext, compare SHA-512(ciphertext||tag), then push a sealed frame of that size through the parser */
    {
        static u8 hdr[CPS_SCR_HDR], msg[CPS_SCR_HDR + CPV_BIG + 16], big_acc[CPS_SCR_HDR + CPV_BIG + 64];
        u8 *pt = msg + CPS_SCR_HDR;
        for (u32 i = 0; i < CPS_SCR_HDR; i++) hdr[i] = 0;
        u32 bl = CPV_BIG + 16;
        hdr[0] = (u8)bl; hdr[1] = (u8)(bl >> 8); hdr[2] = (u8)(bl >> 16); hdr[3] = (u8)(bl >> 24);
        for (u32 i = 24; i < CPS_SCR_HDR; i++) hdr[i] = (u8)((i * 7) & 0xff);
        for (u32 i = 0; i < CPV_BIG; i++) pt[i] = (u8)((i * 7 + (i >> 9)) & 0xff);
        u8 nonce[12] = {0}, tag[16], h[64];
        nonce[4] = 2;
        static u8 ct[CPV_BIG + 16];
        chacha20poly1305_seal(cpv_key_out, nonce, hdr, CPS_SCR_HDR, pt, CPV_BIG, ct, ct + CPV_BIG);
        sha512(ct, CPV_BIG + 16, h);
        T_OK(memcmp(h, cpv_big_sha, 64) == 0, "100 KB frame sealed == python (SHA-512)");
        /* through the parser: counter 0, sealed in place behind the header */
        nonce[4] = 0;
        for (u32 i = 0; i < CPS_SCR_HDR; i++) msg[i] = hdr[i];
        chacha20poly1305_seal(cpv_key_out, nonce, hdr, CPS_SCR_HDR, pt, CPV_BIG, pt, tag);
        for (int i = 0; i < 16; i++) pt[CPV_BIG + i] = tag[i];
        cps_screen s;
        reset_seen();
        content_reset();
        cps_screen_init(&s, big_acc, sizeof(big_acc), cpv_key_out);
        for (u32 off = 0; off < sizeof(msg); off += 65536)
            cps_screen_push(&s, msg + off, sizeof(msg) - off < 65536 ? (u32)(sizeof(msg) - off) : 65536, 0, 0);
        T_OK(s.frames == 1 && s.auth_fail == 0, "100 KB frame opens through the parser (frames %u, auth_fail %u)", s.frames, s.auth_fail);
    }

    /* audio */
    {
        u8 out[256];
        int n = cps_audio_open(cpv_key_out, cpv_audio, sizeof(cpv_audio), out, sizeof(out));
        T_OK(n == (int)(12 + sizeof(cpv_pcm_be)) && memcmp(out, cpv_rtp, 12) == 0 && memcmp(out + 12, cpv_pcm_be, sizeof(cpv_pcm_be)) == 0,
             "audio: open (AAD = RTP 4..12, trailing 8-byte nonce)");
        u8 sealed[256];
        int m = cps_audio_seal(cpv_key_out, cpv_rtp, 5, cpv_pcm_be, sizeof(cpv_pcm_be), sealed, sizeof(sealed));
        T_OK(m == (int)sizeof(cpv_audio) && memcmp(sealed, cpv_audio, sizeof(cpv_audio)) == 0, "audio: seal == python vector");
        sealed[20] ^= 0x80;
        T_OK(cps_audio_open(cpv_key_out, sealed, (u32)m, out, sizeof(out)) == -1, "audio: tampered datagram refused");
        T_OK(cps_audio_open(cpv_key_out, cpv_audio, 30, out, sizeof(out)) == -1, "audio: short datagram refused");
        memcpy(out, cpv_pcm_be, sizeof(cpv_pcm_be));
        cps_pcm16_swap(out, sizeof(cpv_pcm_be));
        T_OK(out[0] == 1 && out[1] == 0 && out[2] == 0xfe && out[3] == 0xff, "audio: S16BE -> S16LE");

        /* through the content seam with the BE flag: the ring holds S16LE */
        content_reset();
        content_audio_pcm_be(1);
        content_audio_packet(out, 0, 0);                   /* empty: dropped, no crash */
        n = cps_audio_open(cpv_key_out, cpv_audio, sizeof(cpv_audio), out, sizeof(out));
        content_audio_packet(out, (u32)n, 0);
        content_au au;
        T_OK(content_audio_next(&au) && au.len == sizeof(cpv_pcm_be) && au.data[0] == 1 && au.data[1] == 0 && au.data[14] == 0x00 && au.data[15] == 0x80,
             "content: audio payload swapped to S16LE");
        content_audio_pcm_be(0);
    }

    /* formats + helpers */
    {
        u32 r = 0, c = 0;
        T_OK(cps_pcm_format(0x8000, &r, &c) == 0 && r == 48000 && c == 2, "pcm 0x8000 = 48k stereo");
        T_OK(cps_pcm_format(0x10, &r, &c) == 0 && r == 16000 && c == 1, "pcm 0x10 = 16k mono");
        T_OK(cps_pcm_format(0x8010, &r, &c) == -1, "pcm: a mask is not one format");
        T_OK(cps_pcm_format(0x1000000, &r, &c) == -1, "pcm: AAC is not PCM");
        const u8 f1264[4] = {0x00, 0x00, 0x9e, 0x44}, fhalf[4] = {0x00, 0x00, 0x00, 0x3f}, fneg[4] = {0x00, 0x00, 0x80, 0xbf};
        T_OK(cps_f32_to_u32(f1264) == 1264 && cps_f32_to_u32(fhalf) == 1 && cps_f32_to_u32(fneg) == 0, "f32 -> u32");
        const u8 *rec;
        T_OK(cps_avcc_locate(cpv_avcc, sizeof(cpv_avcc), &rec) == sizeof(cpv_avcc) && rec == cpv_avcc, "avcC without a tag = the body");
    }
    return t_done("test_cpstream");
}
