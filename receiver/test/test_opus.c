/* test_opus.c - D-082: the libopus decoder behind Opus streams (src/opusdec_wcar.c), host build.
 *
 * Vectors: test/opus_vectors.h (gen_opus_vectors.py: Apple's own Opus encoder via afconvert, 32 kb/s, a 24 kHz mono
 * 440 Hz tone at -6 dBFS). Decoded at 24 kHz every packet must give 480 samples (20 ms), and a single-tone fit at
 * 440 Hz must explain the middle of the signal to > 20 dB SNR at -6 dBFS +- 1.5 dB; at 48 kHz output 960 samples. */
#include <math.h>
#include "t.h"
#include "opusdec_wcar.h"
#include "cpstream.h"
#include "opus_vectors.h"

static short pcm[40 * 960];

static double tone_fit(const short *x, int n, double f, double rate, double *snr_db)
{
    double ss = 0, cc = 0, sc = 0, xs = 0, xc = 0, xx = 0;
    for (int i = 0; i < n; i++) {
        double t = 2 * M_PI * f * i / rate, s = sin(t), c = cos(t), v = x[i];
        ss += s * s; cc += c * c; sc += s * c; xs += v * s; xc += v * c; xx += v * v;
    }
    double det = ss * cc - sc * sc, a = (xs * cc - xc * sc) / det, b = (xc * ss - xs * sc) / det;
    double fit = a * xs + b * xc, res = xx - fit;
    if (snr_db) *snr_db = 10 * log10(fit / (res > 1e-9 ? res : 1e-9));
    return sqrt(a * a + b * b);
}

int main(void)
{
    u32 r = 0, c = 0, fr = 0;
    T_OK(cps_opus_format(0x10000000ULL, &r, &c) == 0 && r == 16000 && c == 1, "0x10000000 = Opus 16 kHz mono");
    T_OK(cps_opus_format(0x20000000ULL, &r, &c) == 0 && r == 24000 && c == 1, "0x20000000 = Opus 24 kHz mono");
    T_OK(cps_opus_format(0x40000000ULL, &r, &c) == 0 && r == 48000 && c == 1, "0x40000000 = Opus 48 kHz mono");
    T_OK(cps_opus_format(0x70000000ULL, &r, &c) != 0 && cps_opus_format(0x8000ULL, &r, &c) != 0, "a mask / PCM is not one Opus format");
    T_OK(wcar_opus_decode(1, OPUS_VEC_DATA, OPUS_VEC_LEN[0], pcm, 960, &fr) == -1, "decode before open refused");
    T_OK(wcar_opus_open(1, 44100, 1) == -1, "44.1 kHz is not an Opus output rate");
    T_OK(wcar_opus_open(1, 24000, 1) == 0, "open slot 1 at 24 kHz mono");

    u32 off = 0, total = 0, bad = 0;
    for (u32 i = 0; i < OPUS_VEC_N; i++) {
        u32 f = 0;
        int e = wcar_opus_decode(1, OPUS_VEC_DATA + off, OPUS_VEC_LEN[i], pcm + total, sizeof(pcm) / sizeof(pcm[0]) - total, &f);
        off += OPUS_VEC_LEN[i];
        if (e != 0 || f != 480) { bad++; printf("  packet %u (%u B): err %d frames %u\n", i, OPUS_VEC_LEN[i], e, f); continue; }
        total += f;
    }
    T_OK(bad == 0 && total == OPUS_VEC_N * 480, "every packet decodes to 480 samples at 24 kHz (%u bad, %u samples)", bad, total);
    int start = 2400, n = 9600;           /* skip priming / onset; 0.4 s */
    if ((int)total >= start + n) {
        double snr, amp = tone_fit(pcm + start, n, 440.0, 24000.0, &snr);
        printf("  440 Hz: amp %.0f, SNR %.1f dB\n", amp, snr);
        T_OK(snr > 20, "decoded tone SNR > 20 dB (%.1f)", snr);
        T_OK(fabs(20 * log10(amp / (32767 * 0.5))) < 1.5, "amplitude -6 dBFS +- 1.5 dB (%.0f)", amp);
    } else {
        T_OK(0, "not enough decoded samples (%u)", total);
    }
    T_OK(wcar_opus_open(0, 48000, 1) == 0, "slot 0 at 48 kHz");
    T_OK(wcar_opus_decode(0, OPUS_VEC_DATA, OPUS_VEC_LEN[0], pcm, 5760, &fr) == 0 && fr == 960, "48 kHz output: 960 samples per 20 ms (%u)", fr);
    static u8 junk[200];
    for (u32 i = 0; i < sizeof(junk); i++) junk[i] = (u8)(i * 53 + 7);
    (void)wcar_opus_decode(0, junk, sizeof(junk), pcm, 5760, &fr);    /* garbage: any result, no fault (ASan) */
    T_OK(wcar_opus_decode(0, junk, 0, pcm, 5760, &fr) == -2 && wcar_opus_decode(0, junk, 10, pcm, 100, &fr) == -2,
         "empty packet / small buffer refused");
    wcar_opus_close(0); wcar_opus_close(1); wcar_opus_close(1);
    T_OK(wcar_opus_decode(1, OPUS_VEC_DATA, OPUS_VEC_LEN[1], pcm, 5760, &fr) == -1, "closed slot refuses");
    printf("opus: %u packets, %u samples decoded (libopus 1.5.2 fixed point)\n", OPUS_VEC_N, total);
    return t_done("test_opus");
}
