/* aacdec_wcar.c - see aacdec_wcar.h (D-081). Thin wrapper around the Helix raw-block API. */
#include "aacdec_wcar.h"
#include "aacdec.h"                       /* third_party/helix-aac */

static HAACDecoder g_dec[2];
static u32 g_rate[2], g_ch[2];

void wcar_aac_close(int slot)
{
    if (slot < 0 || slot > 1 || !g_dec[slot]) return;
    AACFreeDecoder(g_dec[slot]);
    g_dec[slot] = 0;
    g_rate[slot] = g_ch[slot] = 0;
}

int wcar_aac_open(int slot, u32 rate, u32 ch)
{
    if (slot < 0 || slot > 1 || !rate || (ch != 1 && ch != 2)) return -1;
    if (g_dec[slot] && g_rate[slot] == rate && g_ch[slot] == ch) return 0;
    wcar_aac_close(slot);
    HAACDecoder d = AACInitDecoder();
    if (!d) return -2;
    AACFrameInfo fi;
    memset(&fi, 0, sizeof(fi));
    fi.nChans = (int)ch;
    fi.sampRateCore = (int)rate;
    fi.profile = AAC_PROFILE_LC;
    if (AACSetRawBlockParams(d, 0, &fi) != 0) { AACFreeDecoder(d); return -3; }
    g_dec[slot] = d; g_rate[slot] = rate; g_ch[slot] = ch;
    return 0;
}

int wcar_aac_decode(int slot, const u8 *au, u32 len, short *pcm, u32 cap, u32 *frames)
{
    *frames = 0;
    if (slot < 0 || slot > 1 || !g_dec[slot]) return -1;
    if (cap < WCAR_AAC_MAXPCM || !len || len > 6144u) return -2;
    unsigned char *in = (unsigned char *)au;
    int left = (int)len;
    int r = AACDecode(g_dec[slot], &in, &left, pcm);
    if (r != 0) return r;
    AACFrameInfo fi;
    AACGetLastFrameInfo(g_dec[slot], &fi);
    if (fi.nChans <= 0 || fi.outputSamps <= 0 || (u32)fi.outputSamps > cap) return -3;
    *frames = (u32)(fi.outputSamps / fi.nChans);
    return 0;
}
