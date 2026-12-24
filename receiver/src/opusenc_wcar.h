/* opusenc_wcar.h - D-084: the car microphone as Opus packets for CarPlay streams that negotiated Opus (calls, Siri).
 *
 * Why: trials 27-35 offered PCM-only microphone inputs (0x4154) and the phone never set up an audio stream over Wi-Fi.
 * LIVI 187730f9 info.rs, DiPlay AirPlayInfoPlist.kt and MIB3 P33000P all add Opus to the default / telephony /
 * speechRecognition INPUTS; DiPlay PR 468 (iOS 27.0, hardware): PCM-only microphone formats over Wi-Fi -> only the
 * screen and iAP streams, no audio stream; wired accepted PCM. With Opus offered, the phone picks Opus for both
 * directions of a call or Siri stream, so the uplink must send Opus.
 *
 * Encoder: CELT-only Opus from the vendored libopus 1.5.2 CELT encoder (third_party/opus-1.5.2/celt/celt_encoder.c,
 * fixed point; no new download). We write the TOC byte ourselves (RFC 6716 3.1, CELT-only configs 16-31), as libopus's
 * own opus_encoder.c does in CELT mode (signalling off, end band per bandwidth). CBR: every packet has the same size.
 *
 * Wire (FACT-UPSTREAM LIVI livi-audio player/uplink.rs, DiPlay MicrophonePacketizer.kt): one Opus packet per RTP
 * payload, 20 ms, encoded at the format's rate (Opus 16/24/48 kHz = 0x10000000/0x20000000/0x40000000), the RTP
 * timestamp advancing by that rate's samples per packet. Bitrate as LIVI setup_audio: 48 kb/s up to 24 kHz, else 96.
 */
#ifndef WCAR_OPUSENC_H
#define WCAR_OPUSENC_H
#include "plat.h"

#define WCAR_OPUSENC_MAXPKT 1276u     /* TOC + the CELT frame (libopus caps a frame at 1275 bytes) */

/* the CBR bitrate LIVI picks for a microphone rate (bits/s) */
u32  wcar_opusenc_bitrate(u32 rate);
/* the TOC byte of a CELT-only mono packet: rate 8/12/16/24/48 kHz -> NB/WB/WB/SWB/FB, frame = 2.5/5/10/20 ms at rate;
 * 0 when the pair is not encodable */
u8   wcar_opusenc_toc(u32 rate, u32 frame);
/* one encoder per audio slot (0 main, 1 alt): mono at rate, frame samples per packet at rate, CBR bitrate; 0 = ready */
int  wcar_opusenc_open(int slot, u32 rate, u32 frame, u32 bitrate);
/* one frame of host-endian S16 mono -> one Opus packet (TOC + CELT); returns the packet length or a negative error */
int  wcar_opusenc_encode(int slot, const short *pcm, u8 *out, u32 cap);
void wcar_opusenc_close(int slot);
#endif
