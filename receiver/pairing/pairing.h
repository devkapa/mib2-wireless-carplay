/* pairing.h - accessory-side HomeKit-style pair-setup (M1-M6) and
 * pair-verify (M1-M4) state machines plus the post-verify encrypted framing.
 *
 * Pure functions of (state, input bytes) -> output bytes: no sockets, no
 * malloc, no files. The daemon feeds request bodies in and sends the reply
 * body back on the same persistent connection.
 *
 * Wire shapes follow the public HAP pairing specification (TLV8 bodies,
 * SRP-6a 3072 / SHA-512, HKDF-SHA-512, ChaCha20-Poly1305 with 8-byte ASCII
 * nonce tags "PS-Msg05" etc., Ed25519 long-term identities, X25519
 * ephemerals). The HKDF label strings live in pairing.c as constants so they
 * can be corrected in one place if the car/phone disagree.
 * Evidence for the labels (FACT-UPSTREAM, MH2p libairplay 320.17.1, airplay-dio.md
 * 2.3): Pair-Setup-Encrypt-Salt/Info, Pair-Verify-Encrypt-*, Control-Salt,
 * Control-Read/Write-Encryption-Key. The same list has Pair-Verify-ECDH-Salt/Info,
 * which is NOT used here (role unknown). K4525's own libairplay has none of these. */
#ifndef PAIRING_H
#define PAIRING_H
#include "crypto_wcar.h"
#include "srp3072.h"
#include "tlv8.h"

#define PAIR_ID_MAX 40
#define PAIR_MAX_MSG 1500

/* randomness source; returns 0 on success. Default reads /dev/urandom|/dev/random
 * in the daemon; tests install a deterministic one. */
typedef int (*pair_rng_fn)(u8 *out, u32 len);
void pair_set_rng(pair_rng_fn fn);
int  pair_random(u8 *out, u32 len);

/* total TLV error replies generated (pair-setup/verify): the daemon maps an increment
 * to status err=pair_failed once (stage-H design section 6) */
u32  pair_tlv_errors(void);

/* Diagnostics (v2.1): every TLV error reply, the M1 Method/Flags bytes, A/B
 * lengths and the time spent in each crypto stage are reported through this
 * printf-style hook. NULL (the default, used by the offline tests) = silent.
 * clock returns milliseconds; NULL = no timing. */
typedef void (*pair_log_fn)(const char *fmt, ...);
typedef long (*pair_clock_fn)(void);
void pair_set_hooks(pair_log_fn log, pair_clock_fn clock);

/* M1 Flags TLV (0x13) bits, HAP / CoreUtils PairingFlags */
#define PAIR_FLAG_TRANSIENT 0x00000010u   /* pair-setup ends at M4, keys from SRP K */
#define PAIR_FLAG_SPLIT     0x01000000u
#define PAIR_METHOD_SETUP          0
#define PAIR_METHOD_SETUP_WITH_AUTH 1     /* MFi-signed M4; not implemented here */

typedef struct {
    u8  sk[64];                 /* accessory Ed25519 long-term secret (seed||h) */
    u8  pk[32];                 /* accessory long-term public key */
    u8  id[PAIR_ID_MAX]; u32 idlen;       /* accessory pairing identifier */
    u8  peer_pk[32];            /* controller long-term public key (from pair-setup) */
    u8  peer_id[PAIR_ID_MAX]; u32 peer_idlen;
    int peer_valid;
    u8  setup_code[16]; u32 setup_len;    /* SRP password, e.g. "3939" */
    u8  srp_user[16];  u32 srp_userlen;   /* SRP identity, "Pair-Setup" */
    u32 setup_fails;            /* consecutive failed pair-setup proofs (all connections) */
} pair_identity;

/* derive the long-term key from a 32-byte seed */
void pair_identity_init(pair_identity *id, const u8 seed[32],
                        const u8 *ident, u32 identlen,
                        const char *setup_code);

typedef struct {
    int stage;                  /* 0 = expect M1, 1 = expect M3, 2 = expect M5, 3 = done */
    srp_server srp;
    int done;                   /* M6 produced (normal pairing: persist the controller) */
    int transient;              /* M1 carried PAIR_FLAG_TRANSIENT */
    int transient_done;         /* M4 produced for a transient pairing: encrypt from here */
    u8  method;                 /* M1 Method byte (0 if absent) */
    u32 flags;                  /* M1 Flags value (0 if absent) */
    u8  session_key[64];        /* SRP K, kept only for a transient pairing */
} pair_setup_ctx;

typedef struct {
    int stage;                  /* 0 = expect M1, 1 = expect M3, 2 = verified */
    u8  acc_eph_sk[32], acc_eph_pk[32], cli_eph_pk[32];
    u8  shared[32];
    u8  enc_key[32];
    int verified;
} pair_verify_ctx;

typedef struct {
    u8  rd_key[32];             /* controller -> accessory */
    u8  wr_key[32];             /* accessory -> controller */
    u64 rd_ctr, wr_ctr;
} pair_session;

void pair_setup_reset(pair_setup_ctx *c);
void pair_verify_reset(pair_verify_ctx *c);

/* Handle one request body. Writes the reply body to out/outlen.
 * Return: 0 = reply is valid (may be a TLV error reply), -1 = unparseable
 * request (caller should drop the connection). */
int pair_setup_step(pair_setup_ctx *c, pair_identity *id, const srp_group *grp,
                    const u8 *in, u32 inlen, u8 *out, u32 outcap, u32 *outlen);
int pair_verify_step(pair_verify_ctx *c, pair_identity *id,
                     const u8 *in, u32 inlen, u8 *out, u32 outcap, u32 *outlen);

/* after pair-verify M4: derive the Control-* session keys */
void pair_session_start(pair_session *s, const pair_verify_ctx *v);
/* same derivation from any shared secret (transient pair-setup uses SRP K) */
void pair_session_start_secret(pair_session *s, const u8 *secret, u32 len);
/* HKDF-SHA-512 -> 32-byte key, for the Events-* / DataStream-* channel keys */
void pair_derive_key(const u8 *secret, u32 slen, const char *salt, const char *info, u8 out[32]);

/* Encrypted frames: [len:2 LE][ciphertext:len][tag:16]; AAD = the 2 length
 * bytes; nonce = 4 zero bytes || 8-byte LE counter. Max plaintext 1024. */
#define PAIR_FRAME_MAX 1024
/* seal one frame (ptlen <= 1024). Returns total frame bytes or -1. */
int pair_frame_seal(pair_session *s, const u8 *pt, u32 ptlen, u8 *out, u32 outcap);
/* try to open one frame at the head of `in`.
 * Return: 1 = frame opened (plaintext in out, *ptlen, *consumed set),
 *         0 = need more bytes, -1 = authentication/format failure. */
int pair_frame_open(pair_session *s, const u8 *in, u32 inlen,
                    u8 *out, u32 outcap, u32 *ptlen, u32 *consumed);

#endif
