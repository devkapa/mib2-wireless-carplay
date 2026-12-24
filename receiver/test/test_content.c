/* test_content.c - host test of the content seam (Track B items 3/4): decrypted transport
 * packets in, plaintext access units + PCM out, for BOTH screen framings a real iPhone may
 * use (media note 7 item 2: raw Annex-B vs the 210.81 opcode framing - the module
 * auto-detects) and for RTP audio. The media plumbing's call sequence is driven by the
 * daemon; here the seam alone is exercised from synthetic captures. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plat.h"
#include "content.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) fails++;
}

/* a tiny H.264 "stream": NALs are [00 00 00 01][hdr]; VCL types 1/5, SPS 7, PPS 8 */
static int mk_nal(u8 *out, u8 type, int len)
{
    out[0] = 0; out[1] = 0; out[2] = 0; out[3] = 1;
    out[4] = (u8)(0x60 | type);
    memset(out + 5, 0xA5, len - 5);
    return len;
}

int main(void)
{
    /* ---------------- screen, raw Annex-B mode ---------------- */
    content_reset();
    u8 sps[16], pps[12], idr[64], p1[32], p2[32];
    mk_nal(sps, 7, sizeof(sps));
    mk_nal(pps, 8, sizeof(pps));
    mk_nal(idr, 5, sizeof(idr));
    mk_nal(p1, 1, sizeof(p1));
    mk_nal(p2, 1, sizeof(p2));

    /* chunk 1: SPS+PPS only -> nothing complete yet */
    u8 chunk[256];
    memcpy(chunk, sps, sizeof(sps));
    memcpy(chunk + sizeof(sps), pps, sizeof(pps));
    content_screen_packet(chunk, sizeof(sps) + sizeof(pps), 1000);
    content_au au;
    memset(&au, 0, sizeof au);
    check(content_screen_next(&au) == 0, "raw: SPS/PPS alone emit no AU yet");

    /* chunk 2: the IDR; raw mode proves the AU complete when the NEXT frame begins */
    content_screen_packet(idr, sizeof(idr), 2000);
    check(content_screen_next(&au) == 0, "raw: IDR alone does not emit (boundary not proven)");
    content_screen_packet(p1, 10, 3000);                  /* first bytes of the next (P) frame */
    check(content_screen_next(&au) == 1, "raw: AU completes when the next frame begins");
    check(au.len == sizeof(sps) + sizeof(pps) + sizeof(idr), "raw: AU = SPS+PPS+IDR concatenated");
    check(au.data[4] == 0x67 && au.data[20] == 0x68 && au.data[32] == 0x65, "raw: NAL order SPS(7) PPS(8) IDR(5)");
    check(content_screen_next(&au) == 0, "raw: partial P frame waits");

    /* rest of the P frame + a whole next one: the boundary flushes the split frame */
    content_screen_packet(p1 + 10, sizeof(p1) - 10, 3000);
    content_screen_packet(p2, sizeof(p2), 4000);
    check(content_screen_next(&au) == 1 && au.len == sizeof(p1), "raw: split P frame assembled");
    check(content_screen_next(&au) == 0, "raw: trailing frame waits for its successor");
    content_screen_flush();                               /* teardown: the last frame is not lost */
    check(content_screen_next(&au) == 1 && au.len == sizeof(p2), "raw: flush emits the final pending frame");
    check(strcmp(content_screen_mode(), "raw-annexb") == 0, "raw: mode label");
    u32 aus1 = content_screen_aus();

    /* ---------------- screen, opcode-framed mode (210.81) ---------------- */
    content_reset();
    /* header: [u32 0][u32 len][u32 opcode][u64 ts][u64 0], body = Annex-B NAL */
    u8 pkt[128];
    memset(pkt, 0, 32);
    u32 blen = (u32)(sizeof(sps) + sizeof(pps));
    pkt[8] = (u8)(blen >> 24); pkt[9] = (u8)(blen >> 16); pkt[10] = (u8)(blen >> 8); pkt[11] = (u8)blen;
    pkt[12] = 0; pkt[13] = 0; pkt[14] = 0; pkt[15] = 0;   /* opcode 0 = VideoConfig */
    u64 ts = 0x1234ULL;
    for (int i = 0; i < 8; i++) pkt[16 + i] = (u8)(ts >> (56 - 8 * i));
    memcpy(pkt + 32, sps, sizeof(sps));
    memcpy(pkt + 32 + sizeof(sps), pps, sizeof(pps));
    content_screen_packet(pkt, 32 + blen, 5000);
    check(content_screen_next(&au) == 1 && au.is_config, "framed: VideoConfig emits a config AU");
    check(au.len == blen && au.data[4] == 0x67, "framed: config AU body is the NAL payload");

    /* a VideoFrame with opcode 1 */
    memset(pkt, 0, 32);
    blen = (u32)sizeof(idr);
    pkt[8] = 0; pkt[9] = 0; pkt[10] = 0; pkt[11] = (u8)blen;
    pkt[15] = 1;                                          /* opcode 1 = VideoFrame */
    memcpy(pkt + 32, idr, sizeof(idr));
    content_screen_packet(pkt, 32 + blen, 6000);
    check(content_screen_next(&au) == 1 && !au.is_config && au.len == blen, "framed: VideoFrame emits the frame AU");

    /* keep-alive (opcode 2) with no body: consumed silently */
    memset(pkt, 0, 32);
    pkt[15] = 2;
    content_screen_packet(pkt, 32, 7000);
    check(content_screen_next(&au) == 0, "framed: keep-alive emits nothing");
    check(strcmp(content_screen_mode(), "opcode-framed") == 0, "framed: mode label");

    /* split body across segments */
    content_reset();
    memset(pkt, 0, 32);
    blen = (u32)sizeof(idr);
    pkt[11] = (u8)blen;
    pkt[15] = 1;
    memcpy(pkt + 32, idr, sizeof(idr));
    content_screen_packet(pkt, 32 + 10, 8000);
    check(content_screen_next(&au) == 0, "framed: partial body waits");
    content_screen_packet(pkt + 42, blen - 10, 8000);
    check(content_screen_next(&au) == 1 && au.len == blen, "framed: body assembled across segments");

    /* ---------------- audio: RTP PCM ---------------- */
    content_reset();
    u8 rtp[12 + 64];
    memset(rtp, 0, sizeof(rtp));
    rtp[0] = 0x80;                                        /* v2, no ext/pad */
    rtp[1] = 96;                                          /* payload type */
    rtp[2] = 0x10; rtp[3] = 0x01;                         /* seq */
    for (int i = 0; i < 64; i++) rtp[12 + i] = (u8)i;
    content_audio_packet(rtp, sizeof(rtp), 9000);
    content_au pcm;
    check(content_audio_next(&pcm) == 1 && pcm.len == 64, "audio: RTP payload extracted");
    check(pcm.data[0] == 0 && pcm.data[63] == 63, "audio: PCM bytes verbatim");

    /* sequence tracking: a lost packet is counted, a duplicate dropped */
    rtp[2] = 0x10; rtp[3] = 0x03;                         /* skip seq 2 */
    content_audio_packet(rtp, sizeof(rtp), 9100);
    rtp[3] = 0x03;                                        /* duplicate */
    content_audio_packet(rtp, sizeof(rtp), 9200);
    check(content_audio_dropped() >= 1, "audio: a gap is counted as loss");
    u32 before = content_audio_frames();
    rtp[3] = 0x04;
    content_audio_packet(rtp, sizeof(rtp), 9300);
    check(content_audio_frames() == before + 1, "audio: in-order packet accepted after the gap");

    /* RTP with a CSRC list and a header extension: the payload offset must follow both */
    content_reset();
    u8 x[12 + 4 + 4 + 4 + 8];
    memset(x, 0, sizeof(x));
    x[0] = 0x91;                                          /* v2 + extension bit + CC=1 */
    x[1] = 96;
    x[2] = 0x10; x[3] = 0x09;
    x[16] = 0xBE; x[17] = 0xDE; x[19] = 1;                /* ext profile + length 1 word */
    memcpy(x + 24, "PCMPCM01", 8);                        /* payload after 12 + 4*1 + 4 + 4*1 */
    content_audio_packet(x, sizeof(x), 9400);
    check(content_audio_next(&pcm) == 1 && pcm.len == 8 && memcmp(pcm.data, "PCMPCM01", 8) == 0,
          "audio: CSRC + extension headers are skipped");

    /* reset clears state */
    content_reset();
    check(content_screen_aus() == 0 && content_audio_frames() == 0, "reset clears the seam");
    (void)aus1;

    printf("%s\n", fails ? "TEST_FAILED" : "ALL PASS");
    return fails ? 1 : 0;
}
