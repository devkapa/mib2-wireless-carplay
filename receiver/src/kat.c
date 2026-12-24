#include "plat.h"
#include "crypto_wcar.h"
#include "bn3072.h"
#include "kat_vectors.h"
#include "kat.h"

static int chk(const char *name, int ok)
{
    wlog("KAT %-22s %s\n", name, ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

int wcar_kat_run(void)
{
    int fails = 0;
    u8 b[64], sig[64], sk[64], pk[32];

    sha512((const u8 *)"abc", 3, b);
    fails += chk("sha512(abc)", memcmp(b, KAT_SHA512_ABC, 64) == 0);

    {
        u8 okm[42];
        hkdf_sha512(KAT_HK_IKM, sizeof(KAT_HK_IKM), KAT_HK_SALT, sizeof(KAT_HK_SALT), KAT_HK_INFO, sizeof(KAT_HK_INFO), okm, 42);
        fails += chk("hkdf-sha512", memcmp(okm, KAT_HK_OKM, 42) == 0);
    }
    {
        u8 ct[sizeof(KAT_AE_PT)], tag[16], pt[sizeof(KAT_AE_PT)];
        chacha20poly1305_seal(KAT_AE_KEY, KAT_AE_NONCE, KAT_AE_AAD, sizeof(KAT_AE_AAD), KAT_AE_PT, sizeof(KAT_AE_PT), ct, tag);
        int ok = memcmp(ct, KAT_AE_CT, sizeof(ct)) == 0 && memcmp(tag, KAT_AE_TAG, 16) == 0;
        fails += chk("chacha20poly1305 seal", ok);
        int r = chacha20poly1305_open(KAT_AE_KEY, KAT_AE_NONCE, KAT_AE_AAD, sizeof(KAT_AE_AAD), KAT_AE_CT, sizeof(KAT_AE_CT), KAT_AE_TAG, pt);
        fails += chk("chacha20poly1305 open", r == 0 && memcmp(pt, KAT_AE_PT, sizeof(pt)) == 0);
        u8 bad[16]; memcpy(bad, KAT_AE_TAG, 16); bad[0] ^= 1;
        fails += chk("aead rejects bad tag", chacha20poly1305_open(KAT_AE_KEY, KAT_AE_NONCE, KAT_AE_AAD, sizeof(KAT_AE_AAD), KAT_AE_CT, sizeof(KAT_AE_CT), bad, pt) != 0);
    }
    {
        u8 pa[32], pb[32], sh[32];
        x25519_base(pa, KAT_X_A);
        fails += chk("x25519 public", memcmp(pa, KAT_X_PUBA, 32) == 0);
        x25519(sh, KAT_X_A, KAT_X_PUBB);
        (void)pb;
        fails += chk("x25519 shared (7748)", memcmp(sh, KAT_X_SHARED, 32) == 0);
    }
    ed25519_keypair(pk, sk, KAT_ED_SEED);
    fails += chk("ed25519 pk (8032 t1)", memcmp(pk, KAT_ED_PK, 32) == 0);
    ed25519_sign(sig, (const u8 *)"", 0, sk);
    fails += chk("ed25519 sign", memcmp(sig, KAT_ED_SIG, 64) == 0);
    fails += chk("ed25519 verify", ed25519_verify(KAT_ED_SIG, (const u8 *)"", 0, KAT_ED_PK) == 0);
    {
        u8 bs[64]; memcpy(bs, KAT_ED_SIG, 64); bs[5] ^= 8;
        fails += chk("ed25519 rejects forged", ed25519_verify(bs, (const u8 *)"", 0, KAT_ED_PK) != 0);
    }
    /* 3072-bit modexp against python pow() on the RFC 3526 prime */
    {
        static bn n, g, r; static bn_mont m; u8 out[384];
        bn_from_bytes(&n, KAT_BN_N, 384);
        bn_mont_init(&m, &n);
        bn_set_u32(&g, 5);
        bn_modexp(&r, &g, KAT_BN_EXP, 64, &m);
        bn_to_bytes(out, &r);
        fails += chk("bn3072 modexp (RFC3526)", memcmp(out, KAT_BN_WANT, 384) == 0);
    }
    return fails;
}
