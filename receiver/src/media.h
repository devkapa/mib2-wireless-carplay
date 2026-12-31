/* media.h - screen/audio output plumbing for wcard_v2 (handoff Track B items 2, 5, 6).
 *
 * A default-off module (-X / W2_MEDIA) that drives the head unit's stock media outputs by
 * calling the exported platform layer of the unit's own libairplay.so (the same library
 * wcard_v2 already dlopens for MFi-SAP), binding every function by name exactly the way
 * src/mfi.c / src/receiver.c do:
 *
 *   screen: ScreenStreamCreate -> _ScreenStreamSetProperty(widthPixels/heightPixels/
 *           maxFPS/windowWidth/windowHeight/xOffset/yOffset/avcc) -> ScreenStreamStart ->
 *           ScreenStreamProcessData(annexB AU) per frame -> ScreenStreamStop
 *   audio:  AudioStreamCreate -> _AudioStreamSetProperty(format=ASBD PCM, streamType=100,
 *           audioType="media") -> AudioStreamSetAudioAvailabilityACKCallback (our callback
 *           answers 1: a second process satisfies the HMI-ACK gate itself, media note 9.2)
 *           -> AudioStreamSetOutputCallback (pulls our PCM ring) -> AudioStreamPrepare ->
 *           AudioStreamStart -> AudioStreamStop
 *
 * The video frames come from the content seam (content.h) as plaintext Annex-B access
 * units; the PCM comes from the seam as S16LE/48k/stereo. "decode-and-log" sub-mode (the
 * default until the HMI canvas switch is proven): the decoder runs and the calls are
 * logged, nothing forces the CarPlay display context.
 *
 * Coexistence (media note 4.3 - a hard rule): the video decoder, display layer and audio
 * route are single-owner and shared with the stock wired-CarPlay dio_manager, which always
 * runs. media_start* REFUSES while the wcar_mmipod guard says mm-ipod is running (the same
 * signal iap2btd uses; install.sh's monitor maintains it) and re-checks it before every
 * frame; on a wired session appearing mid-stream everything is torn down.
 */
#ifndef MEDIA_H
#define MEDIA_H

#include "plat.h"

int  media_init(void (*log)(const char *, ...));   /* dlopen + resolve; 0 = ready */
int  media_available(void);                        /* 1 = functions resolved */

/* the wired-CarPlay guard file (install.sh monitor); default /dev/shmem/wcar_mmipod */
void media_set_guard(const char *path);
int  media_wired_busy(void);                       /* 1 = mm-ipod running: refuse/tear down */

typedef struct {
    u32 width, height;         /* pixel size of the phone's stream */
    u32 win_w, win_h;          /* window (display) size */
    u32 x_off, y_off;
    u32 fps;
} media_geom;

/* screen lifecycle; avcc/avcclen = the avcC record from SETUP (may be 0) */
int  media_screen_start(const media_geom *g, const u8 *avcc, u32 avcclen);
int  media_screen_frame(const u8 *annexb_au, u32 len, u64 ts_us);   /* 0 = handed to decoder */
/* D-073: the same with a presentation delay: the decoder gets UpTicks() + delay (stock passes the phone's frame time
 * mapped to UpTicks); delay_us <= 0 = show at once */
int  media_screen_frame_at(const u8 *annexb_au, u32 len, s64 delay_us);
void media_screen_stop(void);
int  media_screen_active(void);
int  media_screen_visible(int on);   /* ScreenStreamSetVisibility; -1 when not running / not exported */

/* audio lifecycle, one stock AudioStream per slot (D-068: 0 = main audio 100/102, 1 = alt audio 101): S16LE
 * interleaved PCM; stream type, audioType and rate/channels from the stream's SETUP */
#define MEDIA_AUD_MAIN 0
#define MEDIA_AUD_ALT  1
/* input = 1: also capture the car microphone on this stream (stock bidirectional AudioStream, telephony / Siri) */
int  media_audio_start(int slot, u32 stype, const char *atype, u32 rate, u32 channels, int input);
/* D-085: the stock AudioStream "format" value for 16-bit PCM (36 bytes, see media.c); pure, host-tested */
#define MEDIA_PCM_DESC_LEN 36u
void media_pcm_desc(u32 rate, u32 channels, u8 out[MEDIA_PCM_DESC_LEN]);
/* captured mono S16LE PCM at 16 kHz since the last call (0 = none / no capture) */
u32  media_mic_read(int slot, u8 *out, u32 cap);
u32  media_mic_dropped(int slot);                /* bytes lost since the start because they were read too late */
int  media_audio_write(int slot, const u8 *pcm, u32 bytes);   /* into the slot's pull ring; 0 = queued */
void media_audio_stop(int slot);
int  media_audio_active(int slot);
void media_audio_hold(int slot, int on);     /* D-133: the output gives silence and keeps what is written */
u32  media_audio_queued(int slot);           /* bytes written and not yet played */

/* process-level teardown (also called on window end / error streak / exit) */
void media_teardown(void);

/* stats for the status file / log */
u32  media_frames_decoded(void);
/* D-090: the largest access unit (bytes) handed to the decoder since the last reset */
u32  media_screen_au_max(int reset);
u32  media_pcm_written(void);

#endif
