/* opusenc_wcar.c - see opusenc_wcar.h (D-084). CELT-only Opus packets from libopus's own CELT encoder. */
#include "opusenc_wcar.h"
#include "opus_custom.h"                  /* third_party/opus-1.5.2/include: OpusCustomEncoder, opus_custom_encoder_ctl */

/* libopus's internal CELT API, the calls src/opus_encoder.c makes in CELT mode (prototypes as celt/celt.h:140-144 in
 * the vendored 1.5.2; FIXED_POINT: opus_val16 = opus_int16) and the two requests it sends (celt.h:111, 118) */
struct ec_ctx;
int celt_encoder_get_size(int channels);
int celt_encoder_init(OpusCustomEncoder *st, opus_int32 sampling_rate, int channels, int arch);
int celt_encode_with_ec(OpusCustomEncoder *st, const opus_int16 *pcm, int frame_size, unsigned char *compressed,
                        int nbCompressedBytes, struct ec_ctx *enc);
#define WCAR_CELT_SET_END_BAND_REQUEST   10012
#define WCAR_CELT_SET_SIGNALLING_REQUEST 10016

static OpusCustomEncoder *g_enc[2];
static u32 g_rate[2], g_frame[2], g_bitrate[2], g_bytes[2];
static u8 g_toc[2];

u32 wcar_opusenc_bitrate(u32 rate)
{
    return rate <= 24000 ? 48000u : rate <= 32000 ? 64000u : 96000u;   /* LIVI setup_audio mic bitrate */
}

/* CELT has no mediumband: libopus codes 12 kHz input as wideband. Index = the TOC bandwidth field (NB 0 .. FB 3);
 * the end band libopus sets for it (opus_encoder.c, and the decoder derives the same from the TOC) */
static int bw_of(u32 rate)
{
    switch (rate) {
    case 8000: return 0;
    case 12000: case 16000: return 1;
    case 24000: return 2;
    case 48000: return 3;
    default: return -1;
    }
}
static const int k_endband[4] = { 13, 17, 19, 21 };

u8 wcar_opusenc_toc(u32 rate, u32 frame)
{
    int bw = bw_of(rate);
    if (bw < 0 || !frame || (frame * 400u) % rate) return 0;
    u32 q = frame * 400u / rate;                       /* 1, 2, 4, 8 = 2.5, 5, 10, 20 ms */
    int period = q == 1 ? 0 : q == 2 ? 1 : q == 4 ? 2 : q == 8 ? 3 : -1;
    if (period < 0) return 0;
    /* RFC 6716 3.1 / libopus gen_toc (MODE_CELT_ONLY): config 16 + 4 * bandwidth + period, code 0, mono */
    return (u8)(0x80 | (bw << 5) | (period << 3));
}

void wcar_opusenc_close(int slot)
{
    if (slot < 0 || slot > 1 || !g_enc[slot]) return;
    free(g_enc[slot]);
    g_enc[slot] = 0;
    g_rate[slot] = g_frame[slot] = g_bitrate[slot] = g_bytes[slot] = 0;
    g_toc[slot] = 0;
}

int wcar_opusenc_open(int slot, u32 rate, u32 frame, u32 bitrate)
{
    if (slot < 0 || slot > 1) return -1;
    u8 toc = wcar_opusenc_toc(rate, frame);
    if (!toc || bitrate < 6000 || bitrate > 510000) return -1;
    if (g_enc[slot] && g_rate[slot] == rate && g_frame[slot] == frame && g_bitrate[slot] == bitrate) return 0;
    wcar_opusenc_close(slot);
    /* CBR: the whole packet (TOC included) carries bitrate * frame duration, as libopus sizes a CBR packet */
    u32 total = (bitrate * frame + 4u * rate) / (8u * rate);
    if (total < 3) total = 3;
    if (total > WCAR_OPUSENC_MAXPKT) total = WCAR_OPUSENC_MAXPKT;
    int sz = celt_encoder_get_size(1);
    OpusCustomEncoder *st = sz > 0 ? (OpusCustomEncoder *)malloc((size_t)sz) : 0;
    if (!st) return -2;
    /* the settings src/opus_encoder.c gives its CELT encoder in CELT-only mode: no CELT signalling (the TOC is ours),
     * hard CBR, 16-bit input, the end band of the bandwidth the TOC names; complexity 5 is the CELT default */
    int err = celt_encoder_init(st, (opus_int32)rate, 1, 0);
    if (err == OPUS_OK) err = opus_custom_encoder_ctl(st, WCAR_CELT_SET_SIGNALLING_REQUEST, (opus_int32)0);
    if (err == OPUS_OK) err = opus_custom_encoder_ctl(st, OPUS_SET_VBR(0));
    if (err == OPUS_OK) err = opus_custom_encoder_ctl(st, OPUS_SET_COMPLEXITY(5));
    if (err == OPUS_OK) err = opus_custom_encoder_ctl(st, OPUS_SET_LSB_DEPTH(16));
    if (err == OPUS_OK) err = opus_custom_encoder_ctl(st, WCAR_CELT_SET_END_BAND_REQUEST, (opus_int32)k_endband[bw_of(rate)]);
    if (err != OPUS_OK) { free(st); return err < 0 ? err : -3; }
    g_enc[slot] = st;
    g_rate[slot] = rate; g_frame[slot] = frame; g_bitrate[slot] = bitrate;
    g_bytes[slot] = total - 1;
    g_toc[slot] = toc;
    return 0;
}

int wcar_opusenc_encode(int slot, const short *pcm, u8 *out, u32 cap)
{
    if (slot < 0 || slot > 1 || !g_enc[slot]) return -1;
    if (cap < 1 + g_bytes[slot]) return -2;
    int n = celt_encode_with_ec(g_enc[slot], (const opus_int16 *)pcm, (int)g_frame[slot], out + 1, (int)g_bytes[slot], 0);
    if (n < 0) return n;
    out[0] = g_toc[slot];
    return n + 1;
}
