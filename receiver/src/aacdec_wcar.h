/* aacdec_wcar.h - D-081: AAC-LC access units of CarPlay stream 102 -> 16-bit PCM.
 *
 * Why: trials 27-33 never got an audio stream. Both working wireless receivers announce type 102 "media" AAC-LC in
 * /info and we never did: FACT-ARTIFACT MIB3 P33000P tsd.sal.app 0x566194/0x5665bc (AirPlayInfoArrayAddAudioLatency /
 * AddAudioFormat (102, "media", 0xC00000 = AAC-LC 44.1 + 48 kHz)), FACT-UPSTREAM LIVI 3fb5210f info.rs
 * (102 media 0x800000). LIVI contributors (f-io/LIVI PR 357) and DiPlay (choko510/DiPlay PR 10) state that wireless
 * CarPlay carries music as AAC-LC on stream 102.
 *
 * Payload (FACT-UPSTREAM LIVI livi-gst-video/rust/audio reframe_aac + rtp_caps): after the stream's ChaCha20-Poly1305
 * is opened, each RTP packet carries ONE raw AAC access unit (raw_data_block, no ADTS, no RFC 3640 AU header); the
 * AudioSpecificConfig is implied by the negotiated audioFormat (AAC-LC, 44.1/48 kHz, stereo). The stock K4525
 * libairplay has no AAC decoder (AudioConverterNew_compat 0x3ab90 returns kUnsupportedErr -6735), so the decoder is
 * the RealNetworks Helix fixed-point decoder in third_party/helix-aac (AAC-LC only, no SBR; PROVENANCE.md).
 */
#ifndef WCAR_AACDEC_H
#define WCAR_AACDEC_H
#include "plat.h"

#define WCAR_AAC_FRAME   1024u          /* samples per channel per AAC-LC access unit */
#define WCAR_AAC_MAXPCM  (WCAR_AAC_FRAME * 2u)   /* shorts per decoded access unit (stereo) */

/* the audioFormat bits: cps_aac_format (cpstream.h) */
/* one decoder per output slot (0 main, 1 alt); 0 = ready (re-open with another rate/channels resets it) */
int  wcar_aac_open(int slot, u32 rate, u32 ch);
/* decode one raw access unit into interleaved host-endian S16 (cap >= WCAR_AAC_MAXPCM shorts); 0 = ok and *frames =
 * samples per channel, else the Helix error code (negative) */
int  wcar_aac_decode(int slot, const u8 *au, u32 len, short *pcm, u32 cap, u32 *frames);
void wcar_aac_close(int slot);
#endif
