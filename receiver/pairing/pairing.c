#include "pairing.h"

/* ---- HKDF labels (single place to adjust) ---- */
#define L(s) ((const u8 *)(s)), (sizeof(s) - 1)
#define LBL_PS_ENC_SALT   L("Pair-Setup-Encrypt-Salt")
#define LBL_PS_ENC_INFO   L("Pair-Setup-Encrypt-Info")
#define LBL_PS_CTRL_SALT  L("Pair-Setup-Controller-Sign-Salt")
#define LBL_PS_CTRL_INFO  L("Pair-Setup-Controller-Sign-Info")
#define LBL_PS_ACC_SALT   L("Pair-Setup-Accessory-Sign-Salt")
#define LBL_PS_ACC_INFO   L("Pair-Setup-Accessory-Sign-Info")
#define LBL_PV_ENC_SALT   L("Pair-Verify-Encrypt-Salt")
#define LBL_PV_ENC_INFO   L("Pair-Verify-Encrypt-Info")
#define LBL_CTL_SALT      L("Control-Salt")
#define LBL_CTL_READ      L("Control-Read-Encryption-Key")   /* accessory -> controller */
#define LBL_CTL_WRITE     L("Control-Write-Encryption-Key")  /* controller -> accessory */

static pair_rng_fn g_rng;
static pair_log_fn g_log;
static pair_clock_fn g_clock;
#define PLOG(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)
static long tnow(void) { return g_clock ? g_clock() : 0; }

void pair_set_rng(pair_rng_fn fn) { g_rng = fn; }
void pair_set_hooks(pair_log_fn log, pair_clock_fn clock) { g_log = log; g_clock = clock; }
int pair_random(u8 *out, u32 len)
{
    if (!g_rng) return -1;          /* never fall back to a predictable source */
    return g_rng(out, len);
}

static void wipe(void *p, u32 n)
{
    volatile u8 *v = (volatile u8 *)p;
    while (n--) *v++ = 0;
}

void pair_identity_init(pair_identity *id, const u8 seed[32],
                        const u8 *ident, u32 identlen, const char *setup_code)
{
    ed25519_keypair(id->pk, id->sk, seed);
    id->idlen = identlen > PAIR_ID_MAX ? PAIR_ID_MAX : identlen;
    for (u32 i = 0; i < id->idlen; i++) id->id[i] = ident[i];
    id->peer_valid = 0; id->peer_idlen = 0; id->setup_fails = 0;
    u32 n = 0;
    while (setup_code[n] && n < sizeof(id->setup_code)) { id->setup_code[n] = (u8)setup_code[n]; n++; }
    id->setup_len = n;
    static const char user[] = "Pair-Setup";
    id->srp_userlen = sizeof(user) - 1;
    for (u32 i = 0; i < id->srp_userlen; i++) id->srp_user[i] = (u8)user[i];
}

void pair_setup_reset(pair_setup_ctx *c)
{
    wipe(c, sizeof(*c));
}
void pair_verify_reset(pair_verify_ctx *c)
{
    wipe(c, sizeof(*c));
}

static const char *tlv_err_name(u8 e)
{
    switch (e) {
    case TLVERR_AUTHENTICATION: return "Authentication";
    case TLVERR_BACKOFF: return "Backoff";
    case TLVERR_MAX_TRIES: return "MaxTries";
    case TLVERR_UNAVAILABLE: return "Unavailable";
    case TLVERR_BUSY: return "Busy";
    default: return "?";
    }
}

/* every error reply is logged with the reason, so a phone-side failure is never silent;
 * the counter lets the daemon map a new error to status err=pair_failed exactly once */
static u32 tlv_errors;
u32 pair_tlv_errors(void) { return tlv_errors; }

static int reply_error(u8 *out, u32 cap, u32 *outlen, const char *who, u8 state, u8 err, const char *why)
{
    tlv_errors++;
    PLOG("%s: TLV error reply state=%u error=%u (%s): %s\n", who, state, err, tlv_err_name(err), why);
    int n = tlv8_put(out, 0, cap, TLV_STATE, &state, 1);
    if (n < 0) return -1;
    n = tlv8_put(out, (u32)n, cap, TLV_ERROR, &err, 1);
    if (n < 0) return -1;
    *outlen = (u32)n;
    return 0;
}

static const char *tlv_get_err(int r)
{
    return r == -1 ? "absent" : r == -2 ? "malformed TLV buffer" : r == -3 ? "value too long" : "bad length";
}

static void make_nonce(u8 nonce[12], const char tag8[8])
{
    for (int i = 0; i < 4; i++) nonce[i] = 0;
    for (int i = 0; i < 8; i++) nonce[4 + i] = (u8)tag8[i];
}

/* seal `pt` -> ct||tag appended into out at len; returns new len or -1 */
static int seal_into(u8 *out, u32 len, u32 cap, u8 type, const u8 key[32],
                     const char tag8[8], const u8 *pt, u32 ptlen)
{
    static u8 tmp[PAIR_MAX_MSG];
    u8 nonce[12];
    if (ptlen + 16 > sizeof(tmp)) return -1;
    make_nonce(nonce, tag8);
    chacha20poly1305_seal(key, nonce, 0, 0, pt, ptlen, tmp, tmp + ptlen);
    return tlv8_put(out, len, cap, type, tmp, ptlen + 16);
}

static int open_enc(const u8 *ct, u32 ctlen, const u8 key[32], const char tag8[8],
                    u8 *pt, u32 ptcap)
{
    u8 nonce[12];
    if (ctlen < 16 || ctlen - 16 > ptcap) return -1;
    make_nonce(nonce, tag8);
    if (chacha20poly1305_open(key, nonce, 0, 0, ct, ctlen - 16, ct + ctlen - 16, pt) != 0)
        return -1;
    return (int)(ctlen - 16);
}

/* msg = X | ident | pk, signed with sk */
static int sign3(u8 sig[64], const u8 *a, u32 al, const u8 *b, u32 bl,
                 const u8 *c, u32 cl, const u8 sk[64])
{
    u8 buf[32 + PAIR_ID_MAX + 32 + 32];
    u32 n = 0;
    if (al + bl + cl > sizeof(buf)) return -1;
    for (u32 i = 0; i < al; i++) buf[n++] = a[i];
    for (u32 i = 0; i < bl; i++) buf[n++] = b[i];
    for (u32 i = 0; i < cl; i++) buf[n++] = c[i];
    long t0 = tnow();
    int r = ed25519_sign(sig, buf, n, sk);
    PLOG("crypto: ed25519 sign %ld ms\n", tnow() - t0);
    return r;
}
static int verify3(const u8 sig[64], const u8 *a, u32 al, const u8 *b, u32 bl,
                   const u8 *c, u32 cl, const u8 pk[32])
{
    u8 buf[32 + PAIR_ID_MAX + 32 + 32];
    u32 n = 0;
    if (al + bl + cl > sizeof(buf)) return -1;
    for (u32 i = 0; i < al; i++) buf[n++] = a[i];
    for (u32 i = 0; i < bl; i++) buf[n++] = b[i];
    for (u32 i = 0; i < cl; i++) buf[n++] = c[i];
    long t0 = tnow();
    int r = ed25519_verify(sig, buf, n, pk);
    PLOG("crypto: ed25519 verify %ld ms -> %s\n", tnow() - t0, r == 0 ? "valid" : "INVALID");
    return r;
}

/* TLV integers are little-endian, minimal length (HAP) */
static u32 le_uint(const u8 *b, int n)
{
    u32 v = 0;
    for (int i = n - 1; i >= 0; i--) if (i < 4) v = (v << 8) | b[i];
    return v;
}

/* ================= pair-setup ================= */

#define PS "pair-setup"

int pair_setup_step(pair_setup_ctx *c, pair_identity *id, const srp_group *grp,
                    const u8 *in, u32 inlen, u8 *out, u32 outcap, u32 *outlen)
{
    u8 st;
    int sr = tlv8_get(in, inlen, TLV_STATE, &st, 1);
    if (sr != 1) { PLOG(PS ": request without a 1-byte State TLV (%s, body %u bytes) - dropping\n", tlv_get_err(sr), inlen); return -1; }

    if (st == 1) {                                   /* M1 -> M2 */
        u8 method = 0, fl[4] = {0, 0, 0, 0};
        int mr = tlv8_get(in, inlen, TLV_METHOD, &method, 1);
        int fr = tlv8_get(in, inlen, TLV_FLAGS, fl, sizeof(fl));
        u32 flags = fr > 0 ? le_uint(fl, fr) : 0;
        PLOG(PS " M1: Method=%s%u Flags=%s0x%08x%s (body %u bytes)\n",
             mr >= 0 ? "" : "(absent)", method, fr > 0 ? "" : "(absent)", flags,
             (flags & PAIR_FLAG_TRANSIENT) ? " TRANSIENT" : "", inlen);
        if (mr >= 0 && method != PAIR_METHOD_SETUP) {
            /* Method 1 = PairSetupWithAuth: M4 must carry an MFi signature + certificate.
               Not implemented: MFi goes through /auth-setup (stock APSMFiSAP) in this build. */
            return reply_error(out, outcap, outlen, PS " M1", 2, TLVERR_UNAVAILABLE,
                               method == PAIR_METHOD_SETUP_WITH_AUTH ? "Method 1 (PairSetupWithAuth / MFi in pair-setup) not supported"
                                                                    : "unknown Method");
        }
        /* the PIN is short: stop guessing after 10 consecutive failures, across connections
           (cleared by a successful pair-setup or a daemon restart) */
        if (id->setup_fails >= 10) return reply_error(out, outcap, outlen, PS " M1", 2, TLVERR_MAX_TRIES, "10 consecutive bad proofs; restart the daemon to re-enable");
        pair_setup_reset(c);
        c->method = method; c->flags = flags; c->transient = (flags & PAIR_FLAG_TRANSIENT) != 0;
        u8 salt[SRP_SALT_BYTES], b[SRP_PRIV_BYTES];
        if (pair_random(salt, sizeof(salt)) || pair_random(b, sizeof(b)))
            return reply_error(out, outcap, outlen, PS " M1", 2, TLVERR_UNAVAILABLE, "no randomness");
        long t0 = tnow();
        srp_server_start(&c->srp, grp, salt, id->srp_user, id->srp_userlen,
                         id->setup_code, id->setup_len, b);
        PLOG("crypto: srp verifier + B %ld ms\n", tnow() - t0);
        wipe(b, sizeof(b));
        u8 s2 = 2;
        int n = tlv8_put(out, 0, outcap, TLV_STATE, &s2, 1);
        if (n >= 0) n = tlv8_put(out, (u32)n, outcap, TLV_PUBLIC_KEY, c->srp.B, BN_BYTES);
        if (n >= 0) n = tlv8_put(out, (u32)n, outcap, TLV_SALT, c->srp.salt, SRP_SALT_BYTES);
        if (n < 0) return -1;
        *outlen = (u32)n;
        c->stage = 1;
        PLOG(PS " M2: B %u bytes, salt %u bytes\n", (u32)BN_BYTES, (u32)SRP_SALT_BYTES);
        return 0;
    }

    if (st == 3) {                                   /* M3 -> M4 */
        static u8 A[BN_BYTES], araw[BN_BYTES];
        u8 proof[64];
        if (c->stage != 1) return reply_error(out, outcap, outlen, PS " M3", 4, TLVERR_UNAVAILABLE, "M3 without a preceding M1 on this connection");
        int al = tlv8_get(in, inlen, TLV_PUBLIC_KEY, araw, sizeof(araw));
        int pl = tlv8_get(in, inlen, TLV_PROOF, proof, sizeof(proof));
        /* A is a big-endian integer; a controller may send it without leading zero bytes
           (about 1 in 256 values has a zero top byte). Left-pad to the 384-byte wire width
           used by u = H(PAD(A)|PAD(B)) and M1. */
        if (al < 1 || al > BN_BYTES || pl != 64) {
            PLOG(PS " M3: A %s (len %d), proof len %d\n", al < 0 ? tlv_get_err(al) : "ok", al, pl);
            pair_setup_reset(c);
            return reply_error(out, outcap, outlen, PS " M3", 4, TLVERR_AUTHENTICATION, "missing/oversized A or proof not 64 bytes");
        }
        for (int i = 0; i < BN_BYTES - al; i++) A[i] = 0;
        for (int i = 0; i < al; i++) A[BN_BYTES - al + i] = araw[i];
        PLOG(PS " M3: A %d bytes%s, proof 64 bytes\n", al, al < BN_BYTES ? " (left-padded to 384)" : "");
        long t0 = tnow();
        int ar = srp_server_set_A(&c->srp, grp, A, BN_BYTES);
        PLOG("crypto: srp premaster S (2 modexp) %ld ms\n", tnow() - t0);
        if (ar != 0) {
            pair_setup_reset(c);
            id->setup_fails++;
            return reply_error(out, outcap, outlen, PS " M3", 4, TLVERR_AUTHENTICATION, "A mod N == 0 (invalid public value)");
        }
        if (srp_server_check_M1(&c->srp, proof, (u32)pl) != 0) {
            pair_setup_reset(c);
            id->setup_fails++;
            PLOG(PS " M3: proof mismatch #%u (wrong setup code, or A hashed differently by the controller)\n", id->setup_fails);
            return reply_error(out, outcap, outlen, PS " M3", 4, TLVERR_AUTHENTICATION, "SRP proof M1 does not match");
        }
        u8 s4 = 4;
        int n = tlv8_put(out, 0, outcap, TLV_STATE, &s4, 1);
        if (n >= 0) n = tlv8_put(out, (u32)n, outcap, TLV_PROOF, c->srp.M2, 64);
        if (n < 0) return -1;
        *outlen = (u32)n;
        id->setup_fails = 0;
        if (c->transient) {
            /* transient pairing ends here: the SRP session key is the shared secret */
            for (int i = 0; i < 64; i++) c->session_key[i] = c->srp.K[i];
            wipe(&c->srp, sizeof(c->srp));
            c->stage = 3; c->transient_done = 1;
            PLOG(PS " M4: proof accepted; TRANSIENT pairing complete (no M5/M6, keys from SRP K)\n");
        } else {
            c->stage = 2;
            PLOG(PS " M4: proof accepted; expecting M5\n");
        }
        return 0;
    }

    if (st == 5) {                                   /* M5 -> M6 */
        static u8 enc[PAIR_MAX_MSG], sub[PAIR_MAX_MSG];
        u8 key[32], x[32];
        if (c->stage != 2) return reply_error(out, outcap, outlen, PS " M5", 6, TLVERR_UNAVAILABLE,
                                              c->transient ? "M5 after a transient pairing" : "M5 without accepted M3");
        int el = tlv8_get(in, inlen, TLV_ENCRYPTED, enc, sizeof(enc));
        if (el < 0) { pair_setup_reset(c); return reply_error(out, outcap, outlen, PS " M5", 6, TLVERR_AUTHENTICATION, tlv_get_err(el)); }
        hkdf_sha512(c->srp.K, 64, LBL_PS_ENC_SALT, LBL_PS_ENC_INFO, key, 32);
        int sl = open_enc(enc, (u32)el, key, "PS-Msg05", sub, sizeof(sub));
        if (sl < 0) { wipe(key, 32); pair_setup_reset(c); return reply_error(out, outcap, outlen, PS " M5", 6, TLVERR_AUTHENTICATION, "EncryptedData failed ChaCha20-Poly1305 (PS-Msg05)"); }
        u8 cid[PAIR_ID_MAX], cpk[32], csig[64];
        int il = tlv8_get(sub, (u32)sl, TLV_IDENTIFIER, cid, sizeof(cid));
        int kl = tlv8_get(sub, (u32)sl, TLV_PUBLIC_KEY, cpk, sizeof(cpk));
        int gl = tlv8_get(sub, (u32)sl, TLV_SIGNATURE, csig, sizeof(csig));
        PLOG(PS " M5: inner TLV id=%d pk=%d sig=%d bytes\n", il, kl, gl);
        if (il <= 0 || kl != 32 || gl != 64) { wipe(key, 32); pair_setup_reset(c); return reply_error(out, outcap, outlen, PS " M5", 6, TLVERR_AUTHENTICATION, "inner TLV lengths wrong (id>0, pk 32, sig 64; id max 40)"); }
        hkdf_sha512(c->srp.K, 64, LBL_PS_CTRL_SALT, LBL_PS_CTRL_INFO, x, 32);
        if (verify3(csig, x, 32, cid, (u32)il, cpk, 32, cpk) != 0) {
            wipe(key, 32); wipe(x, 32); pair_setup_reset(c);
            return reply_error(out, outcap, outlen, PS " M5", 6, TLVERR_AUTHENTICATION, "controller signature invalid");
        }
        for (int i = 0; i < 32; i++) id->peer_pk[i] = cpk[i];
        id->peer_idlen = (u32)il;
        for (int i = 0; i < il; i++) id->peer_id[i] = cid[i];
        id->peer_valid = 1;
        id->setup_fails = 0;

        /* M6: sealed {Identifier, PublicKey, Signature} */
        u8 sig[64];
        hkdf_sha512(c->srp.K, 64, LBL_PS_ACC_SALT, LBL_PS_ACC_INFO, x, 32);
        if (sign3(sig, x, 32, id->id, id->idlen, id->pk, 32, id->sk) != 0) { wipe(key, 32); return -1; }
        int n = tlv8_put(sub, 0, sizeof(sub), TLV_IDENTIFIER, id->id, id->idlen);
        if (n >= 0) n = tlv8_put(sub, (u32)n, sizeof(sub), TLV_PUBLIC_KEY, id->pk, 32);
        if (n >= 0) n = tlv8_put(sub, (u32)n, sizeof(sub), TLV_SIGNATURE, sig, 64);
        if (n < 0) { wipe(key, 32); return -1; }
        u8 s6 = 6;
        int o = tlv8_put(out, 0, outcap, TLV_STATE, &s6, 1);
        if (o >= 0) o = seal_into(out, (u32)o, outcap, TLV_ENCRYPTED, key, "PS-Msg06", sub, (u32)n);
        wipe(key, 32); wipe(x, 32);
        if (o < 0) return -1;
        *outlen = (u32)o;
        c->stage = 3; c->done = 1;
        wipe(&c->srp, sizeof(c->srp));
        PLOG(PS " M6: controller %.*s stored; pairing complete\n", il, (const char *)cid);
        return 0;
    }
    return reply_error(out, outcap, outlen, PS, (u8)(st + 1), TLVERR_UNAVAILABLE, "unexpected State value");
}

/* ================= pair-verify ================= */

#define PV "pair-verify"

int pair_verify_step(pair_verify_ctx *c, pair_identity *id,
                     const u8 *in, u32 inlen, u8 *out, u32 outcap, u32 *outlen)
{
    u8 st;
    int sr = tlv8_get(in, inlen, TLV_STATE, &st, 1);
    if (sr != 1) { PLOG(PV ": request without a 1-byte State TLV (%s, body %u bytes) - dropping\n", tlv_get_err(sr), inlen); return -1; }

    if (st == 1) {                                   /* M1 -> M2 */
        u8 cpk[32];
        int kr = tlv8_get(in, inlen, TLV_PUBLIC_KEY, cpk, sizeof(cpk));
        if (kr != 32) { PLOG(PV " M1: PublicKey %s (len %d, want 32) - dropping\n", tlv_get_err(kr), kr); return -1; }
        PLOG(PV " M1: controller ephemeral %02x%02x%02x%02x..., controller %s\n", cpk[0], cpk[1], cpk[2], cpk[3],
             id->peer_valid ? "known" : "NOT PAIRED YET (M3 will fail; pair-setup first)");
        pair_verify_reset(c);
        if (pair_random(c->acc_eph_sk, 32)) return reply_error(out, outcap, outlen, PV " M1", 2, TLVERR_UNAVAILABLE, "no randomness");
        long t0 = tnow();
        x25519_base(c->acc_eph_pk, c->acc_eph_sk);
        for (int i = 0; i < 32; i++) c->cli_eph_pk[i] = cpk[i];
        x25519(c->shared, c->acc_eph_sk, c->cli_eph_pk);
        PLOG("crypto: x25519 keypair + shared %ld ms\n", tnow() - t0);
        u8 any = 0;
        for (int i = 0; i < 32; i++) any |= c->shared[i];
        if (!any) return reply_error(out, outcap, outlen, PV " M1", 2, TLVERR_AUTHENTICATION, "low-order controller point");
        hkdf_sha512(c->shared, 32, LBL_PV_ENC_SALT, LBL_PV_ENC_INFO, c->enc_key, 32);

        u8 sig[64];
        static u8 sub[256];
        if (sign3(sig, c->acc_eph_pk, 32, id->id, id->idlen, c->cli_eph_pk, 32, id->sk) != 0) return -1;
        int n = tlv8_put(sub, 0, sizeof(sub), TLV_IDENTIFIER, id->id, id->idlen);
        if (n >= 0) n = tlv8_put(sub, (u32)n, sizeof(sub), TLV_SIGNATURE, sig, 64);
        if (n < 0) return -1;
        u8 s2 = 2;
        int o = tlv8_put(out, 0, outcap, TLV_STATE, &s2, 1);
        if (o >= 0) o = tlv8_put(out, (u32)o, outcap, TLV_PUBLIC_KEY, c->acc_eph_pk, 32);
        if (o >= 0) o = seal_into(out, (u32)o, outcap, TLV_ENCRYPTED, c->enc_key, "PV-Msg02", sub, (u32)n);
        if (o < 0) return -1;
        *outlen = (u32)o;
        c->stage = 1;
        return 0;
    }

    if (st == 3) {                                   /* M3 -> M4 */
        static u8 enc[256], sub[256];
        if (c->stage != 1) return reply_error(out, outcap, outlen, PV " M3", 4, TLVERR_UNAVAILABLE, "M3 without M1 on this connection");
        int el = tlv8_get(in, inlen, TLV_ENCRYPTED, enc, sizeof(enc));
        if (el < 0) { pair_verify_reset(c); return reply_error(out, outcap, outlen, PV " M3", 4, TLVERR_AUTHENTICATION, tlv_get_err(el)); }
        int sl = open_enc(enc, (u32)el, c->enc_key, "PV-Msg03", sub, sizeof(sub));
        if (sl < 0) {
            pair_verify_reset(c);
            return reply_error(out, outcap, outlen, PV " M3", 4, TLVERR_AUTHENTICATION,
                               "EncryptedData failed ChaCha20-Poly1305 (PV-Msg03): verify-key HKDF labels differ from the phone's?");
        }
        u8 cid[PAIR_ID_MAX], csig[64];
        int il = tlv8_get(sub, (u32)sl, TLV_IDENTIFIER, cid, sizeof(cid));
        int gl = tlv8_get(sub, (u32)sl, TLV_SIGNATURE, csig, sizeof(csig));
        PLOG(PV " M3: inner id=%d sig=%d bytes\n", il, gl);
        if (il <= 0 || gl != 64) { pair_verify_reset(c); return reply_error(out, outcap, outlen, PV " M3", 4, TLVERR_AUTHENTICATION, "inner TLV lengths wrong"); }
        if (!id->peer_valid) { pair_verify_reset(c); return reply_error(out, outcap, outlen, PV " M3", 4, TLVERR_AUTHENTICATION, "no paired controller stored"); }
        u32 diff = (u32)il ^ id->peer_idlen;
        for (int i = 0; i < il && i < PAIR_ID_MAX; i++) diff |= (u32)(cid[i] ^ id->peer_id[i]);
        if (diff) {
            PLOG(PV " M3: controller id %.*s is not the stored %.*s\n", il, (const char *)cid, (int)id->peer_idlen, (const char *)id->peer_id);
            pair_verify_reset(c); return reply_error(out, outcap, outlen, PV " M3", 4, TLVERR_AUTHENTICATION, "unknown controller identifier");
        }
        if (verify3(csig, c->cli_eph_pk, 32, cid, (u32)il, c->acc_eph_pk, 32, id->peer_pk) != 0) {
            pair_verify_reset(c); return reply_error(out, outcap, outlen, PV " M3", 4, TLVERR_AUTHENTICATION, "controller signature invalid");
        }
        u8 s4 = 4;
        int o = tlv8_put(out, 0, outcap, TLV_STATE, &s4, 1);
        if (o < 0) return -1;
        *outlen = (u32)o;
        c->stage = 2; c->verified = 1;
        PLOG(PV " M4: controller verified\n");
        return 0;
    }
    return reply_error(out, outcap, outlen, PV, (u8)(st + 1), TLVERR_UNAVAILABLE, "unexpected State value");
}

/* ================= session framing ================= */

void pair_session_start_secret(pair_session *s, const u8 *secret, u32 len)
{
    hkdf_sha512(secret, len, LBL_CTL_SALT, LBL_CTL_WRITE, s->rd_key, 32);
    hkdf_sha512(secret, len, LBL_CTL_SALT, LBL_CTL_READ, s->wr_key, 32);
    s->rd_ctr = 0; s->wr_ctr = 0;
}

void pair_session_start(pair_session *s, const pair_verify_ctx *v)
{
    pair_session_start_secret(s, v->shared, 32);
}

void pair_derive_key(const u8 *secret, u32 slen, const char *salt, const char *info, u8 out[32])
{
    u32 sl = 0, il = 0;
    while (salt[sl]) sl++;
    while (info[il]) il++;
    hkdf_sha512(secret, slen, (const u8 *)salt, sl, (const u8 *)info, il, out, 32);
}

static void frame_nonce(u8 nonce[12], u64 ctr)
{
    for (int i = 0; i < 4; i++) nonce[i] = 0;
    for (int i = 0; i < 8; i++) nonce[4 + i] = (u8)(ctr >> (8 * i));
}

int pair_frame_seal(pair_session *s, const u8 *pt, u32 ptlen, u8 *out, u32 outcap)
{
    u8 nonce[12], aad[2];
    if (ptlen > PAIR_FRAME_MAX || ptlen + 18 > outcap) return -1;
    aad[0] = (u8)ptlen; aad[1] = (u8)(ptlen >> 8);
    out[0] = aad[0]; out[1] = aad[1];
    frame_nonce(nonce, s->wr_ctr++);
    chacha20poly1305_seal(s->wr_key, nonce, aad, 2, pt, ptlen, out + 2, out + 2 + ptlen);
    return (int)(ptlen + 18);
}

int pair_frame_open(pair_session *s, const u8 *in, u32 inlen,
                    u8 *out, u32 outcap, u32 *ptlen, u32 *consumed)
{
    u8 nonce[12];
    if (inlen < 2) return 0;
    u32 len = (u32)in[0] | ((u32)in[1] << 8);
    if (len > PAIR_FRAME_MAX || len > outcap) {
        PLOG("frame: declared length %u exceeds %u - not a ChaCha frame (plaintext after verify?)\n", len, (u32)PAIR_FRAME_MAX);
        return -1;
    }
    if (inlen < len + 18) return 0;
    frame_nonce(nonce, s->rd_ctr);
    if (chacha20poly1305_open(s->rd_key, nonce, in, 2, in + 2, len, in + 2 + len, out) != 0) {
        PLOG("frame: #%u (len %u) failed authentication (wrong Control-* key direction or counter)\n", (u32)s->rd_ctr, len);
        return -1;
    }
    s->rd_ctr++;
    *ptlen = len; *consumed = len + 18;
    return 1;
}
