/* crypto_wcar.h - public interface of the vendored wireless-CarPlay crypto.
 * All implementations follow the public RFCs; correctness is proven by the
 * RFC test vectors in selftest_wcar.c (run natively and on-unit). */
#ifndef CRYPTO_WCAR_H
#define CRYPTO_WCAR_H

typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long long u64;

/* SHA-512 (FIPS 180-4) */
void sha512(const u8 *m, u32 mlen, u8 out[64]);

/* HMAC-SHA-512 (RFC 2104) and HKDF-SHA-512 (RFC 5869) */
void hmac_sha512(const u8 *key, u32 keylen, const u8 *m, u32 mlen, u8 out[64]);
void hkdf_sha512(const u8 *ikm, u32 ikmlen, const u8 *salt, u32 saltlen,
                 const u8 *info, u32 infolen, u8 *okm, u32 okmlen);

/* ChaCha20 (RFC 8439), Poly1305, and the ChaCha20-Poly1305 AEAD */
void chacha20_block(const u8 key[32], u32 counter, const u8 nonce[12], u8 out[64]);
void chacha20_xor(const u8 key[32], u32 counter, const u8 nonce[12],
                  const u8 *in, u8 *out, u32 len);
void poly1305(const u8 key[32], const u8 *m, u32 mlen, u8 tag[16]);
int  chacha20poly1305_seal(const u8 key[32], const u8 nonce[12],
                           const u8 *aad, u32 aadlen,
                           const u8 *pt, u32 ptlen, u8 *ct, u8 tag[16]);
int  chacha20poly1305_open(const u8 key[32], const u8 nonce[12],
                           const u8 *aad, u32 aadlen,
                           const u8 *ct, u32 ctlen, const u8 tag[16], u8 *pt);

/* X25519 (RFC 7748) */
int x25519(u8 out_shared[32], const u8 scalar[32], const u8 point[32]);
void x25519_base(u8 out_public[32], const u8 scalar[32]);

/* Ed25519 (RFC 8032) */
int ed25519_keypair(u8 pk[32], u8 sk[64], const u8 seed[32]);
int ed25519_sign(u8 sig[64], const u8 *m, u32 mlen, const u8 sk[64]);
int ed25519_verify(const u8 sig[64], const u8 *m, u32 mlen, const u8 pk[32]);

/* self-test: returns 0 iff ALL RFC test vectors pass */
int wcar_crypto_selftest(void);

#endif
