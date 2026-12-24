/* ChaCha20-Poly1305 (RFC 8439, formerly 7539) offline validation, plus the
 * other primitives the pairing layer leans on (SHA-512, HKDF-SHA-512,
 * X25519). Vectors: RFC 8439 2.8.2 + generated cases from OpenSSL. */
#include "t.h"
#include "vectors_gen.h"

int main(void)
{
    int n = (int)(sizeof(AEAD_VECS) / sizeof(AEAD_VECS[0]));
    for (int i = 0; i < n; i++) {
        const struct aead_vec *v = &AEAD_VECS[i];
        static u8 ct[2048], pt[2048];
        u8 tag[16];
        chacha20poly1305_seal(v->key, v->nonce, v->aad, v->aadlen, v->pt, v->ptlen, ct, tag);
        T_EQ(ct, v->ct, v->ptlen, "aead %d ciphertext", i);
        T_EQ(tag, v->tag, 16, "aead %d tag", i);
        int r = chacha20poly1305_open(v->key, v->nonce, v->aad, v->aadlen, v->ct, v->ptlen, v->tag, pt);
        T_OK(r == 0, "aead %d open failed", i);
        T_EQ(pt, v->pt, v->ptlen, "aead %d round trip", i);
        /* tamper checks */
        u8 bad[16]; memcpy(bad, v->tag, 16); bad[15] ^= 1;
        T_OK(chacha20poly1305_open(v->key, v->nonce, v->aad, v->aadlen, v->ct, v->ptlen, bad, pt) != 0, "aead %d bad tag accepted", i);
        if (v->ptlen) {
            memcpy(ct, v->ct, v->ptlen); ct[v->ptlen / 2] ^= 0x80;
            T_OK(chacha20poly1305_open(v->key, v->nonce, v->aad, v->aadlen, ct, v->ptlen, v->tag, pt) != 0, "aead %d bad ct accepted", i);
        }
        if (v->aadlen) {
            u8 aad[32]; memcpy(aad, v->aad, v->aadlen); aad[0] ^= 1;
            T_OK(chacha20poly1305_open(v->key, v->nonce, aad, v->aadlen, v->ct, v->ptlen, v->tag, pt) != 0, "aead %d bad aad accepted", i);
        }
        u8 nonce[12]; memcpy(nonce, v->nonce, 12); nonce[11] ^= 1;
        T_OK(chacha20poly1305_open(v->key, nonce, v->aad, v->aadlen, v->ct, v->ptlen, v->tag, pt) != 0, "aead %d bad nonce accepted", i);
    }
    /* HKDF-SHA-512 (python/OpenSSL reference), 82-byte output spans 2 blocks */
    {
        u8 okm[82];
        hkdf_sha512(HKDF_IKM, sizeof(HKDF_IKM), HKDF_SALT, sizeof(HKDF_SALT), HKDF_INFO, sizeof(HKDF_INFO), okm, 82);
        T_EQ(okm, HKDF_OKM, 82, "hkdf-sha512");
    }
    /* X25519 */
    for (int i = 0; i < 4; i++) {
        const struct x_vec *v = &X_VECS[i];
        u8 pa[32], pb[32], s1[32], s2[32];
        x25519_base(pa, v->a); x25519_base(pb, v->b);
        T_EQ(pa, v->pa, 32, "x25519 pub a %d", i); T_EQ(pb, v->pb, 32, "x25519 pub b %d", i);
        x25519(s1, v->a, v->pb); x25519(s2, v->b, v->pa);
        T_EQ(s1, v->shared, 32, "x25519 shared ab %d", i); T_EQ(s2, v->shared, 32, "x25519 shared ba %d", i);
    }
    int nb = t_bulk_n(BULK_N), done_b = 0;
    t_bulk_begin();
    for (int i = 0; i < nb; i++) {
        if (t_over_budget()) { printf("X25519 bulk: time budget reached after %d cases\n", i); break; }
        done_b++;
        u8 out[32];
        x25519(out, BULK_X_SC + 32 * i, BULK_X_PT + 32 * i);
        T_EQ(out, BULK_X_RES + 32 * i, 32, "bulk x25519 %d", i);
    }
    printf("ChaCha20-Poly1305: %d vectors; HKDF-SHA512; X25519: 4 vectors + %d/%d bulk\n", n, done_b, BULK_N);
    return t_done("test_chacha20poly1305");
}
