/* test_opusenc.c - D-084: the CELT-only Opus microphone encoder (src/opusenc_wcar.c), host build.
 *
 * For each microphone rate the phone can pick (Opus 16/24/48 kHz) a 1 s mono tone at -6 dBFS is encoded in 20 ms
 * packets. Every packet must carry the TOC of a one-frame CELT-only mono packet of the right bandwidth, have the CBR
 * size of LIVI's bitrate, parse with libopus's own packet parser, and decode (src/opusdec_wcar.c, libopus) to a tone
 * that a single-tone fit explains to > 20 dB SNR at -6 dBFS +- 2 dB. Bad rates/frames are refused.
 * WCAR_OPUSENC_DUMP=<dir>: also writes <dir>/opusenc_<rate>.bin ([u16 BE length][packet]...) for
 * test/check_opusenc_apple.py, which decodes them with Apple's own Opus decoder (afconvert). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "t.h"
#include "opusenc_wcar.h"
#include "opusdec_wcar.h"
#include "opus.h"

static short in[48000], outp[48000 + 5760];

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

static void one_rate(u32 rate, double f, u8 toc_want, int bw_want, const char *dumpdir)
{
    u32 frame = rate / 50, br = wcar_opusenc_bitrate(rate);
    u32 want_len = (br * frame + 4 * rate) / (8 * rate);
    T_OK(wcar_opusenc_toc(rate, frame) == toc_want, "%u Hz 20 ms: TOC 0x%02x (want 0x%02x)", rate, wcar_opusenc_toc(rate, frame), toc_want);
    T_OK(wcar_opusenc_open(0, rate, frame, br) == 0, "%u Hz encoder opens (%u b/s, %u-byte packets)", rate, br, want_len);
    T_OK(wcar_opus_open(0, rate, 1) == 0, "%u Hz decoder opens", rate);
    for (u32 i = 0; i < rate; i++) in[i] = (short)lrint(32767 * 0.5 * sin(2 * M_PI * f * i / rate));
    FILE *dump = 0;
    if (dumpdir) {
        char p[512]; snprintf(p, sizeof p, "%s/opusenc_%u.bin", dumpdir, rate);
        dump = fopen(p, "wb");
    }
    u32 npk = rate / frame, bad = 0, badlen = 0, badparse = 0, total = 0;
    for (u32 k = 0; k < npk; k++) {
        static u8 pkt[WCAR_OPUSENC_MAXPKT];
        int n = wcar_opusenc_encode(0, in + k * frame, pkt, sizeof pkt);
        if (n <= 0) { bad++; continue; }
        if ((u32)n != want_len || pkt[0] != toc_want) badlen++;
        if (opus_packet_get_nb_frames(pkt, n) != 1 || opus_packet_get_samples_per_frame(pkt, 48000) != 960 ||
            opus_packet_get_bandwidth(pkt) != bw_want || opus_packet_get_nb_channels(pkt) != 1)
            badparse++;
        if (dump) { u8 l[2] = { (u8)(n >> 8), (u8)n }; fwrite(l, 1, 2, dump); fwrite(pkt, 1, (size_t)n, dump); }
        u32 fr = 0;
        if (wcar_opus_decode(0, pkt, (u32)n, outp + total, sizeof(outp) / sizeof(outp[0]) - total, &fr) != 0 || fr != frame) { bad++; continue; }
        total += fr;
    }
    if (dump) fclose(dump);
    T_OK(bad == 0 && total == rate, "%u Hz: %u packets encode and decode to %u samples each (%u bad)", rate, npk, frame, bad);
    T_OK(badlen == 0, "%u Hz: every packet %u bytes with the TOC (%u off)", rate, want_len, badlen);
    T_OK(badparse == 0, "%u Hz: libopus parses each as one 20 ms mono frame of the TOC's bandwidth (%u off)", rate, badparse);
    int start = (int)rate / 5, n = (int)rate / 2;     /* skip the onset; 0.5 s */
    double snr, amp = tone_fit(outp + start, n, f, rate, &snr);
    printf("  %u Hz, %.0f Hz tone: amp %.0f, SNR %.1f dB\n", rate, f, amp, snr);
    T_OK(snr > 20, "%u Hz: decoded tone SNR > 20 dB (%.1f)", rate, snr);
    T_OK(fabs(20 * log10(amp / (32767 * 0.5))) < 2.0, "%u Hz: amplitude -6 dBFS +- 2 dB (%.0f)", rate, amp);
    wcar_opusenc_close(0);
    wcar_opus_close(0);
}

int main(void)
{
    const char *dumpdir = getenv("WCAR_OPUSENC_DUMP");
    static u8 pkt[WCAR_OPUSENC_MAXPKT];
    T_OK(wcar_opusenc_encode(0, in, pkt, sizeof pkt) == -1, "encode before open refused");
    T_OK(wcar_opusenc_open(0, 44100, 882, 64000) == -1, "44.1 kHz is not an Opus rate");
    T_OK(wcar_opusenc_open(0, 24000, 300, 48000) == -1, "12.5 ms is not an Opus frame");
    T_OK(wcar_opusenc_open(2, 24000, 480, 48000) == -1, "slot 2 refused");
    T_OK(wcar_opusenc_toc(48000, 120) == 0xE0 && wcar_opusenc_toc(48000, 480) == 0xF0 && wcar_opusenc_toc(8000, 160) == 0x98,
         "TOC: FB 2.5 ms 0xE0, FB 10 ms 0xF0, NB 20 ms 0x98");
    T_OK(wcar_opusenc_bitrate(16000) == 48000 && wcar_opusenc_bitrate(24000) == 48000 && wcar_opusenc_bitrate(48000) == 96000,
         "LIVI's microphone bitrates: 48 kb/s up to 24 kHz, 96 kb/s at 48 kHz");
    one_rate(16000, 440.0, 0xB8, OPUS_BANDWIDTH_WIDEBAND, dumpdir);         /* 0x10000000: config 23, CELT WB 20 ms */
    one_rate(24000, 440.0, 0xD8, OPUS_BANDWIDTH_SUPERWIDEBAND, dumpdir);    /* 0x20000000 (Siri): config 27 */
    one_rate(48000, 1000.0, 0xF8, OPUS_BANDWIDTH_FULLBAND, dumpdir);        /* 0x40000000 (calls): config 31 */
    T_OK(wcar_opusenc_open(1, 24000, 480, 48000) == 0 && wcar_opusenc_encode(1, in, pkt, 50) == -2, "small output buffer refused");
    wcar_opusenc_close(1); wcar_opusenc_close(1);
    T_OK(wcar_opusenc_encode(1, in, pkt, sizeof pkt) == -1, "closed slot refuses");
    return t_done("test_opusenc");
}
