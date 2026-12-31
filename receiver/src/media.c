/* media.c - see media.h.
 *
 * ABI provenance (FACT-ARTIFACT, K4525 libairplay.so 193a4fd9..., research/notes/
 * 2026-10-13_WCAR_MEDIA_PATH_RE.md sections 2/3/9 + this session's disassembly):
 *   ScreenStreamCreate(cfg CFDictionary, out**)                  @0x800d4
 *   _ScreenStreamSetProperty(self, flags=1, key CFString, 0, value CFObject, 0, 0) @0x7f980
 *       int keys are read with CFGetInt64 -> values must be CF numbers; the stock caller
 *       (AirPlayReceiverSessionScreen_StartSession 0x27158) passes exactly this shape.
 *   ScreenStreamStart(self)                                       @0x7f190
 *   ScreenStreamProcessData(self, data, len, ts u64, opts, done, ctx) @0x7f3dc (no crypto)
 *   ScreenStreamStop(self)                                        @0x7f040
 *   AudioStreamCreate(type, out**)                                @0x444b0
 *   _AudioStreamSetProperty(self, flags, key, 0, value, ...)      @0x457cc
 *   AudioStreamSetAudioAvailabilityACKCallback(self, fn, ctx, val)@0x43de8 (fn(ctx, val) -> 1)
 *   AudioStreamSetOutputCallback(self, fn, ctx)                   @0x43b68
 *       CAudioOutputThread 0x46238 invokes fn(frames u32, now u64 UpTicks, buf void*,
 *       bytes u32, ctx) - verified against the stock callback 0x1c8e4 (AirPlayReceiver-
 *       SessionReadAudio/WriteAudio) which uses exactly a4 as the buffer and a5 as bytes.
 *   AudioStreamPrepare(self) / AudioStreamStart(self) / AudioStreamStop(self, 1)
 * CF helpers: CFStringCreateWithCString, CFDataCreate, CFNumberCreateInt64 (value in
 * r0:r1 = the int64 itself, see 0x50ddc), CFDictionaryCreateMutable, CFRelease.
 */
#include "cushion.h"
#include "plat.h"
#include "media.h"

/* D-085: the PCM description the stock AudioStream takes as "format" - NOT Apple's 40-byte ASBD with a double rate.
 * FACT-ARTIFACT (libairplay 193a4fd9): AirPlayAudioFormatToPCM 0x290a8 fills 9 little-endian u32s - sampleRate (Hz) |
 * formatID 'lpcm' as a native u32 0x6C70636D | flags 0xC (signed | packed; 0x14 for non-byte depths) | bytesPerPacket |
 * framesPerPacket 1 | bytesPerFrame | channelsPerFrame | bitsPerChannel | 0; _AudioStreamSetProperty "format" copies at
 * most 36 bytes to self+0x44 (CFGetData 0x45940) and logs +0/+28/+24 as "Audio Format: (%u[kHz] | %u[bits] |
 * channels: %u)" (the stock wired slog: "(48000[kHz] | 16[bits] | channels: 2)"); AudioStreamPrepare 0x4510c refuses
 * the stream unless self[0x48] == 0x6C70636D. Trial 36: 2.25's 40-byte ASBD -> AudioStreamPrepare -6717 (kFormatErr) */
void media_pcm_desc(u32 rate, u32 channels, u8 out[MEDIA_PCM_DESC_LEN])
{
    const u32 bits = 16, bpf = channels * (bits / 8);
    const u32 w[9] = { rate, 0x6C70636Du, 0x0Cu, bpf, 1u, bpf, channels, bits, 0u };
    for (u32 i = 0; i < 9; i++)
        for (u32 k = 0; k < 4; k++) out[4 * i + k] = (u8)(w[i] >> (8 * k));
}

#ifndef WCAR_HOST

/* pthreads for the audio ring: the unit's libc exports these (strict-link verified) */
typedef struct { int opaque[8]; } pthread_mutex_t_wcar;   /* QNX pthread_mutex_t is <= 32 bytes */
int pthread_mutex_init(void *, const void *);
int pthread_mutex_lock(void *);
int pthread_mutex_unlock(void *);

typedef unsigned int CFIndex;

/* ---- resolved stock functions ---- */
static int  (*f_SSCreate)(void *cfg, void **out);
static int  (*f_SSSetProp)(void *, unsigned long, void *, void *, void *, void *, void *);
static int  (*f_SSStart)(void *);
static int  (*f_SSProcess)(void *, const void *, size_t, u64, void *, void *, void *);
static void (*f_SSStop)(void *);
static int  (*f_SSVisible)(void *, unsigned char);     /* ScreenStreamSetVisibility @0x7eeb4 (optional) */
static u64  (*f_UpTicks)(void);                        /* UpTicks @0x8c560: the time base ProcessData expects */
static u64  (*f_UsToUpTicks)(u64);                     /* MicrosecondsToUpTicks @0x8c468 (D-073 pacing) */
static int  (*f_ASCreate)(int, void **);
static int  (*f_ASSetProp)(void *, unsigned long, void *, void *, void *, void *, void *);
static int  (*f_ASSetAckCb)(void *, void *, void *, unsigned long);
static int  (*f_ASSetOutCb)(void *, void *, void *);
static int  (*f_ASSetInCb)(void *, void *, void *);   /* AudioStreamSetInputCallback @0x43b5c -> self[0x30]/[0x34] */
static int  (*f_ASCheckPrepare)(void *);
static int  (*f_ASStart)(void *);
static int  (*f_ASStop)(void *, int);

static void *(*f_CFCStr)(void *, const char *, unsigned long);
static void *(*f_CFData)(void *, const void *, CFIndex);
static void *(*f_CFNumI64)(long long);                 /* value in r0:r1 = one int64 arg */
static void *(*f_CFDictMut)(void *, CFIndex, const void *, const void *);
static void  (*f_CFRelease)(void *);

static void (*mlog)(const char *, ...);
static void *scr;                                      /* ScreenStreamPrivate* */
/* D-068: one stock AudioStream per output slot (0 = main audio 100/102, 1 = alt audio 101) */
#define AUD_SLOTS 2
static const char *guard_path = "/dev/shmem/wcar_mmipod";
static u32 frames_decoded, pcm_written;
static u32 au_max;          /* D-090: the largest access unit handed to the decoder since the last read */
static int inited, avail;

/* ---- the audio PCM rings (producer: daemon thread, consumer: libairplay's output thread), one per slot ---- */
typedef struct {
    void *aud;                                         /* AudioStreamPrivate* */
    pthread_mutex_t_wcar mu;
    u8  ring[1024 * 1024];       /* D-081: 5.5 s of 48 kHz stereo (stream 102 is buffered audio; was 256 KB) */
    u32 head, count;
    u32 written;
    int idx;
    int input;                                         /* D-068: capture enabled (microphone uplink) */
    u8  mic[64 * 1024];                                /* captured S16LE mono, producer: CAudioInputThread */
    u32 mic_head, mic_count, mic_drop;
    u32 overflows;               /* D-081: ring-full drops (logged every 200th) */
    cushion cu;                  /* D-125 */
    int hold;                    /* D-133: collect, play nothing yet */
} aslot;
static aslot A[AUD_SLOTS];

/* ---- guard ---- */
void media_set_guard(const char *path) { if (path) guard_path = path; }

int media_wired_busy(void)
{
    int fd = open(guard_path, O_RDONLY);
    if (fd < 0) return 0;                              /* no guard file = no wired session known */
    char b[8];
    int n = (int)read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n <= 0) return 0;
    b[n] = 0;
    for (int i = 0; i < n; i++) if (b[i] == '\n' || b[i] == '\r' || b[i] == ' ') { b[i] = 0; break; }
    return b[0] == '1';
}

int media_init(void (*log)(const char *, ...))
{
    mlog = log;
    if (inited) return 0;
    inited = 1;
    void *h = dlopen("libairplay.so", RTLD_LAZY | RTLD_GLOBAL);
    if (!h) { if (mlog) mlog("media: dlopen libairplay.so failed: %s\n", dlerror()); return -1; }
    f_SSCreate   = (int (*)(void *, void **))dlsym(h, "ScreenStreamCreate");
    f_SSSetProp  = (int (*)(void *, unsigned long, void *, void *, void *, void *, void *))dlsym(h, "_ScreenStreamSetProperty");
    f_SSStart    = (int (*)(void *))dlsym(h, "ScreenStreamStart");
    f_SSProcess  = (int (*)(void *, const void *, size_t, u64, void *, void *, void *))dlsym(h, "ScreenStreamProcessData");
    f_SSStop     = (void (*)(void *))dlsym(h, "ScreenStreamStop");
    /* optional: enable/disable rendering on the decoder's hardware layer (NvSSVideoSetAttribs).
     * Stock never calls it (default after start = rendering); we assert it explicitly once the
     * decoder is up so the layer is guaranteed on when the HMI composes the CarPlay canvas. */
    f_SSVisible  = (int (*)(void *, unsigned char))dlsym(h, "ScreenStreamSetVisibility");
    f_UpTicks    = (u64 (*)(void))dlsym(h, "UpTicks");
    f_UsToUpTicks = (u64 (*)(u64))dlsym(h, "MicrosecondsToUpTicks");
    f_ASCreate   = (int (*)(int, void **))dlsym(h, "AudioStreamCreate");
    f_ASSetProp  = (int (*)(void *, unsigned long, void *, void *, void *, void *, void *))dlsym(h, "_AudioStreamSetProperty");
    f_ASSetAckCb = (int (*)(void *, void *, void *, unsigned long))dlsym(h, "AudioStreamSetAudioAvailabilityACKCallback");
    f_ASSetOutCb = (int (*)(void *, void *, void *))dlsym(h, "AudioStreamSetOutputCallback");
    f_ASSetInCb  = (int (*)(void *, void *, void *))dlsym(h, "AudioStreamSetInputCallback");
    f_ASCheckPrepare = (int (*)(void *))dlsym(h, "AudioStreamPrepare");
    f_ASStart    = (int (*)(void *))dlsym(h, "AudioStreamStart");
    f_ASStop     = (int (*)(void *, int))dlsym(h, "AudioStreamStop");
    f_CFCStr     = (void *(*)(void *, const char *, unsigned long))dlsym(h, "CFStringCreateWithCString");
    f_CFData     = (void *(*)(void *, const void *, CFIndex))dlsym(h, "CFDataCreate");
    f_CFNumI64   = (void *(*)(long long))dlsym(h, "CFNumberCreateInt64");
    f_CFDictMut  = (void *(*)(void *, CFIndex, const void *, const void *))dlsym(h, "CFDictionaryCreateMutable");
    f_CFRelease  = (void (*)(void *))dlsym(h, "CFRelease");
    if (!f_SSCreate || !f_SSSetProp || !f_SSStart || !f_SSProcess || !f_SSStop ||
        !f_ASCreate || !f_ASSetProp || !f_ASSetAckCb || !f_ASSetOutCb || !f_ASSetInCb || !f_ASCheckPrepare ||
        !f_ASStart || !f_ASStop || !f_CFCStr || !f_CFData || !f_CFNumI64 || !f_CFDictMut || !f_CFRelease) {
        if (mlog) mlog("media: stock media ABI incomplete in libairplay.so - media disabled\n");
        return -1;
    }
    for (int i = 0; i < AUD_SLOTS; i++) { pthread_mutex_init(&A[i].mu, 0); A[i].idx = i; }
    /* trial 25: dio::NvssVideoImpl::start (0x80a7c) returns -6705 (kParamErr) before NvSSVideoOpen when the env var
     * NVSS_VIDEO_OUTPUT_DEVICE is absent (getenv at 0x80aac, string 0xa2a44). The stock dio_manager gets it from
     * dio_manager.json screen.nvSSOutputDevice = "NVSS_VIDEO_OUTPUT_DEVICE=0" (0 = the LVDS head-unit display). */
    if (!getenv("NVSS_VIDEO_OUTPUT_DEVICE")) {
        static char nvss_env[] = "NVSS_VIDEO_OUTPUT_DEVICE=0";
        int pr = putenv(nvss_env);
        if (mlog) mlog("media: NVSS_VIDEO_OUTPUT_DEVICE was unset - set to 0 (LVDS, as dio_manager.json) -> %d\n", pr);
    } else if (mlog) mlog("media: NVSS_VIDEO_OUTPUT_DEVICE=%s (inherited)\n", getenv("NVSS_VIDEO_OUTPUT_DEVICE"));
    avail = 1;
    if (mlog) mlog("media: stock ScreenStream/AudioStream ABI resolved from libairplay.so\n");
    return 0;
}

int media_available(void) { return avail; }

/* _ScreenStreamSetProperty(self, 1, key, 0, value, 0, 0) - exactly the stock call shape */
static int setprop(void *obj, const char *key, void *value)
{
    void *k = f_CFCStr(0, key, 0);
    if (!k) return -1;
    int r = f_SSSetProp(obj, 1, k, 0, value, 0, 0);
    f_CFRelease(k);
    return r;
}
static void *num64(long long v) { return f_CFNumI64(v); }
/* D-085: _AudioStreamSetProperty(self, 1, key, 0, value, 0, 0) - the stock call shape (AirPlayReceiverSession audio
 * setup 0x1b1c0: r1 = 1, r2 = key, r3 = 0, value on the stack; the setter reads it at sp+56 = the 5th argument).
 * 2.21-2.25 sent the AudioStream's keys through _ScreenStreamSetProperty (setprop above), so the stream never got its
 * format/streamType/audioType - harmless until trial 36, the first session in which audio reached the output. */
static int asetprop(void *obj, const char *key, void *value)
{
    void *k = f_CFCStr(0, key, 0);
    if (!k) return -1;
    int r = f_ASSetProp(obj, 1, k, 0, value, 0, 0);
    f_CFRelease(k);
    return r;
}

int media_screen_start(const media_geom *g, const u8 *avcc, u32 avcclen)
{
    if (!avail) return -1;
    if (media_wired_busy()) { if (mlog) mlog("media: wired CarPlay session active (mm-ipod) - screen refused\n"); return -1; }
    if (scr) return 0;
    void *cfg = f_CFDictMut(0, 0, 0, 0);
    if (!cfg) { if (mlog) mlog("media: CFDictionaryCreateMutable failed\n"); return -1; }
    int r = f_SSCreate(cfg, &scr);
    f_CFRelease(cfg);
    if (r != 0 || !scr) { scr = 0; if (mlog) mlog("media: ScreenStreamCreate -> %d\n", r); return -1; }
    struct { const char *k; long long v; } ints[] = {
        {"widthPixels", (long long)g->width}, {"heightPixels", (long long)g->height},
        {"windowWidth", (long long)g->win_w}, {"windowHeight", (long long)g->win_h},
        {"xOffset", (long long)g->x_off}, {"yOffset", (long long)g->y_off},
        {"maxFPS", (long long)(g->fps ? g->fps : 30)},
    };
    for (u32 i = 0; i < sizeof(ints) / sizeof(ints[0]); i++) {
        void *v = num64(ints[i].v);
        int pr = setprop(scr, ints[i].k, v);
        if (mlog) mlog("media: %s=%lld -> %d\n", ints[i].k, ints[i].v, pr);
        if (v) f_CFRelease(v);
    }
    if (avcc && avcclen) {
        void *d = f_CFData(0, avcc, (CFIndex)avcclen);
        int pr = setprop(scr, "avcc", d);
        if (mlog) mlog("media: avcc (%u bytes) -> %d\n", avcclen, pr);
        if (d) f_CFRelease(d);
    }
    r = f_SSStart(scr);
    if (mlog) mlog("media: ScreenStreamStart -> %d (window %ux%u at %u,%u; the HMI's CarPlay canvas composes the layer)\n",
                   r, g->win_w, g->win_h, g->x_off, g->y_off);
    if (r != 0) { f_SSStop(scr); scr = 0; return -1; }
    media_screen_visible(1);
    return 0;
}

int media_screen_visible(int on)
{
    if (!scr) return -1;
    if (!f_SSVisible) { if (mlog) mlog("media: ScreenStreamSetVisibility not exported - relying on the default\n"); return -1; }
    int r = f_SSVisible(scr, (unsigned char)(on ? 1 : 0));
    if (mlog) mlog("media: ScreenStreamSetVisibility(%d) -> %d\n", on ? 1 : 0, r);
    return r;
}

static s64 g_delay_us;      /* D-073: presentation delay for the frame being handed over (media_screen_frame_at) */

int media_screen_frame_at(const u8 *au, u32 len, s64 delay_us)
{
    g_delay_us = delay_us;
    int r = media_screen_frame(au, len, 0);
    g_delay_us = 0;
    return r;
}

int media_screen_frame(const u8 *au, u32 len, u64 ts_us)
{
    if (!scr) return -1;
    if (media_wired_busy()) {                          /* single-owner rule, re-checked per frame */
        if (mlog) mlog("media: wired session appeared mid-stream - tearing the screen down\n");
        media_screen_stop();
        return -1;
    }
    /* trial 26 (black screen): ScreenStreamProcessData converts its timestamp with UpTicksToMicroseconds (0x7f45c) to
     * get the decoder's presentation time - it expects host UpTicks (stock: the phone time mapped to UpTicks,
     * 0x284b8..0x2857c). Our process-relative microseconds were the wrong unit; "now" in UpTicks = show at once. */
    u64 ts = f_UpTicks ? f_UpTicks() : ts_us;
    if (f_UpTicks && f_UsToUpTicks && g_delay_us > 0) ts += f_UsToUpTicks((u64)g_delay_us);   /* D-073 pacing */
    if (frames_decoded == 0 && mlog) mlog("media: frame timestamps in UpTicks (%s)\n", f_UpTicks ? "libairplay UpTicks" : "NOT exported - microseconds");
    int r = f_SSProcess(scr, au, len, ts, 0, 0, 0);
    if (len > au_max) au_max = len;                    /* D-090: the per-second video line */
    if (r == 0 && ++frames_decoded == 1 && mlog)
        mlog("media: FIRST screen frame decoded (%u bytes) - status media=1, stage H may enter the canvas\n", len);
    if (r == 0 && mlog && (frames_decoded % 300) == 0) mlog("media: %u screen frames decoded\n", frames_decoded);
    else if (mlog && (frames_decoded < 8 || (frames_decoded % 100) == 0))
        mlog("media: ScreenStreamProcessData(%u bytes) -> %d\n", len, r);
    return r == 0 ? 0 : -1;
}

void media_screen_stop(void)
{
    if (!scr) return;
    f_SSStop(scr);
    scr = 0;
    if (mlog) mlog("media: ScreenStreamStop (%u frames decoded total)\n", frames_decoded);
}

int media_screen_active(void) { return scr != 0; }

/* ---- audio ---- */

/* the ACK the HMI would send dio_manager: our own process answers "available" itself
 * (media note 9.2: a second process satisfies the gate by registering its own callback) */
static int ack_cb(void *ctx, unsigned long val)
{
    (void)ctx; (void)val;
    return 1;
}

/* the output pull: CAudioOutputThread hands us its period buffer; we fill it from the slot's ring */
static void out_cb(unsigned int frames, u64 now_ticks, void *buf, unsigned int bytes, void *ctx)
{
    (void)frames; (void)now_ticks;
    aslot *a = (aslot *)ctx;
    if (!buf || !bytes || !a) return;
    u8 *dst = (u8 *)buf;
    pthread_mutex_lock(&a->mu);
    u32 n = a->hold ? 0 : cushion_take(&a->cu, a->count, bytes);
    u32 first = sizeof(a->ring) - a->head;
    if (first > n) first = n;
    memcpy(dst, a->ring + a->head, first);
    if (n > first) memcpy(dst + first, a->ring, n - first);
    a->head = (a->head + n) % sizeof(a->ring);
    a->count -= n;
    pthread_mutex_unlock(&a->mu);
    if (n < bytes) memset(dst + n, 0, bytes - n);      /* underrun: silence */
}

/* the capture push (D-068): CAudioInputThread::thread 0x445e8 reads the driver, keeps every third 16-bit sample (48 kHz -> 16 kHz, whatever
 * rate the stream has: D-130) and calls
 * self[0x30](sample_count u32, UpTicks u64, buf, bytes, self[0x34]) at 0x447e4 - the same shape as the output
 * callback (FACT-ARTIFACT libairplay 193a4fd9). We copy the mono S16LE block into the slot's mic ring. */
static void in_cb(unsigned int frames, u64 now_ticks, void *buf, unsigned int bytes, void *ctx)
{
    (void)frames; (void)now_ticks;
    aslot *a = (aslot *)ctx;
    if (!buf || !bytes || !a) return;
    const u8 *src = (const u8 *)buf;
    pthread_mutex_lock(&a->mu);
    if (bytes > sizeof(a->mic)) { src += bytes - sizeof(a->mic); bytes = sizeof(a->mic); }
    if (a->mic_count + bytes > sizeof(a->mic)) {       /* the daemon is behind: drop the oldest */
        u32 freeup = a->mic_count + bytes - sizeof(a->mic);
        a->mic_head = (a->mic_head + freeup) % sizeof(a->mic);
        a->mic_count -= freeup;
        a->mic_drop += freeup;
    }
    u32 tail = (a->mic_head + a->mic_count) % sizeof(a->mic);
    u32 first = sizeof(a->mic) - tail;
    if (first > bytes) first = bytes;
    memcpy(a->mic + tail, src, first);
    if (bytes > first) memcpy(a->mic, src + first, bytes - first);
    a->mic_count += bytes;
    pthread_mutex_unlock(&a->mu);
}

u32 media_mic_dropped(int slot) { return slot >= 0 && slot < AUD_SLOTS ? A[slot].mic_drop : 0; }
u32 media_mic_read(int slot, u8 *out, u32 cap)
{
    if (slot < 0 || slot >= AUD_SLOTS || !A[slot].aud || !A[slot].input) return 0;
    aslot *a = &A[slot];
    pthread_mutex_lock(&a->mu);
    u32 n = a->mic_count < cap ? a->mic_count : cap;
    u32 first = sizeof(a->mic) - a->mic_head;
    if (first > n) first = n;
    memcpy(out, a->mic + a->mic_head, first);
    if (n > first) memcpy(out + first, a->mic, n - first);
    a->mic_head = (a->mic_head + n) % sizeof(a->mic);
    a->mic_count -= n;
    pthread_mutex_unlock(&a->mu);
    return n;
}

int media_audio_start(int slot, u32 stype, const char *atype, u32 rate, u32 channels, int input)
{
    if (!avail || slot < 0 || slot >= AUD_SLOTS) return -1;
    if (media_wired_busy()) { if (mlog) mlog("media: wired CarPlay session active - audio refused\n"); return -1; }
    aslot *a = &A[slot];
    if (a->aud) return 0;
    if (!rate) rate = 48000;
    if (channels != 1) channels = 2;
    /* the stock 36-byte PCM description (D-085, media_pcm_desc); rate/channels from the stream's audioFormat (D-068) */
    unsigned char desc[MEDIA_PCM_DESC_LEN];
    media_pcm_desc(rate, channels, desc);
    int r = f_ASCreate((int)stype, &a->aud);
    if (r != 0 || !a->aud) { a->aud = 0; if (mlog) mlog("media: AudioStreamCreate(%u) -> %d\n", stype, r); return -1; }
    void *v;
    int rf, rs, rt;
    v = f_CFData(0, desc, MEDIA_PCM_DESC_LEN); rf = asetprop(a->aud, "format", v);     if (v) f_CFRelease(v);
    v = num64((long long)stype);               rs = asetprop(a->aud, "streamType", v); if (v) f_CFRelease(v);
    v = f_CFCStr(0, atype && atype[0] && atype[0] != '-' ? atype : "media", 0);
    rt = asetprop(a->aud, "audioType", v); if (v) f_CFRelease(v);
    if (mlog) mlog("media: audio slot %d: _AudioStreamSetProperty format %u Hz x%u 16-bit (36-byte lpcm) -> %d, "
                   "streamType %u -> %d, audioType %s -> %d\n", slot, rate, channels, rf, stype, rs,
                   atype && atype[0] && atype[0] != '-' ? atype : "media", rt);
    f_ASSetAckCb(a->aud, (void *)ack_cb, 0, 1);
    f_ASSetOutCb(a->aud, (void *)out_cb, a);
    a->input = 0;
    if (input) {                                       /* bidirectional stream: CAudioInputThread too (self[0x40]) */
        v = num64(1); int ir = asetprop(a->aud, "input", v); if (v) f_CFRelease(v);
        f_ASSetInCb(a->aud, (void *)in_cb, a);
        a->input = 1;
        if (mlog) mlog("media: audio slot %d: capture enabled (input=1 -> %d) for the phone's microphone uplink\n", slot, ir);
    }
    cushion_init(&a->cu, rate, channels, input ? 60 : slot ? 80 : 150);   /* ms; a call must not lag */
    pthread_mutex_lock(&a->mu); a->hold = 0; a->head = a->count = 0; a->mic_head = a->mic_count = a->mic_drop = 0; pthread_mutex_unlock(&a->mu);
    r = f_ASCheckPrepare(a->aud);
    if (mlog) mlog("media: audio slot %d: AudioStreamPrepare -> %d (stream %u, %s, %u Hz x%u; ACK callback answers itself)\n",
                   slot, r, stype, atype ? atype : "-", rate, channels);
    if (r != 0) { f_ASStop(a->aud, 1); a->aud = 0; return -1; }
    r = f_ASStart(a->aud);
    if (mlog) mlog("media: audio slot %d: AudioStreamStart -> %d\n", slot, r);
    if (r != 0) { f_ASStop(a->aud, 1); a->aud = 0; return -1; }
    return 0;
}

int media_audio_write(int slot, const u8 *pcm, u32 bytes)
{
    if (slot < 0 || slot >= AUD_SLOTS || !A[slot].aud) return -1;
    aslot *a = &A[slot];
    if (bytes > sizeof(a->ring)) { pcm += bytes - sizeof(a->ring); bytes = sizeof(a->ring); }
    pthread_mutex_lock(&a->mu);
    int over = 0;
    if (a->count + bytes > sizeof(a->ring)) {          /* full: drop the oldest */
        u32 freeup = a->count + bytes - sizeof(a->ring);
        a->head = (a->head + freeup) % sizeof(a->ring);
        a->count -= freeup;
        over = 1;
    }
    u32 tail = (a->head + a->count) % sizeof(a->ring);
    u32 first = sizeof(a->ring) - tail;
    if (first > bytes) first = bytes;
    memcpy(a->ring + tail, pcm, first);
    if (bytes > first) memcpy(a->ring, pcm + first, bytes - first);
    a->count += bytes;
    pthread_mutex_unlock(&a->mu);
    if (over && (a->overflows++ % 200) == 0 && mlog)
        mlog("media: audio slot %d ring full - oldest PCM dropped (%u times; the phone sends ahead of the output)\n",
             a->idx, a->overflows);
    a->written += bytes;
    pcm_written += bytes;
    return 0;
}

void media_audio_stop(int slot)
{
    if (slot < 0 || slot >= AUD_SLOTS || !A[slot].aud) return;
    f_ASStop(A[slot].aud, 1);
    A[slot].aud = 0;
    if (mlog) mlog("media: audio slot %d: AudioStreamStop (%u bytes PCM queued%s; ran dry %u times)\n", slot, A[slot].written,
                   A[slot].input ? ", capture stopped" : "", A[slot].cu.dry);
    A[slot].written = 0; A[slot].input = 0;
}

int media_audio_active(int slot) { return slot >= 0 && slot < AUD_SLOTS && A[slot].aud != 0; }

void media_audio_hold(int slot, int on)
{
    if (slot < 0 || slot >= AUD_SLOTS) return;
    pthread_mutex_lock(&A[slot].mu); A[slot].hold = on; pthread_mutex_unlock(&A[slot].mu);
}

u32 media_audio_queued(int slot)
{
    if (!media_audio_active(slot)) return 0;
    pthread_mutex_lock(&A[slot].mu); u32 n = A[slot].count; pthread_mutex_unlock(&A[slot].mu);
    return n;
}

void media_teardown(void)
{
    media_screen_stop();
    for (int i = 0; i < AUD_SLOTS; i++) media_audio_stop(i);
}

u32 media_frames_decoded(void) { return frames_decoded; }
u32 media_pcm_written(void) { return pcm_written; }
u32 media_screen_au_max(int reset) { u32 m = au_max; if (reset) au_max = 0; return m; }

#else /* WCAR_HOST: the seam is host-tested; the stock library is not present */

static void (*mlog)(const char *, ...);
static u32 frames_decoded, pcm_written;
static int inited;

int media_init(void (*log)(const char *, ...)) { mlog = log; inited = 1; if (mlog) mlog("media: not available in the host build (content seam is host-tested)\n"); return -1; }
int media_available(void) { return 0; }
void media_set_guard(const char *path) { (void)path; }
int  media_wired_busy(void) { return 0; }
int  media_screen_start(const media_geom *g, const u8 *avcc, u32 avcclen) { (void)g; (void)avcc; (void)avcclen; return -1; }
int  media_screen_frame(const u8 *au, u32 len, u64 ts) { (void)au; (void)len; (void)ts; return -1; }
int  media_screen_frame_at(const u8 *au, u32 len, s64 d) { (void)au; (void)len; (void)d; return -1; }
void media_screen_stop(void) {}
int  media_screen_active(void) { return 0; }
/* host: WCAR_HOST_FAKE_AUDIO=1 makes the audio outputs "start" (PCM is counted) and the capture deliver a 20 ms
 * block of a known pattern per call, so the loopback can check the microphone uplink end to end */
static int fake_on[2], fake_in[2], fake_hold[2];
static u32 fake_q[2], fake_bpms[2]; static long fake_t[2];
static void fake_play(int s) { long t = now_ms(); u32 n = (u32)(t - fake_t[s]) * fake_bpms[s]; fake_t[s] = t; if (!fake_hold[s]) fake_q[s] -= n < fake_q[s] ? n : fake_q[s]; }
static int fake_audio(void) { const char *e = getenv("WCAR_HOST_FAKE_AUDIO"); return e && e[0] == '1'; }
int  media_audio_start(int slot, u32 stype, const char *atype, u32 rate, u32 channels, int input)
{
    (void)stype; (void)atype;
    if (!fake_audio() || slot < 0 || slot > 1) return -1;
    fake_on[slot] = 1; fake_in[slot] = input; fake_hold[slot] = 0; fake_q[slot] = 0; fake_bpms[slot] = rate * channels * 2u / 1000u; fake_t[slot] = now_ms();
    if (mlog) mlog("media: host fake audio slot %d started (input=%d)\n", slot, input);
    return 0;
}
int  media_audio_write(int slot, const u8 *pcm, u32 bytes) { (void)pcm; if (slot < 0 || slot > 1 || !fake_on[slot]) return -1; fake_play(slot); fake_q[slot] += bytes; pcm_written += bytes; return 0; }
void media_audio_stop(int slot) { if (slot >= 0 && slot <= 1) fake_on[slot] = fake_in[slot] = 0; }
int  media_audio_active(int slot) { return slot >= 0 && slot <= 1 && fake_on[slot]; }
void media_audio_hold(int slot, int on) { if (media_audio_active(slot)) { fake_play(slot); fake_hold[slot] = on; } }
u32  media_audio_queued(int slot) { if (!media_audio_active(slot)) return 0; fake_play(slot); return fake_q[slot]; }
u32  media_mic_read(int slot, u8 *out, u32 cap)
{
    static long last[2];
    if (slot < 0 || slot > 1 || !fake_on[slot] || !fake_in[slot]) return 0;
    long t = now_ms();
    if (t - last[slot] > 1000) last[slot] = t - 20;
    if (t - last[slot] < 20 || cap < 640) return 0;  /* real-time pace */
    last[slot] += 20;
    u32 blk = 640;                                   /* 20 ms at 16 kHz, whatever the stream's rate is, as the car does (D-130) */
    u32 n = cap < blk ? cap : blk;
    for (u32 i = 0; i + 1 < n; i += 2) { out[i] = (u8)(i / 2); out[i + 1] = 0x10; }   /* S16LE samples 0x10nn */
    return n & ~1u;
}
u32  media_mic_dropped(int slot) { (void)slot; return 0; }
void media_teardown(void) {}
u32  media_frames_decoded(void) { return frames_decoded; }
u32  media_pcm_written(void) { return pcm_written; }
u32  media_screen_au_max(int reset) { (void)reset; return 0; }

#endif
