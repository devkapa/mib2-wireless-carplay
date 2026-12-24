/* bn3072.h - fixed-width 3072-bit modular arithmetic for SRP-3072.
 * Montgomery multiplication on 32-bit limbs; no malloc; byte-level I/O only
 * (alignment safe). The modulus is public (RFC 3526 group 15), the exponents
 * are private, so the windowed exponentiation selects table entries with a
 * full-table masked scan instead of an indexed load. */
#ifndef BN3072_H
#define BN3072_H
#include "crypto_wcar.h"

#define BN_LIMBS 96
#define BN_BYTES 384

typedef struct { u32 w[BN_LIMBS]; } bn;

typedef struct {
    bn n;        /* modulus (odd) */
    bn r2;       /* 2^(2*32*BN_LIMBS) mod n */
    u32 n0inv;   /* -n^-1 mod 2^32 */
} bn_mont;

void bn_zero(bn *r);
void bn_set_u32(bn *r, u32 v);
int  bn_from_bytes(bn *r, const u8 *be, u32 len);   /* 0 ok, -1 if len>384 */
void bn_to_bytes(u8 out[BN_BYTES], const bn *a);    /* big endian, zero padded */
u32  bn_to_bytes_min(u8 out[BN_BYTES], const bn *a);/* minimal length (>=1) */
int  bn_cmp(const bn *a, const bn *b);
int  bn_is_zero(const bn *a);

/* modulus context; n must be odd. */
void bn_mont_init(bn_mont *m, const bn *n);

/* r = a*b mod n  (a,b < n) */
void bn_modmul(bn *r, const bn *a, const bn *b, const bn_mont *m);
/* r = a+b mod n, r = a-b mod n  (a,b < n) */
void bn_modadd(bn *r, const bn *a, const bn *b, const bn_mont *m);
void bn_modsub(bn *r, const bn *a, const bn *b, const bn_mont *m);
/* r = base^exp mod n; exp is big-endian bytes of any length */
void bn_modexp(bn *r, const bn *base, const u8 *exp, u32 explen, const bn_mont *m);
/* r = a*b (plain integer product); returns -1 if it does not fit in 3072 bits */
int  bn_mul_int(bn *r, const bn *a, const bn *b);
/* r = a+b (plain integer); returns -1 on overflow */
int  bn_add_int(bn *r, const bn *a, const bn *b);

#endif
