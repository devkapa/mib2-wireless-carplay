/* test_media.c - D-085: the PCM description our stock AudioStream gets as "format" (src/media.c media_pcm_desc).
 *
 * Expected bytes = what the stock libairplay (193a4fd9) builds for PCM: AirPlayAudioFormatToASBD 0x28b40 /
 * AirPlayAudioFormatToPCM 0x290a8 write 9 little-endian u32s - rate (integer Hz), 0x6C70636D ('lpcm'), flags 12,
 * bytesPerPacket, framesPerPacket 1, bytesPerFrame, channels, bits, 0 - and AudioStreamPrepare 0x4510c refuses the
 * stream unless the u32 at +4 is 0x6C70636D. Trial 36 sent Apple's 40-byte ASBD (double rate, 'lpcm' bytes at +8)
 * and every start failed with -6717 (kFormatErr). */
#include "t.h"
#include <stdlib.h>
#include "media.h"
#include "cushion.h"
#include "alert.h"

static u32 rd32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }

int main(void)
{
    u8 d[MEDIA_PCM_DESC_LEN];
    static const u8 want48[36] = {
        0x80, 0xBB, 0x00, 0x00,  0x6D, 0x63, 0x70, 0x6C,  0x0C, 0x00, 0x00, 0x00,  0x04, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00,  0x04, 0x00, 0x00, 0x00,  0x02, 0x00, 0x00, 0x00,  0x10, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00 };
    T_OK(MEDIA_PCM_DESC_LEN == 36, "the stock description is 36 bytes (CFGetData max 36 into self+0x44)");
    media_pcm_desc(48000, 2, d);
    T_OK(memcmp(d, want48, 36) == 0, "48 kHz stereo (music, stream 102 decoded): the exact stock bytes");
    T_OK(rd32(d + 4) == 0x6C70636Du, "formatID at +4 = 0x6C70636D, the u32 AudioStreamPrepare compares");
    T_OK(rd32(d) == 48000 && rd32(d + 24) == 2 && rd32(d + 28) == 16,
         "+0 / +24 / +28 = what the setter logs as (%%u[kHz] | %%u[bits] | channels: %%u)");
    media_pcm_desc(24000, 1, d);
    T_OK(rd32(d) == 24000 && rd32(d + 12) == 2 && rd32(d + 16) == 1 && rd32(d + 20) == 2 && rd32(d + 24) == 1 &&
         rd32(d + 8) == 12 && rd32(d + 32) == 0, "24 kHz mono (Siri, Opus decoded): 2-byte frames, flags 12");
    media_pcm_desc(16000, 1, d);
    T_OK(rd32(d) == 16000 && rd32(d + 20) == 2, "16 kHz mono (calls)");

    /* D-125 the output cushion: 48 kHz stereo, 150 ms = 28800 bytes, the output asks for 10 ms = 1920 bytes at a time */
    {
        cushion c; cushion_init(&c, 48000, 2, 150);
        T_OK(c.want == 28800 && cushion_take(&c, 0, 1920) == 0 && c.waited == 0, "nothing there: silence, no waiting counted");
        T_OK(cushion_take(&c, 1920, 1920) == 0 && cushion_take(&c, 28799, 1920) == 0, "still collecting");
        T_OK(cushion_take(&c, 28800, 1920) == 1920 && cushion_take(&c, 1920, 1920) == 1920, "collected: plays down to the last byte");
        T_OK(cushion_take(&c, 100, 1920) == 100 && c.dry == 1 && cushion_take(&c, 1920, 1920) == 0, "ran dry: collects again");
        cushion_init(&c, 48000, 2, 150);
        int k = 0; while (cushion_take(&c, 4000, 1920) == 0 && k < 100) k++;
        T_OK(k == 15, "a sound shorter than the cushion plays after 150 ms (%d steps)", k);
        /* a phone that sends 10 ms packets with up to 120 ms of delay: no hole after the start */
        unsigned have = 0, holes = 0, late = 0, started = 0; cushion_init(&c, 48000, 2, 150);
        srand(7);
        for (int t = 0; t < 20000; t++) {
            late += 1920;                                   /* sent, on its way */
            if (late > 12 * 1920u || rand() % 6 == 0) { have += late; late = 0; }
            unsigned n = cushion_take(&c, have, 1920); have -= n;
            if (n) started = 1; else if (started) holes++;
        }
        T_OK(started && holes == 0 && c.dry == 0, "late packets make no holes (%u, dry %u)", holes, c.dry);
        cushion_init(&c, 16000, 1, 60); T_OK(c.want == 1920, "a call waits 60 ms only");
    }
    /* D-133 alerts wait for the car's own sound channel */
    {
        alert_st a; memset(&a, 0, sizeof a);
        T_OK(!alert_begin(&a, -1, 100) && !alert_begin(&a, 1, 100), "nobody tells us, or open already: no waiting");
        T_OK(alert_begin(&a, 0, 1000) && a.held && !alert_begin(&a, 0, 1010), "not open: wait, once");
        T_OK(alert_release(&a, 0, 2499) == 0 && a.held && alert_wanted(&a, 1, -100000, 2499), "waiting is wanted too");
        T_OK(alert_release(&a, 1, 1400) == 1 && !a.held, "open: play");
        alert_begin(&a, 0, 1000);
        T_OK(alert_release(&a, 0, 1000 + ALERT_HOLD_MS) == 2 && !a.held, "no answer: play anyway");
        alert_begin(&a, 0, 1000);
        T_OK(alert_release(&a, -1, 1001) == 1, "the HMI went away: play");
        T_OK(!alert_wanted(&a, 0, 0, 5000) && alert_wanted(&a, 1, 4500, 5000) && !alert_wanted(&a, 1, 4000, 5000), "sound of the last second");
        a.early = 6000; T_OK(alert_wanted(&a, 0, 0, 5999) && !alert_wanted(&a, 0, 0, 6000), "announced before the first sound");
        a.early = 0; a.drain = 9000; T_OK(alert_wanted(&a, 1, 0, 8000) && !alert_wanted(&a, 0, 0, 8000), "the rest is still playing");
    }
    return t_done("test_media");
}
