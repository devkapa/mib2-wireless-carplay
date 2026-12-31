/* wcard v2.1 - wireless CarPlay receiver front end (accessory side).
 *
 * v2.0: pairing front end (pair-setup M1-M6, pair-verify M1-M4, encrypted
 *       channel on one persistent connection).
 * v2.1: + transient pair-setup (Flags 0x10, setup code 3939), A left-padding,
 *         full request/response/TLV-error/crypto-timing logging
 *       + session layer: GET /info, SETUP (event/timing/stream sockets),
 *         RECORD, FLUSH, TEARDOWN, GET/SET_PARAMETER, /command, /feedback
 *       + /auth-setup through the unit's own MFi-SAP (stock libairplay)  [-m]
 *       + Bonjour: registers _airplay._tcp on the hotspot interface and
 *         browses the phone's _carplay-ctrl._tcp, then sends
 *         GET /ctrl-int/1/connect  [-A advertise, -C ctrl-int]
 *       + HMI status file (state machine for a later cluster/HMI reader) [-S]
 * Audio and screen payloads are received, counted and logged, not decoded.
 *
 * Single-threaded select() loop: the crypto, parser and session layer use
 * static scratch buffers, so exactly one thread touches them by design.
 *
 *   wcard_v2 [-p port] [-s statedir] [-c setupcode] [-i deviceid] [-I ifname]
 *            [-n name] [-l logfile] [-S statusfile] [-F lo,hi] [-W px] [-H px]
 *            [-T regtype] [-A] [-C] [-m] [-r] [-v] [-t]
 *     -t   run the known-answer self-check and exit (0 = pass)
 */
#include "plat.h"
#include "rtsp.h"
#include "kat.h"
#include "receiver.h"
#include "mdns.h"
#include "mfi.h"
#include "timing.h"
#include "media.h"
#include "alert.h"
#include "micres.h"
#include "content.h"
#include "carplay_input.h"
#include "carplay_hid.h"
#include "cpstream.h"
#include "bplist.h"
#include "crypto_wcar.h"
#include "aacdec_wcar.h"
#include "opusdec_wcar.h"
#include "opusenc_wcar.h"

#define WCARD_VERSION "2.30"
#define MAX_CONN 4
#define MAX_AUX 48   /* D-082: was 24 - screen + iAP + event/timing/keepalive + 3 audio streams (each with IPv6 twins) filled it */
#define IDLE_UNAUTH_MS 60000
/* D-075: a verified session is answered every ~2 s (/feedback, keep-alive commands); trial 29: the phone's Wi-Fi went off
 * at 555 s and nothing noticed until it came back and closed the socket at 740 s - the car showed a frozen picture.
 * The longest quiet gap in a healthy trial-29 session was under 6 s. */
#define IDLE_SESSION_MS 12000

static srp_group g_grp;
static pair_identity g_id;
static rtsp_env g_env;
static sess_env g_senv;
static wcar_cfg g_cfg;
static const char *g_statedir = "/fs/sda0/wcar";
static const char *g_statusfile;
static char g_idpath[160];

/* media mode (-X / W2_MEDIA, default OFF): the stock-library render plumbing plus the
 * timing client. Everything below is inert without the flag. */
static int g_media;
static const char *g_run = "";          /* -R: run id shared with install.sh / iap2btd */
static int g_media_owner_conn = -1;      /* the connection whose stream owns the outputs */
static u32 g_media_err_streak;
static int g_media_noavcc_logged;
static long g_media_retry_at;             /* no decoder start attempt before this time (after a failure) */
static int g_timing_fd = -1;             /* the UDP socket SETUP opened for timing (stype 0) */
static int g_timing_fd6 = -1;            /* its IPv6 twin (D-060) */

static struct { int fd; long last; rtsp_conn c; u8 peer[32] __attribute__((aligned(8))); socklen_t peerlen; } g_slot[MAX_CONN];
/* -P lo,hi: session sockets (event/timing/audio/screen) bind inside this fixed range instead of an
 * ephemeral port, so the unit's pf firewall can open exactly these ports on the hotspot (stock
 * /etc/pf.conf drops everything to (uap0) except a short list; install.sh adds this range).
 * 0,0 = ephemeral (old behaviour). */
static u16 g_aux_lo, g_aux_hi;
/* -B file: the Bluetooth half of the chain (install.sh's monitor, from btiap.log / iap2btd.log) writes
 * one word here - BT_LINK (iAP2 RFCOMM link up), BT_AUTH (MFi authentication OK), BT_WIFI (credentials
 * sent). They map to hmi=CONNECTING, so the stage-H App-Connect "connecting" popup appears as soon as the
 * phone reaches the car over Bluetooth instead of only after the Wi-Fi join. */
static const char *g_btstage_file;
static const char *g_input_file;          /* -U: the HMI input seam (default /dev/shmem/wcar_input.txt) */
static int g_input_port = CPIN_UDP_PORT;   /* -J: D-073 the HMI event stream (127.0.0.1 UDP; 0 = off) */
static int g_input_udp = -1;
/* D-073 frame pacing: the decoder gets the phone's frame time (screen header [8..16], NTP on the phone's clock) mapped to
 * our clock, as stock does, instead of "now" - smooths Wi-Fi arrival jitter. -D 0 = off. Only delays in (0, 500 ms]
 * are used; no clock offset yet / late / implausible = shown at once (the 2.16 behaviour).
 * D-078: the mapping finally works (wrap-safe offset, timing.c) and the due time is the frame time plus the stream's
 * latencyMs from its SETUP (the phone's presentation budget, trials: 75 ms; capped at PACE_LAT_MAX_MS), so frames that
 * arrive in Wi-Fi bursts are shown at the phone's own spacing. */
#define PACE_LAT_MAX_MS 250
static int g_pace = 1;
static struct { u32 n, held, late, unmapped, wild; s64 held_sum, held_max, late_min; long t0; } g_pst;

/* session sockets: event/timing/audio/screen, owned by a control connection */
static struct {
    int fd, conn, proto, listening, stype, v6;   /* v6: the IPv6 twin of an aux port (D-060) */
    char purpose[16];
    u16 port;
    u32 pkts, bytes, logged;
    long first, last_sum;
} g_aux[MAX_AUX];

/* D-068: the event channel is sealed like the control channel ([len:2 LE][ct][tag:16], AAD = the length bytes,
 * nonce = 4 zero bytes || u64 LE counter) with its own keys: HKDF(pv shared, "Events-Salt", "Events-Read-Encryption-Key")
 * for what the phone sends, "Events-Write-Encryption-Key" for what we send (LIVI stack.rs on_event_connection +
 * its phone-side test rig). One event connection at a time (the session owner's). */
#define EV_IN_MAX  (20 * 1024)
#define EV_FRAME_MAX 0x4000                    /* LIVI ControlCipher MAX_PAYLOAD */
static struct {
    int aux, on;
    u8  rk[32], wk[32];
    u64 rc, wc;
    u8  in[EV_IN_MAX]; u32 inlen;              /* sealed bytes not yet a whole frame */
    u8  pt[EV_IN_MAX]; u32 ptlen;              /* opened bytes not yet a whole RTSP message */
    u32 msgs, replies, fail;
} g_ev = { .aux = -1 };

/* D-071: iAP2 inside the session (LIVI iap_tunnel.rs + stack.rs relay). The phone's iAP2 link bytes arrive as 'comm'
 * packages on the type-130 TCP tunnel (sealed like the control channel with the stream's DataStream Output key); our
 * engine (a second iap2btd, --tunnel) is a client of the AF_LOCAL socket -Y and exchanges raw link bytes; its bytes go
 * to the phone as the event command iAPSendMessage {data}. */
#define TUN_PT_MAX (64 * 1024)
static const char *g_iap_path;            /* -Y: engine socket path ("" / NULL = no tunnel, iAPChannel not offered) */
static int g_iap_srv = -1, g_iap_cl = -1;
static struct {
    int aux;
    u8  key[32];
    u64 rc;
    u8  in[EV_IN_MAX]; u32 inlen;
    u8  pt[TUN_PT_MAX]; u32 ptlen;
    u32 pkgs, comm, to_engine, to_phone, msgs_out, dropped;
} g_tun = { .aux = -1 };
static void iap_engine_close(const char *why);

/* D-068: the screen stream parser (cpstream.h) for the one live screen connection */
#define SCR_ACC_MAX (CPS_SCR_HDR + 512 * 1024)
static u8 g_scr_acc[SCR_ACC_MAX];
static struct { int aux; long t0; cps_screen p; } g_scr = { .aux = -1 };
/* the audio stream feeding the one stock output (first PCM stream with packets; -1 = none yet) */
/* D-068: the stock audio outputs, one per slot (media.h: 0 = main audio 100/102, 1 = alt audio 101). Each follows
 * the stream that feeds it: type, audioType and PCM rate from its SETUP; a stream re-SETUP with another format or
 * audioType restarts the output, a stream TEARDOWN stops it. */
static struct {
    int  stype;                           /* feeding stream type, -1 = none */
    u32  rate, ch;
    char atype[24];                       /* its audioType, for the HMI's audio focus (status atype=/alttype=) */
    long last_ms;                         /* last PCM handed to the stock output */
    int  flag;                            /* audio=/alt= as last written to the status file */
    /* microphone uplink (D-068, LIVI mic seal_packet): the phone's dataPort, Input key, RTP counters */
    u16  mic_port;
    u32  mic_spp;
    u8   mic_key[32];
    u16  mic_seq;
    u32  mic_ts;
    u64  mic_nonce;
    u8   mic_acc[4096];
    u32  mic_len, mic_sent;
    int  mic_opus;                        /* D-084: the stream negotiated Opus: one CELT-only packet per frame (opusenc_wcar.h) */
    u32  mic_enc_us, mic_enc_n;           /* encode time of the first packets, logged once */
    s64  mic_t0;                          /* D-130: when the first samples came; how many since; logged = the rate line is out */
    u32  mic_in; int mic_rated;
    micres mic_rs;                        /* the 16 kHz the car delivers -> the stream's rate */
    u32  start_fails;                     /* D-085: consecutive stock-output start failures (retry every 3 s, not per packet) */
    long start_fail_ms;
} g_as[2] = { { .stype = -1, .atype = "-", .last_ms = -100000L }, { .stype = -1, .atype = "-", .last_ms = -100000L } };
static u32 g_alt_rate, g_alt_ch;          /* what the alt output runs with */
static alert_st g_alert;                  /* D-133: the alt slot waits for the car's channel and plays to its end */
static int aud_slot_of(int stype) { return stype == 101 ? MEDIA_AUD_ALT : MEDIA_AUD_MAIN; }
static void aud_slot_reset(int slot, const char *why);
#define AUD_GONE "its stream was torn down"

/* ------------------------------------------------------------- randomness */
static int sys_rng(u8 *out, u32 n)
{
    static const char *paths[] = {"/dev/urandom", "/dev/random", 0};
    for (int p = 0; paths[p]; p++) {
        int fd = open(paths[p], O_RDONLY);
        if (fd < 0) continue;
        u32 got = 0;
        while (got < n) {
            int r = (int)read(fd, out + got, n - got);
            if (r <= 0) break;
            got += (u32)r;
        }
        close(fd);
        if (got == n) return 0;
    }
    return -1;       /* fail closed: no predictable fallback */
}

/* ------------------------------------------------------------- HMI status */
/* "wcar-status/2" (stage-H design 3.2): proto/src/run/seq/hb/stage/err/name/media plus the
 * legacy hmi/state/detail/peer/t keys (the shipped stage-H jar still reads those), written
 * atomically (tmp + rename) with version= as the LAST line. seq bumps on content change;
 * hb advances at least every 5 s so a reader can detect a crashed daemon; the stage codes
 * follow design 3.3. */
static char g_hmi[16] = "OFF", g_peer[64];
static char g_state_name[24] = "", g_state_detail[64] = "";
static int g_stage;                     /* 0 OFF .. 8 STREAMING */
static char g_err[24];                  /* last error code ("" = none) */
static u32 g_seq = 1, g_hb = 1;
static long g_last_hb_ms = -1000000L;
static u32 g_pair_err_seen;
static void scopy(char *d, u32 cap, const char *s);   /* defined with the config helpers below */
static void phone_remember(int conn, const char *name);   /* D-062: App-Connect list record, below */
static void timing_negotiate(int conn);                   /* D-064: clock sync before the SETUP reply, below */

static u32 g_win_w = 800, g_win_h = 480;   /* decoder window (-G), defaults = the display */
static int g_win_x, g_win_y;

static int media_rendered(void)
{
    return g_media && media_frames_decoded() > 0;
}

/* D-073: the phone's requestUI commands (its CarPlay "car" icon: show the car's own UI) - a counter in the status
 * file; stage H leaves the CarPlay canvas when it grows (stock: DSICarplay oemAppSelected -> App-Connect) */
static u32 g_ui_req;
/* D-074: the phone's Bluetooth address from disableBluetooth ("" = none / session over) - status cpbt= for stage H */
static char g_cpbt[24];
/* D-078 -N: while the phone has moved iAP2 into our session (disableBluetooth) this file exists; libbtiap closes its
 * iAP2 RFCOMM link to the phone (RF_CloseChannel) as LIVI drops the phone's whole Bluetooth link. "" = off */
static const char *g_btclose = "";
static int write_atomic(const char *path, const char *b, int n);
/* D-079: the phone's modes (modesChanged) for stage H: turn-by-turn / phone call owner (0 none, 1 phone, 2 car), speech
 * mode (-1 none, 1 speaking, 2 recognizing), main screen / main audio owner. Reset when the last session ends. */
static int g_mode_nav, g_mode_call, g_mode_speech = -1, g_mode_scr, g_mode_aud;
static u32 g_mode_seq;
/* D-079: stage H's files - the car's day/night (-g "night=0|1") and the car navigation's request to take or give back
 * turn-by-turn (-k "tbt=1|-1" + "seq=N"); "" = off */
static const char *g_nightfile = "", *g_navreq = "";
/* D-089: stage H's "the car took the main audio" request file (-j "take=1" + "seq=N"); "" = off */
static const char *g_audreq = "";
static u32 g_audreq_done;                /* the last take request seq handled */
static int g_night_sent = -1;            /* the nightMode last sent in this session (-1 = none yet) */
static u32 g_navreq_done;                /* the last request seq sent to the phone */
static int mac_text_ok(const char *m)
{
    for (int i = 0; i < 17; i++) {
        char c = m[i];
        if (i % 3 == 2) { if (c != ':') return 0; }
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return 0;
    }
    return m[17] == 0;
}

/* D-073: the CarPlay OEM app tile. iOS shows it because /info announces enhancedRequestCarUI; its tap sends requestUI.
 * The icon is the unit's own file (stock dio_manager.json oem.iconPath), read once; only a PNG with a sane IHDR is
 * used, otherwise the tile keeps the label alone. */
static u8 g_oem_png[OEM_PNG_MAX];
static void oem_icon_load(const char *label, const char *path)
{
    if (!label || !label[0]) return;
    u32 i = 0;
    for (; label[i] && i + 1 < sizeof(g_cfg.oem_label); i++) g_cfg.oem_label[i] = label[i];
    g_cfg.oem_label[i] = 0;
    if (!path || !path[0]) { wlog("oem: tile \"%s\" without an icon (no -O)\n", g_cfg.oem_label); return; }
    int fd = open(path, O_RDONLY);
    if (fd < 0) { wlog("oem: %s not readable - tile \"%s\" without an icon\n", path, g_cfg.oem_label); return; }
    u32 n = 0;
    for (;;) {
        int r = (int)read(fd, g_oem_png + n, sizeof(g_oem_png) - n);
        if (r <= 0) break;
        n += (u32)r;
        if (n == sizeof(g_oem_png)) break;
    }
    u8 extra;
    int more = n == sizeof(g_oem_png) && read(fd, &extra, 1) == 1;
    close(fd);
    static const u8 sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    u32 w = 0, h = 0;
    if (n >= 24 && !memcmp(g_oem_png, sig, 8) && !memcmp(g_oem_png + 12, "IHDR", 4)) {
        w = ((u32)g_oem_png[16] << 24) | ((u32)g_oem_png[17] << 16) | ((u32)g_oem_png[18] << 8) | g_oem_png[19];
        h = ((u32)g_oem_png[20] << 24) | ((u32)g_oem_png[21] << 16) | ((u32)g_oem_png[22] << 8) | g_oem_png[23];
    }
    if (more || !w || !h || w > 1024 || h > 1024) {
        wlog("oem: %s refused (%s) - tile \"%s\" without an icon\n", path,
             more ? "larger than 48 KB" : "not a PNG with a sane IHDR", g_cfg.oem_label);
        return;
    }
    g_cfg.oem_png = g_oem_png; g_cfg.oem_png_len = n; g_cfg.oem_w = w; g_cfg.oem_h = h;
    wlog("oem: tile \"%s\" with icon %s (%u x %u, %u B)\n", g_cfg.oem_label, path, w, h, n);
}

static void status_write(int bump)
{
    if (!g_statusfile) return;
    if (bump) g_seq++;
    char b[640];
    int n = snprintf(b, sizeof(b),
        "proto=2\nsrc=air\nrun=%s\nseq=%u\nhb=%u\nstage=%d\nerr=%s\nname=%s\nmedia=%d\naudio=%d\natype=%s\nalt=%d\nalttype=%s\n"
        "ui=%u\ncpbt=%s\nnav=%d\ncall=%d\nspeech=%d\nmscr=%d\nmaud=%d\nmodeseq=%u\nnight=%d\n"
        "hmi=%s\nstate=%s\ndetail=%s\npeer=%s\nt=%ld\nversion=wcard-" WCARD_VERSION "\n",
        g_run, g_seq, g_hb, g_stage, g_err, g_peer, media_rendered() ? 1 : 0,
        g_as[0].flag, g_as[0].flag ? g_as[0].atype : "-", g_as[1].flag, g_as[1].flag ? g_as[1].atype : "-",
        g_ui_req, g_cpbt[0] ? g_cpbt : "-", g_mode_nav, g_mode_call, g_mode_speech, g_mode_scr, g_mode_aud, g_mode_seq,
        g_night_sent, g_hmi, g_state_name, g_state_detail, g_peer, now_ms());
    /* atomic for readers (the stage-H HMI poller): write a temp file, then rename over the status file;
     * if rename is refused on this filesystem fall back to the direct rewrite (readers also accept a
     * snapshot only when its last line, version=, is present) */
    char tmp[200];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_statusfile);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        int ok = write(fd, b, (size_t)n) == (ssize_t)n;
        close(fd);
        if (ok && rename(tmp, g_statusfile) == 0) return;
        unlink(tmp);
    }
    fd = open(g_statusfile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { write(fd, b, (size_t)n); close(fd); }
}
/* D-133: what the HMI says about the car's own channel for alerts (next to the status file): "0" not open, "1" open */
static int alt_open(void)
{
    char p[200], b[4];
    const char *e = 0;
    for (const char *q = g_statusfile; q && *q; q++) if (*q == '/') e = q;
    if (!e || (size_t)(e - g_statusfile) + 20 > sizeof(p)) return -1;
    size_t n = (size_t)(e - g_statusfile) + 1;
    memcpy(p, g_statusfile, n);
    memcpy(p + n, "wcar_altopen.txt", 17);
    int fd = open(p, O_RDONLY);
    if (fd < 0) return -1;
    int r = (int)read(fd, b, 1);
    close(fd);
    return r == 1 && b[0] == '1' ? 1 : r == 1 && b[0] == '0' ? 0 : -1;
}
static void alt_flag(int f) { if (g_as[MEDIA_AUD_ALT].flag != f) { g_as[MEDIA_AUD_ALT].flag = f; status_write(1); } }
/* every turn of the main loop: let a waiting sound go, stop the output once the rest of a closed stream has played */
static void alert_tick(long now)
{
    if (g_alert.held) {
        int r = alert_release(&g_alert, alt_open(), now);
        if (r) {
            media_audio_hold(MEDIA_AUD_ALT, 0);
            wlog("alert: %s after %ld ms - playing (%u bytes were waiting)\n", r == 1 ? "the car's channel is open" : "NO answer from the HMI",
                 now - g_alert.since, media_audio_queued(MEDIA_AUD_ALT));
        }
    }
    if (g_alert.drain && !g_alert.held && (!media_audio_queued(MEDIA_AUD_ALT) || now >= g_alert.drain)) {
        wlog("alert: played to its end%s\n", now >= g_alert.drain ? " (time limit)" : "");
        g_alert.drain = 0;
        media_audio_stop(MEDIA_AUD_ALT);
    }
    alt_flag(alert_wanted(&g_alert, media_audio_active(MEDIA_AUD_ALT), g_as[MEDIA_AUD_ALT].last_ms, now));
}
static void aud_slot_reset(int slot, const char *why)
{
    int drain = 0;
    if (slot == MEDIA_AUD_ALT) {
        if (why && !strcmp(why, AUD_GONE) && media_audio_active(slot) && media_audio_queued(slot)) {
            if (!g_alert.drain) g_alert.drain = now_ms() + ALERT_DRAIN_MS;
            drain = 1;
            wlog("alert: the phone closed the stream, %u bytes still to play\n", media_audio_queued(slot));
        } else { g_alert.held = 0; g_alert.drain = 0; g_alert.early = 0; }
    }
    if (media_audio_active(slot) && !drain) {
        if (why) wlog("media: audio slot %d stopped - %s\n", slot, why);
        media_audio_stop(slot);
    }
    content_audio_reset_ch(slot);
    wcar_aac_close(slot);                 /* D-081: a new stream starts with a fresh AAC decoder */
    wcar_opus_close(slot);                /* D-082: and a fresh Opus decoder */
    wcar_opusenc_close(slot);             /* D-084: and a fresh microphone encoder */
    if (g_as[slot].mic_sent)
        wlog("media: microphone uplink on slot %d stopped - %u packets sent, %u samples in %u ms, %u bytes came too late\n", slot,
             g_as[slot].mic_sent, g_as[slot].mic_in, g_as[slot].mic_t0 ? (u32)((timing_local_us() - g_as[slot].mic_t0) / 1000) : 0, media_mic_dropped(slot));
    g_as[slot].stype = -1;
    g_as[slot].last_ms = -100000L;
    g_as[slot].mic_port = 0; g_as[slot].mic_sent = 0; g_as[slot].mic_len = 0;
    g_as[slot].mic_opus = 0; g_as[slot].mic_enc_us = 0; g_as[slot].mic_enc_n = 0;
    g_as[slot].start_fails = 0;
    scopy(g_as[slot].atype, sizeof(g_as[slot].atype), "-");
    if (g_as[slot].flag && !drain) { g_as[slot].flag = 0; status_write(1); }
}
static int any_session(void)
{
    for (int i = 0; i < MAX_CONN; i++) if (g_slot[i].fd >= 0 && g_slot[i].c.ss.setup_done) return 1;
    return 0;
}
static int stage_of(const char *state)
{
    /* design 3.3: producer -> stage mapping for the air file */
    if (!strcmp(state, "SESSION") || !strcmp(state, "STREAM_SETUP")) return 7;
    if (!strcmp(state, "STREAMING")) return media_rendered() ? 8 : 7;
    if (!strcmp(state, "PHONE_FOUND")) return 5;
    if (!strcmp(state, "CONNECTING") || !strcmp(state, "PAIRING") || !strcmp(state, "PAIRED") ||
        !strcmp(state, "VERIFIED") || !strcmp(state, "INFO") || !strcmp(state, "MFI_AUTH")) return 6;
    if (!strcmp(state, "BT_LINK")) return 2;
    if (!strcmp(state, "BT_AUTH")) return 3;
    if (!strcmp(state, "BT_WIFI")) return 4;
    if (!strcmp(state, "LISTENING") || !strcmp(state, "ADVERTISED")) return 1;
    if (!strcmp(state, "SESSION_ENDED") || !strcmp(state, "DISCONNECTED"))
        return any_session() ? 7 : 1;
    return g_stage;
}
static void set_err(const char *code)
{
    u32 i = 0;
    for (; code && code[i] && i + 1 < sizeof(g_err); i++) g_err[i] = code[i];
    g_err[i] = 0;
}
static void set_state(int conn, const char *state, const char *detail)
{
    const char *hmi = g_hmi;
    scopy(g_state_name, sizeof(g_state_name), state);
    scopy(g_state_detail, sizeof(g_state_detail), detail ? detail : "");
    if (!strcmp(state, "ADVERTISED") || !strcmp(state, "LISTENING")) { if (!strcmp(g_hmi, "OFF")) hmi = "AVAILABLE"; }
    else if (!strcmp(state, "SESSION_ENDED") || !strcmp(state, "DISCONNECTED")) hmi = any_session() ? "CONNECTED" : "AVAILABLE";
    else if (!strcmp(state, "BT_LINK") || !strcmp(state, "BT_AUTH") || !strcmp(state, "BT_WIFI") ||
             !strcmp(state, "PHONE_FOUND") || !strcmp(state, "CONNECTING") || !strcmp(state, "PAIRING") ||
             !strcmp(state, "PAIRED") || !strcmp(state, "VERIFIED") || !strcmp(state, "INFO") || !strcmp(state, "MFI_AUTH")) {
        if (strcmp(g_hmi, "CONNECTED")) hmi = "CONNECTING";
    } else if (!strcmp(state, "SESSION") || !strcmp(state, "STREAMING") || !strcmp(state, "STREAM_SETUP")) hmi = "CONNECTED";
    if (!strcmp(state, "SESSION") && detail) { u32 i = 0; for (; detail[i] && i + 1 < sizeof(g_peer); i++) g_peer[i] = detail[i]; g_peer[i] = 0; }
    if (!strcmp(state, "SESSION")) { timing_negotiate(conn); phone_remember(conn, detail); }
    if (!strcmp(hmi, "AVAILABLE") || !strcmp(hmi, "OFF")) g_peer[0] = 0;   /* no session left: forget the phone name */
    if (strcmp(hmi, g_hmi)) {
        u32 i = 0; for (; hmi[i] && i + 1 < sizeof(g_hmi); i++) g_hmi[i] = hmi[i]; g_hmi[i] = 0;
        wlog("STATUS hmi=%s (%s: %s)\n", g_hmi, state, detail ? detail : "");
    } else {
        wlog("event conn %d %s: %s\n", conn, state, detail ? detail : "");
    }
    /* errors surfaced through the status protocol (design 3.3/6) */
    if (!strcmp(state, "MFI_FAIL")) set_err("mfi_failed");
    if (!strcmp(state, "SESSION_ENDED") || !strcmp(state, "DISCONNECTED")) {
        int had_stage7 = g_stage >= 7;
        int clean = conn >= 0 && conn < MAX_CONN && g_slot[conn].fd >= 0 && g_slot[conn].c.ss.teardown_seen;
        if (had_stage7 && !clean) set_err("session_lost");
    }
    if (!strcmp(state, "SESSION") || !strcmp(state, "STREAM_SETUP")) set_err("");   /* a new attempt clears */
    int ui_bump = 0;
    /* D-133: an alert is coming; the first sound follows ~100 ms later. The HMI opens the car's channel now */
    if (g_media && !strcmp(state, "STREAM_SETUP") && detail && !strncmp(detail, "altAudio", 8)) {
        g_alert.early = now_ms() + ALERT_EARLY_MS;
        g_as[MEDIA_AUD_ALT].flag = 1;                            /* written with the status below */
        ui_bump = 1;
    }
    if (!strcmp(state, "BT_DISABLE")) {
        if (detail && mac_text_ok(detail)) {
            scopy(g_cpbt, sizeof(g_cpbt), detail);
            ui_bump = 1;
            if (g_btclose[0]) {
                if (write_atomic(g_btclose, "1\n", 2) == 0) wlog("bt: close request written - libbtiap closes our iAP2 Bluetooth link (D-078)\n");
                else wlog("bt: close request could not be written (%s)\n", g_btclose);
            }
            wlog("bt: the phone asked to drop Bluetooth (disableBluetooth) - status cpbt= set; stage H puts the car's "
                 "Bluetooth into CarPlay mode for it (stock updateSmartphoneMode)\n");
        } else {
            wlog("bt: disableBluetooth without a usable deviceID - ignored\n");
        }
    }
    if ((!strcmp(state, "SESSION_ENDED") || !strcmp(state, "DISCONNECTED")) && !any_session() && g_cpbt[0]) {
        g_cpbt[0] = 0;
        ui_bump = 1;
        wlog("bt: session over - status cpbt cleared (stage H gives Bluetooth back)\n");
        if (g_btclose[0]) { unlink(g_btclose); wlog("bt: close request removed - the phone may use our iAP2 Bluetooth link again\n"); }
    }
    if (!strcmp(state, "MODES") && detail) {
        int v[5] = {0, 0, -1, 0, 0}, k = 0, neg = 0, any = 0, acc = 0;
        for (const char *q = detail; ; q++) {
            if (*q == '-') neg = 1;
            else if (*q >= '0' && *q <= '9') { acc = acc * 10 + (*q - '0'); any = 1; }
            else { if (any && k < 5) v[k++] = neg ? -acc : acc; acc = 0; any = 0; neg = 0; if (!*q) break; }
        }
        if (k == 5 && (v[0] != g_mode_nav || v[1] != g_mode_call || v[2] != g_mode_speech || v[3] != g_mode_scr || v[4] != g_mode_aud)) {
            if (v[0] != g_mode_nav)
                wlog("modes: turn-by-turn %s (any CarPlay navigation app; stage H hands the car's navigation over)\n",
                     v[0] == 1 ? "owned by the PHONE" : v[0] == 2 ? "owned by the car" : "released");
            g_mode_nav = v[0]; g_mode_call = v[1]; g_mode_speech = v[2]; g_mode_scr = v[3]; g_mode_aud = v[4];
            g_mode_seq++;
            ui_bump = 1;
            wlog("modes: nav=%d call=%d speech=%d screen=%d audio=%d (#%u)\n", g_mode_nav, g_mode_call, g_mode_speech,
                 g_mode_scr, g_mode_aud, g_mode_seq);
        }
    }
    if ((!strcmp(state, "SESSION_ENDED") || !strcmp(state, "DISCONNECTED")) && !any_session()) {
        if (g_mode_nav || g_mode_call || g_mode_speech != -1 || g_mode_scr || g_mode_aud) { g_mode_seq++; ui_bump = 1; }
        g_mode_nav = g_mode_call = g_mode_scr = g_mode_aud = 0; g_mode_speech = -1;
        g_night_sent = -1;
    }
    if (!strcmp(state, "COMMAND") && detail && !strcmp(detail, "requestUI")) {
        g_ui_req++;
        ui_bump = 1;
        wlog("requestUI #%u from the phone: the car's own UI is wanted (status ui=%u; stage H leaves the CarPlay screen)\n", g_ui_req, g_ui_req);
    }
    int old = g_stage;
    g_stage = stage_of(state);
    if (g_stage >= 2 && g_stage <= 6 && g_stage > old) set_err("");   /* stage advance clears a stale error */
    status_write(g_stage != old || g_err[0] || ui_bump);
}
static void sess_event(void *ctx, int conn, const char *state, const char *detail) { (void)ctx; set_state(conn, state, detail); }

/* heartbeat + pairing-error poll from the main loop (media note design 6: hb at least every 5 s) */
static void status_heartbeat(long now)
{
    u32 pe = pair_tlv_errors();
    if (pe != g_pair_err_seen) {
        g_pair_err_seen = pe;
        set_err("pair_failed");
        status_write(1);
    }
    if (now - g_last_hb_ms >= 5000L || now < g_last_hb_ms) {
        g_last_hb_ms = now;
        g_hb++;
        if (g_media && media_rendered() && g_stage == 7) g_stage = 8;
        status_write(0);
    }
}

/* stage H2 (2026-10-14): the HMI publishes the CarPlay canvas geometry the stock phone would get
 * (skin canvas 1264x640 at 8,0 + physical mm) to /dev/shmem/wcar_hmi.txt at HMI start, and writes the
 * same size into the canvas list before entering it. Adopt it for /info and the decoder window; until
 * it appears (older stage-H jar: the canvas stays at its 800x480 default) -W/-H/-G apply. Polled every
 * 5 s until found, then fixed for the session (the phone reads /info once per connection). */
static const char *g_hmi_geom_file = "/dev/shmem/wcar_hmi.txt";
static int g_hmi_geom_loaded;
static u32 kv_u32(const char *b, const char *key)
{
    size_t kl = strlen(key);
    for (const char *p = b; *p; ) {
        if (!strncmp(p, key, kl) && p[kl] == '=') return (u32)strtoul(p + kl + 1, 0, 10);
        const char *nl = strchr(p, '\n');
        if (!nl) break;
        p = nl + 1;
    }
    return 0;
}
static void hmi_geom_poll(long now)
{
    static long last = -100000L;
    if (g_hmi_geom_loaded || !g_hmi_geom_file || now - last < 5000) return;
    last = now;
    char b[256];
    int fd = open(g_hmi_geom_file, O_RDONLY);
    if (fd < 0) return;
    int n = (int)read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n <= 0) return;
    b[n] = 0;
    /* D-068: the HMI may have to write the file in place (rename is refused on /dev/shmem, trials 23/24); its last
     * line is src=..., so a file without it is still being written - look again at the next poll */
    if (!strstr(b, "\nsrc=")) return;
    u32 w = kv_u32(b, "w"), h = kv_u32(b, "h"), x = kv_u32(b, "x"), y = kv_u32(b, "y");
    u32 mmw = kv_u32(b, "mmw"), mmh = kv_u32(b, "mmh");
    if (w < 320 || h < 240 || w > 4096 || h > 4096 || x > 4096 || y > 4096) {
        wlog("hmi geometry: %s has implausible values (%ux%u at %u,%u) - keeping %ux%u\n", g_hmi_geom_file, w, h, x, y, g_cfg.disp_w, g_cfg.disp_h);
        g_hmi_geom_loaded = 1;
        return;
    }
    g_cfg.disp_w = w; g_cfg.disp_h = h;
    if (mmw > 0 && mmh > 0 && mmw < 2000 && mmh < 2000) { g_cfg.disp_mm_w = mmw; g_cfg.disp_mm_h = mmh; }
    g_win_w = w; g_win_h = h; g_win_x = (int)x; g_win_y = (int)y;
    g_hmi_geom_loaded = 1;
    cphid_set_display((int)w, (int)h);                 /* touch range = the display announced in /info */
    wlog("hmi geometry (stage H2): display %ux%u, %ux%u mm, decoder window %ux%u at %u,%u (from %s)\n",
         w, h, g_cfg.disp_mm_w, g_cfg.disp_mm_h, w, h, x, y, g_hmi_geom_file);
}

static void btstage_poll(long now)
{
    static long last;
    static char seen[16];
    if (!g_btstage_file || now - last < 1000) return;
    last = now;
    char b[16];
    int fd = open(g_btstage_file, O_RDONLY);
    if (fd < 0) return;
    int n = (int)read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n <= 0) return;
    b[n] = 0;
    for (int i = 0; i < n; i++) if (b[i] == '\n' || b[i] == '\r' || b[i] == ' ') { b[i] = 0; break; }
    if (!strcmp(b, seen)) return;
    const char *detail = !strcmp(b, "BT_LINK") ? "phone connected over Bluetooth (iAP2)" :
                         !strcmp(b, "BT_AUTH") ? "MFi authentication OK over Bluetooth" :
                         !strcmp(b, "BT_WIFI") ? "Wi-Fi credentials sent to the phone" : 0;
    if (!detail) return;
    u32 i = 0; for (; b[i] && i + 1 < sizeof(seen); i++) seen[i] = b[i]; seen[i] = 0;
    /* the shell passes these on with a delay: a notice that arrives after the session is up must not take its stage back */
    if (any_session()) { wlog("bt stage %s arrived late: the session is already up - stage %d kept\n", seen, g_stage); return; }
    set_state(-1, seen, detail);
}
static void mdns_event(const char *state, const char *detail) { set_state(-1, state, detail); }

/* -------------------------------------------------------- identity storage */
/* file: "WCV2" | seed[32] | peer_valid | peer_idlen | peer_id[40] | peer_pk[32] */
#define IDFILE_LEN (4 + 32 + 1 + 1 + PAIR_ID_MAX + 32)
static u8 g_seed[32];

static void save_identity(const u8 seed[32])
{
    u8 f[IDFILE_LEN];
    memset(f, 0, sizeof(f));
    memcpy(f, "WCV2", 4);
    memcpy(f + 4, seed, 32);
    f[36] = (u8)g_id.peer_valid;
    f[37] = (u8)g_id.peer_idlen;
    memcpy(f + 38, g_id.peer_id, PAIR_ID_MAX);
    memcpy(f + 38 + PAIR_ID_MAX, g_id.peer_pk, 32);
    int fd = open(g_idpath, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) { wlog("identity: cannot write %s\n", g_idpath); return; }
    int w = (int)write(fd, f, sizeof(f));
    fsync(fd); close(fd);
    wlog("identity: saved %s (%s)\n", g_idpath, w == (int)sizeof(f) ? "ok" : "SHORT WRITE");
}

/* -------------------------------------------- remembered phone (D-062) */
/* The stage-H App-Connect list shows the phone this receiver is paired with (MIB3 lists known wireless phones
 * even when they are not connected) and a tap on it asks for a connect. wcar_v2.id holds ONE controller
 * pairing, so there is one remembered phone. Its name is the one the phone gave in SETUP; it is recorded only
 * for a pair-verified (non-transient) connection, i.e. it belongs to the stored pairing.
 *   <statedir>/wcar_phones.txt  persistent copy (SD): proto/name/id(hex of the controller id)/version
 *   -K path (/dev/shmem/wcar_phones.txt)   RAM copy for the HMI: proto/slot/name/version (no id); uninstall removes it
 *   -Q path (/dev/shmem/wcar_connect.req)  written by the HMI on a tap; consumed here -> mdns_kick() */
static char g_phonesfile[200];
static const char *g_phones_ram = "/dev/shmem/wcar_phones.txt";
static const char *g_connreq = "/dev/shmem/wcar_connect.req";
static const char *g_kfreq = "/dev/shmem/wcar_kf.req";   /* D-075 -E: stage H entered our canvas -> forceKeyFrame */
static char g_phone_name[64], g_phone_id[2 * PAIR_ID_MAX + 1];
static int g_mdns_on;

static int write_atomic(const char *path, const char *b, int n)
{
    char tmp[220];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        int ok = write(fd, b, (size_t)n) == (ssize_t)n;
        fsync(fd); close(fd);
        if (ok && rename(tmp, path) == 0) return 0;
        unlink(tmp);
    }
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    int ok = write(fd, b, (size_t)n) == (ssize_t)n;
    fsync(fd); close(fd);
    return ok ? 0 : -1;
}

/* printable copy for a one-line key=value file: control bytes dropped, UTF-8 kept, never cut inside a character */
static void phone_name_clean(char *d, u32 cap, const char *s)
{
    u32 n = 0;
    for (; s && *s && n + 1 < cap; s++) {
        u8 c = (u8)*s;
        if (c < 0x20 || c == 0x7f) continue;
        d[n++] = (char)c;
    }
    u32 i = n;
    while (i > 0 && ((u8)d[i - 1] & 0xC0) == 0x80) i--;          /* i - 1 = lead byte of the last character */
    if (i > 0) {
        u8 lead = (u8)d[i - 1];
        u32 need = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : (lead & 0xF8) == 0xF0 ? 4 : 0;
        if (need == 0 || n - (i - 1) != need) n = i - 1;           /* invalid or cut short: drop it */
    } else {
        n = 0;                                                      /* only continuation bytes */
    }
    while (n > 0 && d[n - 1] == ' ') n--;
    d[n] = 0;
}

static void peer_id_hex(char *out)
{
    static const char hx[] = "0123456789abcdef";
    u32 n = g_id.peer_valid ? g_id.peer_idlen : 0;
    if (n > PAIR_ID_MAX) n = PAIR_ID_MAX;
    for (u32 i = 0; i < n; i++) { out[2 * i] = hx[g_id.peer_id[i] >> 4]; out[2 * i + 1] = hx[g_id.peer_id[i] & 15]; }
    out[2 * n] = 0;
}

/* value of "key=" at the start of a line in b (NUL-terminated), copied to out; 1 if found */
static int line_val(const char *b, const char *key, char *out, u32 cap)
{
    u32 kl = (u32)strlen(key);
    for (const char *p = b; p && *p; ) {
        if (!strncmp(p, key, kl)) {
            p += kl;
            u32 i = 0;
            for (; p[i] && p[i] != '\n' && p[i] != '\r' && i + 1 < cap; i++) out[i] = p[i];
            out[i] = 0;
            return 1;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    return 0;
}

static void phone_publish_ram(void)
{
    if (!g_phones_ram || !g_phones_ram[0]) return;
    if (!g_phone_name[0]) { unlink(g_phones_ram); return; }
    char b[160];
    int n = snprintf(b, sizeof(b), "proto=1\nslot=1\nname=%s\nversion=wcard-" WCARD_VERSION "\n", g_phone_name);
    if (write_atomic(g_phones_ram, b, n) != 0) wlog("phones: cannot write %s\n", g_phones_ram);
}

/* start-up: the SD record -> RAM, only while it belongs to the pairing in wcar_v2.id */
static void phone_load(void)
{
    snprintf(g_phonesfile, sizeof(g_phonesfile), "%s/wcar_phones.txt", g_statedir);
    char b[320], nm[64], id[2 * PAIR_ID_MAX + 1], cur[2 * PAIR_ID_MAX + 1];
    g_phone_name[0] = 0; g_phone_id[0] = 0;
    int n = read_file(g_phonesfile, (u8 *)b, (int)sizeof(b) - 1);
    peer_id_hex(cur);
    if (n > 0) {
        b[n] = 0;
        if (line_val(b, "name=", nm, sizeof(nm)) && line_val(b, "id=", id, sizeof(id)) && cur[0] && !strcmp(id, cur)) {
            phone_name_clean(g_phone_name, sizeof(g_phone_name), nm);
            scopy(g_phone_id, sizeof(g_phone_id), id);
        } else {
            wlog("phones: %s is not for the stored pairing - ignored\n", g_phonesfile);
        }
    }
    if (g_phone_name[0]) wlog("phones: remembered phone \"%s\" (paired) - published for the App-Connect list\n", g_phone_name);
    else wlog("phones: no remembered phone yet (recorded at the first verified session)\n");
    phone_publish_ram();
}

static void phone_remember(int conn, const char *name)
{
    if (conn < 0 || conn >= MAX_CONN || g_slot[conn].fd < 0) return;
    if (!g_id.peer_valid || !g_slot[conn].c.encrypted || g_slot[conn].c.transient) return;   /* not the stored pairing */
    if (!name || !name[0] || !strcmp(name, "phone")) return;                                  /* SETUP carried no name */
    char clean[64], id[2 * PAIR_ID_MAX + 1];
    phone_name_clean(clean, sizeof(clean), name);
    peer_id_hex(id);
    if (!clean[0] || (!strcmp(clean, g_phone_name) && !strcmp(id, g_phone_id))) return;    /* unchanged: no SD write */
    scopy(g_phone_name, sizeof(g_phone_name), clean);
    scopy(g_phone_id, sizeof(g_phone_id), id);
    char b[320];
    int n = snprintf(b, sizeof(b), "proto=1\nname=%s\nid=%s\nversion=wcard-" WCARD_VERSION "\n", g_phone_name, g_phone_id);
    int r = g_phonesfile[0] ? write_atomic(g_phonesfile, b, n) : -1;
    wlog("phones: remembering \"%s\" for the App-Connect list (%s)\n", g_phone_name, r == 0 ? "saved" : "SD write failed - this run only");
    phone_publish_ram();
}

/* pair-setup stored a controller: a DIFFERENT phone replaces the remembered one (its name comes with its SETUP) */
static void phone_paired(void)
{
    char id[2 * PAIR_ID_MAX + 1];
    peer_id_hex(id);
    if (!g_phone_name[0] || !strcmp(id, g_phone_id)) return;
    wlog("phones: a different phone paired - forgetting \"%s\"\n", g_phone_name);
    g_phone_name[0] = 0; g_phone_id[0] = 0;
    if (g_phonesfile[0]) unlink(g_phonesfile);
    phone_publish_ram();
}

/* the HMI wrote the connect request (tap on the App-Connect row): consume it, then connect now */
static void connreq_poll(long now)
{
    static long last = -1000000L;
    if (!g_connreq || !g_connreq[0] || (now - last < 500 && now >= last)) return;
    last = now;
    char b[96];
    int n = read_file(g_connreq, (u8 *)b, (int)sizeof(b) - 1);
    if (n < 0) return;
    unlink(g_connreq);
    if (any_session()) { wlog("tap: connect request from the App-Connect list - a session is already up, nothing to do\n"); return; }
    wlog("tap: connect request from the App-Connect list - %s\n", g_mdns_on ? mdns_kick(now) : "mdns off, nothing to trigger");
}

static void request_keyframe(const char *why);

/* D-075: stage H (re-)entered the CarPlay canvas. The phone sends frames only when its picture changes, so a static
 * screen stayed black on re-entry until the next change (trial 29: 10-20 s). Consume the request, ask for a key frame. */
static void kfreq_poll(long now)
{
    static long last = -1000000L;
    if (!g_kfreq || !g_kfreq[0] || (now - last < 200 && now >= last)) return;
    last = now;
    char b[32];
    if (read_file(g_kfreq, (u8 *)b, (int)sizeof(b) - 1) < 0) return;
    unlink(g_kfreq);
    if (!media_screen_active()) return;   /* the decoder start asks for its own key frame */
    request_keyframe("canvas entered on the car");
}

static void on_paired(pair_identity *id) { (void)id; save_identity(g_seed); phone_paired(); }

/* D-066: the car's Bluetooth MAC for /info bluetoothIDs (MIB3 publishes it). install.sh writes it into the [bluetooth]
 * section of <statedir>/iap2_run.cfg; that file also carries the hotspot passphrase, so only the one validated
 * "mac=" line of that section is read and nothing of the file is ever logged. -b MAC overrides (host tests). */
static void bt_mac_load(const char *override)
{
    char mac[18];
    mac[0] = 0;
    if (override && override[0]) {
        scopy(mac, sizeof(mac), override);
    } else {
        static char b[16384];
        char path[200];
        snprintf(path, sizeof(path), "%s/iap2_run.cfg", g_statedir);
        int n = read_file(path, (u8 *)b, (int)sizeof(b) - 1);
        if (n > 0) {
            b[n] = 0;
            /* the stock config carries a commented "#[bluetooth]" earlier (trial 24) - only a line-start header counts */
            const char *sec = !strncmp(b, "[bluetooth]", 11) ? b : strstr(b, "\n[bluetooth]");
            if (sec && *sec == '\n') sec++;
            const char *end = sec ? strchr(sec + 1, '[') : 0;
            for (const char *p = sec; p && *p && (!end || p < end); ) {
                if (!strncmp(p, "mac=", 4)) {
                    u32 i = 0;
                    for (p += 4; *p && *p != '\n' && *p != '\r' && i + 1 < sizeof(mac); p++) mac[i++] = *p;
                    mac[i] = 0;
                    break;
                }
                p = strchr(p, '\n');
                if (p) p++;
            }
        }
    }
    int ok = strlen(mac) == 17;
    for (int i = 0; ok && i < 17; i++) {
        char c = mac[i];
        if (i % 3 == 2) ok = c == ':';
        else ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
        if (ok && c >= 'a' && c <= 'f') mac[i] = (char)(c - 32);
    }
    if (ok) {
        scopy(g_cfg.btmac, sizeof(g_cfg.btmac), mac);
        wlog("bt: car Bluetooth address published in /info bluetoothIDs (%c%c:..:%c%c)\n", mac[0], mac[1], mac[15], mac[16]);
    } else {
        g_cfg.btmac[0] = 0;
        wlog("bt: car Bluetooth address unknown (no [bluetooth] mac= in iap2_run.cfg) - /info without bluetoothIDs\n");
    }
}

static int load_or_create_identity(const char *ident, const char *code)
{
    u8 f[IDFILE_LEN];
    int n = read_file(g_idpath, f, sizeof(f));
    int fresh = !(n == (int)sizeof(f) && memcmp(f, "WCV2", 4) == 0);
    if (fresh) {
        if (sys_rng(g_seed, 32) != 0) { wlog("identity: no random source (/dev/urandom, /dev/random) - refusing to start\n"); return -1; }
    } else {
        memcpy(g_seed, f + 4, 32);
    }
    u32 il = 0; while (ident[il]) il++;
    long t0 = now_ms();
    pair_identity_init(&g_id, g_seed, (const u8 *)ident, il, code);
    wlog("crypto: ed25519 key derivation %ld ms\n", now_ms() - t0);
    if (!fresh && f[36] && f[37] && f[37] <= PAIR_ID_MAX) {
        g_id.peer_valid = 1; g_id.peer_idlen = f[37];
        memcpy(g_id.peer_id, f + 38, PAIR_ID_MAX);
        memcpy(g_id.peer_pk, f + 38 + PAIR_ID_MAX, 32);
    }
    if (fresh) save_identity(g_seed);
    wlog("identity: %s accessory id=%s, controller %s%.*s\n", fresh ? "NEW" : "loaded", ident,
         g_id.peer_valid ? "paired: " : "not paired yet", g_id.peer_valid ? (int)g_id.peer_idlen : 0, (const char *)g_id.peer_id);
    return 0;
}

/* ------------------------------------------------------------ config */
static int parse_mac(const char *s, u8 mac[6])
{
    for (int i = 0; i < 6; i++) {
        int v = 0;
        for (int k = 0; k < 2; k++) {
            char c = *s++;
            int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (d < 0) return -1;
            v = v * 16 + d;
        }
        mac[i] = (u8)v;
        if (i < 5 && *s++ != ':') return -1;
    }
    return *s ? -1 : 0;
}
static void u64_dec(char *o, u64 v)
{
    char t[24]; int k = 0;
    if (!v) t[k++] = '0';
    while (v) { t[k++] = (char)('0' + (int)(v % 10)); v /= 10; }
    int p = 0; while (k) o[p++] = t[--k]; o[p] = 0;
}
static void scopy(char *d, u32 cap, const char *s) { u32 i = 0; for (; s[i] && i + 1 < cap; i++) d[i] = s[i]; d[i] = 0; }

static void cfg_finish(void)
{
    static const char hx[] = "0123456789ABCDEF", lx[] = "0123456789abcdef";
    u64 v = 0;
    for (int i = 0; i < 6; i++) v = (v << 8) | g_cfg.mac[i];
    u64_dec(g_cfg.devid_dec, v);
    for (int i = 0, k = 0; i < 6; i++) {
        g_cfg.devid[k++] = hx[g_cfg.mac[i] >> 4]; g_cfg.devid[k++] = hx[g_cfg.mac[i] & 15];
        g_cfg.devid[k++] = i < 5 ? ':' : 0;
    }
    memcpy(g_cfg.pk, g_id.pk, 32);
    /* pairing identity: stable UUID derived from the long-term public key */
    u8 h[64]; u8 m[40];
    memcpy(m, "wcard-pi", 8); memcpy(m + 8, g_id.pk, 32);
    sha512(m, sizeof(m), h);
    int k = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) g_cfg.pi[k++] = '-';
        u8 b = h[i];
        if (i == 6) b = (u8)((b & 0x0f) | 0x40);
        if (i == 8) b = (u8)((b & 0x3f) | 0x80);
        g_cfg.pi[k++] = lx[b >> 4]; g_cfg.pi[k++] = lx[b & 15];
    }
    g_cfg.pi[k] = 0;
}

/* --------------------------------------------------------------- plumbing */
static int sock_send(void *ctx, const u8 *d, u32 n)
{
    int fd = *(int *)ctx;
    u32 off = 0;
    while (off < n) {
        int w = (int)send(fd, d + off, n - off, 0);
        if (w <= 0) return -1;
        off += (u32)w;
    }
    return 0;
}

static void aux_close(int i, const char *why)
{
    if (g_aux[i].fd < 0) return;
    if (g_aux[i].fd == g_timing_fd) g_timing_fd = -1;
    if (g_aux[i].fd == g_timing_fd6) g_timing_fd6 = -1;
    wlog("aux %s(%d) port %u%s closed: %s - %u packets/chunks, %u bytes\n", g_aux[i].purpose, g_aux[i].stype, g_aux[i].port,
         g_aux[i].v6 ? " (IPv6)" : "", why, g_aux[i].pkts, g_aux[i].bytes);
    if (i == g_tun.aux) {
        wlog("iap-tunnel: DataStream closed - %u package(s), %u 'comm'\n", g_tun.pkgs, g_tun.comm);
        g_tun.aux = -1;
    }
    if (i == g_ev.aux) {
        iap_engine_close("session ended");               /* its bytes ride the event channel: a fresh link next time */
        if (g_ev.on) wlog("event: channel closed - %u message(s) from the phone, %u answered, %u auth failure(s)\n", g_ev.msgs, g_ev.replies, g_ev.fail);
        g_ev.aux = -1; g_ev.on = 0;
    }
    if (g_aux[i].proto == SP_UDP && !strcmp(g_aux[i].purpose, "audio-data") && g_aux[i].conn == g_media_owner_conn &&
        g_as[aud_slot_of(g_aux[i].stype)].stype == g_aux[i].stype && !g_aux[i].v6)
        aud_slot_reset(aud_slot_of(g_aux[i].stype), AUD_GONE);
    if (i == g_scr.aux) {
        cps_screen *p = &g_scr.p;
        wlog("screen: stream closed - %llu bytes, %u config(s), %u frame(s) (%u in the clear), %u auth-failed, %u resync, %u oversized, %u other%s\n",
             (unsigned long long)p->bytes, p->configs, p->frames, p->clear, p->auth_fail, p->resync, p->skipped, p->other,
             p->dead ? ", parser STOPPED (implausible size)" : "");
        g_scr.aux = -1;
    }
    close(g_aux[i].fd);
    g_aux[i].fd = -1;
}

static void drop(int i, const char *why)
{
    wlog("conn %d closed: %s (requests=%u, %s)\n", i, why, g_slot[i].c.requests, g_slot[i].c.encrypted ? "was encrypted" : "never encrypted");
    int had = g_slot[i].c.ss.setup_done;
    rtsp_close(&g_slot[i].c);
    for (int a = 0; a < MAX_AUX; a++) if (g_aux[a].fd >= 0 && g_aux[a].conn == i) aux_close(a, "control connection closed");
    if (had || g_slot[i].c.encrypted) iap_engine_close("session ended");
    close(g_slot[i].fd);
    g_slot[i].fd = -1;
    if (had || g_slot[i].c.encrypted) set_state(i, "DISCONNECTED", why);
}

static int listen_on(int port)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    make_sockaddr(&a, INADDR_ANY, (u16)port);
    if (bind(s, (const struct sockaddr *)&a, sizeof(a)) < 0 || listen(s, 4) < 0) { close(s); return -1; }
    return s;
}

/* IPv6 control listener next to the IPv4 one (D-058): the simplified flow's CarPlayStartSession
 * gives the phone uap0's fe80 address, so its control connection arrives over IPv6. A v6-only
 * socket on the same port; failure leaves the daemon IPv4-only, exactly as before. */
static int listen_on6(int port)
{
    int s = socket(W_AF_INET6, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    (void)setsockopt(s, W_IPPROTO_IPV6, W_IPV6_V6ONLY, &one, sizeof(one));
    struct w_sockaddr_in6 a;
    memset(&a, 0, sizeof(a));
    W_SIN6_SETLEN(a);
    a.sin6_family = (u8)W_AF_INET6;
    a.sin6_port = htons((u16)port);
    if (bind(s, (const struct sockaddr *)&a, sizeof(a)) < 0 || listen(s, 4) < 0) { close(s); return -1; }
    return s;
}

/* D-098: a larger TCP receive window for the video. It must be set before listen(): the window scale is agreed in the
 * SYN exchange, and an accepted socket inherits the buffer. The stock default closes the window during a decoder or
 * radio hiccup, the phone then measures a slow link and lowers the picture quality (its bit rate follows its own
 * capacity estimate). kern.sbmax may refuse the larger size: halve until one is taken. */
static void video_rcvbuf(int s, int stype, const char *what)
{
    if (stype != 110) return;
    int was = 0, got = 0;
    socklen_t l = sizeof(was);
    (void)getsockopt(s, SOL_SOCKET, SO_RCVBUF, &was, &l);
    for (int want = 512 * 1024; want >= 128 * 1024 && want > was; want /= 2)
        if (setsockopt(s, SOL_SOCKET, SO_RCVBUF, &want, sizeof(want)) == 0) break;
    l = sizeof(got);
    (void)getsockopt(s, SOL_SOCKET, SO_RCVBUF, &got, &l);
    wlog("screen: %s receive buffer %d -> %d bytes\n", what, was, got);
}

/* IPv6 twin of an aux port (D-060). Trial 19: the phone ran pair-setup, pair-verify, auth-setup and SETUP
 * over IPv6 (it connects to the fe80 link-local address), then could not reach the IPv4-only event/timing
 * ports - 0 bytes on either - and dropped every session ~1 s after SETUP. Same port number, v6-only socket,
 * its own table entry; failure only logs (the IPv4 socket stays). */
static void aux_twin6(int src)
{
    int slot = -1;
    for (int i = 0; i < MAX_AUX; i++) if (g_aux[i].fd < 0) { slot = i; break; }
    if (slot < 0) { wlog("aux: table full - no IPv6 twin for port %u\n", g_aux[src].port); return; }
    int proto = g_aux[src].proto;
    int s = socket(W_AF_INET6, proto == SP_UDP ? SOCK_DGRAM : SOCK_STREAM, 0);
    if (s < 0) { wlog("aux %s(%d): no IPv6 socket for port %u\n", g_aux[src].purpose, g_aux[src].stype, g_aux[src].port); return; }
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    (void)setsockopt(s, W_IPPROTO_IPV6, W_IPV6_V6ONLY, &one, sizeof(one));
    if (proto == SP_TCP) video_rcvbuf(s, g_aux[src].stype, "IPv6");
    struct w_sockaddr_in6 a;
    memset(&a, 0, sizeof(a));
    W_SIN6_SETLEN(a);
    a.sin6_family = (u8)W_AF_INET6;
    a.sin6_port = htons(g_aux[src].port);
    if (bind(s, (const struct sockaddr *)&a, sizeof(a)) < 0 || (proto == SP_TCP && listen(s, 2) < 0)) {
        close(s);
        wlog("aux %s(%d): IPv6 twin on port %u unavailable - IPv4 only\n", g_aux[src].purpose, g_aux[src].stype, g_aux[src].port);
        return;
    }
    g_aux[slot] = g_aux[src];
    g_aux[slot].fd = s; g_aux[slot].v6 = 1;
    g_aux[slot].pkts = g_aux[slot].bytes = g_aux[slot].logged = 0;
    if (proto == SP_UDP && g_aux[src].stype == 0) g_timing_fd6 = s;
    wlog("aux %s(%d) %s port %u for conn %d (IPv6 twin)\n", g_aux[src].purpose, g_aux[src].stype,
         proto == SP_UDP ? "UDP" : "TCP listen", g_aux[src].port, g_aux[src].conn);
}

static int aux_open(void *ctx, int conn, int proto, const char *purpose, int stype, u16 *port)
{
    (void)ctx;
    int slot = -1;
    for (int i = 0; i < MAX_AUX; i++) if (g_aux[i].fd < 0) { slot = i; break; }
    if (slot < 0) { wlog("aux: table full\n"); return -1; }
    int s = socket(AF_INET, proto == SP_UDP ? SOCK_DGRAM : SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in a;
    int bound = 0;
    if (g_aux_lo && g_aux_hi >= g_aux_lo) {
        for (u32 p = g_aux_lo; p <= g_aux_hi && !bound; p++) {   /* first free port of the range */
            make_sockaddr(&a, INADDR_ANY, (u16)p);
            if (bind(s, (const struct sockaddr *)&a, sizeof(a)) == 0) bound = 1;
        }
        if (!bound) wlog("aux: no free port in %u-%u for %s - falling back to an ephemeral port (pf may drop it)\n",
                         g_aux_lo, g_aux_hi, purpose);
    }
    if (!bound) {
        make_sockaddr(&a, INADDR_ANY, 0);
        if (bind(s, (const struct sockaddr *)&a, sizeof(a)) < 0) { close(s); return -1; }
    }
    if (proto == SP_TCP) video_rcvbuf(s, stype, "IPv4");
    if (proto == SP_TCP && listen(s, 2) < 0) { close(s); return -1; }
    static struct sockaddr_in got;                  /* static: naturally aligned */
    socklen_t gl = sizeof(got);
    if (getsockname(s, (struct sockaddr *)&got, &gl) < 0) { close(s); return -1; }
    const u8 *pb = (const u8 *)&got.sin_port;
    *port = (u16)((pb[0] << 8) | pb[1]);
    g_aux[slot].fd = s; g_aux[slot].conn = conn; g_aux[slot].proto = proto; g_aux[slot].listening = proto == SP_TCP; g_aux[slot].v6 = 0;
    g_aux[slot].stype = stype; g_aux[slot].port = *port; g_aux[slot].pkts = g_aux[slot].bytes = g_aux[slot].logged = 0;
    g_aux[slot].first = 0; g_aux[slot].last_sum = now_ms();
    scopy(g_aux[slot].purpose, sizeof(g_aux[slot].purpose), purpose);
    if (proto == SP_UDP && stype == 0) g_timing_fd = s;   /* the NTP timing socket (Track B item 1) */
    wlog("aux %s(%d) %s port %u for conn %d\n", purpose, stype, proto == SP_UDP ? "UDP" : "TCP listen", *port, conn);
    aux_twin6(slot);
    return 0;
}

static void aux_close_conn(void *ctx, int conn, int stype)
{
    (void)ctx;
    for (int i = 0; i < MAX_AUX; i++)
        if (g_aux[i].fd >= 0 && g_aux[i].conn == conn && (stype < 0 || g_aux[i].stype == stype)) aux_close(i, "teardown");
}

static void aux_summaries(long now);
static int ev_write(const u8 *msg, u32 n);
/* Route-B delivery: frame a built CarPlay command as POST /command and write it over the accepted
 * command/event connection (the receiver-opened port advertised in SETUP; RE wireformat note), sealed with the
 * Events-* keys when the session was pair-verified (D-068, LIVI send_event_command). */
static int cphid_event_send(const u8 *body, u32 blen) {
    static u8 frame[512];
    static int cseq;
    if (g_ev.aux < 0 || g_aux[g_ev.aux].fd < 0) return -1;   /* phone has not opened the command/event connection yet */
    int fn = cphid_http_frame(frame, sizeof(frame), body, blen, cseq++);
    if (fn <= 0) return -1;
    return ev_write(frame, (u32)fn);                      /* D-068: sealed with the Events-Write key */
}

/* D-064: SETUP #1 (the SESSION event fires before the 200 OK is written). Point the NTP client at the phone - the
 * control connection's address + the timingPort from SETUP - and sync before replying, like the stock receiver
 * (trial 20: the phone tore every session down ~0.25 s after RECORD with no timing ever exchanged). Up to 3 tries of
 * 300 ms; the phone's own requests are answered meanwhile; a failure is logged and the session continues. */
static void timing_negotiate(int conn)
{
    if (conn < 0 || conn >= MAX_CONN || g_slot[conn].fd < 0 || !g_slot[conn].peerlen) return;
    timing_set_peer_addr((const struct sockaddr *)(void *)g_slot[conn].peer, g_slot[conn].peerlen);
    int fd = timing_peer_is_v6() ? g_timing_fd6 : g_timing_fd;
    if (fd < 0) { wlog("timing: no %s timing socket - cannot negotiate\n", timing_peer_is_v6() ? "IPv6" : "IPv4"); return; }
    if (!timing_peer_known()) { wlog("timing: the phone named no timingPort - cannot negotiate\n"); return; }
    u32 s0 = timing_samples();
    long t0 = now_ms();
    int tries = 0;
    while (tries < 3 && timing_samples() == s0) {
        tries++;
        if (!timing_request_now(fd, now_ms())) break;
        long until = now_ms() + 300;
        while (timing_samples() == s0) {
            long left = until - now_ms();
            if (left <= 0) break;
            fd_set rf; FD_ZERO(&rf); FD_SET(fd, &rf);
            wtimeval tv; tv.tv_sec = 0; tv.tv_usec = left * 1000;
            if (select(fd + 1, &rf, 0, 0, &tv) <= 0) break;
            static u8 b[64];
            static u8 from[32] __attribute__((aligned(8)));
            socklen_t fl = sizeof(from);
            int n = (int)recvfrom(fd, b, sizeof(b), 0, (void *)from, &fl);
            if (n > 0) timing_input(fd, b, n, (const struct sockaddr *)(void *)from, fl);
        }
    }
    if (timing_samples() != s0)
        wlog("timing: negotiated with the phone before the SETUP reply (%d request(s), %ld ms)\n", tries, now_ms() - t0);
    else
        wlog("timing: negotiate FAILED - no reply from the phone's timingPort (%d request(s), %ld ms); continuing\n", tries, now_ms() - t0);
}

/* ---------------------------------------------------- D-068: event channel */
static sess_state *aux_session(int i)
{
    int c = g_aux[i].conn;
    if (c < 0 || c >= MAX_CONN || g_slot[c].fd < 0) return 0;
    return &g_slot[c].c.ss;
}

static void ev_attach(int i)
{
    sess_state *ss = aux_session(i);
    g_ev.aux = i; g_ev.on = 0; g_ev.rc = g_ev.wc = 0; g_ev.inlen = g_ev.ptlen = 0; g_ev.msgs = g_ev.replies = g_ev.fail = 0;
    if (ss && ss->pv_have) {
        pair_derive_key(ss->pv_shared, 32, "Events-Salt", "Events-Read-Encryption-Key", g_ev.rk);
        pair_derive_key(ss->pv_shared, 32, "Events-Salt", "Events-Write-Encryption-Key", g_ev.wk);
        g_ev.on = 1;
        wlog("event: channel sealed with the Events-* keys (pair-verify session)\n");
    } else {
        wlog("event: channel left in the clear (no pair-verify secret: transient pairing)\n");
    }
}

static void ev_nonce(u8 nonce[12], u64 ctr)
{
    for (int i = 0; i < 4; i++) nonce[i] = 0;
    for (int i = 0; i < 8; i++) nonce[4 + i] = (u8)(ctr >> (8 * i));
}

/* seal and write a plaintext message (split into frames of at most EV_FRAME_MAX), or write it as is */
static int ev_write(const u8 *msg, u32 n)
{
    if (g_ev.aux < 0) return -1;
    int fd = g_aux[g_ev.aux].fd;
    if (!g_ev.on) return sock_send(&fd, msg, n);
    static u8 fr[2 + 1024 + 16];
    u32 off = 0;
    do {
        u32 c = n - off < 1024 ? n - off : 1024;   /* 1 KB frames like the control channel replies */
        u8 nonce[12];
        fr[0] = (u8)c; fr[1] = (u8)(c >> 8);
        ev_nonce(nonce, g_ev.wc++);
        if (chacha20poly1305_seal(g_ev.wk, nonce, fr, 2, msg + off, c, fr + 2, fr + 2 + c) != 0) return -1;
        if (sock_send(&fd, fr, c + 18) != 0) return -1;
        off += c;
    } while (off < n);
    return 0;
}

static u32 ev_header_int(const u8 *h, u32 hl, const char *name, u32 dflt)
{
    u32 nl = (u32)strlen(name);
    for (u32 p = 0; p + nl + 1 < hl; p++) {
        if ((p == 0 || h[p - 1] == '\n') && strncasecmp((const char *)h + p, name, nl) == 0 && h[p + nl] == ':') {
            u32 v = 0, q = p + nl + 1;
            while (q < hl && h[q] == ' ') q++;
            if (q >= hl || h[q] < '0' || h[q] > '9') return dflt;
            while (q < hl && h[q] >= '0' && h[q] <= '9') v = v * 10 + (u32)(h[q++] - '0');
            return v;
        }
    }
    return dflt;
}

/* whole RTSP messages from the phone: requests are answered 200 (LIVI), replies to our commands are logged */
static void ev_messages(void)
{
    for (;;) {
        u32 he = 0;
        for (u32 p = 0; p + 3 < g_ev.ptlen; p++)
            if (g_ev.pt[p] == '\r' && g_ev.pt[p + 1] == '\n' && g_ev.pt[p + 2] == '\r' && g_ev.pt[p + 3] == '\n') { he = p + 4; break; }
        if (!he) { if (g_ev.ptlen == sizeof(g_ev.pt)) g_ev.ptlen = 0; return; }
        u32 cl = ev_header_int(g_ev.pt, he, "Content-Length", 0);
        if (cl > sizeof(g_ev.pt) - he) { wlog("event: message body %u bytes too large - dropped\n", cl); g_ev.ptlen = 0; return; }
        if (g_ev.ptlen < he + cl) return;
        u32 line = 0;
        while (line < he && g_ev.pt[line] != '\r') line++;
        char first[96];
        u32 fl = line < sizeof(first) - 1 ? line : (u32)sizeof(first) - 1;
        memcpy(first, g_ev.pt, fl); first[fl] = 0;
        g_ev.msgs++;
        static bp_doc d;
        static char txt[1024];
        txt[0] = 0;
        if (cl && bp_is_bplist(g_ev.pt + he, cl)) {
            int root = bp_parse(&d, g_ev.pt + he, cl);
            if (root >= 0) bp_to_text(&d, root, txt, sizeof(txt));
        }
        if (strncmp(first, "RTSP/", 5) == 0 || strncmp(first, "HTTP/", 5) == 0) {
            if (g_ev.msgs <= 20 || strncmp(first + 9, "200", 3) != 0)
                wlog("event: phone reply '%s' (%u-byte body)%s%s\n", first, cl, txt[0] ? " " : "", txt);
        } else {
            u32 cseq = ev_header_int(g_ev.pt, he, "CSeq", 0);
            if (g_ev.msgs <= 40) wlog("event: phone sent '%s' CSeq %u (%u-byte body)%s%s\n", first, cseq, cl, txt[0] ? " " : "", txt);
            char rep[96];
            int rn = snprintf(rep, sizeof(rep), "RTSP/1.0 200 OK\r\nCSeq: %u\r\nContent-Length: 0\r\n\r\n", cseq);
            if (rn > 0 && ev_write((const u8 *)rep, (u32)rn) == 0) g_ev.replies++;
        }
        u32 used = he + cl;
        memmove(g_ev.pt, g_ev.pt + used, g_ev.ptlen - used);
        g_ev.ptlen -= used;
    }
}

static void ev_input(const u8 *b, u32 n)
{
    if (g_ev.inlen + n > sizeof(g_ev.in)) { wlog("event: sealed backlog overflow - resetting the buffer\n"); g_ev.inlen = 0; if (n > sizeof(g_ev.in)) return; }
    memcpy(g_ev.in + g_ev.inlen, b, n);
    g_ev.inlen += n;
    u32 off = 0;
    while (g_ev.inlen - off >= 2) {
        u32 len = (u32)g_ev.in[off] | ((u32)g_ev.in[off + 1] << 8);
        if (len > EV_FRAME_MAX) { wlog("event: frame length %u implausible - the channel is not sealed? closing\n", len); aux_close(g_ev.aux, "event frame implausible"); return; }
        if (g_ev.inlen - off < len + 18) break;
        if (g_ev.ptlen + len > sizeof(g_ev.pt)) g_ev.ptlen = 0;
        u8 nonce[12];
        ev_nonce(nonce, g_ev.rc);
        if (chacha20poly1305_open(g_ev.rk, nonce, g_ev.in + off, 2, g_ev.in + off + 2, len, g_ev.in + off + 2 + len, g_ev.pt + g_ev.ptlen) != 0) {
            g_ev.fail++;
            wlog("event: frame #%llu (%u bytes) failed authentication - wrong Events-* key direction? closing\n", (unsigned long long)g_ev.rc, len);
            aux_close(g_ev.aux, "event auth failed");
            return;
        }
        g_ev.rc++;
        g_ev.ptlen += len;
        off += len + 18;
    }
    memmove(g_ev.in, g_ev.in + off, g_ev.inlen - off);
    g_ev.inlen -= off;
    ev_messages();
}

/* ---------------------------------------------------- D-071: iAP2 tunnel */
static int iap_srv_open(const char *path)
{
    int fd = socket(W_AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    unlink(path);
#ifdef WCAR_HOST
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
#else
    struct w_sockaddr_un_bsd sa;
    memset(&sa, 0, sizeof(sa));
    sa.family = W_AF_UNIX;
    for (int i = 0; i < 103 && path[i]; i++) sa.path[i] = path[i];
    sa.len = (u8)(2 + strlen(path));
#endif
    if (bind(fd, (const struct sockaddr *)(void *)&sa, sizeof(sa)) != 0 || listen(fd, 2) != 0) { close(fd); return -1; }
    return fd;
}

/* open the engine socket while an event channel is up, close and unlink it otherwise */
static void iap_srv_sync(void)
{
    int want = g_iap_path && g_iap_path[0] && g_ev.aux >= 0 && g_ev.on;
    if (want && g_iap_srv < 0) {
        g_iap_srv = iap_srv_open(g_iap_path);
        wlog("iap-tunnel: engine socket %s %s\n", g_iap_path, g_iap_srv >= 0 ? "listening (session up)" : "open FAILED");
        if (g_iap_srv < 0) g_iap_srv = -2;               /* do not retry every tick */
    } else if (!want && g_iap_srv != -1) {
        if (g_iap_srv >= 0) close(g_iap_srv);
        g_iap_srv = -1;
        unlink(g_iap_path);
    }
}

static void iap_engine_close(const char *why)
{
    if (g_iap_cl < 0) return;
    wlog("iap-tunnel: engine disconnected (%s) - %u bytes to the engine, %u to the phone in %u message(s)\n", why,
         g_tun.to_engine, g_tun.to_phone, g_tun.msgs_out);
    close(g_iap_cl);
    g_iap_cl = -1;
}

/* the engine's link bytes -> the phone: POST /command {type iAPSendMessage, params {data}} on the sealed event channel */
static void iap_engine_readable(void)
{
    static u8 b[4096];
    int n = (int)read(g_iap_cl, b, sizeof(b));
    if (n <= 0) { iap_engine_close("engine closed"); return; }
    static bpw w;
    static u8 body[sizeof(b) + 256], frame[sizeof(body) + 200];
    static int cseq = 100000;                      /* distinct from the HID sender's sequence */
    bpw_init(&w);
    int r = bpw_dict(&w);
    bpw_kstr(&w, r, "type", "iAPSendMessage");
    int pa = bpw_add(&w, r, "params", bpw_dict(&w));
    bpw_kdata(&w, pa, "data", b, (u32)n);
    int bl = bpw_write(&w, r, body, sizeof(body));
    int fl = bl > 0 ? cphid_http_frame(frame, sizeof(frame), body, (u32)bl, cseq++) : -1;
    if (fl <= 0 || g_ev.aux < 0 || ev_write(frame, (u32)fl) != 0) {
        g_tun.dropped++;
        if (g_tun.dropped == 1) wlog("iap-tunnel: engine bytes dropped - no event channel (the link retransmits)\n");
        return;
    }
    g_tun.to_phone += (u32)n;
    if (++g_tun.msgs_out <= 4) { wlog("iap-tunnel: %d engine byte(s) -> phone (iAPSendMessage #%u)\n", n, g_tun.msgs_out); whex("    ", b, n, 16); }
}

static void tun_attach(int i)
{
    sess_state *ss = aux_session(i);
    cp_stream *k = ss ? session_stream_keys(ss, 130) : 0;
    g_tun.aux = i; g_tun.rc = 0; g_tun.inlen = g_tun.ptlen = 0; g_tun.pkgs = g_tun.comm = 0;
    if (k && k->have) memcpy(g_tun.key, k->key, 32);
    wlog("iap-tunnel: phone connected the iAP DataStream (%s)\n", k && k->have ? "sealed, DataStream key" : "NO key");
}

static void tun_packages(void)
{
    for (;;) {
        if (g_tun.ptlen < CPS_PKG_HDR) return;
        u32 size = ((u32)g_tun.pt[0] << 24) | ((u32)g_tun.pt[1] << 16) | ((u32)g_tun.pt[2] << 8) | g_tun.pt[3];
        if (size < CPS_PKG_HDR || size > sizeof(g_tun.pt)) {
            wlog("iap-tunnel: implausible package size %u - dropping the buffered bytes\n", size);
            g_tun.ptlen = 0;
            return;
        }
        if (g_tun.ptlen < size) return;
        u32 kind = ((u32)g_tun.pt[4] << 24) | ((u32)g_tun.pt[5] << 16) | ((u32)g_tun.pt[6] << 8) | g_tun.pt[7];
        u32 mt = ((u32)g_tun.pt[16] << 24) | ((u32)g_tun.pt[17] << 16) | ((u32)g_tun.pt[18] << 8) | g_tun.pt[19];
        u32 bl = size - CPS_PKG_HDR;
        g_tun.pkgs++;
        if (mt == CPS_PKG_COMM) {
            g_tun.comm++;
            if (g_tun.comm <= 4) { wlog("iap-tunnel: phone -> engine %u byte(s) (package %u, kind %08x)\n", bl, g_tun.pkgs, kind); whex("    ", g_tun.pt + CPS_PKG_HDR, (int)bl, 16); }
            if (g_iap_cl >= 0 && bl) {
                if (sock_send(&g_iap_cl, g_tun.pt + CPS_PKG_HDR, bl) == 0) g_tun.to_engine += bl;
                else iap_engine_close("write failed");
            } else if (bl) {
                g_tun.dropped++;
                if (g_tun.dropped == 1) wlog("iap-tunnel: phone bytes dropped - the engine is not connected\n");
            }
        } else if (g_tun.pkgs <= 8) {
            wlog("iap-tunnel: package kind %08x type %08x (%u bytes) ignored\n", kind, mt, bl);
        }
        memmove(g_tun.pt, g_tun.pt + size, g_tun.ptlen - size);
        g_tun.ptlen -= size;
    }
}

static void tun_input(const u8 *b, u32 n)
{
    if (g_tun.inlen + n > sizeof(g_tun.in)) { wlog("iap-tunnel: sealed backlog overflow - resetting\n"); g_tun.inlen = 0; if (n > sizeof(g_tun.in)) return; }
    memcpy(g_tun.in + g_tun.inlen, b, n);
    g_tun.inlen += n;
    u32 off = 0;
    while (g_tun.inlen - off >= 2) {
        u32 len = (u32)g_tun.in[off] | ((u32)g_tun.in[off + 1] << 8);
        if (len > EV_FRAME_MAX) { wlog("iap-tunnel: frame length %u implausible - closing\n", len); aux_close(g_tun.aux, "tunnel frame implausible"); return; }
        if (g_tun.inlen - off < len + 18) break;
        if (g_tun.ptlen + len > sizeof(g_tun.pt)) g_tun.ptlen = 0;
        u8 nonce[12];
        ev_nonce(nonce, g_tun.rc);
        if (chacha20poly1305_open(g_tun.key, nonce, g_tun.in + off, 2, g_tun.in + off + 2, len, g_tun.in + off + 2 + len, g_tun.pt + g_tun.ptlen) != 0) {
            wlog("iap-tunnel: frame #%llu (%u bytes) failed authentication - closing\n", (unsigned long long)g_tun.rc, len);
            aux_close(g_tun.aux, "tunnel auth failed");
            return;
        }
        g_tun.rc++;
        g_tun.ptlen += len;
        off += len + 18;
    }
    memmove(g_tun.in, g_tun.in + off, g_tun.inlen - off);
    g_tun.inlen -= off;
    tun_packages();
}

/* ---------------------------------------------------- D-068: screen stream */
static void scr_attach(int i)
{
    sess_state *ss = aux_session(i);
    cp_stream *k = ss ? session_stream_keys(ss, 110) : 0;
    g_scr.aux = i; g_scr.t0 = now_ms();
    cps_screen_init(&g_scr.p, g_scr_acc, sizeof(g_scr_acc), (k && k->have) ? k->key : 0);
    wlog("screen: parser ready (128-byte headers, %s)\n", (k && k->have) ? "frames opened with the DataStream key" : "NO key: frames counted sealed");
}

/* D-071 diagnosis: the first 3 MB of the phone's video as an Annex-B elementary stream on the card
 * (<statedir>/screen_dump.h264, overwritten every run) - decodable offline to see what the phone actually drew */
#define SCR_DUMP_MAX (3u * 1024u * 1024u)
static int g_dump_fd = -2;
static u32 g_dump_ls = 4;
static u32 g_dump_bytes;
static void scr_dump(const u8 *p, u32 n, int avcc_rec, u32 ls)
{
    if (g_dump_fd == -1 || g_dump_bytes >= SCR_DUMP_MAX) return;
    if (g_dump_fd == -2) {
        char path[200];
        snprintf(path, sizeof(path), "%s/screen_dump.h264", g_statedir);
        g_dump_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        wlog("screen: dumping the first %u bytes of video to %s%s\n", SCR_DUMP_MAX, path, g_dump_fd < 0 ? " - open FAILED" : "");
        if (g_dump_fd < 0) { g_dump_fd = -1; return; }
    }
    static const u8 sc[4] = {0, 0, 0, 1};
    u32 q = 0;
    if (avcc_rec) {                                     /* avcC: SPS list then PPS list */
        if (n < 7) return;
        u32 cnt = p[5] & 0x1f;
        q = 6;
        for (int pass = 0; pass < 2; pass++) {
            if (pass) { if (q >= n) return; cnt = p[q++]; }
            for (u32 k = 0; k < cnt && q + 2 <= n; k++) {
                u32 l = ((u32)p[q] << 8) | p[q + 1];
                q += 2;
                if (q + l > n) return;
                if (write(g_dump_fd, sc, 4) == 4 && write(g_dump_fd, p + q, l) == (int)l) g_dump_bytes += 4 + l;
                q += l;
            }
        }
        return;
    }
    while (q + ls <= n) {
        u32 l = 0;
        for (u32 k = 0; k < ls; k++) l = (l << 8) | p[q + k];
        q += ls;
        if (l > n - q) return;
        if (write(g_dump_fd, sc, 4) == 4 && write(g_dump_fd, p + q, l) == (int)l) g_dump_bytes += 4 + l;
        q += l;
    }
}

/* D-098: what the phone itself thinks of the link. Its encoder's bit rate and frame rate follow this estimate, so this
 * line tells a weak radio (rtt/loss high) from a cautious phone (capacity low with rtt/loss fine). Numbers only. */
static void scr_stats(const u8 *body, u32 len)
{
    static const char *const key[] = {"txCapacityAvg", "txUsageAvg", "rttAvg", "lossAvg", "encoderCurrentFPS",
                                      "sinkOverflowDropFPS", "encoderDropFPS", "queuedFramesAvg"};
    static bp_doc d;
    char line[320], v[40];
    int root = bp_parse(&d, body, len), n = 0;
    line[0] = 0;
    for (u32 i = 0; root >= 0 && i < sizeof(key) / sizeof(key[0]); i++) {
        int k = bp_dict_get(&d, root, key[i]);
        if (k < 0) continue;
        bp_to_text(&d, k, v, sizeof(v));
        n += snprintf(line + n, sizeof(line) - (u32)n, " %s=%s", key[i], v);
        if (n >= (int)sizeof(line) - 1) break;
    }
    static int bad;
    if (n) wlog("phone link:%s\n", line);
    else if (!bad++) wlog("phone link: a %u-byte report without a known value\n", len);
}

static void scr_msg(void *ctx, int op, const u8 *hdr, u8 *body, u32 len)
{
    long now = *(long *)ctx;
    cps_screen *p = &g_scr.p;
    sess_state *ss = g_scr.aux >= 0 ? aux_session(g_scr.aux) : 0;
    if (op == CPS_OP_STATS) { scr_stats(body, len); return; }
    if (op == CPS_OP_CONFIG) {
        const u8 *rec;
        u32 rl = cps_avcc_locate(body, len, &rec);
        u32 w = cps_f32_to_u32(hdr + 16), h = cps_f32_to_u32(hdr + 20);
        if (p->configs <= 3)
            wlog("screen: video config #%u at +%ld ms: %ux%u, avcC %u bytes (profile %u level %u, NAL length %u)\n", p->configs,
                 now - g_scr.t0, w, h, rl, rl > 3 ? rec[1] : 0, rl > 3 ? rec[3] : 0, rl > 4 ? (rec[4] & 3) + 1 : 0);
        if (p->configs == 1) whex("    ", body, (int)len, 48);
        if (ss) {
            if (w && h) { ss->scr_w = w; ss->scr_h = h; }
            /* with -X the decoder feed (media_drain) adopts the avcC in stream order, so a changed one restarts it */
            if (!g_media && rl && rl <= sizeof(ss->avcc)) { memcpy(ss->avcc, rec, rl); ss->avcc_len = rl; }
        }
        if (g_media && content_screen_config(rec, rl, (u64)now * 1000ULL) != 0) wlog("screen: avcC record malformed - not handed to the decoder\n");
        scr_dump(rec, rl, 1, 0);
        if (rl > 4) g_dump_ls = (rec[4] & 3) + 1u;
        return;
    }
    u64 pts = 0;                                        /* D-073: the phone's frame time, u64 LE at header[8..16] */
    for (int i = 7; i >= 0; i--) pts = (pts << 8) | hdr[8 + i];
    if (p->frames <= 3) {
        u32 l0 = len >= 4 ? ((u32)body[0] << 24) | ((u32)body[1] << 16) | ((u32)body[2] << 8) | body[3] : 0;
        int ok;
        s64 d = timing_phone_ntp_delay_us(pts, timing_local_ntp_now(), &ok);
        wlog("screen: frame %u at +%ld ms: %u bytes plaintext, first NAL %u bytes type %u; header time %08x.%08x (%s%lld ms on our clock)\n",
             p->frames, now - g_scr.t0, len, l0, len > 4 ? body[4] & 0x1f : 0, (u32)(pts >> 32), (u32)pts,
             ok ? "due in " : "no clock offset yet, ", ok ? (long long)(d / 1000) : 0LL);
    }
    if (g_media) content_screen_avcc_frame(body, len, pts);
    scr_dump(body, len, 0, g_dump_ls);
}

static void scr_input(const u8 *b, u32 n, long now)
{
    u32 af = g_scr.p.auth_fail;
    if (cps_screen_push(&g_scr.p, b, n, scr_msg, &now) != 0 && g_scr.p.dead == 1) {
        g_scr.p.dead = 2;
        wlog("screen: header declares a %u-byte body - not the 128-byte framing; parsing stopped (bytes still counted)\n",
             (u32)g_scr_acc[0] | ((u32)g_scr_acc[1] << 8) | ((u32)g_scr_acc[2] << 16) | ((u32)g_scr_acc[3] << 24));
        whex("    ", g_scr_acc, CPS_SCR_HDR, 32);
    }
    if (g_scr.p.auth_fail != af && (af == 0 || (g_scr.p.auth_fail % 100) == 0))
        wlog("screen: frame authentication FAILED (%u so far, counter %llu) - DataStream key or nonce mismatch\n",
             g_scr.p.auth_fail, (unsigned long long)g_scr.p.ctr);
}

static void aux_readable(int i)
{
    /* the timing socket (stype 0, UDP) answers the phone's NTP requests from here and
     * feeds the offset tracker; it never carries media (Track B item 1) */
    if (g_aux[i].proto == SP_UDP && g_aux[i].stype == 0) {
        static u8 tbuf[64];
        static u8 from[32] __attribute__((aligned(8)));   /* sockaddr_in or w_sockaddr_in6 (D-060) */
        socklen_t fl = sizeof(from);
        int n = (int)recvfrom(g_aux[i].fd, tbuf, sizeof(tbuf), 0, (void *)from, &fl);
        if (n > 0) {
            timing_input(g_aux[i].fd, tbuf, n, (const struct sockaddr *)(void *)from, fl);
            g_aux[i].pkts++; g_aux[i].bytes += (u32)n;
        }
        return;
    }
    static u8 buf[65536];
    if (g_aux[i].listening) {
        int fd = accept(g_aux[i].fd, 0, 0);
        if (fd < 0) return;
        int slot = -1;
        for (int k = 0; k < MAX_AUX; k++) if (g_aux[k].fd < 0) { slot = k; break; }
        if (slot < 0) { close(fd); return; }
        g_aux[slot] = g_aux[i];
        {   /* D-073: event commands (HID reports) and iAP2 link bytes are small writes - no Nagle hold-back */
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        }
        g_aux[slot].fd = fd; g_aux[slot].listening = 0; g_aux[slot].pkts = g_aux[slot].bytes = g_aux[slot].logged = 0;
        wlog("aux %s(%d) port %u: phone connected (TCP%s)\n", g_aux[i].purpose, g_aux[i].stype, g_aux[i].port, g_aux[i].v6 ? ", IPv6" : "");
        if (strcmp(g_aux[i].purpose, "event") == 0) ev_attach(slot);
        if (g_aux[i].stype == 130) tun_attach(slot);
        if (g_aux[i].stype == 110) {
            set_state(g_aux[i].conn, "STREAMING", "screen stream connected");
            if (g_media) { g_media_owner_conn = g_aux[i].conn; content_reset(); }
            scr_attach(slot);
        }
        return;
    }
    int n = (int)recv(g_aux[i].fd, buf, sizeof(buf), 0);
    if (n <= 0) { if (g_aux[i].proto == SP_TCP) aux_close(i, "peer closed"); return; }
    long now = now_ms();
    if (!g_aux[i].pkts) {
        g_aux[i].first = now;
        if (g_aux[i].stype >= 96 && g_aux[i].stype <= 102) set_state(g_aux[i].conn, "STREAMING", "audio packets arriving");
    }
    g_aux[i].pkts++; g_aux[i].bytes += (u32)n;
    if (i == g_ev.aux && g_ev.on) {                      /* D-068: sealed event channel */
        if (g_aux[i].logged < 1) { g_aux[i].logged++; wlog("aux event(0) chunk 1: %d bytes (sealed)\n", n); whex("    ", buf, n, 32); }
        ev_input(buf, (u32)n);
        return;
    }
    if (i == g_tun.aux) {                                /* D-071: the iAP2 tunnel */
        tun_input(buf, (u32)n);
        return;
    }
    if (i == g_scr.aux) {                                /* D-068: the 128-byte-header screen stream */
        if (g_aux[i].logged < 1) { g_aux[i].logged++; wlog("aux screen-data(110) chunk 1: %d bytes\n", n); whex("    ", buf, n, 32); }
        scr_input(buf, (u32)n, now);
        return;
    }
    cp_stream *k = 0;
    if (g_aux[i].conn >= 0 && g_aux[i].conn < MAX_CONN && g_slot[g_aux[i].conn].fd >= 0)
        k = session_stream_keys(&g_slot[g_aux[i].conn].c.ss, g_aux[i].stype);
    if (k && k->have && g_aux[i].proto == SP_UDP && strcmp(g_aux[i].purpose, "audio-data") == 0) {
        /* D-068: [RTP 12][ciphertext][tag 16][nonce 8], AAD = RTP bytes 4..12 (cpstream.h) */
        static u8 pt[65536];
        int pl = cps_audio_open(k->key, buf, (u32)n, pt, sizeof pt);
        if (pl < 0) {
            k->fail++;
            if (k->fail == 1 || (k->fail % 500) == 0) {
                wlog("aux %s(%d) audio auth FAILED (%u so far, %d-byte datagram) - counting only\n",
                     g_aux[i].purpose, g_aux[i].stype, k->fail, n);
                if (k->fail == 1) whex("    ", buf, n, 32);
            }
            return;
        }
        k->ok++;
        if (k->ok <= 3)
            wlog("aux %s(%d) DECRYPTED pkt %u: RTP v%u pt=%u rtpseq=%u ts=%u ssrc=%08x, %d bytes %s\n",
                 g_aux[i].purpose, g_aux[i].stype, k->ok, pt[0] >> 6, pt[1] & 0x7f, (pt[2] << 8) | pt[3],
                 ((u32)pt[4] << 24) | ((u32)pt[5] << 16) | ((u32)pt[6] << 8) | pt[7],
                 ((u32)pt[8] << 24) | ((u32)pt[9] << 16) | ((u32)pt[10] << 8) | pt[11], pl - CPS_RTP_HDR,
                 k->aac ? "AAC-LC access unit" : k->opus ? "Opus packet" : k->rate ? "S16BE PCM" : "(not PCM)");
        if (!k->fb_started) {                 /* D-081: the /feedback origin (LIVI audio_started) */
            k->fb_started = 1;
            k->fb_first_ts = ((u32)pt[4] << 24) | ((u32)pt[5] << 16) | ((u32)pt[6] << 8) | pt[7];
            k->fb_first_us = timing_local_us();
        }
        /* the content seam (Track B items 3/4): PCM out per output slot; the render plumbing drains it from the main
         * loop. Main audio (100/102) and alt audio (101) each own one stock AudioStream. */
        if (g_media && k->rate) {
            int sl = aud_slot_of(g_aux[i].stype);
            const char *at = k->atype[0] ? k->atype : "-";
            if (g_as[sl].stype >= 0 && (g_as[sl].stype != g_aux[i].stype || g_as[sl].rate != k->rate || g_as[sl].ch != k->ch ||
                                        strcmp(g_as[sl].atype, at) != 0))
                aud_slot_reset(sl, "the stream changed (type/format/audioType)");
            if (g_as[sl].stype < 0) {
                g_as[sl].stype = g_aux[i].stype; g_as[sl].rate = k->rate; g_as[sl].ch = k->ch;
                scopy(g_as[sl].atype, sizeof(g_as[sl].atype), at);
                /* the phone asked for our microphone on this stream (mono: the stock capture delivers one channel).
                 * D-084: an Opus stream gets the CELT-only encoder at the format's rate - 20 ms unless framesPerPacket
                 * names another Opus frame at that rate (LIVI reads it in the format's rate too) */
                u32 spp = k->mic_spp;
                int mic_ok = k->mic_port && k->ch == 1 && !k->aac;
                if (mic_ok && k->opus) {
                    if (!wcar_opusenc_toc(k->rate, spp)) spp = k->rate / 50;
                    int er = wcar_opusenc_open(sl, k->rate, spp, wcar_opusenc_bitrate(k->rate));
                    if (er != 0) {
                        wlog("media: the Opus microphone encoder refused %u Hz / %u samples (%d) - no uplink\n", k->rate, spp, er);
                        mic_ok = 0;
                    } else {
                        wlog("media: microphone as Opus on stream %d: CELT-only, TOC 0x%02x, %u Hz, %u samples/packet, %u b/s CBR\n",
                             g_aux[i].stype, wcar_opusenc_toc(k->rate, spp), k->rate, spp, wcar_opusenc_bitrate(k->rate));
                    }
                }
                g_as[sl].mic_port = (mic_ok && spp && spp * 2 <= sizeof(g_as[sl].mic_acc)) ? k->mic_port : 0;
                g_as[sl].mic_spp = spp;
                g_as[sl].mic_opus = k->opus && g_as[sl].mic_port;
                g_as[sl].mic_enc_us = 0; g_as[sl].mic_enc_n = 0;
                memcpy(g_as[sl].mic_key, k->mic_key, 32);
                g_as[sl].mic_seq = 0; g_as[sl].mic_ts = 0; g_as[sl].mic_nonce = 0; g_as[sl].mic_len = 0; g_as[sl].mic_sent = 0;
                g_as[sl].mic_t0 = 0; g_as[sl].mic_in = 0; g_as[sl].mic_rated = 0;
                if (g_as[sl].mic_port && micres_open(&g_as[sl].mic_rs, k->rate) != 0) {
                    wlog("media: the microphone's %u Hz cannot be made into %u Hz\n", MICRES_IN, k->rate); g_as[sl].mic_port = 0;
                }
                if (k->mic_port && !g_as[sl].mic_port)
                    wlog("media: the phone wants our microphone on stream %d but it is not mono PCM or Opus (%u ch%s) - no uplink\n",
                         g_aux[i].stype, k->ch, k->aac ? ", AAC-LC" : "");
                g_media_owner_conn = g_aux[i].conn;
                content_audio_pcm_be(1);
            }
            if (!k->aac && !k->opus) {
                content_audio_packet_ch(sl, pt, (u32)pl, (u64)now * 1000ULL);
                return;
            }
            /* D-081: stream 102 - one raw AAC-LC access unit per packet (aacdec_wcar.h). Decoded to S16 here and handed
             * on as a PCM packet with the same RTP header (big-endian samples, as stream 100 sends them), so the
             * slot, the stock output and the audio focus treat it exactly like PCM main audio. */
            /* D-082: Opus packets (voice, alerts, nav prompts) take the same route through libopus */
            static short dec[WCAR_OPUS_MAXFRAME * 2];
            static u8 syn[CPS_RTP_HDR + WCAR_OPUS_MAXFRAME * 4];
            u32 fr = 0;
            const char *cn = k->aac ? "aac" : "opus";
            int er = k->aac ? wcar_aac_open(sl, k->rate, k->ch) : wcar_opus_open(sl, k->rate, k->ch);
            if (er == 0)
                er = k->aac ? wcar_aac_decode(sl, pt + CPS_RTP_HDR, (u32)(pl - CPS_RTP_HDR), dec, sizeof(dec) / sizeof(dec[0]), &fr)
                            : wcar_opus_decode(sl, pt + CPS_RTP_HDR, (u32)(pl - CPS_RTP_HDR), dec, sizeof(dec) / sizeof(dec[0]), &fr);
            if (er != 0 || !fr) {
                k->aac_err++;
                if (k->aac_err <= 3 || (k->aac_err % 500) == 0)
                    wlog("%s: stream %d packet %u (%d bytes) refused by the decoder (error %d, %u so far)\n",
                         cn, g_aux[i].stype, k->ok, pl - CPS_RTP_HDR, er, k->aac_err);
                return;
            }
            if (k->ok <= 3 || (k->ok % 1000) == 0)
                wlog("%s: stream %d packet %u: %d bytes -> %u frames (%u Hz x%u, %u refused so far)\n",
                     cn, g_aux[i].stype, k->ok, pl - CPS_RTP_HDR, fr, k->rate, k->ch, k->aac_err);
            u32 nb = fr * k->ch * 2u;
            memcpy(syn, pt, CPS_RTP_HDR);
            syn[0] = 0x80;                    /* plain RTP v2: no padding/extension/CSRC in the synthesized packet */
            memcpy(syn + CPS_RTP_HDR, dec, nb);
            cps_pcm16_swap(syn + CPS_RTP_HDR, nb);   /* host S16 -> big-endian, the PCM wire order */
            content_audio_packet_ch(sl, syn, CPS_RTP_HDR + nb, (u64)now * 1000ULL);
        }
        return;
    }
    if (g_aux[i].logged < 3) {
        g_aux[i].logged++;
        if (g_aux[i].proto == SP_UDP && n >= 12 && (buf[0] >> 6) == 2)
            wlog("aux %s(%d) pkt %u: %d bytes RTP v2 pt=%u seq=%u ts=%u ssrc=%08x\n", g_aux[i].purpose, g_aux[i].stype, g_aux[i].pkts, n,
                 buf[1] & 0x7f, (buf[2] << 8) | buf[3], ((u32)buf[4] << 24) | ((u32)buf[5] << 16) | ((u32)buf[6] << 8) | buf[7],
                 ((u32)buf[8] << 24) | ((u32)buf[9] << 16) | ((u32)buf[10] << 8) | buf[11]);
        else
            wlog("aux %s(%d) %s %u: %d bytes\n", g_aux[i].purpose, g_aux[i].stype, g_aux[i].proto == SP_UDP ? "pkt" : "chunk", g_aux[i].pkts, n);
        whex("    ", buf, n, 32);
    }
}

/* does this AVCC access unit hold an IDR slice (NAL type 5)? */
static int media_frame_is_idr(const u8 *au, u32 len, u32 ls)
{
    u32 p = 0;
    while (p + ls < len) {
        u32 n = 0;
        for (u32 k = 0; k < ls; k++) n = (n << 8) | au[p + k];
        p += ls;
        if (p < len && (au[p] & 0x1f) == 5) return 1;
        if (n > len - p) break;
        p += n;
    }
    return 0;
}

/* ask the phone for a key frame on the main screen (LIVI force_keyframe: {type forceKeyFrame, params {uuid}} over the
 * sealed event channel), so a decoder that starts mid-stream gets a clean picture at once */
static void request_keyframe(const char *why)
{
    static bpw w;
    static u8 body[256];
    char uuid[37];
    session_display_uuid(&g_cfg, uuid);
    bpw_init(&w);
    int r = bpw_dict(&w);
    bpw_kstr(&w, r, "type", "forceKeyFrame");
    int pa = bpw_add(&w, r, "params", bpw_dict(&w));
    bpw_kstr(&w, pa, "uuid", uuid);
    int n = bpw_write(&w, r, body, sizeof(body));
    int rc = n > 0 ? cphid_event_send(body, (u32)n) : -1;
    wlog("media: forceKeyFrame requested (%s) -> %s\n", why, rc == 0 ? "sent" : "no event channel");
}

/* D-079: one key=value integer from a small stage-H file (dflt when absent/unreadable) */
static int small_int(const char *path, const char *key, int dflt, int *found)
{
    char b[128];
    if (found) *found = 0;
    int n = read_file(path, (u8 *)b, (int)sizeof(b) - 1);
    if (n <= 0) return dflt;
    b[n] = 0;
    size_t kl = strlen(key);
    for (char *q = b; *q; ) {
        if (!strncmp(q, key, kl) && q[kl] == '=') {
            char *v = q + kl + 1;
            int neg = *v == '-', r = 0, any = 0;
            if (neg) v++;
            while (*v >= '0' && *v <= '9') { r = r * 10 + (*v - '0'); v++; any = 1; }
            if (!any) return dflt;
            if (found) *found = 1;
            return neg ? -r : r;
        }
        while (*q && *q != '\n') q++;
        if (*q) q++;
    }
    return dflt;
}

static int send_command_plist(const char *what, bpw *w, int root)
{
    static u8 body[512];
    int n = bpw_write(w, root, body, sizeof(body));
    int rc = n > 0 ? cphid_event_send(body, (u32)n) : -1;
    if (rc != 0) wlog("%s: not sent (%s)\n", what, n > 0 ? "no event channel yet" : "plist too large");
    return rc;
}

/* D-079 night mode: the car's day/night (stage H reads the stock datapool 1583, the value stock hands to CarPlay with
 * event 4300038) -> /info nightMode/appearance for the next session and, once the event channel is up and whenever it
 * changes, setNightMode {nightMode} + ui/mapAppearanceUpdate {uuid, appearanceMode, appearanceSetting 0} (stock
 * AirPlayReceiverSessionSetNightMode 0x25508; LIVI stack.rs send_night_mode / send_appearance) */
static void night_poll(long now)
{
    static long last = -1000000L;
    if (!g_nightfile[0] || (now - last < 1000 && now >= last)) return;
    last = now;
    int found;
    int night = small_int(g_nightfile, "night", 0, &found) ? 1 : 0;
    if (!found) return;
    g_cfg.night = night;
    if (!any_session() || g_ev.aux < 0 || night == g_night_sent) return;
    char uuid[37];
    session_display_uuid(&g_cfg, uuid);
    static bpw w;
    bpw_init(&w);
    int r = bpw_dict(&w);
    bpw_kstr(&w, r, "type", "setNightMode");
    int pa = bpw_add(&w, r, "params", bpw_dict(&w));
    bpw_kbool(&w, pa, "nightMode", night);
    if (send_command_plist("night mode", &w, r) != 0) return;
    static const char *const kinds[2] = {"uiAppearanceUpdate", "mapAppearanceUpdate"};
    for (int i = 0; i < 2; i++) {
        bpw_init(&w);
        r = bpw_dict(&w);
        bpw_kstr(&w, r, "type", kinds[i]);
        pa = bpw_add(&w, r, "params", bpw_dict(&w));
        bpw_kstr(&w, pa, "uuid", uuid);
        bpw_kint(&w, pa, "appearanceMode", (u64)night);
        bpw_kint(&w, pa, "appearanceSetting", 0);
        send_command_plist(kinds[i], &w, r);
    }
    g_night_sent = night;
    status_write(1);
    wlog("night mode: %s sent to the phone (setNightMode + ui/map appearance)\n", night ? "NIGHT" : "DAY");
}

/* D-079 navigation hand-over, car -> phone: stage H writes tbt=1 when the car's own navigation starts guiding and
 * tbt=-1 when it hands turn-by-turn back; each new seq becomes one changeModes {appStates: [{appStateID 3, state}]}
 * (stock NavigationHandler.updateGuidanceActive -> requestModeChange; libairplay AirPlayReceiverSessionChangeModes
 * 0x2588c / AirPlayCreateModesDictionary 0x2a4c4). tbt also sets the /info initial state for the next session. */
static void navreq_poll(long now)
{
    static long last = -1000000L;
    if (!g_navreq[0] || (now - last < 500 && now >= last)) return;
    last = now;
    int found, fs;
    int tbt = small_int(g_navreq, "tbt", 0, &found);
    u32 seq = (u32)small_int(g_navreq, "seq", 0, &fs);
    if (!found || !fs) return;
    g_cfg.car_nav = tbt == 1;
    if (seq == g_navreq_done || !any_session() || g_ev.aux < 0) return;
    static bpw w;
    bpw_init(&w);
    int r = bpw_dict(&w);
    bpw_kstr(&w, r, "type", "changeModes");
    int pa = bpw_add(&w, r, "params", bpw_dict(&w));
    int as = bpw_add(&w, pa, "appStates", bpw_array(&w));
    int a3 = bpw_add(&w, as, 0, bpw_dict(&w));
    bpw_kint(&w, a3, "appStateID", 3);
    bpw_kbool(&w, a3, "state", tbt == 1);
    bpw_kstr(&w, pa, "reasonStr", tbt == 1 ? "car navigation started" : "car navigation ended");
    if (send_command_plist("changeModes", &w, r) != 0) return;
    g_navreq_done = seq;
    wlog("modes: changeModes turn-by-turn %s sent to the phone (car navigation, request #%u)\n",
         tbt == 1 ? "TAKE" : "give back", seq);
}

/* D-089 the car takes the main audio (trial 39: the user picked the radio, the phone was never told and kept playing,
 * so CarPlay never got the source back). Stage H writes take=1 + a new seq when the car's source moves away from our
 * CarPlay music (AudioFocusPolicy "source taken by another context"); each new seq becomes the stock take:
 * ASLHandler.checkForSync -> CarPlayAudiohandling.takeMainAudio -> requestModeChange(getRessourceRequest(2)) =
 * ResourceRequest(MAIN_AUDIO, TAKE, USER_INITIATED, ALWAYS, ALWAYS, ALWAYS), in AirPlay values changeModes
 * {resources: [{resourceID 2, transferType 1, transferPriority 500, take/borrow/unborrowConstraint 100}]} (dio_manager
 * names priority 100/500 and constraints 100/500/1000 at 0x157440..0x157494; our /info modes use the same encoding).
 * Like stock, only while the phone owns the main audio. The phone pauses; a play in CarPlay takes it back
 * (modesChanged audio=1 -> maud=1), and stage H then asks for the car's source again. A request written while no
 * session runs is consumed unsent: it must never pause the phone at the start of the next session. */
static void audreq_poll(long now)
{
    static long last = -1000000L;
    if (!g_audreq[0] || (now - last < 300 && now >= last)) return;
    last = now;
    int ft, fs;
    int take = small_int(g_audreq, "take", 0, &ft);
    u32 seq = (u32)small_int(g_audreq, "seq", 0, &fs);
    if (!ft || !fs || seq == g_audreq_done) return;
    if (take != 1 || !any_session()) { g_audreq_done = seq; return; }
    if (g_ev.aux < 0) return;                         /* the event channel comes up shortly after the session */
    if (g_mode_aud != 1) {
        g_audreq_done = seq;
        wlog("modes: main audio take #%u not sent - the phone does not own the main audio (owner %d)\n", seq, g_mode_aud);
        return;
    }
    static bpw w;
    bpw_init(&w);
    int r = bpw_dict(&w);
    bpw_kstr(&w, r, "type", "changeModes");
    int pa = bpw_add(&w, r, "params", bpw_dict(&w));
    int rs = bpw_add(&w, pa, "resources", bpw_array(&w));
    int rd = bpw_add(&w, rs, 0, bpw_dict(&w));
    bpw_kint(&w, rd, "resourceID", 2);                /* main audio */
    bpw_kint(&w, rd, "transferType", 1);              /* take */
    bpw_kint(&w, rd, "transferPriority", 500);        /* userInitiated */
    bpw_kint(&w, rd, "takeConstraint", 100);          /* anytime: a play in CarPlay takes it back */
    bpw_kint(&w, rd, "borrowConstraint", 100);
    bpw_kint(&w, rd, "unborrowConstraint", 100);
    bpw_kstr(&w, pa, "reasonStr", "car audio source changed");
    if (send_command_plist("changeModes", &w, r) != 0) return;
    g_audreq_done = seq;
    wlog("modes: changeModes main audio TAKE sent to the phone (the car's source changed, request #%u)\n", seq);
}

/* the full packets in mic_acc go out; comment at mic_uplink */
static void mic_send(int sl, int conn, int fd, int v6, u32 frame)
{
    while (g_as[sl].mic_len >= frame) {
        static u8 pcm[4096], pkt[4096 + CPS_RTP_HDR + CPS_RTP_TAIL];
        u32 plen = frame;
        memcpy(pcm, g_as[sl].mic_acc, frame);
        if (g_as[sl].mic_opus) {
            /* D-084: one CELT-only Opus packet per frame. The capture is S16LE = host order (ARM little-endian) */
            static short s16[2048];
            static u8 op[WCAR_OPUSENC_MAXPKT];
            memcpy(s16, pcm, frame);
            s64 t0 = timing_local_us();
            int on = wcar_opusenc_encode(sl, s16, op, sizeof(op));
            if (g_as[sl].mic_enc_n < 50) {
                g_as[sl].mic_enc_us += (u32)(timing_local_us() - t0);
                if (++g_as[sl].mic_enc_n == 50)
                    wlog("media: Opus microphone encode on slot %d: %u us per packet (average of 50; %u us of audio each)\n",
                         sl, g_as[sl].mic_enc_us / 50, g_as[sl].mic_spp * 1000u / (g_as[sl].rate / 1000u));
            }
            if (on > 0) { memcpy(pcm, op, (u32)on); plen = (u32)on; }
            else {
                static u32 fails;
                plen = 0;
                if (++fails <= 3 || (fails % 500) == 0)
                    wlog("media: Opus microphone encode failed on slot %d (%d, %u so far) - frame dropped\n", sl, on, fails);
            }
        } else {
            cps_pcm16_swap(pcm, frame);                /* S16LE (capture) -> S16BE (wire) */
        }
        u8 hdr[12] = { 0x80, (u8)(g_as[sl].stype & 0x7f), (u8)(g_as[sl].mic_seq >> 8), (u8)g_as[sl].mic_seq,
                       (u8)(g_as[sl].mic_ts >> 24), (u8)(g_as[sl].mic_ts >> 16), (u8)(g_as[sl].mic_ts >> 8), (u8)g_as[sl].mic_ts,
                       0, 0, 0, 0 };
        int n = plen ? cps_audio_seal(g_as[sl].mic_key, hdr, g_as[sl].mic_nonce, pcm, plen, pkt, sizeof(pkt)) : -1;
        static u8 to[32] __attribute__((aligned(8)));
        memcpy(to, g_slot[conn].peer, sizeof(to));
        to[2] = (u8)(g_as[sl].mic_port >> 8); to[3] = (u8)g_as[sl].mic_port;   /* port: bytes 2..3 in both families */
        if (n > 0 && sendto(fd, pkt, (u32)n, 0, (const struct sockaddr *)(void *)to, g_slot[conn].peerlen) == n) {
            if (++g_as[sl].mic_sent == 1)
                wlog("media: microphone uplink on slot %d started -> the phone's port %u (%u samples/packet, %s, %s)\n",
                     sl, g_as[sl].mic_port, g_as[sl].mic_spp, v6 ? "IPv6" : "IPv4",
                     g_as[sl].mic_opus ? "Opus" : "S16BE PCM");
        }
        g_as[sl].mic_seq++; g_as[sl].mic_ts += g_as[sl].mic_spp; g_as[sl].mic_nonce++;
        g_as[sl].mic_len -= frame;
        memmove(g_as[sl].mic_acc, g_as[sl].mic_acc + frame, g_as[sl].mic_len);
    }
}

/* D-068: the car microphone to the phone (telephony / Siri). Captured mono S16LE from the stock AudioStream input
 * thread -> S16BE -> RTP [80][pt = stream type][seq BE][timestamp BE][ssrc 0] sealed with the stream's Input key
 * (AAD = RTP 4..12, nonce = counter, appended LE) -> the phone's dataPort at the control connection's address, sent
 * from our own data socket of that family (FACT-UPSTREAM LIVI livi-gst-video/rust/mic seal_packet, stack.rs mic_plan) */
static void mic_uplink(int sl)
{
    int conn = g_media_owner_conn;
    if (conn < 0 || conn >= MAX_CONN || g_slot[conn].fd < 0 || !g_slot[conn].peerlen) return;
    int v6 = ((const struct sockaddr *)(void *)g_slot[conn].peer)->sa_family == W_AF_INET6;
    int fd = -1;
    for (int k = 0; k < MAX_AUX; k++)
        if (g_aux[k].fd >= 0 && g_aux[k].conn == conn && g_aux[k].stype == g_as[sl].stype && g_aux[k].v6 == v6 &&
            !strcmp(g_aux[k].purpose, "audio-data")) { fd = g_aux[k].fd; break; }
    if (fd < 0) return;
    /* D-130: everything captured since the last call, converted to the stream's rate (micres.h) */
    u32 frame = g_as[sl].mic_spp * 2;
    for (;;) {
        static short raw[MICRES_BUF];
        micres *rs = &g_as[sl].mic_rs;
        u32 got = media_mic_read(sl, (u8 *)raw, micres_room(rs) * 2) / 2;
        micres_push(rs, raw, got);
        u32 made = micres_pull(rs, raw, (sizeof(g_as[sl].mic_acc) - g_as[sl].mic_len) / 2);
        if (!got && !made) break;
        memcpy(g_as[sl].mic_acc + g_as[sl].mic_len, raw, made * 2);
        g_as[sl].mic_len += made * 2;
        if (got && !g_as[sl].mic_t0) g_as[sl].mic_t0 = timing_local_us();
        else g_as[sl].mic_in += got;
        mic_send(sl, conn, fd, v6, frame);
    }
    s64 us = g_as[sl].mic_t0 ? timing_local_us() - g_as[sl].mic_t0 : 0;
    if (!g_as[sl].mic_rated && us > 5000000) {
        g_as[sl].mic_rated = 1;
        wlog("media: the car's microphone delivers %u Hz (expected %u), sent as %u Hz: %u packets in %u ms\n",
             (u32)((u64)g_as[sl].mic_in * 1000 / (u32)(us / 1000)), MICRES_IN, g_as[sl].rate, g_as[sl].mic_sent, (u32)(us / 1000));
    }
}

/* media drain (main loop, media mode): pull access units/PCM through the seam into the
 * stock outputs; auto-start on the first unit; teardown on a decode error streak */
static void media_drain(long now)
{
    if (!g_media || g_media_owner_conn < 0) return;
    if (g_media_owner_conn >= MAX_CONN || g_slot[g_media_owner_conn].fd < 0) {
        if (media_screen_active() || media_audio_active(0) || media_audio_active(1))
            wlog("media: owner connection gone - tearing the outputs down\n");
        media_teardown();
        content_reset();
        g_media_owner_conn = -1;
        aud_slot_reset(0, 0); aud_slot_reset(1, 0);
        return;
    }
    sess_state *ss = &g_slot[g_media_owner_conn].c.ss;
    content_au au;
    while (content_screen_next(&au)) {
        if (au.is_config) {
            /* D-068: an avcC record = decoder setup, never a frame. The first one starts the decoder below with it;
             * a different one later (new resolution/profile) restarts the decoder with the new parameter sets */
            int same = ss->avcc_len == au.len && memcmp(ss->avcc, au.data, au.len) == 0;
            if (!same && au.len <= sizeof(ss->avcc)) { memcpy(ss->avcc, au.data, au.len); ss->avcc_len = au.len; }
            if (media_screen_active() && !same) {
                wlog("media: new avcC (%u bytes) - restarting the decoder with it\n", au.len);
                media_screen_stop();
            }
            continue;
        }
        if (!media_screen_active()) {
            if (!ss->avcc_len) {                    /* frames before any config: the decoder cannot start yet */
                if (!g_media_noavcc_logged) { g_media_noavcc_logged = 1; wlog("media: screen frame before the video config - dropped until the avcC arrives\n"); }
                continue;
            }
            media_geom g;
            g.width = ss->scr_w ? ss->scr_w : g_cfg.disp_w;
            g.height = ss->scr_h ? ss->scr_h : g_cfg.disp_h;
            g.win_w = g_win_w; g.win_h = g_win_h;
            g.x_off = (u32)g_win_x; g.y_off = (u32)g_win_y; g.fps = g_cfg.max_fps ? g_cfg.max_fps : 30;
            wlog("media: first screen frame (%u bytes, %s) - starting the decoder (%ux%u in %ux%u, avcc %u bytes)\n",
                 au.len, content_screen_mode(), g.width, g.height, g.win_w, g.win_h, ss->avcc_len);
            if (now < g_media_retry_at) continue;          /* back off after a failed start: drop frames meanwhile */
            if (media_screen_start(&g, ss->avcc, ss->avcc_len) != 0) {
                g_media_retry_at = now + 3000;
                wlog("media: decoder start failed - next attempt in 3 s (frames are dropped meanwhile)\n");
                continue;
            }
            if (!au.is_config && !media_frame_is_idr(au.data, au.len, ss->avcc_len ? (ss->avcc[4] & 3) + 1u : 4u))
                request_keyframe("decoder started on a non-key frame");
        }
        s64 delay = 0;
        if (!au.is_config) {                            /* D-073 pacing: due time on our clock, bounded */
            int ok;
            s64 d = timing_phone_ntp_delay_us(au.ts_us, timing_local_ntp_now(), &ok);
            if (ok) d += (s64)(ss->scr_latency_ms < PACE_LAT_MAX_MS ? ss->scr_latency_ms : PACE_LAT_MAX_MS) * 1000;   /* D-078 */
            if (!g_pst.t0) g_pst.t0 = now;
            g_pst.n++;
            if (!ok) g_pst.unmapped++;
            else if (d <= 0) { g_pst.late++; if (d < g_pst.late_min) g_pst.late_min = d; }
            else if (d > 500000) g_pst.wild++;
            else { g_pst.held++; g_pst.held_sum += d; if (d > g_pst.held_max) g_pst.held_max = d; if (g_pace) delay = d; }
            if (now - g_pst.t0 >= 10000) {
                wlog("pacing(%s): %u frames: %u held (avg %lld ms, max %lld ms), %u late (worst %lld ms), %u beyond 500 ms, %u unmapped\n",
                     g_pace ? "on" : "off - logged only", g_pst.n, g_pst.held,
                     g_pst.held ? (long long)(g_pst.held_sum / g_pst.held / 1000) : 0LL, (long long)(g_pst.held_max / 1000),
                     g_pst.late, (long long)(g_pst.late_min / 1000), g_pst.wild, g_pst.unmapped);
                memset(&g_pst, 0, sizeof(g_pst));
                g_pst.t0 = now;
            }
        }
        if (media_screen_frame_at(au.data, au.len, delay) == 0) g_media_err_streak = 0;
        else if (++g_media_err_streak >= 10) {
            wlog("media: 10 consecutive decode failures - tearing the screen down (framing?)\n");
            media_screen_stop();
            g_media_err_streak = 0;
            break;
        }
    }
    for (int sl = 0; sl < 2; sl++) {
        while (g_as[sl].stype >= 0 && content_audio_next_ch(sl, &au)) {
            if (sl == MEDIA_AUD_ALT && g_alert.drain) {          /* the next alert while the last one still plays */
                g_alert.drain = 0;
                if (g_alt_rate != g_as[sl].rate || g_alt_ch != g_as[sl].ch) media_audio_stop(sl);
            }
            if (!media_audio_active(sl)) {
                /* D-085: after a failed start, retry every 3 s; the PCM in between is dropped (trial 36 rebuilt a stock
                 * AudioStream for every packet, 3531 times in 96 s, each failing the same way) */
                if (g_as[sl].start_fails && now - g_as[sl].start_fail_ms < 3000) continue;
                wlog("media: first PCM on audio slot %d (%u bytes) - starting the output (stream %d, %s, %u Hz x%u)\n",
                     sl, au.len, g_as[sl].stype, g_as[sl].atype, g_as[sl].rate, g_as[sl].ch);
                /* D-081: the stock AudioStream knows 100 (main) and 101 (alternate) only - stream 102 plays as main */
                u32 ost = g_as[sl].stype == 102 ? 100u : (u32)g_as[sl].stype;
                if (media_audio_start(sl, ost, g_as[sl].atype, g_as[sl].rate, g_as[sl].ch, g_as[sl].mic_port != 0) != 0) {
                    g_as[sl].start_fails++;
                    g_as[sl].start_fail_ms = now;
                    wlog("media: audio slot %d: the stock output did not start (%u time(s)) - next try in 3 s, PCM dropped meanwhile\n",
                         sl, g_as[sl].start_fails);
                    continue;
                }
                if (g_as[sl].start_fails) wlog("media: audio slot %d: the stock output started after %u failed start(s)\n", sl, g_as[sl].start_fails);
                g_as[sl].start_fails = 0;
                if (sl == MEDIA_AUD_ALT) { g_alt_rate = g_as[sl].rate; g_alt_ch = g_as[sl].ch; g_as[sl].last_ms = -100000L; g_alert.held = 0; }
            }
            if (sl == MEDIA_AUD_ALT && now - g_as[sl].last_ms >= 1000 && !media_audio_queued(sl) && alert_begin(&g_alert, alt_open(), now)) {
                media_audio_hold(sl, 1);
                wlog("alert: waiting for the car's channel\n");
            }
            if (media_audio_write(sl, au.data, au.len) == 0) { g_as[sl].last_ms = now; if (sl == MEDIA_AUD_ALT) g_alert.early = 0; }
        }
        if (g_as[sl].mic_port && media_audio_active(sl)) mic_uplink(sl);
        /* status audio=/atype= (main) and alt=/alttype= for the stage-H audio focus (D-068 contract): 1 while PCM
         * reached that stock output in the last second; a change is published at once */
        if (sl == MEDIA_AUD_ALT) continue;                       /* alert_tick */
        int af = media_audio_active(sl) && now - g_as[sl].last_ms < 1000;
        if (af != g_as[sl].flag) { g_as[sl].flag = af; status_write(1); }
    }
}

/* D-090: the phone's video every second (owner, trial 40: blocky small elements such as the Waze speed): received
 * bit rate, access units received vs decoded, the largest AU and the decoder queue - shows whether the phone starves
 * the stream (low kbit/s) or our decoding falls behind (decoded < received, queue/drops growing), at 30 or 60 fps */
static void video_rate(long now)
{
    static long last = -1;
    static u32 b0, fr0, dec0, drop0;
    static int slot = -1;
    if (g_scr.aux < 0 || g_aux[g_scr.aux].fd < 0 || g_aux[g_scr.aux].listening) { last = -1; slot = -1; return; }
    if (slot != g_scr.aux || last < 0) {
        slot = g_scr.aux; last = now;
        b0 = g_aux[slot].bytes; fr0 = g_scr.p.frames; dec0 = media_frames_decoded(); drop0 = content_screen_dropped();
        (void)media_screen_au_max(1);
        return;
    }
    long dt = now - last;
    if (dt < 1000) return;
    u32 b = g_aux[slot].bytes, fr = g_scr.p.frames, dec = media_frames_decoded(), drop = content_screen_dropped();
    wlog("video: %ld kbit/s, rx %u AU, decoded %u, max AU %u B, queue %u, dropped +%u\n",
         (long)((u64)(b - b0) * 8u / (u64)dt), fr - fr0, dec - dec0, media_screen_au_max(1), content_screen_aus(), drop - drop0);
    last = now; b0 = b; fr0 = fr; dec0 = dec; drop0 = drop;
}

static void aux_summaries(long now)
{
    video_rate(now);
    for (int i = 0; i < MAX_AUX; i++) {
        if (g_aux[i].fd < 0 || g_aux[i].listening || !g_aux[i].pkts) continue;
        if (now - g_aux[i].last_sum < 10000) continue;
        g_aux[i].last_sum = now;
        long secs = (now - g_aux[i].first) / 1000; if (secs < 1) secs = 1;
        wlog("aux %s(%d) port %u: %u packets/chunks, %u bytes in %ld s (%ld B/s)\n", g_aux[i].purpose, g_aux[i].stype,
             g_aux[i].port, g_aux[i].pkts, g_aux[i].bytes, secs, (long)g_aux[i].bytes / secs);
        if (i == g_scr.aux)
            wlog("screen: %u config(s), %u frame(s) opened, %u auth-failed, %u resync; decoder queue %u AU(s), %u dropped\n",
                 g_scr.p.configs, g_scr.p.frames, g_scr.p.auth_fail, g_scr.p.resync, content_screen_aus(), content_screen_dropped());
        else if (strcmp(g_aux[i].purpose, "audio-data") == 0 && g_aux[i].conn >= 0 && g_aux[i].conn < MAX_CONN && g_slot[g_aux[i].conn].fd >= 0) {
            cp_stream *k = session_stream_keys(&g_slot[g_aux[i].conn].c.ss, g_aux[i].stype);
            if (k && k->have && (k->ok || k->fail))
                wlog("aux %s(%d) audio: %u opened, %u auth-failed%s\n", g_aux[i].purpose, g_aux[i].stype, k->ok, k->fail,
                     g_aux[i].stype == g_as[aud_slot_of(g_aux[i].stype)].stype ? " (feeding an output)" : "");
        }
    }
}

static int mfi_cb(void *ctx, const u8 *in, u32 inlen, u8 *out, u32 cap, u32 *outlen) { (void)ctx; return mfi_exchange(in, inlen, out, cap, outlen); }

static void usage(void)
{
    wlog("usage: wcard_v2 [-p port] [-s statedir] [-c code] [-i AA:BB:CC:DD:EE:FF] [-I ifname] [-n name]\n"
         "                [-l log] [-S statusfile] [-F feat_lo,feat_hi] [-P auxport_lo,auxport_hi] [-W px] [-H px]\n"
         "                [-B btstagefile] [-R runid] [-T regtype] [-G winW,winH,xOff,yOff] [-A] [-C] [-m] [-r] [-X] [-v] [-t]\n"
         "       -X  media mode (default OFF): NTP timing client + the stock screen/audio outputs,\n"
         "           fed from the decrypted streams (decode-and-log until the HMI canvas exists)\n"
         "       -R  status run id (install.sh exports WCAR_RUN so all producers agree)\n"
         "       -U  HMI input seam file (default /dev/shmem/wcar_input.txt)\n"
         "       -J  HMI event stream UDP port on 127.0.0.1 (default 47090, 0 = off; D-073)\n"
         "       -D  screen frame pacing by the phone's frame time (default 1, 0 = show each frame at once; D-073)\n"
         "       -L  CarPlay OEM app tile label (e.g. Volkswagen; none = no OEM keys in /info; D-073)\n"
         "       -O  CarPlay OEM app icon PNG (the unit's /etc/eso/media/carplay_oemicon.png; D-073)\n"
         "       -Z  OEM icon form: stock (default: legacy oemIcon, as K4525 libairplay) or livi (oemIcons array; D-074)\n"
         "       -Y  iAP2 tunnel engine socket (AF_LOCAL; enables iAPChannel + the type-130 iAP DataStream)\n"
         "       -K  RAM phone record for the App-Connect list (default /dev/shmem/wcar_phones.txt, \"\" = off)\n"
         "       -Q  tap connect-request file (default /dev/shmem/wcar_connect.req, \"\" = off)\n"
         "       -E  canvas-entered key-frame request file (default /dev/shmem/wcar_kf.req, \"\" = off)\n"
         "       -N  iAP2 Bluetooth close request file for libbtiap, written on disableBluetooth (default off; D-078)\n"
         "       -u  wire details: parity (default: Server = srcvers, plain RECORD, LIVI's /info keys + latencies) or legacy\n"
         "           (2.23: Server AirTunes/320.17.3, RECORD Audio-Latency, macAddress/pi/pk/... in /info; D-083)\n"
         "       -g  the car's day/night file from stage H (night=0|1): /info nightMode + setNightMode (default off; D-079)\n"
         "       -k  the car navigation's turn-by-turn request file (tbt=1|-1, seq=N): changeModes (default off; D-079)\n"
         "       -j  stage H's main-audio take request file (take=1, seq=N): changeModes main audio take (default off; D-089)\n"
         "       -V  /info maxFPS: 30 (default) or 60\n"
         "       -a  /info audio latencies/formats: livi (default, D-080) or stock (pre-2.21)\n"
         "       -e  /info keepAliveLowPower/keepAliveSendStatsAsBody: livi (default false/false, D-081),\n"
         "           mib3 (true/true, 2.11-2.21) or stats (false/true: the phone logs its link estimate here; D-098)\n"
         "       -f  /info stream 102 media AAC-LC 48 kHz (Helix-decoded): on (default, D-081) or off (2.21 entries)\n"
         "       -o  /info Opus on the voice/alert outputs (libopus-decoded): on (default, D-082) or off (2.22 entries)\n"
         "       -q  /info Opus on the default/telephony/speech microphone inputs (CELT-only encoder): on (default, D-084)\n"
         "           or off (2.24 PCM-only inputs)\n");
}

int main(int argc, char **argv)
{
    int port = 5100, run_receiver = 0, kat_only = 0, advertise = 0, ctrlint = 0, use_mfi = 0, verbose = 0;
    const char *code = "3939";                  /* AirPlay transient-pairing PIN (FACT-ARTIFACT: MIB3 0x24012 next to /pair-setup) */
    const char *ident = "02:00:5E:00:B3:01";
    const char *ifname = "uap0";
    const char *logfile = 0, *name = "MIB2 K4525", *regtype = "_airplay._tcp", *feat = 0;
    u32 dw = 800, dh = 480;
    const char *geom = 0;                       /* -G winW,winH,xOff,yOff: decoder window on the screen */
    const char *btmac_arg = 0;                  /* -b: the car's Bluetooth MAC (default: <statedir>/iap2_run.cfg) */
    const char *oem_label = 0, *oem_png = 0;    /* -L / -O: the CarPlay OEM app tile (D-073) */
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || !a[1]) continue;
        char f = a[1];
        if (f == 'r') run_receiver = 1;
        else if (f == 't') kat_only = 1;
        else if (f == 'A') advertise = 1;
        else if (f == 'C') ctrlint = 1;
        else if (f == 'm') use_mfi = 1;
        else if (f == 'v') verbose = 1;
        else if (f == 'X') g_media = 1;
        else if (f == 'h') { usage(); return 0; }
        else if (i + 1 < argc) {
            const char *v = argv[++i];
            if (f == 'p') port = atoi(v);
            else if (f == 's') g_statedir = v;
            else if (f == 'c') code = v;
            else if (f == 'i') ident = v;
            else if (f == 'I') ifname = v;
            else if (f == 'l') logfile = v;
            else if (f == 'n') name = v;
            else if (f == 'S') g_statusfile = v;
            else if (f == 'F') feat = v;
            else if (f == 'W') dw = (u32)atoi(v);
            else if (f == 'H') dh = (u32)atoi(v);
            else if (f == 'T') regtype = v;
            else if (f == 'B') g_btstage_file = v;
            else if (f == 'R') g_run = v;
            else if (f == 'G') geom = v;
            else if (f == 'M') g_hmi_geom_file = v[0] ? v : 0;   /* host tests: another path, "" = off */
            else if (f == 'K') g_phones_ram = v;                 /* D-062 RAM phone record ("" = off) */
            else if (f == 'Q') g_connreq = v;                    /* D-062 tap connect request ("" = off) */
            else if (f == 'E') g_kfreq = v;                      /* D-075 canvas-entered key-frame request ("" = off) */
            else if (f == 'N') g_btclose = v;                    /* D-078 iAP2 Bluetooth close request file ("" = off) */
            else if (f == 'g') g_nightfile = v;                  /* D-079 the car's day/night from stage H ("" = off) */
            else if (f == 'k') g_navreq = v;                     /* D-079 car navigation take/give-back requests ("" = off) */
            else if (f == 'j') g_audreq = v;                     /* D-089 the car took the main audio ("" = off) */
            else if (f == 'a') g_cfg.audio_stock = !strcmp(v, "stock");   /* D-080 /info audio: livi (default) | stock */
            else if (f == 'e') g_cfg.keepalive_mib3 = !strcmp(v, "stats") ? 2 : !strcmp(v, "mib3"); /* D-081/D-098: livi (default) | mib3 | stats */
            else if (f == 'f') g_cfg.no102 = !strcmp(v, "off");          /* D-081 /info type 102 AAC-LC media: on (default) | off */
            else if (f == 'o') g_cfg.noopus = !strcmp(v, "off");         /* D-082 /info Opus outputs: on (default) | off */
            else if (f == 'q') g_cfg.noopusin = !strcmp(v, "off");       /* D-084 /info Opus microphone inputs: on (default) | off */
            else if (f == 'u') g_cfg.legacy_wire = !strcmp(v, "legacy"); /* D-083 wire details: parity (default) | legacy */
            else if (f == 'V') g_cfg.max_fps = (u32)atoi(v) == 60 ? 60u : 30u;   /* D-075 /info maxFPS: 30 or 60 */
            else if (f == 'b') btmac_arg = v;                    /* D-066 car BT MAC override (host tests) */
            else if (f == 'U') g_input_file = v;                 /* D-068 input seam path (host tests) */
            else if (f == 'J') g_input_port = atoi(v);           /* D-073 HMI event stream port (0 = off) */
            else if (f == 'L') oem_label = v;                    /* D-073 OEM app tile label */
            else if (f == 'D') g_pace = atoi(v);                 /* D-073 frame pacing (0 = off) */
            else if (f == 'O') oem_png = v;                      /* D-073 OEM app icon (PNG file) */
            else if (f == 'Z') g_cfg.oem_livi = !strcmp(v, "livi");   /* D-074 OEM icon form */
            else if (f == 'Y') g_iap_path = v;                   /* D-071 iAP2 tunnel engine socket */
            else if (f == 'P') {
                g_aux_lo = (u16)atoi(v);
                const char *cm = strchr(v, ',');
                g_aux_hi = cm ? (u16)atoi(cm + 1) : g_aux_lo;
            }
        }
    }
    if (logfile) {
        int fd = open(logfile, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd >= 0) g_log_fd = fd;
    }
    signal(SIGPIPE, SIG_IGN);
    wlog("wcard v" WCARD_VERSION " starting (port %d, state %s, if %s, advertise %d, ctrl-int %d, mfi %d, verbose %d, aux ports %u-%u, media %d, run %s)\n",
         port, g_statedir, ifname, advertise, ctrlint, use_mfi, verbose, g_aux_lo, g_aux_hi, g_media, g_run);
    timing_init(wlog);
    cpin_init(wlog, g_input_file);
    oem_icon_load(oem_label, oem_png);
    if (g_input_port > 0) {
        g_input_udp = cpin_udp_open(g_input_port);
        wlog("carplay-input: event stream %s on 127.0.0.1:%d (UDP)\n", g_input_udp >= 0 ? "listening" : "bind FAILED - file seam only", g_input_port);
    }
    cphid_register(wlog, g_cfg.devid, (int)g_cfg.disp_w, (int)g_cfg.disp_h);   /* Route-B: seam events -> CarPlay HID/Siri commands */
    cphid_set_sender(cphid_event_send);  /* deliver over the accepted command/event connection */
    session_set_hid_provider(cphid_hid_provider);  /* announce the virtual HID devices in /info */
    if (g_media) {
        if (media_init(wlog) == 0) {
            wlog("media: mode ON - timing client + stock screen/audio outputs armed behind the flag\n");
        } else {
            wlog("media: mode requested but the stock media ABI is unavailable - continuing timing-only\n");
        }
    }

    long tk = now_ms();
    int kf = wcar_kat_run();
    if (kf) { wlog("known-answer self-check FAILED (%d) - refusing to start\n", kf); return 3; }
    wlog("known-answer self-check passed (%ld ms)\n", now_ms() - tk);
    if (kat_only) return 0;

    pair_set_rng(sys_rng);
    pair_set_hooks(wlog, now_ms);
    tk = now_ms();
    srp_group_init(&g_grp);
    wlog("crypto: srp group init %ld ms\n", now_ms() - tk);
    snprintf(g_idpath, sizeof(g_idpath), "%s/wcar_v2.id", g_statedir);
    if (load_or_create_identity(ident, code) != 0) return 4;
    phone_load();
    bt_mac_load(btmac_arg);

    /* receiver identity (one struct for /info and the TXT record) */
    scopy(g_cfg.name, sizeof(g_cfg.name), name);
    scopy(g_cfg.ifname, sizeof(g_cfg.ifname), ifname);
    scopy(g_cfg.model, sizeof(g_cfg.model), "AirPlayGeneric1,1");
    if (parse_mac(ident, g_cfg.mac) != 0) { wlog("FATAL: -i must be a MAC address like 02:00:5E:00:B3:01\n"); return 2; }
    /* D-067: which receiver identity the phone sees. Default "livi": the full tuple of the LIVI wireless CarPlay
     * receiver (f-io/LIVI bonjour.rs + info.rs + config.rs, proven with current iPhones): srcvers 950.7.1, TXT
     * features 0x44540380,0x61 + flags 0x4 + protovers 1.1, /info features 0x615653AEE2 + statusFlags 4.
     * "mib3" (trials 18-24): srcvers 320.17.3, MIB3's constant feature part 0x61_04040280 for both, no flags.
     * <statedir>/wcar_profile.txt ("livi" / "mib3") selects it without a rebuild. */
    {
        char pf[16], path[200];
        snprintf(path, sizeof(path), "%s/wcar_profile.txt", g_statedir);
        int pn = read_file(path, (u8 *)pf, (int)sizeof(pf) - 1);
        pf[pn > 0 ? pn : 0] = 0;
        int mib3 = pn > 0 && !strncmp(pf, "mib3", 4);
        scopy(g_cfg.profile, sizeof(g_cfg.profile), mib3 ? "mib3" : "livi");
        if (mib3) {
            scopy(g_cfg.srcvers, sizeof(g_cfg.srcvers), "320.17.3");
            g_cfg.features_lo = 0x04040280u; g_cfg.features_hi = 0x61u;   /* MIB3 AirPlayGetFeatures constant part */
            g_cfg.info_features_lo = g_cfg.features_lo; g_cfg.info_features_hi = g_cfg.features_hi;
            g_cfg.status_flags = 0;
            g_cfg.protovers[0] = 0;
        } else {
            scopy(g_cfg.srcvers, sizeof(g_cfg.srcvers), "950.7.1");
            g_cfg.features_lo = 0x44540380u; g_cfg.features_hi = 0x61u;
            g_cfg.info_features_lo = 0x5653AEE2u; g_cfg.info_features_hi = 0x61u;
            g_cfg.status_flags = 0x4;
            scopy(g_cfg.protovers, sizeof(g_cfg.protovers), "1.1");
        }
        wlog("profile: %s (srcvers %s, TXT features 0x%X,0x%X flags 0x%X, /info features 0x%X_%08X)%s\n", g_cfg.profile,
             g_cfg.srcvers, g_cfg.features_lo, g_cfg.features_hi, g_cfg.status_flags, g_cfg.info_features_hi,
             g_cfg.info_features_lo, pn > 0 ? " - from wcar_profile.txt" : " - default");
    }
    /* D-084 */
    wlog("mic: %s\n", g_cfg.audio_stock ? "stock /info audio (-a stock): PCM inputs only"
                      : g_cfg.noopusin ? "PCM-only inputs (-q off, the 2.24 offer)"
                                       : "Opus 0x70000000 + PCM 0x4154 on the default/telephony/speechRecognition inputs (CELT-only encoder)");
    /* D-083 */
    wlog("wire: %s\n", g_cfg.legacy_wire ? "legacy (2.23: Server AirTunes/320.17.3, RECORD Audio-Latency, macAddress/pi/pk/firmwareRevision/"
                                           "hardwareRevision/nightMode/limitedUI/txtAirPlay in /info, our latency values)"
                                         : "parity (Server AirTunes/<srcvers>, plain RECORD, LIVI's /info key set and latencies)");
    if (feat) {
        g_cfg.features_lo = (u32)strtoul(feat, 0, 0);
        const char *comma = strchr(feat, ',');
        g_cfg.features_hi = comma ? (u32)strtoul(comma + 1, 0, 0) : 0;
    }
    g_cfg.disp_w = dw; g_cfg.disp_h = dh; g_cfg.port = (u16)port; g_cfg.media = g_media;
    if (g_iap_path && g_iap_path[0]) {
        /* the socket exists only while a session's event channel can carry the engine's bytes (iap_srv_sync): an
         * engine connect() queued in a listen backlog would otherwise start its link early and reach the phone as a
         * burst of stale SYNs; one engine connection = one session */
        g_cfg.iapchan = 1;
        unlink(g_iap_path);
        wlog("iap-tunnel: engine socket %s armed - iAPChannel offered (the socket opens with a session's event channel)\n", g_iap_path);
    }
    cphid_set_display((int)dw, (int)dh);           /* the touch range announced in /info = this display */
    g_win_w = dw; g_win_h = dh; g_win_x = 0; g_win_y = 0;
    if (geom) {
        int gv[4] = { (int)dw, (int)dh, 0, 0 }, k = 0;
        for (const char *q = geom; *q && k < 4; k++) {
            gv[k] = atoi(q);
            const char *cm = strchr(q, ',');
            if (!cm) break;
            q = cm + 1;
        }
        if (gv[0] > 0 && gv[1] > 0 && gv[0] <= 4096 && gv[1] <= 4096) {
            g_win_w = (u32)gv[0]; g_win_h = (u32)gv[1]; g_win_x = gv[2]; g_win_y = gv[3];
        }
        wlog("media: decoder window %ux%u at %d,%d (-G %s)\n", g_win_w, g_win_h, g_win_x, g_win_y, geom);
    }
    cfg_finish();
    hmi_geom_poll(now_ms());                    /* the HMI usually published it long before we start */
    char pkhex[65];                             /* PUBLIC long-term key: install.sh hands it to 4301 */
    for (int i = 0; i < 32; i++) { pkhex[2 * i] = "0123456789abcdef"[g_cfg.pk[i] >> 4]; pkhex[2 * i + 1] = "0123456789abcdef"[g_cfg.pk[i] & 15]; }
    pkhex[64] = 0;
    wlog("receiver identity: name=\"%s\" deviceid=%s (%s) pi=%s features=0x%X,0x%X model=%s srcvers=%s display=%ux%u pk=%s\n",
         g_cfg.name, g_cfg.devid, g_cfg.devid_dec, g_cfg.pi, g_cfg.features_lo, g_cfg.features_hi, g_cfg.model, g_cfg.srcvers, g_cfg.disp_w, g_cfg.disp_h, pkhex);

    g_senv.cfg = &g_cfg; g_senv.open_port = aux_open; g_senv.close_ports = aux_close_conn;
    g_senv.event = sess_event; g_senv.log = wlog; g_senv.ctx = 0;
    if (use_mfi) g_senv.mfi = mfi_init(wlog) == 0 ? mfi_cb : 0;
    g_env.grp = &g_grp; g_env.id = &g_id; g_env.logf = wlog; g_env.clock_ms = now_ms; g_env.on_paired = on_paired;
    g_env.sess = &g_senv; g_env.verbose = verbose;
    for (int i = 0; i < MAX_CONN; i++) g_slot[i].fd = -1;
    for (int i = 0; i < MAX_AUX; i++) g_aux[i].fd = -1;

    if (run_receiver) {
        if (receiver_start(g_cfg.mac, ifname) != 0) wlog("receiver start failed; continuing without the stock receiver\n");
    }

    int ls = listen_on(port);
    if (ls < 0) { wlog("FATAL: cannot listen on %d\n", port); return 1; }
    wlog("listening on 0.0.0.0:%d\n", port);
    int ls6 = listen_on6(port);
    if (ls6 >= 0) wlog("listening on [::]:%d too (IPv6, for the simplified flow's link-local address)\n", port);
    else wlog("IPv6 listener unavailable - IPv4 only\n");
    set_state(-1, "LISTENING", "control port open");

    if (advertise || ctrlint) {
        mdns_opts mo;
        memset(&mo, 0, sizeof(mo));
        mo.cfg = &g_cfg; mo.regtype = regtype; mo.ctrlint = ctrlint; mo.log = wlog; mo.event = mdns_event;
        if (mdns_start(&mo) != 0) wlog("mdns: unavailable - no advertisement, no ctrl-int trigger (manual connect only)\n");
        else g_mdns_on = ctrlint;
        u32 tl; g_senv.txt = mdns_txt(&tl); g_senv.txtlen = tl;
    }

    static u8 rbuf[1024];
    for (;;) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(ls, &rf);
        int maxfd = ls;
        if (ls6 >= 0) { FD_SET(ls6, &rf); if (ls6 > maxfd) maxfd = ls6; }
        for (int i = 0; i < MAX_CONN; i++)
            if (g_slot[i].fd >= 0) { FD_SET(g_slot[i].fd, &rf); if (g_slot[i].fd > maxfd) maxfd = g_slot[i].fd; }
        for (int i = 0; i < MAX_AUX; i++)
            if (g_aux[i].fd >= 0) { FD_SET(g_aux[i].fd, &rf); if (g_aux[i].fd > maxfd) maxfd = g_aux[i].fd; }
        /* the engine is accepted only while a session's event channel can carry its bytes; it waits in the backlog */
        iap_srv_sync();
        int iap_accept_ok = g_iap_srv >= 0 && g_iap_cl < 0;
        if (iap_accept_ok) { FD_SET(g_iap_srv, &rf); if (g_iap_srv > maxfd) maxfd = g_iap_srv; }
        if (g_iap_cl >= 0) { FD_SET(g_iap_cl, &rf); if (g_iap_cl > maxfd) maxfd = g_iap_cl; }
        if (g_input_udp >= 0) { FD_SET(g_input_udp, &rf); if (g_input_udp > maxfd) maxfd = g_input_udp; }
        int mfds[4], nm = (advertise || ctrlint) ? mdns_fds(mfds, 4) : 0;
        for (int i = 0; i < nm; i++) { FD_SET(mfds[i], &rf); if (mfds[i] > maxfd) maxfd = mfds[i]; }
        wtimeval tv; tv.tv_sec = 1; tv.tv_usec = 0;
        /* D-130: the microphone has no socket that wakes us; its packets must not wait for the phone's */
        for (int i = 0; i < 2; i++) if (g_as[i].mic_port && media_audio_active(i)) { tv.tv_sec = 0; tv.tv_usec = 10000; }
        if ((g_alert.held || g_alert.drain || g_as[MEDIA_AUD_ALT].flag) && tv.tv_sec) { tv.tv_sec = 0; tv.tv_usec = 20000; }
        int sr = select(maxfd + 1, &rf, 0, 0, &tv);
        long now = now_ms();
        if (sr > 0) for (int i = 0; i < nm; i++) if (FD_ISSET(mfds[i], &rf)) mdns_process(mfds[i]);
        /* D-073: touch first - every point goes to the phone the moment the HMI sent it */
        if (sr > 0 && g_input_udp >= 0 && FD_ISSET(g_input_udp, &rf)) cpin_udp_readable(g_input_udp, now);
        for (int lv = 0; lv < 2; lv++) {
          int lfd = lv ? ls6 : ls;
          if (!(sr > 0 && lfd >= 0 && FD_ISSET(lfd, &rf))) continue;
            static u8 peerbuf[32] __attribute__((aligned(8)));   /* sockaddr_in or w_sockaddr_in6; aligned (D-052 lesson) */
            socklen_t pl = sizeof(peerbuf);
            memset(peerbuf, 0, sizeof(peerbuf));
            int fd = accept(lfd, (struct sockaddr *)peerbuf, &pl);
            if (fd >= 0) {
                int slot = -1;
                for (int i = 0; i < MAX_CONN; i++) if (g_slot[i].fd < 0) { slot = i; break; }
                if (slot < 0) { wlog("too many connections; refusing\n"); close(fd); }
                else {
                    int one = 1;
                    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
                    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
                    g_slot[slot].fd = fd; g_slot[slot].last = now;
                    memcpy(g_slot[slot].peer, peerbuf, sizeof(g_slot[slot].peer));   /* D-064: the phone's address for timing */
                    g_slot[slot].peerlen = pl < (socklen_t)sizeof(g_slot[slot].peer) ? pl : (socklen_t)sizeof(g_slot[slot].peer);
                    rtsp_init(&g_slot[slot].c, &g_env);
                    rtsp_set_id(&g_slot[slot].c, slot);
                    if (lv) {
                        const struct w_sockaddr_in6 *p6 = (const struct w_sockaddr_in6 *)peerbuf;
                        const u8 *a6 = p6->sin6_addr, *pp = (const u8 *)&p6->sin6_port;
                        wlog("conn %d accepted from [%x:%x:%x:%x:%x:%x:%x:%x]:%u (IPv6)\n", slot,
                             (a6[0] << 8) | a6[1], (a6[2] << 8) | a6[3], (a6[4] << 8) | a6[5], (a6[6] << 8) | a6[7],
                             (a6[8] << 8) | a6[9], (a6[10] << 8) | a6[11], (a6[12] << 8) | a6[13], (a6[14] << 8) | a6[15],
                             (pp[0] << 8) | pp[1]);
                    } else {
                        const struct sockaddr_in *p4 = (const struct sockaddr_in *)peerbuf;
                        const u8 *pa = (const u8 *)&p4->sin_addr, *pp = (const u8 *)&p4->sin_port;
                        wlog("conn %d accepted from %u.%u.%u.%u:%u\n", slot, pa[0], pa[1], pa[2], pa[3], (pp[0] << 8) | pp[1]);
                    }
                    set_state(slot, "CONNECTING", "phone opened the control connection");
                }
            }
        }
        for (int i = 0; i < MAX_CONN; i++) {
            int fd = g_slot[i].fd;
            if (fd < 0) continue;
            if (sr > 0 && FD_ISSET(fd, &rf)) {
                int n = (int)recv(fd, rbuf, sizeof(rbuf), 0);
                if (n <= 0) { drop(i, "peer closed"); continue; }
                g_slot[i].last = now;
                if (rtsp_feed(&g_slot[i].c, rbuf, (u32)n, sock_send, &fd) != 0) { drop(i, "protocol error"); continue; }
            } else if (!g_slot[i].c.encrypted && now - g_slot[i].last > IDLE_UNAUTH_MS) {
                drop(i, "idle before verify");
            } else if (g_slot[i].c.encrypted && now - g_slot[i].last > IDLE_SESSION_MS && now >= g_slot[i].last) {
                drop(i, "phone silent for 12 s (Wi-Fi gone)");
            }
        }
        if (sr > 0) for (int i = 0; i < MAX_AUX; i++) if (g_aux[i].fd >= 0 && FD_ISSET(g_aux[i].fd, &rf)) aux_readable(i);
        if (sr > 0 && iap_accept_ok && FD_ISSET(g_iap_srv, &rf)) {
            g_iap_cl = accept(g_iap_srv, 0, 0);
            if (g_iap_cl >= 0) {
                g_tun.to_engine = g_tun.to_phone = g_tun.msgs_out = g_tun.dropped = 0;
                wlog("iap-tunnel: engine connected - iAP2 link bytes relayed (event channel up)\n");
            }
        }
        if (sr > 0 && g_iap_cl >= 0 && FD_ISSET(g_iap_cl, &rf)) iap_engine_readable();
        aux_summaries(now);
        if (advertise || ctrlint) mdns_tick(now, any_session());
        connreq_poll(now);
        kfreq_poll(now);
        night_poll(now);
        navreq_poll(now);
        audreq_poll(now);
        btstage_poll(now);
        hmi_geom_poll(now);
        cpin_poll(now);
        /* Track B: the NTP client polls from the timing socket, the status heartbeat keeps
         * the producer file fresh, and the content seam drains into the stock outputs */
        {   /* the client role answers in the family the phone's requests came in (D-060) */
            int tfd = timing_peer_is_v6() ? g_timing_fd6 : g_timing_fd;
            if (tfd >= 0) timing_tick(tfd, now);
        }
        status_heartbeat(now);
        media_drain(now);
        if (g_media) alert_tick(now);
    }
    return 0;
}
