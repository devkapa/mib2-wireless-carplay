/* content.h - the content seam of the wcard_v2 media path (handoff Track B items 3 + 4).
 *
 * One in-process interface: "give me the next plaintext access unit (and, once, the parameter
 * set) for this stream." The screen/audio plumbing (media.c) consumes this interface; the
 * content module implements it. Keeping them separate lets the screen path be host- and
 * bench-tested end to end against a stub that reads from a local capture file, independently
 * of anything behind the seam.
 *
 * Input side: plaintext from the session streams. D-068: the CarPlay screen stream arrives as
 * whole messages from cpstream.h (content_screen_config / content_screen_avcc_frame below);
 * the older packet entry points remain for the framings tried before it:
 *   - stream 110 (screen), TCP: either the stock 210.81 opcode framing or raw Annex-B H.264.
 *     Which one a given iPhone sends is an on-car unknown (media note 7 item 2) - the parser
 *     auto-detects on the first bytes and logs its decision, exactly the branch the note
 *     prescribes ("log the first header bytes to decide").
 *   - streams 96..102 (audio), UDP: RTP. /info advertises PCM/48000/16/2 only (bit 15), so
 *     the payload after the RTP header is S16LE interleaved PCM and no decoder is needed
 *     (media note 9.5); the module still tracks the RTP sequence so losses are visible.
 *
 * Output side: complete video access units (Annex-B, with is_config set for SPS/PPS-only
 * units) and PCM frames, each with a local-microsecond presentation timestamp derived from
 * the timing client's offset when a phone-domain timestamp is available.
 */
#ifndef CONTENT_H
#define CONTENT_H

#include "plat.h"

typedef struct {
    u8 *data;      /* video: an AVCC frame / avcC record (carplay-avcc mode) or an Annex-B AU (older modes); audio: S16LE PCM */
    u32 len;
    u64 ts_us;     /* D-073: screen frames carry the phone's header NTP time (hdr[8..16]; 0 = none), see timing.h */
    int is_config; /* video only: parameter-set AU (feed before/among frames) */
} content_au;

void content_reset(void);
void content_set_avcc(const u8 *avcc, u32 len);        /* avcC record from SETUP, if the phone sent one */

/* feed one decrypted transport packet (call only while media mode is on) */
void content_screen_packet(const u8 *pkt, u32 len, u64 recv_us);
void content_audio_packet(const u8 *pkt, u32 len, u64 recv_us);
/* D-068: two PCM channels, one per stock output: 0 = main audio (100/102), 1 = alt audio (101). The plain
 * content_audio_packet / content_audio_next are channel 0. */
#define CONTENT_AUD_CH 2
void content_audio_packet_ch(int ch, const u8 *pkt, u32 len, u64 recv_us);
int  content_audio_next_ch(int ch, content_au *out);
void content_audio_reset_ch(int ch);
/* 1 = the RTP payload is S16BE (the CarPlay wire format, D-068) and is swapped to S16LE before queueing */
void content_audio_pcm_be(int on);

/* D-068: whole messages from the CarPlay screen parser (cpstream.h), queued unchanged for the stock decoder: the
 * avcC record of a video-config message (is_config = 1: decoder setup, never fed as a frame) and the AVCC payload of
 * one video frame (ScreenStreamProcessData converts AVCC itself once "avcc" is set). 0 = queued, -1 = malformed
 * (counted as dropped). */
int  content_screen_config(const u8 *avcc, u32 len, u64 ts_us);
int  content_screen_avcc_frame(const u8 *au, u32 len, u64 ts_us);

/* drain: 1 = out filled, 0 = nothing queued */
int  content_screen_next(content_au *out);
int  content_audio_next(content_au *out);
/* raw-Annex-B mode can only prove an AU complete when the next frame begins; flush
 * emits the pending AU (when it holds a VCL NAL). The daemon calls this on stream
 * teardown so the last frame is not lost. */
void content_screen_flush(void);

/* stats for the log */
u32  content_screen_aus(void);
u32  content_screen_dropped(void);
u32  content_audio_frames(void);
u32  content_audio_dropped(void);
const char *content_screen_mode(void);   /* "raw-annexb" | "opcode-framed" | "carplay-avcc" | "undecided" */

#endif
