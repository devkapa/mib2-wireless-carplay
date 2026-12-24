/* rtsp.h - one persistent RTSP/HTTP-style control connection.
 *
 * A connection object owns its parse buffers and its pairing state, so
 * pair-setup M1..M6 (or M1..M4 for a transient pairing), pair-verify M1..M4 and
 * every request after them share ONE socket. After pair-verify M4 (or transient
 * pair-setup M4) has been sent in the clear, both directions switch to
 * ChaCha20-Poly1305 frames on the same connection.
 *
 * v2.1: every request line + headers, every response status, TLV error replies
 * (via pairing.c hooks) and per-step timing are logged; non-pairing requests go
 * to the session layer (session.c) when env->sess is set, else 404/501 as in v2.0.
 *
 * No sockets in here: bytes in via rtsp_feed(), bytes out via a callback, so
 * test/mock_handshake.c drives it without a network. */
#ifndef RTSP_H
#define RTSP_H
#include "pairing.h"
#include "session.h"

#define RTSP_BUF 20480   /* D-067: room for the larger /info reply */
#define RTSP_OUT_BUF (RTSP_BUF + 48 * 1024)   /* D-073: one reply buffer with room for /info + the OEM icon (OEM_PNG_MAX) */

typedef int (*rtsp_send_fn)(void *ctx, const u8 *data, u32 len);   /* 0 ok */
typedef void (*rtsp_logf_fn)(const char *fmt, ...);

typedef struct {
    const srp_group *grp;
    pair_identity *id;
    rtsp_logf_fn logf;             /* may be NULL */
    long (*clock_ms)(void);        /* may be NULL */
    /* called once when pair-setup M6 has been produced (persist peer key) */
    void (*on_paired)(pair_identity *id);
    const sess_env *sess;          /* NULL: v2.0 behaviour (pairing only, 501 for the rest) */
    int verbose;                   /* 1: hex-dump request bodies */
} rtsp_env;

typedef struct {
    rtsp_env *env;
    int id;                            /* connection number for logs / session ports */
    u8  in[RTSP_BUF];  u32 inlen;      /* raw bytes from the socket */
    u8  req[RTSP_BUF]; u32 reqlen;     /* plaintext request bytes */
    int encrypted;
    int transient;                     /* encryption came from a transient pair-setup */
    pair_setup_ctx ps;
    pair_verify_ctx pv;
    pair_session sess;
    sess_state ss;
    u32 requests;                      /* handled so far on this connection */
} rtsp_conn;

void rtsp_init(rtsp_conn *c, rtsp_env *env);
void rtsp_set_id(rtsp_conn *c, int id);
/* the socket closed: release session resources */
void rtsp_close(rtsp_conn *c);

/* Feed bytes received from the peer. Returns 0 to keep the connection open,
 * -1 if it must be closed (malformed input / failed decrypt / send failure). */
int rtsp_feed(rtsp_conn *c, const u8 *data, u32 len, rtsp_send_fn send, void *sctx);

#endif
