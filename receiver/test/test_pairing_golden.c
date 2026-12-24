/* Golden-transcript test of the pairing layer. test/gen_vectors.py plays the
 * controller (iPhone) with python/OpenSSL primitives and fixed randomness;
 * this test feeds those exact messages to the accessory implementation and
 * requires BYTE-IDENTICAL replies (Ed25519 and ChaCha20-Poly1305 are
 * deterministic), then exercises the encrypted framing and the failure paths.
 * Caveat: this proves self-consistency with an independent implementation of
 * the HAP pairing description, not interoperability with a real iPhone. */
#include "t.h"
#include "vectors_gen.h"
#include "pairing.h"

static u8 g_rng[256]; static u32 g_rng_len, g_rng_pos;
static int test_rng(u8 *out, u32 n)
{
    if (g_rng_pos + n > g_rng_len) return -1;
    memcpy(out, g_rng + g_rng_pos, n); g_rng_pos += n; return 0;
}
static void rng_load(void)
{
    g_rng_len = 0; g_rng_pos = 0;
    memcpy(g_rng + g_rng_len, PAIR_PS_SALT, 16); g_rng_len += 16;
    memcpy(g_rng + g_rng_len, PAIR_PS_B, 32); g_rng_len += 32;
    memcpy(g_rng + g_rng_len, PV_ACC_EPH_SK, 32); g_rng_len += 32;
}

#define STEP(fn, ctx, ...) fn(ctx, __VA_ARGS__)

int main(void)
{
    static srp_group grp;
    static pair_identity id;
    static pair_setup_ctx ps;
    static pair_verify_ctx pv;
    static pair_session sess;
    u8 out[PAIR_MAX_MSG]; u32 on;

    srp_group_init(&grp);
    pair_set_rng(test_rng);
    rng_load();
    pair_identity_init(&id, PAIR_ACC_SEED, PAIR_ACC_ID, sizeof(PAIR_ACC_ID), SRP_CODE);
    T_EQ(id.pk, PAIR_ACC_PK, 32, "accessory LTPK");

    /* ---- pair-setup M1..M6 ---- */
    pair_setup_reset(&ps);
    T_OK(pair_setup_step(&ps, &id, &grp, PS_M1, sizeof(PS_M1), out, sizeof(out), &on) == 0, "M1 step");
    T_OK(on == sizeof(PS_M2), "M2 length %u != %u", on, (unsigned)sizeof(PS_M2));
    T_EQ(out, PS_M2, sizeof(PS_M2), "M2 bytes");
    T_OK(pair_setup_step(&ps, &id, &grp, PS_M3, sizeof(PS_M3), out, sizeof(out), &on) == 0, "M3 step");
    T_OK(on == sizeof(PS_M4), "M4 length"); T_EQ(out, PS_M4, sizeof(PS_M4), "M4 bytes");
    T_EQ(ps.srp.K, PS_K, 64, "SRP session key");
    T_OK(pair_setup_step(&ps, &id, &grp, PS_M5, sizeof(PS_M5), out, sizeof(out), &on) == 0, "M5 step");
    T_OK(on == sizeof(PS_M6), "M6 length %u != %u", on, (unsigned)sizeof(PS_M6));
    T_EQ(out, PS_M6, sizeof(PS_M6), "M6 bytes");
    T_OK(id.peer_valid && id.peer_idlen == sizeof(PAIR_CTL_ID), "controller identity stored");
    T_EQ(id.peer_pk, PAIR_CTL_PK, 32, "controller LTPK stored");

    /* ---- pair-verify M1..M4 ---- */
    pair_verify_reset(&pv);
    T_OK(pair_verify_step(&pv, &id, PV_M1, sizeof(PV_M1), out, sizeof(out), &on) == 0, "verify M1");
    T_OK(on == sizeof(PV_M2), "verify M2 length"); T_EQ(out, PV_M2, sizeof(PV_M2), "verify M2 bytes");
    T_OK(pair_verify_step(&pv, &id, PV_M3, sizeof(PV_M3), out, sizeof(out), &on) == 0, "verify M3");
    T_OK(on == sizeof(PV_M4), "verify M4 length"); T_EQ(out, PV_M4, sizeof(PV_M4), "verify M4 bytes");
    T_OK(pv.verified, "verified flag");

    /* ---- session framing ---- */
    pair_session_start(&sess, &pv);
    T_EQ(sess.rd_key, SESS_C2A, 32, "controller->accessory key");
    T_EQ(sess.wr_key, SESS_A2C, 32, "accessory->controller key");
    {
        u8 pt[256]; u32 ptl, used;
        T_OK(pair_frame_open(&sess, SESS_REQ_FRAME, sizeof(SESS_REQ_FRAME), pt, sizeof(pt), &ptl, &used) == 1, "open frame 0");
        T_OK(ptl == sizeof(SESS_REQ) && used == sizeof(SESS_REQ_FRAME), "frame 0 lengths");
        T_EQ(pt, SESS_REQ, sizeof(SESS_REQ), "frame 0 plaintext");
        /* replay of frame 0 must fail (counter advanced) */
        T_OK(pair_frame_open(&sess, SESS_REQ_FRAME, sizeof(SESS_REQ_FRAME), pt, sizeof(pt), &ptl, &used) < 0, "replayed frame accepted");
        T_OK(pair_frame_open(&sess, SESS_REQ_FRAME2, sizeof(SESS_REQ_FRAME2), pt, sizeof(pt), &ptl, &used) == 1, "open frame 1");
        /* partial frame -> need more data */
        T_OK(pair_frame_open(&sess, SESS_REQ_FRAME2, sizeof(SESS_REQ_FRAME2) - 1, pt, sizeof(pt), &ptl, &used) == 0, "partial frame");
        u8 fr[256];
        int fl = pair_frame_seal(&sess, SESS_RESP, sizeof(SESS_RESP), fr, sizeof(fr));
        T_OK(fl == (int)sizeof(SESS_RESP_FRAME), "seal length");
        T_EQ(fr, SESS_RESP_FRAME, sizeof(SESS_RESP_FRAME), "sealed frame bytes");
    }

    /* ---- failure paths ---- */
    {   /* wrong PIN: M3 carrying a proof computed from another password */
        static pair_identity id2; static pair_setup_ctx ps2;
        rng_load(); pair_identity_init(&id2, PAIR_ACC_SEED, PAIR_ACC_ID, sizeof(PAIR_ACC_ID), SRP_CODE);
        pair_setup_reset(&ps2);
        pair_setup_step(&ps2, &id2, &grp, PS_M1, sizeof(PS_M1), out, sizeof(out), &on);
        T_OK(pair_setup_step(&ps2, &id2, &grp, PS_M3_BADPIN, sizeof(PS_M3_BADPIN), out, sizeof(out), &on) == 0, "bad pin step");
        u8 st = 0, er = 0;
        tlv8_get(out, on, TLV_STATE, &st, 1); tlv8_get(out, on, TLV_ERROR, &er, 1);
        T_OK(st == 4 && er == TLVERR_AUTHENTICATION, "bad PIN not rejected with state 4 / error 2");
        T_OK(ps2.stage == 0 && !id2.peer_valid, "state not reset after bad PIN");
        /* M5 out of order */
        T_OK(pair_setup_step(&ps2, &id2, &grp, PS_M5, sizeof(PS_M5), out, sizeof(out), &on) == 0, "M5 out of order step");
        tlv8_get(out, on, TLV_ERROR, &er, 1);
        T_OK(er == TLVERR_UNAVAILABLE, "out-of-order M5 accepted");
        T_OK(pair_setup_step(&ps2, &id2, &grp, (const u8 *)"\x01\x01", 2, out, sizeof(out), &on) < 0, "request without State accepted");
    }
    {   /* pair-verify with no stored controller key (never paired) */
        static pair_identity id3; static pair_verify_ctx pv3;
        rng_load(); g_rng_pos = 48;
        pair_identity_init(&id3, PAIR_ACC_SEED, PAIR_ACC_ID, sizeof(PAIR_ACC_ID), SRP_CODE);
        pair_verify_reset(&pv3);
        pair_verify_step(&pv3, &id3, PV_M1, sizeof(PV_M1), out, sizeof(out), &on);
        T_OK(pair_verify_step(&pv3, &id3, PV_M3, sizeof(PV_M3), out, sizeof(out), &on) == 0, "unpaired verify step");
        u8 er = 0; tlv8_get(out, on, TLV_ERROR, &er, 1);
        T_OK(er == TLVERR_AUTHENTICATION && !pv3.verified, "unpaired controller verified");
    }
    {   /* tampered M3 ciphertext */
        static pair_verify_ctx pv4; u8 bad[sizeof(PV_M3)];
        rng_load(); g_rng_pos = 48;
        pair_verify_reset(&pv4);
        pair_verify_step(&pv4, &id, PV_M1, sizeof(PV_M1), out, sizeof(out), &on);
        memcpy(bad, PV_M3, sizeof(bad)); bad[sizeof(bad) - 5] ^= 1;
        T_OK(pair_verify_step(&pv4, &id, bad, sizeof(bad), out, sizeof(out), &on) == 0, "tampered M3 step");
        u8 er = 0; tlv8_get(out, on, TLV_ERROR, &er, 1);
        T_OK(er == TLVERR_AUTHENTICATION && !pv4.verified, "tampered M3 verified");
    }
    {   /* no RNG available -> refuse, never fall back to something predictable */
        static pair_setup_ctx ps5; static pair_identity id5;
        pair_set_rng(0);
        pair_identity_init(&id5, PAIR_ACC_SEED, PAIR_ACC_ID, sizeof(PAIR_ACC_ID), SRP_CODE);
        pair_setup_reset(&ps5);
        T_OK(pair_setup_step(&ps5, &id5, &grp, PS_M1, sizeof(PS_M1), out, sizeof(out), &on) == 0, "no-rng step");
        u8 er = 0; tlv8_get(out, on, TLV_ERROR, &er, 1);
        T_OK(er == TLVERR_UNAVAILABLE, "pair-setup ran without an RNG");
        pair_set_rng(test_rng);
    }
    {   /* lockout after 10 consecutive bad proofs, even across fresh connections */
        static pair_identity id6; static pair_setup_ctx ps6;
        pair_identity_init(&id6, PAIR_ACC_SEED, PAIR_ACC_ID, sizeof(PAIR_ACC_ID), SRP_CODE);
        u8 er = 0; u32 n;
        for (int i = 0; i < 10; i++) {
            rng_load(); pair_setup_reset(&ps6);
            pair_setup_step(&ps6, &id6, &grp, PS_M1, sizeof(PS_M1), out, sizeof(out), &n);
            pair_setup_step(&ps6, &id6, &grp, PS_M3_BADPIN, sizeof(PS_M3_BADPIN), out, sizeof(out), &n);
        }
        T_OK(id6.setup_fails == 10, "fail counter %u", id6.setup_fails);
        rng_load(); pair_setup_reset(&ps6);
        pair_setup_step(&ps6, &id6, &grp, PS_M1, sizeof(PS_M1), out, sizeof(out), &n);
        tlv8_get(out, n, TLV_ERROR, &er, 1);
        T_OK(er == TLVERR_MAX_TRIES, "no lockout after 10 failures");
    }
    /* TLV8 fragmentation round trip (384-byte value) */
    {
        u8 buf[600], back[400];
        int n = tlv8_put(buf, 0, sizeof(buf), TLV_PUBLIC_KEY, SRP_A_PUB, 384);
        T_OK(n == 384 + 4, "tlv fragment length %d", n);
        T_OK(tlv8_get(buf, (u32)n, TLV_PUBLIC_KEY, back, sizeof(back)) == 384, "tlv get 384");
        T_EQ(back, SRP_A_PUB, 384, "tlv reassembly");
        T_OK(tlv8_get(buf, (u32)n - 1, TLV_PUBLIC_KEY, back, sizeof(back)) == -2, "truncated tlv accepted");
        T_OK(tlv8_get(buf, (u32)n, TLV_PUBLIC_KEY, back, 100) == -3, "tlv overflow not detected");
    }
    return t_done("test_pairing_golden");
}
