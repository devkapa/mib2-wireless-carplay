/* opusdec_wcar.h - D-082: Opus packets of CarPlay audio streams 100/101 -> 16-bit PCM.
 *
 * Why: trial 34 offered stream 102 AAC-LC and dropped the car's Bluetooth before the phone took audio - still no audio
 * stream. The one capability difference left against every working wireless receiver is Opus: MIB3 P33000P
 * (tsd.sal.app 0x566294: 100 default 0x30000050, telephony 0x30000054, speech 0x20000040, alert / 101 default
 * 0x40008800), LIVI 3fb5210f info.rs and DiPlay AirPlayInfoPlist.kt all offer Opus on the voice/alert types, and
 * DiPlay notes "PCM-only wireless negotiation is not a universal fallback". 2.21/2.22 offered PCM only.
 *
 * Payload (FACT-UPSTREAM LIVI livi-gst-video audioplayer: rtpjitterbuffer ! rtpopusdepay ! opusdec): after the stream's
 * ChaCha20-Poly1305 is opened, the RTP payload is one Opus packet (RFC 7587). Format bits (LIVI stack.rs OPUS_16K/24K/
 * 48K): 0x10000000 Opus 16 kHz, 0x20000000 Opus 24 kHz, 0x40000000 Opus 48 kHz, mono. Decoder: Xiph libopus 1.5.2,
 * fixed point, decoder only (third_party/opus-1.5.2, PROVENANCE.md).
 */
#ifndef WCAR_OPUSDEC_H
#define WCAR_OPUSDEC_H
#include "plat.h"

#define WCAR_OPUS_MAXFRAME 5760u     /* 120 ms at 48 kHz: the longest Opus packet, samples per channel */

/* one decoder per output slot (0 main, 1 alt); output at rate (8/12/16/24/48 kHz), ch 1 or 2; 0 = ready */
int  wcar_opus_open(int slot, u32 rate, u32 ch);
/* decode one Opus packet into interleaved host-endian S16 (cap in shorts >= WCAR_OPUS_MAXFRAME * ch); 0 = ok and
 * *frames = samples per channel, else the libopus error (negative) */
int  wcar_opus_decode(int slot, const u8 *pkt, u32 len, short *pcm, u32 cap, u32 *frames);
void wcar_opus_close(int slot);
#endif
