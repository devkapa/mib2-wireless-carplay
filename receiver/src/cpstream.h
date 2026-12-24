/* cpstream.h - the CarPlay media-stream wire formats (wcard_v2 2.13, D-068).
 *
 * Replaces streamcrypt.c, whose two key schedules were guesses (the trial-24 phone never sent a byte, so they were
 * never tested). Every format below is pinned from a working receiver and, where the stock K4525 libairplay 210.81
 * handles the same bytes, from its disassembly:
 *
 *  key schedule - FACT-UPSTREAM f-io/LIVI 3fb5210f livi-cp/src/stack.rs (stream_key, setup_screen, setup_audio):
 *      key = HKDF-SHA-512(ikm  = the pair-verify X25519 shared secret,
 *                         salt = "DataStream-Salt" + decimal streamConnectionID,
 *                         info = "DataStream-Output-Encryption-Key")      32 bytes, one per SETUP stream
 *      (the phone-bound microphone stream uses info "DataStream-Input-Encryption-Key").
 *
 *  screen, stream 110, TCP - FACT-UPSTREAM LIVI livi-gst-video/rust/screen/src/lib.rs; FACT-ARTIFACT
 *  AirPlayReceiverSessionScreen_ProcessFrames 0x27ef4 (0x80-byte header read, body size u32 at +0, opcode byte at +4
 *  with the switch 0 -> frame path 0x284a0, 1 -> config path 0x286a8):
 *      [128-byte header][body]   header[0..4] body size (u32 LE)   header[4] opcode
 *      opcode 1 = video config: plaintext body = the avcC record (LIVI detect_codec also accepts it behind an 'avcC'
 *                 tag); header[16..24] = width, height as f32 LE (stock 0x286a8 sets widthPixels/heightPixels)
 *      opcode 0 = video frame: a body of >= 16 bytes is ChaCha20-Poly1305 sealed, nonce = 4 zero bytes || u64 LE
 *                 counter (0, +1 per frame), AAD = the whole 128-byte header, tag = the last 16 body bytes.
 *                 The plaintext is AVCC (big-endian NAL lengths) - what ScreenStreamProcessData consumes
 *                 (H264GetNextNALUnit with the avcC length size, 0x7f4f0).
 *      other opcodes (keep-alive etc.): ignored, like stock and LIVI.
 *
 *  audio, streams 100/101, UDP RTP - FACT-UPSTREAM LIVI livi-gst-video/rust/audio/src/lib.rs:
 *      [12-byte RTP header][ciphertext][16-byte tag][8-byte nonce]
 *      AAD = RTP header bytes 4..12 (timestamp, SSRC); nonce = 4 zero bytes || the 8 trailing bytes.
 *      PCM payloads are 16-bit BIG-endian (LIVI: CarPlay PCM -> gst_host Pcm(2) -> Lpcm -> S16BE).
 *
 * Pure code: no sockets, no stock library, host-tested by test/test_cpstream.c against vectors produced with the
 * python `cryptography` package (independent of crypto_wcar.c). */
#ifndef CPSTREAM_H
#define CPSTREAM_H
#include "plat.h"

#define CPS_INFO_OUT "DataStream-Output-Encryption-Key"
#define CPS_INFO_IN  "DataStream-Input-Encryption-Key"

/* HKDF-SHA-512(shared, "DataStream-Salt<scid>", info) -> key */
void cps_stream_key(const u8 shared[32], u64 scid, const char *info, u8 key[32]);
/* the same with the salt suffix as text (the type-130 DataStreams name it "seed", LIVI id_text) */
void cps_stream_key_str(const u8 shared[32], const char *seed, const char *info, u8 key[32]);

/* ---- type-130 DataStream packages (D-071, FACT-UPSTREAM LIVI livi-cp/src/iap_tunnel.rs): inside a channel sealed like
 * the control channel, [u32 BE size incl. this 32-byte header][u32 BE kind][8 zero][u32 BE messageType]
 * [u64 BE replyToken][4 zero][body]. kind 'asyn'/'sync'/'rply'; messageType 'comm' carries iAP2 link bytes. */
#define CPS_PKG_HDR   32
#define CPS_PKG_MAX   (4u * 1024u * 1024u)
#define CPS_PKG_COMM  0x636f6d6du    /* 'comm' */

/* ---- screen ---- */
#define CPS_SCR_HDR      128
#define CPS_OP_FRAME     0
#define CPS_OP_CONFIG    1
#define CPS_OP_STATS     5     /* D-098: the phone's own link statistics, a plaintext bplist, once a second when /info has
                                * keepAliveSendStatsAsBody; handed over only when the body is a bplist */
#define CPS_SCR_MAXBODY  (16u * 1024u * 1024u)   /* larger = not this protocol: the parser stops (LIVI drops at 8 MiB) */

/* op = CPS_OP_CONFIG / CPS_OP_FRAME; body is the plaintext (decrypted in place), len its length */
typedef void (*cps_screen_fn)(void *ctx, int op, const u8 *hdr, u8 *body, u32 len);

typedef struct {
    u8  *buf; u32 cap;          /* accumulator supplied by the caller (frames larger than cap-128 are skipped) */
    u32 len;                    /* buffered bytes */
    u8  key[32]; int have_key;
    u64 ctr;                    /* next frame nonce counter */
    u32 skip;                   /* body bytes still to discard (oversized frame) */
    int dead;                   /* implausible size: parsing stopped */
    /* stats */
    u32 frames, configs, other, auth_fail, resync, skipped, clear;
    u64 bytes;
} cps_screen;

void cps_screen_init(cps_screen *s, u8 *buf, u32 cap, const u8 *key /* NULL = frames stay sealed (counted) */);
/* feed TCP bytes; calls fn for every complete config/frame. Returns 0, or -1 once the stream is implausible. */
int  cps_screen_push(cps_screen *s, const u8 *data, u32 n, cps_screen_fn fn, void *ctx);

/* the avcC record inside a config body (after an 'avcC' tag when present); returns its length, *out set */
u32  cps_avcc_locate(const u8 *body, u32 len, const u8 **out);
/* f32 LE bits -> rounded non-negative integer (no FPU use; 0 for NaN/negative/huge) */
u32  cps_f32_to_u32(const u8 b[4]);

/* ---- audio ---- */
#define CPS_RTP_HDR  12
#define CPS_RTP_TAIL 24
/* open one sealed RTP datagram: out = the 12-byte RTP header + the plaintext payload. Returns the total length
 * written to out, or -1 (short / authentication failure). out may not alias pkt. */
int  cps_audio_open(const u8 key[32], const u8 *pkt, u32 n, u8 *out, u32 cap);
/* the inverse (host tests / the mock phone): nonce counter ctr */
int  cps_audio_seal(const u8 key[32], const u8 rtp_hdr[12], u64 ctr, const u8 *pt, u32 n, u8 *out, u32 cap);
/* swap 16-bit samples in place (big-endian wire -> little-endian nvaudio) */
void cps_pcm16_swap(u8 *p, u32 n);

/* AirPlay audio-format bit -> PCM rate/channels (bits 2..15, stock ladder 0x24bac and LIVI pcm_format);
 * returns 0 and fills rate/ch, or -1 for a non-PCM / unknown format */
int  cps_pcm_format(u64 fmt, u32 *rate, u32 *ch);
/* D-081: AirPlay audio-format bit -> AAC-LC rate/channels: 0x400000 = AAC-LC/44100/2, 0x800000 = AAC-LC/48000/2
 * (stock libairplay format names; LIVI AAC_LC_44K/48K_STEREO); 0 = AAC-LC, -1 = anything else */
int  cps_aac_format(u64 fmt, u32 *rate, u32 *ch);
/* D-082: AirPlay audio-format bit -> Opus rate (mono): 0x10000000 = 16 kHz, 0x20000000 = 24 kHz, 0x40000000 = 48 kHz
 * (LIVI stack.rs OPUS_16K/24K/48K); 0 = Opus, -1 = anything else */
int  cps_opus_format(u64 fmt, u32 *rate, u32 *ch);

#endif
