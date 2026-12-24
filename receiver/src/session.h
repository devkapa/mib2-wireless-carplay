/* session.h - the AirPlay/CarPlay session layer behind pair-verify.
 *
 * Request vocabulary (FACT-ARTIFACT, MIB3 320.17.3 receiver strings 0x23d0c..0x24494:
 * OPTIONS, GET /info, POST /auth-setup, SETUP (plist body), RECORD, FLUSH, TEARDOWN,
 * POST /command, POST /feedback; "Public: ANNOUNCE, SETUP, RECORD, PAUSE, FLUSH,
 * TEARDOWN, OPTIONS, POST, GET, PUT"). Stream types 100/101 (main/alt audio),
 * 102 (main high audio), 110 (screen); everything else is "Unsupported stream type"
 * (FACT-UPSTREAM MH2p P-410).
 *
 * What this layer does: answers every request with a well-formed reply, opens the
 * event/timing/data/control sockets the phone asks for (through env callbacks,
 * so the tests need no sockets), and logs every plist in full.
 * What it does NOT do: decrypt or play audio/screen data (counted and logged by
 * the daemon), run the NTP timing client, or speak iAP2 inside the session.
 * Those are the next layers once a phone has been seen reaching SETUP. */
#ifndef SESSION_H
#define SESSION_H
#include "plat.h"
#include "wcar_cfg.h"
#include "carplay_hid.h"

/* a parsed request, pointers into the connection's plaintext buffer */
typedef struct {
    const u8 *method; u32 mlen;
    const u8 *uri;    u32 ulen;
    int rtsp;                       /* "RTSP/1.0" vs "HTTP/1.1" */
    const u8 *hdr;    u32 hlen;     /* header block after the request line */
    const u8 *body;   u32 blen;
    int encrypted;
} wreq;

#define WRESP_EXTRA 384
typedef struct {
    int code; const char *reason;
    const char *ctype;              /* NULL: no Content-Type */
    const u8 *body; u32 blen;
    char extra[WRESP_EXTRA];        /* additional header lines, each ending in \r\n */
} wresp;

enum { SP_UDP = 1, SP_TCP = 2 };

typedef struct {
    const wcar_cfg *cfg;
    /* open a socket on an ephemeral port for connection conn_id; 0 = ok, *port set */
    int  (*open_port)(void *ctx, int conn_id, int proto, const char *purpose, int stream_type, u16 *port);
    /* close the sockets of conn_id (stream_type -1 = all of them) */
    void (*close_ports)(void *ctx, int conn_id, int stream_type);
    /* MFi SAP exchange for /auth-setup; NULL = not available. 0 = ok */
    int  (*mfi)(void *ctx, const u8 *in, u32 inlen, u8 *out, u32 cap, u32 *outlen);
    /* status transition for the HMI status file and the log */
    void (*event)(void *ctx, int conn_id, const char *state, const char *detail);
    void (*log)(const char *fmt, ...);
    void *ctx;
    const u8 *txt; u32 txtlen;      /* the _airplay._tcp TXT record (for /info txtAirPlay) */
} sess_env;

#include "cpstream.h"

/* one accepted SETUP stream: its DataStream key (cpstream.h) and, for audio, the negotiated format (D-068) */
#define SESS_STREAMS_MAX 8
typedef struct {
    int  stype;              /* AirPlay stream type (96..102 audio, 110 screen) or -1 = free */
    int  have;               /* 1 = key derived (pair-verify secret present); 0 = counted-only */
    u8   key[32];            /* HKDF(pv shared, "DataStream-Salt<scid>", "DataStream-Output-Encryption-Key") */
    u64  scid;               /* streamConnectionID */
    u64  fmt;                /* audio: audioFormat bit */
    u32  rate, ch;           /* audio: PCM rate/channels from fmt (0 = not PCM) */
    char atype[24];          /* audio: audioType ("media", "telephony", ...) */
    u16  mic_port;           /* audio: the phone's dataPort for our microphone uplink (0 = none) */
    u32  mic_spp;            /* audio: samples per uplink packet (framesPerPacket, default 20 ms) */
    u8   mic_key[32];        /* audio: "DataStream-Input-Encryption-Key" for the uplink */
    u32  ok, fail;           /* opened / authentication-failed packets */
    int  aac;                /* D-081: 1 = AAC-LC access units (stream 102), decoded to PCM before the output */
    int  opus;               /* D-082: 1 = Opus packets, decoded to PCM (libopus) before the output */
    u32  lat_ms;             /* D-081: the stream's audioLatencyMs from SETUP (0 = not sent) */
    int  fb_started;         /* D-081: /feedback origin known: the first packet's RTP timestamp and arrival time */
    u32  fb_first_ts;
    s64  fb_first_us;
    u32  aac_err;            /* D-081: access units the decoder refused */
} cp_stream;

typedef struct {
    int conn_id;
    int setup_done, recording, mfi_ok, teardown_seen;
    u16 event_port, timing_port, peer_timing_port;
    u16 keepalive_port;              /* D-066: UDP low-power keepalive port (0 = not requested) */
    u32 nstreams;
    char peer_name[64], peer_model[32], peer_os[24], peer_srcvers[24], peer_devid[32];
    /* screen-stream geometry/avcc as sent (or not) by the phone at SETUP - the media module
     * configures the stock decoder from these; UNKNOWN until a live session says whether
     * iOS sends them per-stream (logged either way by the full SETUP plist dump) */
    u32 scr_w, scr_h;
    u32 scr_latency_ms;              /* D-078: the screen stream's "latencyMs" (trials: 75) = the presentation budget */
    u8  avcc[256];
    u32 avcc_len;
    /* copied in by rtsp.c the moment pair-verify (or a transient pair-setup)
     * establishes the control keys, so SETUP can unwrap ekey/eiv and derive
     * DataStream keys without a pointer into the connection object */
    u8 ctl_rd_key[32], ctl_wr_key[32], pv_shared[32];
    int keys_have;                      /* control keys copied (shared may still be absent) */
    int pv_have;                        /* pv_shared holds the pair-verify secret (not after transient pair-setup) */
    cp_stream sc[SESS_STREAMS_MAX];     /* one entry per accepted SETUP stream */
} sess_state;

void session_init(sess_state *s, int conn_id);
/* rtsp.c calls this right after pair_session_start: copies the control keys and,
 * when available, the pair-verify shared secret into sess_state (plain data, no
 * pointers). `pair_sess` is a pair_session* (kept void* so session.h stays light). */
void session_attach_keys(sess_state *s, const void *pair_sess, const u8 shared[32]);
/* the stream entry for a stream type, or NULL when none was set up */
cp_stream *session_stream_keys(sess_state *s, int stype);
/* D-081: the /feedback body while audio streams exist (LIVI build_feedback); 0 = none (plain 200) */
int  session_build_feedback(const sess_state *s, u8 *out, u32 cap);
/* returns 1 if the request was handled (rs filled), 0 if the path/method is unknown */
int  session_handle(sess_state *s, const sess_env *e, const wreq *rq, wresp *rs);
/* the connection went away: close everything that belongs to it */
void session_close(sess_state *s, const sess_env *e);

/* the main display's uuid as announced in /info */
void session_display_uuid(const wcar_cfg *c, char out[37]);
/* build the /info plist (exposed for tests); returns length or -1 */
int  session_build_info(const sess_env *e, u8 *out, u32 cap);

/* helpers shared with rtsp.c */
int  wreq_is(const wreq *rq, const char *method, const char *uri_prefix);
int  wreq_header(const wreq *rq, const char *name, char *out, u32 cap);

void session_set_hid_provider(int (*fn)(cphid_dev *out, int max));
#endif
