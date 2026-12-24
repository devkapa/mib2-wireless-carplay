/* opusdec_wcar.c - see opusdec_wcar.h (D-082). Thin wrapper around libopus's decoder API. */
#include "opusdec_wcar.h"
#include "opus.h"                         /* third_party/opus-1.5.2/include */

static OpusDecoder *g_dec[2];
static u32 g_rate[2], g_ch[2];

void wcar_opus_close(int slot)
{
    if (slot < 0 || slot > 1 || !g_dec[slot]) return;
    opus_decoder_destroy(g_dec[slot]);
    g_dec[slot] = 0;
    g_rate[slot] = g_ch[slot] = 0;
}

int wcar_opus_open(int slot, u32 rate, u32 ch)
{
    if (slot < 0 || slot > 1 || (ch != 1 && ch != 2)) return -1;
    if (rate != 8000 && rate != 12000 && rate != 16000 && rate != 24000 && rate != 48000) return -1;
    if (g_dec[slot] && g_rate[slot] == rate && g_ch[slot] == ch) return 0;
    wcar_opus_close(slot);
    int err = 0;
    OpusDecoder *d = opus_decoder_create((opus_int32)rate, (int)ch, &err);
    if (!d || err != OPUS_OK) { if (d) opus_decoder_destroy(d); return err ? err : -2; }
    g_dec[slot] = d; g_rate[slot] = rate; g_ch[slot] = ch;
    return 0;
}

int wcar_opus_decode(int slot, const u8 *pkt, u32 len, short *pcm, u32 cap, u32 *frames)
{
    *frames = 0;
    if (slot < 0 || slot > 1 || !g_dec[slot]) return -1;
    u32 maxf = WCAR_OPUS_MAXFRAME * g_rate[slot] / 48000u;
    if (cap < maxf * g_ch[slot] || !len || len > 1500u) return -2;
    int n = opus_decode(g_dec[slot], (const unsigned char *)pkt, (opus_int32)len, (opus_int16 *)pcm, (int)maxf, 0);
    if (n < 0) return n;
    *frames = (u32)n;
    return 0;
}
