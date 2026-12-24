/* sha256_min.h -- minimal self-contained SHA-256 (FIPS 180-4) used by the btstack hash gate.
 *
 * Factored out of btiap.c so the SHIPPING routine is exercised by a host known-answer test
 * (test/sha_kat.c) instead of only ever running inside an ARM process. A length-dependent bug
 * here (see the digest note) would otherwise be invisible until the car.
 *
 * Requires: a prior declaration of memcpy (btiap.c declares it extern; the host KAT includes
 * <string.h>). Pulls in stdint/stddef for the fixed-width types and size_t.
 */
#ifndef SHA256_MIN_H
#define SHA256_MIN_H

#include <stdint.h>
#include <stddef.h>

struct sha256 { uint32_t h[8]; uint64_t bits; uint8_t buf[64]; unsigned len; };
static const uint32_t K256[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};
#define ROR(x,n) (((x) >> (n)) | ((x) << (32 - (n))))
static void sha256_init(struct sha256 *c)
{
    static const uint32_t H0[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    for (int i = 0; i < 8; i++) c->h[i] = H0[i];
    c->bits = 0; c->len = 0;
}
static void sha256_block(struct sha256 *c, const uint8_t *p)
{
    uint32_t w[64], a, b, cc, d, e, f, g, h, t1, t2;
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[4*i] << 24) | ((uint32_t)p[4*i+1] << 16) | ((uint32_t)p[4*i+2] << 8) | p[4*i+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i-15],7) ^ ROR(w[i-15],18) ^ (w[i-15] >> 3);
        uint32_t s1 = ROR(w[i-2],17) ^ ROR(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    a=c->h[0]; b=c->h[1]; cc=c->h[2]; d=c->h[3]; e=c->h[4]; f=c->h[5]; g=c->h[6]; h=c->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR(e,6) ^ ROR(e,11) ^ ROR(e,25);
        uint32_t ch = (e & f) ^ (~e & g);
        t1 = h + S1 + ch + K256[i] + w[i];
        uint32_t S0 = ROR(a,2) ^ ROR(a,13) ^ ROR(a,22);
        uint32_t mj = (a & b) ^ (a & cc) ^ (b & cc);
        t2 = S0 + mj;
        h=g; g=f; f=e; e=d+t1; d=cc; cc=b; b=a; a=t1+t2;
    }
    c->h[0]+=a; c->h[1]+=b; c->h[2]+=cc; c->h[3]+=d; c->h[4]+=e; c->h[5]+=f; c->h[6]+=g; c->h[7]+=h;
}
static void sha256_absorb(struct sha256 *c, const uint8_t *p, size_t n)
{
    c->bits += n;
    while (n) {
        unsigned take = 64 - c->len; if (take > n) take = (unsigned)n;
        memcpy(c->buf + c->len, p, take);
        c->len += take; p += take; n -= take;
        if (c->len == 64) { sha256_block(c, c->buf); c->len = 0; }
    }
}
static void sha256_digest(struct sha256 *c, uint8_t out[32])
{
    uint64_t bits = c->bits << 3;              /* c->bits already counts every byte absorbed
                                                  (including the c->len still buffered); adding
                                                  c->len again double-counted the final partial
                                                  block and broke the hash for any length %64!=0 */
    uint8_t pad = 0x80, z = 0;
    sha256_absorb(c, &pad, 1);
    while (c->len != 56) sha256_absorb(c, &z, 1);
    uint8_t l[8];
    for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_absorb(c, l, 8);
    for (int i = 0; i < 8; i++) {
        out[4*i+0] = (uint8_t)(c->h[i] >> 24); out[4*i+1] = (uint8_t)(c->h[i] >> 16);
        out[4*i+2] = (uint8_t)(c->h[i] >> 8);  out[4*i+3] = (uint8_t)(c->h[i]);
    }
}

#endif /* SHA256_MIN_H */
