/* test_media.c - D-085: the PCM description our stock AudioStream gets as "format" (src/media.c media_pcm_desc).
 *
 * Expected bytes = what the stock libairplay (193a4fd9) builds for PCM: AirPlayAudioFormatToASBD 0x28b40 /
 * AirPlayAudioFormatToPCM 0x290a8 write 9 little-endian u32s - rate (integer Hz), 0x6C70636D ('lpcm'), flags 12,
 * bytesPerPacket, framesPerPacket 1, bytesPerFrame, channels, bits, 0 - and AudioStreamPrepare 0x4510c refuses the
 * stream unless the u32 at +4 is 0x6C70636D. Trial 36 sent Apple's 40-byte ASBD (double rate, 'lpcm' bytes at +8)
 * and every start failed with -6717 (kFormatErr). */
#include "t.h"
#include "media.h"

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
    return t_done("test_media");
}
