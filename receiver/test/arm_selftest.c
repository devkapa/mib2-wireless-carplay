/* One on-unit (or host) binary that runs every offline suite in a single
 * process: Ed25519 17/17 (+ bulk sample), ChaCha20-Poly1305, HKDF, X25519,
 * SRP-3072, the python-built golden pairing transcript, the persistent-
 * connection handshake, bplist and the v2.1 session layer.
 *
 *   wcar_selftest            install gate: bulk loops limited to 8 cases each and
 *                            60 s per loop, then a crypto timing report
 *   wcar_selftest --full     every bulk case, no time budget (minutes on the unit)
 *   wcar_selftest --timing   timing report only
 * Exit status 0 = everything that ran passed. */
#ifndef WCAR_HOST
#define T_NO_STDIO 1
#endif
#include "plat.h"
#include "t.h"
#define main m_ed25519
#include "selftest_ed25519.c"
#undef main
#define main m_aead
#include "test_chacha20poly1305.c"
#undef main
#define main m_srp
#include "selftest_srp.c"
#undef main
#define main m_golden
#include "test_pairing_golden.c"
#undef main
#define main m_mock
#include "mock_handshake.c"
#undef main
#define main m_bplist
#include "test_bplist.c"
#undef main
#define main m_session
#include "test_session.c"
#undef main
#include "aacdec_wcar.h"
#include "aac_vectors.h"
#include "opusdec_wcar.h"
#include "opus_vectors.h"
#include "opusenc_wcar.h"
#include "media.h"

/* D-081: the stream-102 AAC-LC decoder on this CPU (integer checks only: no libm on the unit). The vectors are a
 * 48 kHz tone, 440 Hz left / 1000 Hz right at -6 dBFS (test/aac_vectors.h): every access unit must give 1024 stereo
 * frames, the zero crossings over the middle 20480 frames must match each channel's frequency (+-3 %), and the peak
 * must be -6 dBFS (+-1.5 dB). A decoder that misbehaves here fails the install gate before any session. */
static short aac_pcm[32 * WCAR_AAC_MAXPCM];
static int m_aac(void)
{
    int bad = 0;
    u32 off = 0, total = 0;
    long t = now_ms();
    if (wcar_aac_open(0, 48000, 2) != 0) { printf("AAC open FAILED\n"); return 1; }
    for (u32 i = 0; i < AAC_VEC_N; i++) {
        u32 fr = 0;
        if (total + WCAR_AAC_FRAME > sizeof(aac_pcm) / sizeof(aac_pcm[0]) / 2) break;
        int e = wcar_aac_decode(0, AAC_VEC_DATA + off, AAC_VEC_LEN[i], aac_pcm + 2 * total, WCAR_AAC_MAXPCM, &fr);
        off += AAC_VEC_LEN[i];
        if (e != 0 || fr != WCAR_AAC_FRAME) { bad++; continue; }
        total += fr;
    }
    long dt = now_ms() - t;
    wcar_aac_close(0);
    u32 zl = 0, zr = 0, start = 4096, n = 20480;
    int pk_l = 0, pk_r = 0;
    for (u32 k = start + 1; k < start + n && k < total; k++) {
        int l0 = aac_pcm[2 * (k - 1)], l1 = aac_pcm[2 * k], r0 = aac_pcm[2 * (k - 1) + 1], r1 = aac_pcm[2 * k + 1];
        if ((l0 < 0) != (l1 < 0)) zl++;
        if ((r0 < 0) != (r1 < 0)) zr++;
        if (l1 > pk_l) pk_l = l1; if (-l1 > pk_l) pk_l = -l1;
        if (r1 > pk_r) pk_r = r1; if (-r1 > pk_r) pk_r = -r1;
    }
    /* 20480 frames = 0.4267 s: 440 Hz -> 375 crossings, 1000 Hz -> 853 */
    int ok = !bad && total >= start + n && zl >= 364 && zl <= 386 && zr >= 828 && zr <= 879 &&
             pk_l >= 13800 && pk_l <= 19500 && pk_r >= 13800 && pk_r <= 19500;
    printf("AAC-LC decode: %u access units, %u frames, %u bad, crossings L %u R %u, peak L %d R %d - %s\n",
           AAC_VEC_N, total, bad, zl, zr, pk_l, pk_r, ok ? "PASS" : "FAIL");
    printf("TIMING aac-lc decode %u AU (%u ms of audio) %ld ms\n", AAC_VEC_N, total * 1000u / 48000u, dt);
    return ok ? 0 : 1;
}

/* D-082: the Opus decoder on this CPU (Apple-encoded vectors, a 24 kHz mono 440 Hz tone at -6 dBFS, test/opus_vectors.h):
 * every packet 480 samples, 440 Hz zero crossings over the middle 9600 samples (+-3 %), peak -6 dBFS (+-1.5 dB) */
static int m_opus(void)
{
    int bad = 0;
    u32 off = 0, total = 0;
    long t = now_ms();
    if (wcar_opus_open(1, 24000, 1) != 0) { printf("OPUS open FAILED\n"); return 1; }
    for (u32 i = 0; i < OPUS_VEC_N; i++) {
        u32 fr = 0;
        if (total + WCAR_OPUS_MAXFRAME > sizeof(aac_pcm) / sizeof(aac_pcm[0])) break;
        int e = wcar_opus_decode(1, OPUS_VEC_DATA + off, OPUS_VEC_LEN[i], aac_pcm + total, WCAR_OPUS_MAXFRAME, &fr);
        off += OPUS_VEC_LEN[i];
        if (e != 0 || fr != 480) { bad++; continue; }
        total += fr;
    }
    long dt = now_ms() - t;
    wcar_opus_close(1);
    u32 z = 0, start = 2400, n = 9600;
    int pk = 0;
    for (u32 k = start + 1; k < start + n && k < total; k++) {
        int a = aac_pcm[k - 1], b = aac_pcm[k];
        if ((a < 0) != (b < 0)) z++;
        if (b > pk) pk = b; if (-b > pk) pk = -b;
    }
    /* 9600 samples = 0.4 s: 440 Hz -> 352 crossings */
    int ok = !bad && total >= start + n && z >= 341 && z <= 363 && pk >= 13800 && pk <= 19500;
    printf("Opus decode: %u packets, %u samples, %u bad, crossings %u, peak %d - %s\n", OPUS_VEC_N, total, bad, z, pk, ok ? "PASS" : "FAIL");
    printf("TIMING opus decode %u packets (%u ms of audio) %ld ms\n", OPUS_VEC_N, total * 1000u / 24000u, dt);
    return ok ? 0 : 1;
}

/* D-084: the CELT-only Opus microphone encoder on this CPU. Input = the Apple-encoded tone above decoded by libopus
 * (24 kHz, 440 Hz, -6 dBFS); encoded at 24 kHz (Siri) and, read as 48 kHz (then an 880 Hz tone), at 48 kHz (calls), then
 * decoded again: TOC and size per packet, the same zero crossings over the same middle 9600 samples (+-3 %), peak
 * -6 dBFS (+-2 dB). The encode time per 20 ms packet is what a call or Siri costs the unit's CPU. */
static short oe_out[24 * 1024];         /* 31 x 480 (24 kHz) or 15 x 960 (48 kHz) + one 120 ms decode window */
static u8 oe_pkt[32][WCAR_OPUSENC_MAXPKT];
static int m_opusenc(void)
{
    u32 off = 0, total = 0;
    if (wcar_opus_open(1, 24000, 1) != 0) { printf("Opus encode: source decoder FAILED\n"); return 1; }
    for (u32 i = 0; i < OPUS_VEC_N && total + WCAR_OPUS_MAXFRAME <= sizeof(aac_pcm) / sizeof(aac_pcm[0]); i++) {
        u32 fr = 0;
        if (wcar_opus_decode(1, OPUS_VEC_DATA + off, OPUS_VEC_LEN[i], aac_pcm + total, WCAR_OPUS_MAXFRAME, &fr) == 0) total += fr;
        off += OPUS_VEC_LEN[i];
    }
    wcar_opus_close(1);
    int fail = 0;
    static const u32 rates[2] = { 24000, 48000 };
    for (int r = 0; r < 2; r++) {
        u32 rate = rates[r], frame = rate / 50, n = total / frame, got = 0, bad = 0, len0 = 0;
        if (n > 32) n = 32;
        if (wcar_opusenc_open(0, rate, frame, wcar_opusenc_bitrate(rate)) != 0 || wcar_opus_open(0, rate, 1) != 0) {
            printf("Opus encode %u Hz: open FAILED\n", rate); fail = 1; continue;
        }
        int lens[32];
        long t = now_ms();
        for (u32 k = 0; k < n; k++) lens[k] = wcar_opusenc_encode(0, aac_pcm + k * frame, oe_pkt[k], WCAR_OPUSENC_MAXPKT);
        long dt = now_ms() - t;
        for (u32 k = 0; k < n; k++) {
            u32 fr = 0;
            if (k == 0 && lens[0] > 0) len0 = (u32)lens[0];
            if (lens[k] <= 0 || (u32)lens[k] != len0 || oe_pkt[k][0] != wcar_opusenc_toc(rate, frame) ||
                got + WCAR_OPUS_MAXFRAME > sizeof(oe_out) / sizeof(oe_out[0]) ||
                wcar_opus_decode(0, oe_pkt[k], (u32)lens[k], oe_out + got, WCAR_OPUS_MAXFRAME, &fr) != 0 || fr != frame) { bad++; continue; }
            got += fr;
        }
        wcar_opusenc_close(0); wcar_opus_close(0);
        u32 z = 0, start = 2400, w = 9600;
        int pk = 0;
        for (u32 k = start + 1; k < start + w && k < got; k++) {
            int a = oe_out[k - 1], b = oe_out[k];
            if ((a < 0) != (b < 0)) z++;
            if (b > pk) pk = b; if (-b > pk) pk = -b;
        }
        int ok = !bad && got >= start + w && z >= 341 && z <= 363 && pk >= 13000 && pk <= 20600;
        printf("Opus encode %u Hz: %u packets of %u bytes, %u bad, crossings %u, peak %d - %s\n", rate, n, len0, bad, z, pk, ok ? "PASS" : "FAIL");
        printf("TIMING opus encode %u Hz %u packets (%u ms of audio) %ld ms\n", rate, n, n * 20u, dt);
        fail |= !ok;
    }
    return fail;
}

/* D-085: the "format" bytes our stock AudioStream gets (media_pcm_desc) are the stock 36-byte PCM description on this
 * CPU too: 48000 | 'lpcm' 0x6C70636D | 12 | 4 | 1 | 4 | 2 | 16 | 0 (test/test_media.c has the provenance) */
static int m_pcmdesc(void)
{
    static const u8 want[36] = {
        0x80, 0xBB, 0x00, 0x00,  0x6D, 0x63, 0x70, 0x6C,  0x0C, 0x00, 0x00, 0x00,  0x04, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00,  0x04, 0x00, 0x00, 0x00,  0x02, 0x00, 0x00, 0x00,  0x10, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00 };
    u8 d[MEDIA_PCM_DESC_LEN];
    media_pcm_desc(48000, 2, d);
    int ok = memcmp(d, want, sizeof(want)) == 0;
    printf("AudioStream PCM description (48000 x2, 36-byte lpcm): %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

/* per-operation cost on this CPU: the numbers that decide pairing latency */
static void timing_report(void)
{
    static srp_group grp; static srp_server srv;
    u8 pk[32], sk[64], sig[64], x[32], y[32], key[32], nonce[12], buf[1024], tag[16];
    memset(buf, 0x5a, sizeof(buf)); memset(key, 1, 32); memset(nonce, 2, 12);
    long t;
    t = now_ms(); ed25519_keypair(pk, sk, ED_VECS[1].seed);              printf("TIMING ed25519 keypair   %ld ms\n", now_ms() - t);
    t = now_ms(); ed25519_sign(sig, buf, 64, sk);                        printf("TIMING ed25519 sign      %ld ms\n", now_ms() - t);
    t = now_ms(); ed25519_verify(sig, buf, 64, pk);                      printf("TIMING ed25519 verify    %ld ms\n", now_ms() - t);
    t = now_ms(); x25519_base(x, key);                                   printf("TIMING x25519 base       %ld ms\n", now_ms() - t);
    t = now_ms(); x25519(y, key, x);                                     printf("TIMING x25519 shared     %ld ms\n", now_ms() - t);
    t = now_ms(); for (int i = 0; i < 64; i++) chacha20poly1305_seal(key, nonce, 0, 0, buf, 1024, buf, tag);
    printf("TIMING chacha20poly1305 64 KiB %ld ms\n", now_ms() - t);
    t = now_ms(); srp_group_init(&grp);                                  printf("TIMING srp group init    %ld ms\n", now_ms() - t);
    t = now_ms(); srp_server_start(&srv, &grp, SRP_SALT, (const u8 *)"Pair-Setup", 10, (const u8 *)"3939", 4, SRP_B_PRIV);
    printf("TIMING srp M1->M2 (v, B) %ld ms\n", now_ms() - t);
    t = now_ms(); srp_server_set_A(&srv, &grp, SRP_A_PUB, 384);          printf("TIMING srp M3 (S)        %ld ms\n", now_ms() - t);
    fflush(0);
}

int main(int argc, char **argv)
{
    int full = 0, timing_only = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--full")) full = 1;
        else if (!strcmp(argv[i], "--timing")) timing_only = 1;
    }
    if (timing_only) { timing_report(); return 0; }
    if (!full) { t_bulk_max = 8; t_clock = now_ms; t_budget_ms = 60000; }
    printf("ARM_SELFTEST mode: %s\n", full ? "full (all bulk cases)" : "gate (bulk sample 8, 60 s budget per loop)");
    long t0 = now_ms();
    int f = 0;
    f |= m_ed25519(); f |= m_aead(); f |= m_srp(); f |= m_golden(); f |= m_mock(); f |= m_bplist(); f |= m_session(); f |= m_aac(); f |= m_opus(); f |= m_opusenc(); f |= m_pcmdesc();
    printf("ARM_SELFTEST suites took %ld ms\n", now_ms() - t0);
    timing_report();
    printf("ARM_SELFTEST %s\n", f ? "FAILED" : "ALL PASS");
    fflush(0);
    return f ? 1 : 0;
}
