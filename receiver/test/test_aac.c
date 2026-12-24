/* test_aac.c - D-081: the Helix AAC-LC decoder behind stream 102 (src/aacdec_wcar.c), host build.
 *
 * Vectors: test/aac_vectors.h (gen_aac_vectors.py: macOS afconvert AAC-LC 128 kb/s of a 48 kHz stereo tone, 440 Hz
 * left / 1000 Hz right at -6 dBFS; raw access units = the stream-102 RTP payloads). The decoded signal must be the
 * tone: per channel a least-squares fit of the expected frequency explains the samples to > 30 dB SNR, the other
 * channel's frequency is absent (channel order), and the amplitude is -6 dBFS +- 1 dB. */
#include <math.h>
#include "t.h"
#include "aacdec_wcar.h"
#include "cpstream.h"
#include "aac_vectors.h"

static short pcm[64 * WCAR_AAC_MAXPCM];

/* amplitude of frequency f in x[0..n) (stride 2), and the residual SNR of that single-tone fit */
static double tone_fit(const short *x, int n, double f, double *snr_db)
{
    double ss = 0, cc = 0, sc = 0, xs = 0, xc = 0, xx = 0;
    for (int i = 0; i < n; i++) {
        double t = 2 * M_PI * f * i / 48000.0, s = sin(t), c = cos(t), v = x[2 * i];
        ss += s * s; cc += c * c; sc += s * c; xs += v * s; xc += v * c; xx += v * v;
    }
    double det = ss * cc - sc * sc, a = (xs * cc - xc * sc) / det, b = (xc * ss - xs * sc) / det;
    double fit = a * xs + b * xc, res = xx - fit;
    if (snr_db) *snr_db = 10 * log10(fit / (res > 1e-9 ? res : 1e-9));
    return sqrt(a * a + b * b);
}

int main(void)
{
    u32 r = 0, c = 0, frames = 0;
    T_OK(cps_aac_format(0x800000ULL, &r, &c) == 0 && r == 48000 && c == 2, "0x800000 = AAC-LC/48000/2");
    T_OK(cps_aac_format(0x400000ULL, &r, &c) == 0 && r == 44100 && c == 2, "0x400000 = AAC-LC/44100/2");
    T_OK(cps_aac_format(0x8000ULL, &r, &c) != 0 && cps_aac_format(0xC00000ULL, &r, &c) != 0, "PCM / two bits are not one AAC format");
    T_OK(wcar_aac_decode(0, AAC_VEC_DATA, AAC_VEC_LEN[0], pcm, WCAR_AAC_MAXPCM, &frames) == -1, "decode before open refused");
    T_OK(wcar_aac_open(0, 48000, 2) == 0, "open slot 0 48 kHz stereo");
    T_OK(wcar_aac_open(0, 48000, 2) == 0, "re-open with the same format keeps the decoder");

    u32 off = 0, total = 0, bad = 0;
    for (u32 i = 0; i < AAC_VEC_N; i++) {
        u32 fr = 0;
        int e = wcar_aac_decode(0, AAC_VEC_DATA + off, AAC_VEC_LEN[i], pcm + 2 * total, sizeof(pcm) / sizeof(pcm[0]) - 2 * total, &fr);
        off += AAC_VEC_LEN[i];
        if (e != 0 || fr != WCAR_AAC_FRAME) { bad++; printf("  AU %u (%u B): err %d frames %u\n", i, AAC_VEC_LEN[i], e, fr); continue; }
        total += fr;
    }
    T_OK(bad == 0 && total == AAC_VEC_N * WCAR_AAC_FRAME, "every access unit decodes to 1024 stereo frames (%u bad, %u frames)", bad, total);

    /* skip the encoder priming (~2112 samples) and the tail; fit 20480 frames in the middle */
    int start = 4096, n = 20480;
    if ((int)total >= start + n) {
        double snr_l, snr_r, x_l, x_r;
        double amp_l = tone_fit(pcm + 2 * start, n, 440.0, &snr_l), amp_r = tone_fit(pcm + 2 * start + 1, n, 1000.0, &snr_r);
        double leak_l = tone_fit(pcm + 2 * start, n, 1000.0, &x_l), leak_r = tone_fit(pcm + 2 * start + 1, n, 440.0, &x_r);
        printf("  left 440 Hz: amp %.0f, SNR %.1f dB; right 1000 Hz: amp %.0f, SNR %.1f dB; cross %.0f / %.0f\n",
               amp_l, snr_l, amp_r, snr_r, leak_l, leak_r);
        double want = 32767 * 0.5;
        T_OK(snr_l > 30 && snr_r > 30, "decoded tone SNR > 30 dB (L %.1f, R %.1f)", snr_l, snr_r);
        T_OK(fabs(20 * log10(amp_l / want)) < 1 && fabs(20 * log10(amp_r / want)) < 1, "amplitude -6 dBFS +- 1 dB (L %.0f, R %.0f)", amp_l, amp_r);
        T_OK(leak_l < want / 100 && leak_r < want / 100, "channel order: left 440 Hz, right 1000 Hz (cross %.0f / %.0f)", leak_l, leak_r);
    } else {
        T_OK(0, "not enough decoded frames (%u)", total);
    }

    /* garbage must fail cleanly (ASan watches), and the decoder keeps working afterwards */
    static u8 junk[300];
    for (u32 i = 0; i < sizeof(junk); i++) junk[i] = (u8)(i * 37 + 11);
    u32 fr = 0;
    (void)wcar_aac_decode(0, junk, sizeof(junk), pcm, WCAR_AAC_MAXPCM, &fr);
    T_OK(wcar_aac_decode(0, junk, 0, pcm, WCAR_AAC_MAXPCM, &fr) == -2, "an empty access unit is refused");
    T_OK(wcar_aac_decode(0, AAC_VEC_DATA, AAC_VEC_LEN[0], pcm, 16, &fr) == -2, "a too-small PCM buffer is refused");
    T_OK(wcar_aac_open(0, 44100, 2) == 0 && wcar_aac_open(1, 48000, 2) == 0, "re-open with another rate; second slot");
    wcar_aac_close(0); wcar_aac_close(1); wcar_aac_close(1);
    T_OK(wcar_aac_decode(0, AAC_VEC_DATA, AAC_VEC_LEN[1], pcm, WCAR_AAC_MAXPCM, &fr) == -1, "closed slot refuses");
    printf("aac: %u access units, %u frames decoded (Helix fixed-point, AAC-LC)\n", AAC_VEC_N, total);
    return t_done("test_aac");
}
