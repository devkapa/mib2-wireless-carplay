/* crypto_wcar.c - vendored public-domain-style crypto for the wireless CarPlay
 * session layer. The unit's OpenSSL 1.0.x lacks these four families (verified
 * 2026-10-09 against its export table), so we carry compact RFC-faithful
 * implementations. Nothing here is novel cryptography; every function is
 * exercised by the RFC's own test vectors in selftest_wcar.c.
 *
 * Endianness note: portable code, byte-level loads/stores only. 64-bit math
 * compiles fine on armv7 via the compiler's __aeabi helpers. */
#include "crypto_wcar.h"
#include "sha512_constants.h"
/* minimal memfill for parity with selftest (memcmp/void-cast only) */

/* ------------------------------------------------------------------ */
/* SHA-512 (FIPS 180-4)                                               */
/* ------------------------------------------------------------------ */

static u64 rotr64(u64 x, int n) { return (x >> n) | (x << (64 - n)); }

typedef struct { u64 h[8]; u64 len; u8 buf[128]; u32 buflen; } sha512_ctx;

static void sha512_init(sha512_ctx *c)
{
    for (int i = 0; i < 8; i++) c->h[i] = SHA512_H0[i];
    c->len = 0; c->buflen = 0;
}

static void sha512_block(sha512_ctx *c, const u8 *p)
{
    u64 w[16];
    for (int i = 0; i < 16; i++)
        w[i] = ((u64)p[i*8]<<56)|((u64)p[i*8+1]<<48)|((u64)p[i*8+2]<<40)|((u64)p[i*8+3]<<32)
             | ((u64)p[i*8+4]<<24)|((u64)p[i*8+5]<<16)|((u64)p[i*8+6]<<8)|(u64)p[i*8+7];
    u64 a=c->h[0],b=c->h[1],d=c->h[3],e=c->h[4],f=c->h[5],g=c->h[6],h=c->h[7],cc=c->h[2];
    for (int i = 0; i < 80; i++) {
        u64 wi;
        if (i < 16) wi = w[i];
        else {
            u64 s0 = rotr64(w[(i+1)&15],1) ^ rotr64(w[(i+1)&15],8) ^ (w[(i+1)&15]>>7);
            u64 s1 = rotr64(w[(i+14)&15],19) ^ rotr64(w[(i+14)&15],61) ^ (w[(i+14)&15]>>6);
            wi = w[i&15] + s0 + w[(i+9)&15] + s1;
            w[i&15] = wi;
        }
        u64 S1 = rotr64(e,14) ^ rotr64(e,18) ^ rotr64(e,41);
        u64 ch = (e & f) ^ ((~e) & g);
        u64 t1 = h + S1 + ch + SHA512_K[i] + wi;
        u64 S0 = rotr64(a,28) ^ rotr64(a,34) ^ rotr64(a,39);
        u64 mj = (a & b) ^ (a & cc) ^ (b & cc);
        u64 t2 = S0 + mj;
        h=g; g=f; f=e; e=d+t1; d=cc; cc=b; b=a; a=t1+t2;
    }
    c->h[0]+=a; c->h[1]+=b; c->h[2]+=cc; c->h[3]+=d; c->h[4]+=e; c->h[5]+=f; c->h[6]+=g; c->h[7]+=h;
}

static void sha512_update(sha512_ctx *c, const u8 *m, u32 n)
{
    c->len += n;
    while (n) {
        u32 take = 128 - c->buflen; if (take > n) take = n;
        for (u32 i = 0; i < take; i++) c->buf[c->buflen + i] = m[i];
        c->buflen += take; m += take; n -= take;
        if (c->buflen == 128) { sha512_block(c, c->buf); c->buflen = 0; }
    }
}

static void sha512_final(sha512_ctx *c, u8 out[64])
{
    u64 bits = c->len << 3;
    u8 pad = 0x80;
    sha512_update(c, &pad, 1);
    u8 z = 0;
    while (c->buflen != 112) sha512_update(c, &z, 1);
    u8 lenb[16];
    for (int i = 0; i < 8; i++) lenb[i] = 0; /* high 64 bits of length unused here */
    for (int i = 15; i >= 8; i--) { lenb[i] = (u8)bits; bits >>= 8; }
    sha512_update(c, lenb, 16);
    for (int i = 0; i < 8; i++) {
        out[i*8]   = (u8)(c->h[i] >> 56); out[i*8+1] = (u8)(c->h[i] >> 48);
        out[i*8+2] = (u8)(c->h[i] >> 40); out[i*8+3] = (u8)(c->h[i] >> 32);
        out[i*8+4] = (u8)(c->h[i] >> 24); out[i*8+5] = (u8)(c->h[i] >> 16);
        out[i*8+6] = (u8)(c->h[i] >> 8);  out[i*8+7] = (u8)(c->h[i]);
    }
}

void sha512(const u8 *m, u32 mlen, u8 out[64])
{
    sha512_ctx c; sha512_init(&c); sha512_update(&c, m, mlen); sha512_final(&c, out);
}

/* ------------------------------------------------------------------ */
/* HMAC-SHA-512 (RFC 2104) and HKDF-SHA-512 (RFC 5869)                */
/* ------------------------------------------------------------------ */

void hmac_sha512(const u8 *key, u32 keylen, const u8 *m, u32 mlen, u8 out[64])
{
    u8 k[128]; u8 ipad[128], opad[128];
    for (u32 i = 0; i < 128; i++) k[i] = 0;
    if (keylen > 128) sha512(key, keylen, k);
    else for (u32 i = 0; i < keylen; i++) k[i] = key[i];
    for (int i = 0; i < 128; i++) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5c; }
    u8 inner[64];
    sha512_ctx c;
    sha512_init(&c); sha512_update(&c, ipad, 128); sha512_update(&c, m, mlen); sha512_final(&c, inner);
    sha512_init(&c); sha512_update(&c, opad, 128); sha512_update(&c, inner, 64); sha512_final(&c, out);
}

void hkdf_sha512(const u8 *ikm, u32 ikmlen, const u8 *salt, u32 saltlen,
                 const u8 *info, u32 infolen, u8 *okm, u32 okmlen)
{
    u8 prk[64];
    if (saltlen == 0) { u8 z = 0; hmac_sha512(&z, 0, ikm, ikmlen, prk); }
    else hmac_sha512(salt, saltlen, ikm, ikmlen, prk);
    u8 t[64]; u32 tlen = 0; u32 done = 0; u8 counter = 1;
    while (done < okmlen) {
        /* T(i) = HMAC(prk, T(i-1) | info | i) */
        sha512_ctx dummy; (void)dummy;
        /* build message manually */
        u8 msg[64 + 256 + 1];
        u32 ml = 0;
        for (u32 i = 0; i < tlen; i++) msg[ml++] = t[i];
        for (u32 i = 0; i < infolen && ml < sizeof(msg) - 1; i++) msg[ml++] = info[i];
        msg[ml++] = counter++;
        hmac_sha512(prk, 64, msg, ml, t);
        tlen = 64;
        u32 take = okmlen - done; if (take > 64) take = 64;
        for (u32 i = 0; i < take; i++) okm[done + i] = t[i];
        done += take;
    }
}

/* ------------------------------------------------------------------ */
/* ChaCha20 (RFC 8439 section 2)                                      */
/* ------------------------------------------------------------------ */

static void qr(u32 *a, u32 *b, u32 *c, u32 *d)
{
    *a += *b; *d ^= *a; *d = (*d << 16) | (*d >> 16);
    *c += *d; *b ^= *c; *b = (*b << 12) | (*b >> 20);
    *a += *b; *d ^= *a; *d = (*d << 8)  | (*d >> 24);
    *c += *d; *b ^= *c; *b = (*b << 7)  | (*b >> 25);
}

void chacha20_block(const u8 key[32], u32 counter, const u8 nonce[12], u8 out[64])
{
    u32 st[16];
    st[0]=0x61707865; st[1]=0x3320646e; st[2]=0x79622d32; st[3]=0x6b206574;
    for (int i = 0; i < 8; i++)
        st[4+i] = (u32)key[i*4] | ((u32)key[i*4+1]<<8) | ((u32)key[i*4+2]<<16) | ((u32)key[i*4+3]<<24);
    st[12] = counter;
    for (int i = 0; i < 3; i++)
        st[13+i] = (u32)nonce[i*4] | ((u32)nonce[i*4+1]<<8) | ((u32)nonce[i*4+2]<<16) | ((u32)nonce[i*4+3]<<24);
    u32 x[16];
    for (int i = 0; i < 16; i++) x[i] = st[i];
    for (int i = 0; i < 10; i++) {
        qr(&x[0],&x[4],&x[8],&x[12]); qr(&x[1],&x[5],&x[9],&x[13]);
        qr(&x[2],&x[6],&x[10],&x[14]); qr(&x[3],&x[7],&x[11],&x[15]);
        qr(&x[0],&x[5],&x[10],&x[15]); qr(&x[1],&x[6],&x[11],&x[12]);
        qr(&x[2],&x[7],&x[8],&x[13]);  qr(&x[3],&x[4],&x[9],&x[14]);
    }
    for (int i = 0; i < 16; i++) x[i] += st[i];
    for (int i = 0; i < 16; i++) {
        out[i*4]   = (u8)x[i];       out[i*4+1] = (u8)(x[i]>>8);
        out[i*4+2] = (u8)(x[i]>>16); out[i*4+3] = (u8)(x[i]>>24);
    }
}

void chacha20_xor(const u8 key[32], u32 counter, const u8 nonce[12],
                  const u8 *in, u8 *out, u32 len)
{
    u8 blk[64];
    while (len) {
        chacha20_block(key, counter++, nonce, blk);
        u32 take = len < 64 ? len : 64;
        for (u32 i = 0; i < take; i++) out[i] = in[i] ^ blk[i];
        in += take; out += take; len -= take;
    }
}

/* ------------------------------------------------------------------ */
/* Poly1305 (RFC 8439 section 2.5)                                    */
/* ------------------------------------------------------------------ */

typedef struct { u32 r[5]; u32 h[5]; u32 pad[4]; } poly1305_ctx;

static void poly1305_init(poly1305_ctx *c, const u8 key[32])
{
    /* clamp r */
    c->r[0] = ((u32)key[0] | ((u32)key[1]<<8) | ((u32)key[2]<<16) | ((u32)key[3]<<24)) & 0x3ffffff;
    c->r[1] = (((u32)key[3]>>2) | ((u32)key[4]<<6) | ((u32)key[5]<<14) | ((u32)key[6]<<22)) & 0x3ffff03;
    c->r[2] = (((u32)key[6]>>4) | ((u32)key[7]<<4) | ((u32)key[8]<<12) | ((u32)key[9]<<20)) & 0x3ffc0ff;
    c->r[3] = (((u32)key[9]>>6) | ((u32)key[10]<<2) | ((u32)key[11]<<10) | ((u32)key[12]<<18)) & 0x3f03fff;
    c->r[4] = (((u32)key[12]>>8) | ((u32)key[13]) | ((u32)key[14]<<8) | ((u32)key[15]<<16)) & 0x00fffff;
    for (int i = 0; i < 5; i++) c->h[i] = 0;
    for (int i = 0; i < 4; i++)
        c->pad[i] = (u32)key[16+i*4] | ((u32)key[17+i*4]<<8) | ((u32)key[18+i*4]<<16) | ((u32)key[19+i*4]<<24);
}

static void poly1305_blocks(poly1305_ctx *c, const u8 *m, u32 len, u32 finalbit)
{
    while (len >= 16) {
        u32 hibit = finalbit;
        u64 d0 = (u64)((u32)m[0] | ((u32)m[1]<<8) | ((u32)m[2]<<16) | ((u32)m[3]<<24)) & 0x3ffffff;
        u64 d1 = (((u64)(m[3])>>2) | ((u64)m[4]<<6) | ((u64)m[5]<<14) | ((u64)m[6]<<22)) & 0x3ffffff;
        u64 d2 = (((u64)(m[6])>>4) | ((u64)m[7]<<4) | ((u64)m[8]<<12) | ((u64)m[9]<<20)) & 0x3ffffff;
        u64 d3 = (((u64)(m[9])>>6) | ((u64)m[10]<<2) | ((u64)m[11]<<10) | ((u64)m[12]<<18)) & 0x3ffffff;
        u64 d4 = (((u64)(m[12])>>8) | ((u64)m[13]) | ((u64)m[14]<<8) | ((u64)m[15]<<16)) | (u64)hibit;
        /* h += m */
        u64 hh[5];
        hh[0] = (u64)c->h[0] + d0;
        hh[1] = (u64)c->h[1] + d1;
        hh[2] = (u64)c->h[2] + d2;
        hh[3] = (u64)c->h[3] + d3;
        hh[4] = (u64)c->h[4] + d4;
        /* h *= r (130-bit schoolbook, poly 2^130-5 reduction) */
        u64 r0=c->r[0],r1=c->r[1],r2=c->r[2],r3=c->r[3],r4=c->r[4];
        u64 s1=r1*5, s2=r2*5, s3=r3*5, s4=r4*5;
        u64 o0 = hh[0]*r0 + hh[1]*s4 + hh[2]*s3 + hh[3]*s2 + hh[4]*s1;
        u64 o1 = hh[0]*r1 + hh[1]*r0 + hh[2]*s4 + hh[3]*s3 + hh[4]*s2;
        u64 o2 = hh[0]*r2 + hh[1]*r1 + hh[2]*r0 + hh[3]*s4 + hh[4]*s3;
        u64 o3 = hh[0]*r3 + hh[1]*r2 + hh[2]*r1 + hh[3]*r0 + hh[4]*s4;
        u64 o4 = hh[0]*r4 + hh[1]*r3 + hh[2]*r2 + hh[3]*r1 + hh[4]*r0;
        /* carry chain */
        u64 cc = o0 >> 26; o0 &= 0x3ffffff;
        o1 += cc; cc = o1 >> 26; o1 &= 0x3ffffff;
        o2 += cc; cc = o2 >> 26; o2 &= 0x3ffffff;
        o3 += cc; cc = o3 >> 26; o3 &= 0x3ffffff;
        o4 += cc; cc = o4 >> 26; o4 &= 0x3ffffff;
        o0 += cc * 5; cc = o0 >> 26; o0 &= 0x3ffffff; o1 += cc;
        c->h[0]=(u32)o0; c->h[1]=(u32)o1; c->h[2]=(u32)o2; c->h[3]=(u32)o3; c->h[4]=(u32)o4;
        m += 16; len -= 16;
    }
}

/* QNX ARM: the compiler merged the m[13..15]+hibit byte reads into an unaligned ldrh (offset 13) -> SIGBUS, so every
 * block goes through an aligned 16-byte copy (byte semantics unchanged). Streaming, no length limit: the earlier
 * one-shot version copied the whole message into a static 8 KB buffer, which truncated (and, in aead_mac,
 * overflowed) for messages over 8 KB - every CarPlay screen frame larger than that failed authentication (trial 25). */
static void poly1305_feed(poly1305_ctx *c, const u8 *m, u32 len, int zeropad)
{
    static u8 blk[16] __attribute__((aligned(8)));   /* single-threaded use */
    while (len >= 16) {
        for (int i = 0; i < 16; i++) blk[i] = m[i];
        poly1305_blocks(c, blk, 16, 1u<<24);
        m += 16; len -= 16;
    }
    if (len) {
        for (u32 i = 0; i < len; i++) blk[i] = m[i];
        if (zeropad) {                                /* AEAD: pad16 with zeros, a full block */
            for (u32 i = len; i < 16; i++) blk[i] = 0;
            poly1305_blocks(c, blk, 16, 1u<<24);
        } else {                                      /* plain Poly1305: the 0x01 marker, no hibit */
            blk[len] = 1;
            for (u32 i = len + 1; i < 16; i++) blk[i] = 0;
            poly1305_blocks(c, blk, 16, 0);
        }
    }
}

static void poly1305_finish(poly1305_ctx *cx, u8 tag[16])
{
    poly1305_ctx c = *cx;
    /* finalize: h = h - p if h >= p, then h + pad (mod 2^128) */
    u32 g0 = c.h[0]+5, g1=c.h[1], g2=c.h[2], g3=c.h[3], g4=c.h[4];
    u32 carry = g0 >> 26; g0 &= 0x3ffffff;
    g1 += carry; carry = g1 >> 26; g1 &= 0x3ffffff;
    g2 += carry; carry = g2 >> 26; g2 &= 0x3ffffff;
    g3 += carry; carry = g3 >> 26; g3 &= 0x3ffffff;
    g4 += carry; carry = g4 >> 26; g4 &= 0x3ffffff;
    u32 mask = (g4 >> 31) - 1; /* if g4 bit255 set -> h >= p */
    u32 hh0=(~mask & g0)|(mask & c.h[0]), hh1=(~mask & g1)|(mask & c.h[1]),
        hh2=(~mask & g2)|(mask & c.h[2]), hh3=(~mask & g3)|(mask & c.h[3]),
        hh4=(~mask & g4)|(mask & c.h[4]);
    hh4 = hh4 & 0x3ffffff;
    u64 lo = (u64)hh0 + ((u64)hh1 << 26) + ((u64)hh2 << 52);
    u64 hi = (u64)(hh2 >> 12) + ((u64)hh3 << 14) + ((u64)hh4 << 40);
    u64 slo = (u64)c.pad[0] | ((u64)c.pad[1] << 32);
    u64 shi = (u64)c.pad[2] | ((u64)c.pad[3] << 32);
    lo += slo; if (lo < slo) hi++;
    hi += shi;
    for (int i2 = 0; i2 < 8; i2++) { tag[i2] = (u8)lo; lo >>= 8; }
    for (int i2 = 0; i2 < 8; i2++) { tag[8+i2] = (u8)hi; hi >>= 8; }
}

void poly1305(const u8 key[32], const u8 *m, u32 mlen, u8 tag[16])
{
    poly1305_ctx c;
    poly1305_init(&c, key);
    poly1305_feed(&c, m, mlen, 0);
    poly1305_finish(&c, tag);
}

/* ------------------------------------------------------------------ */
/* ChaCha20-Poly1305 AEAD (RFC 8439 section 2.8)                      */
/* ------------------------------------------------------------------ */

static void aead_mac(const u8 key[32], const u8 nonce[12],
                     const u8 *aad, u32 aadlen, const u8 *ct, u32 ctlen, u8 tag[16])
{
    static u8 polykey[64] __attribute__((aligned(8)));
    chacha20_block(key, 0, nonce, polykey);
    /* mac data = aad || pad16 || ct || pad16 || len(aad) LE64 || len(ct) LE64, streamed (RFC 8439 2.8) */
    poly1305_ctx c;
    poly1305_init(&c, polykey);
    poly1305_feed(&c, aad, aadlen, 1);
    poly1305_feed(&c, ct, ctlen, 1);
    u8 lens[16];
    u64 al = aadlen, cl = ctlen;
    for (int i = 0; i < 8; i++) { lens[i] = (u8)al; al >>= 8; }
    for (int i = 0; i < 8; i++) { lens[8 + i] = (u8)cl; cl >>= 8; }
    poly1305_feed(&c, lens, 16, 1);
    poly1305_finish(&c, tag);
}

int chacha20poly1305_seal(const u8 key[32], const u8 nonce[12],
                          const u8 *aad, u32 aadlen,
                          const u8 *pt, u32 ptlen, u8 *ct, u8 tag[16])
{
    chacha20_xor(key, 1, nonce, pt, ct, ptlen);
    aead_mac(key, nonce, aad, aadlen, ct, ptlen, tag);
    return 0;
}

int chacha20poly1305_open(const u8 key[32], const u8 nonce[12],
                          const u8 *aad, u32 aadlen,
                          const u8 *ct, u32 ctlen, const u8 tag[16], u8 *pt)
{
    u8 t[16];
    aead_mac(key, nonce, aad, aadlen, ct, ctlen, t);
    u32 diff = 0;
    for (int i = 0; i < 16; i++) diff |= (u32)(t[i] ^ tag[i]);
    if (diff) return -1;
    chacha20_xor(key, 1, nonce, ct, pt, ctlen);
    return 0;
}

/* ------------------------------------------------------------------ */
/* X25519 (RFC 7748) - 32-bit limb field arithmetic over 2^255-19     */
/* ------------------------------------------------------------------ */

typedef u32 fe[8]; /* 256-bit little-endian limbs, value < 2^256, implicit mod 2^255-19 */

static void fe_frombytes(fe h, const u8 *s)
{
    for (int i = 0; i < 8; i++)
        h[i] = (u32)s[i*4] | ((u32)s[i*4+1]<<8) | ((u32)s[i*4+2]<<16) | ((u32)s[i*4+3]<<24);
}

static void fe_tobytes(u8 *s, const fe h)
{
    /* canonical reduction mod p = 2^255-19:
       s2 = h + 19 (mod 2^256, carry-out co); q = co | bit255(s2);
       result = q ? s2 - 2^255 : h */
    u32 s2[8];
    u64 carry = 19;
    for (int i = 0; i < 8; i++) {
        u64 x = (u64)h[i] + carry;
        s2[i] = (u32)x;
        carry = x >> 32;
    }
    u32 q = (u32)carry | (s2[7] >> 31);
    const u32 *r = q ? s2 : h;
    if (q) s2[7] &= 0x7fffffff;
    for (int i = 0; i < 8; i++) {
        s[i*4]   = (u8)r[i];       s[i*4+1] = (u8)(r[i]>>8);
        s[i*4+2] = (u8)(r[i]>>16); s[i*4+3] = (u8)(r[i]>>24);
    }
}

static void fe_mul(fe out, const fe a, const fe b)
{
    /* schoolbook 8x8 -> 16 limbs, then fold high half with 38 (=2*19) */
    u32 t[16];
    for (int i = 0; i < 16; i++) t[i] = 0;
    for (int i = 0; i < 8; i++) {
        u64 carry = 0;
        for (int j = 0; j < 8; j++) {
            u64 x = (u64)a[i] * b[j] + t[i+j] + carry;
            t[i+j] = (u32)x;
            carry = x >> 32;
        }
        /* propagate carry into higher limbs */
        u64 v = (u64)t[i+8] + carry;
        t[i+8] = (u32)v;
        carry = v >> 32;
        for (int k = i+9; carry && k < 16; k++) {
            v = (u64)t[k] + carry;
            t[k] = (u32)v;
            carry = v >> 32;
        }
    }
    /* fold: result = lo + 38 * hi  (mod 2^255-19: hi*2^256 = hi*2*(2^255) ≡ hi*2*19) */
    u32 lo[8], hi[8];
    for (int i = 0; i < 8; i++) { lo[i] = t[i]; hi[i] = t[i+8]; }
    u64 acc = 0; u64 m = 38;
    for (int i = 0; i < 8; i++) {
        u64 x = (u64)lo[i] + (u64)hi[i] * m + acc;
        out[i] = (u32)x;
        acc = x >> 32;
    }
    /* final fold: acc (< 2^38*?) times 19 may spill once more */
    /* second fold for the small overflow: acc <= ~38 -> out += acc*38? acc is the 2^256 overflow: acc * 2^256 ≡ acc*38 */
    {
        u64 add = acc * 38;
        u64 x = (u64)out[0] + (add & 0xffffffff);
        out[0] = (u32)x;
        u64 cy = (x >> 32) + (add >> 32);
        for (int i = 1; i < 8 && cy; i++) {
            x = (u64)out[i] + cy;
            out[i] = (u32)x;
            cy = x >> 32;
        }
    }
    /* canonical reduction mod p: add 19; if carry/bit255 -> clear bit255 */
    {
        u32 s2[8];
        u64 carry2 = 19;
        for (int i = 0; i < 8; i++) {
            u64 x = (u64)out[i] + carry2;
            s2[i] = (u32)x;
            carry2 = x >> 32;
        }
        if (carry2 || (s2[7] >> 31)) {
            s2[7] &= 0x7fffffff;
            for (int i = 0; i < 8; i++) out[i] = s2[i];
        }
    }
}

static void fe_mul121666(fe out, const fe a)
{
    u64 c = 0;
    for (int i = 0; i < 8; i++) {
        u64 x = (u64)a[i] * 121665 + c;
        out[i] = (u32)x;
        c = x >> 32;
    }
    /* fold overflow (c < 2^45ish): c*2^256 ≡ c*38 mod p */
    c = c * 38;
    for (int i = 0; i < 8 && c; i++) {
        u64 x = (u64)out[i] + (c & 0xffffffff);
        out[i] = (u32)x;
        c = (c >> 32) + (x >> 32);
    }
}

static void fe_add(fe out, const fe a, const fe b)
{
    u32 carry = 0;
    for (int i = 0; i < 8; i++) {
        u32 x = a[i] + b[i] + carry;   /* may wrap: ok, we track carry via x < either */
        carry = (x < a[i] || (x == a[i] && b[i])) ? 1 : 0; /* overflow detect */
        out[i] = x;
    }
    /* if wrapped: 2^256 = 38 (mod p) -> the wrapped value is short by 38,
       add it back (mod 2^256) */
    if (carry) {
        u32 add = 38, carry2 = 0;
        for (int i = 0; i < 8; i++) {
            u32 x = out[i] + add + carry2;
            carry2 = (x < out[i]) ? 1 : 0;
            out[i] = x;
            add = 0;
        }
    }
}

static void fe_sub(fe out, const fe a, const fe b)
{
    /* out = a - b + 2*(2^255-19) = a - b + 2^256 - 38 */
    u32 borrow = 0;
    for (int i = 0; i < 8; i++) {
        u64 x = (u64)a[i] + 0xffffffffULL - b[i] - borrow + 1; /* +2^32 per limb */
        out[i] = (u32)x;
        borrow = (x >> 32) ? 0 : 1;  /* if x < 2^32, we consumed the +2^32 */
    }
    /* we conceptually added 2^256-38 (= 2p). if the chain wrapped (final
       borrow 1), the 2^256 was consumed and -38 remains to apply; if it did
       not wrap, we added exactly 2p and no correction is needed. */
    if (borrow) {
        u32 sub = 38;
        for (int i = 0; i < 8; i++) {
            u32 bi = sub;
            sub = (out[i] < bi) ? 1 : 0;
            out[i] = out[i] - bi;
            if (!sub) break;
        }
    }
}

static void fe_copy(fe o, const fe a){ for(int i=0;i<8;i++) o[i]=a[i]; }
static void fe_setone(fe a){ a[0]=1; for(int i=1;i<8;i++) a[i]=0; }
static void fe_setzero(fe a){ for(int i=0;i<8;i++) a[i]=0; }

static void cswap(u32 swap, fe a, fe b)
{
    u32 mask = (u32)0 - swap;
    for (int i = 0; i < 8; i++) {
        u32 t = mask & (a[i] ^ b[i]);
        a[i] ^= t; b[i] ^= t;
    }
}

/* ------------------------------------------------------------------ */
/* X25519 (RFC 7748) - 32-bit limb field arithmetic over 2^255-19     */
/* ------------------------------------------------------------------ */


int x25519(u8 out_shared[32], const u8 scalar[32], const u8 point[32])
{
    u8 k[32];
    for (int i = 0; i < 32; i++) k[i] = scalar[i];
    k[0] &= 248; k[31] &= 127; k[31] |= 64;

    fe x1; fe_frombytes(x1, point);
    fe x2, z2, x3, z3;
    fe_setone(x2); fe_setzero(z2);      /* (1,0) = identity  */
    fe_copy(x3, x1); fe_setone(z3);     /* (u,1) = input     */
    u32 swap = 0;

    for (int pos = 254; pos >= 0; pos--) {
        u32 b = (k[pos >> 3] >> (pos & 7)) & 1;
        swap ^= b;
        cswap(swap, x2, x3); cswap(swap, z2, z3);
        swap = b;

        /* RFC 7748 differential-addition-and-doubling step */
        fe A, AA, B, BB, E, DA, CB, sum, dif, t;
        fe_add(A, x2, z2);           /* A  = x2 + z2   */
        fe_mul(AA, A, A);            /* AA = A^2       */
        fe_sub(B, x2, z2);           /* B  = x2 - z2   */
        fe_mul(BB, B, B);            /* BB = B^2       */
        fe_sub(E, AA, BB);           /* E  = AA - BB   */
        fe_sub(dif, x3, z3);         /* D = x3 - z3    */
        fe_add(sum, x3, z3);         /* C = x3 + z3    */
        fe_mul(DA, dif, A);          /* DA = D * A     */
        fe_mul(CB, sum, B);          /* CB = C * B     */
        fe_add(sum, DA, CB);
        fe_sub(dif, DA, CB);

        fe_mul(x3, sum, sum);        /* x3 = (DA+CB)^2      */
        fe_mul(t, dif, dif);
        fe_mul(z3, x1, t);           /* z3 = x1*(DA-CB)^2   */

        fe_mul(x2, AA, BB);          /* x2 = AA*BB          */
        fe_mul121666(t, E);          /* t  = a24*E          */
        fe_add(t, AA, t);            /* t  = AA + a24*E     */
        fe_mul(z2, E, t);            /* z2 = E*(AA+a24*E)   */
    }
    cswap(swap, x2, x3); cswap(swap, z2, z3);

    /* out = x2 * z2^(p-2) */
    fe z; fe_copy(z, z2);
    fe res; fe_setone(res);
    u8 e[32];
    e[31] = 0x7f;
    for (int i = 30; i >= 0; i--) e[i] = 0xff;
    e[0] = 0xeb;   /* p-2 = 2^255 - 21 */
    for (int i = 255; i >= 0; i--) {
        fe_mul(res, res, res);
        if ((e[i>>3]>>(i&7))&1) fe_mul(res, res, z);
    }
    fe outf;
    fe_mul(outf, x2, res);
    fe_tobytes(out_shared, outf);
    return 0;
}

void x25519_base(u8 out_public[32], const u8 scalar[32])
{
    u8 base[32];
    for (int i = 0; i < 32; i++) base[i] = 0;   /* all 32 bytes (was 31: base[31] uninitialised) */
    base[0] = 9;
    x25519(out_public, scalar, base);
}

/* ------------------------------------------------------------------ */
/* Ed25519 (RFC 8032) - via our SHA-512 + curve25519 field ops        */
/* ------------------------------------------------------------------ */

static const u8 ED_D_BYTES[32] = {
    0xa3,0x78,0x59,0x13,0xca,0x4d,0xeb,0x75,0xab,0xd8,0x41,0x41,0x4d,0x0a,0x70,0x00,
    0x98,0xe8,0x79,0x77,0x79,0x40,0xc7,0x8c,0x73,0xfe,0x6f,0x2b,0xee,0x6c,0x03,0x52
}; /* -121665/121666 mod p (python-verified 2026-10-09) */

/* affine Edwards points (verified-python formulas verbatim; one or two
 * inversions per op - irrelevant at pairing-daemon scale, and immune to
 * projective-coordinate convention bugs that bit the extended form) */
typedef struct { fe X, Y; } ge;

static void fe_inv(fe out, const fe z)
{
    fe res, zz;
    fe_copy(zz, z);
    fe_setone(res);
    u8 e[32];
    e[31] = 0x7f;
    for (int i = 30; i >= 0; i--) e[i] = 0xff;
    e[0] = 0xeb;   /* p-2 */
    for (int i = 255; i >= 0; i--) {
        fe_mul(res, res, res);
        if ((e[i>>3]>>(i&7))&1) fe_mul(res, res, zz);
    }
    fe_copy(out, res);
}

static void ge_zero(ge *p){ fe_setzero(p->X); fe_setone(p->Y); }
static void ge_copy(ge *o, const ge *a){ fe_copy(o->X,a->X); fe_copy(o->Y,a->Y); }

static void ge_add(ge *r, const ge *a, const ge *b)
{
    /* twisted a=-1 affine:
       x3=(x1y2+y1x2)/(1+d x1x2y1y2), y3=(y1y2+x1x2)/(1-d x1x2y1y2) */
    fe d; fe_frombytes(d, ED_D_BYTES);
    fe xy1, xy2, yy, xx, t, dt, n1, d0, d1, nx, ny, i1, i0;
    fe_mul(xy1, a->X, b->Y);
    fe_mul(xy2, a->Y, b->X);
    fe_mul(yy, a->Y, b->Y);
    fe_mul(xx, a->X, b->X);
    fe_mul(t, xx, yy);              /* x1x2y1y2 (affine) */
    fe_mul(dt, d, t);
    fe_setone(n1);
    fe_add(d1, n1, dt);             /* 1 + dT */
    fe_sub(d0, n1, dt);             /* 1 - dT */
    fe_add(nx, xy1, xy2);
    fe_add(ny, yy, xx);
    fe_inv(i1, d1);
    fe_inv(i0, d0);
    fe_mul(r->X, nx, i1);
    fe_mul(r->Y, ny, i0);
}

static void ge_double(ge *r, const ge *a)
{
    ge t; ge_copy(&t, a);
    ge_add(r, &t, &t);   /* unified formula - doubling is add(P,P) */
}

static const u8 ED_BASE[32] = {
    0x1a,0xd5,0x25,0x8f,0x60,0x2d,0x56,0xc9,0xb2,0xa7,0x25,0x95,0x60,0xc7,0x2c,0x69,
    0x5c,0xdc,0xd6,0xfd,0x31,0xe2,0xa4,0xc0,0xfe,0x53,0x6e,0xcd,0xd3,0x36,0x69,0x21
};
static const u8 ED_BASE_Y[32] = {
    0x58,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,
    0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66
};

static void ge_scalarmult_base(ge *r, const u8 scalar[32])
{
    ge s, acc;
    ge_zero(&acc);
    fe_frombytes(s.X, ED_BASE);
    fe_frombytes(s.Y, ED_BASE_Y);
    for (int i = 255; i >= 0; i--) {
        ge_double(&acc, &acc);
        if ((scalar[i>>3]>>(i&7))&1) {
            ge t; ge_add(&t, &acc, &s);
            ge_copy(&acc, &t);
        }
    }
    ge_copy(r, &acc);
}

static void ge_scalarmult(ge *r, const u8 scalar[32], const ge *p)
{
    ge acc, q;
    ge_zero(&acc);
    ge_copy(&q, p);
    for (int i = 255; i >= 0; i--) {
        ge_double(&acc, &acc);
        if ((scalar[i>>3]>>(i&7))&1) {
            ge t; ge_add(&t, &acc, &q);
            ge_copy(&acc, &t);
        }
    }
    ge_copy(r, &acc);
}

static void ge_tobytes(u8 out[32], const ge *p)
{
    u8 yb[32], xb[32];
    fe_tobytes(yb, p->Y);
    fe_tobytes(xb, p->X);
    for (int i=0;i<32;i++) out[i]=yb[i];
    out[31] = (yb[31] & 0x7f) | ((xb[0] & 1) << 7);
}

static const u8 ED_L[32] = {
    0xed,0xd3,0xf5,0x5c,0x1a,0x63,0x12,0x58,0xd6,0x9c,0xf7,0xa2,0xde,0xf9,0xde,0x14,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x10
};

static int cmp_ge(const u8 *a, const u8 *b) /* 32-byte LE compare a>=b */
{
    for (int i = 31; i >= 0; i--) {
        if (a[i] > b[i]) return 1;
        if (a[i] < b[i]) return 0;
    }
    return 1; /* equal */
}

static void scalar_reduce(u8 out[32], const u8 in[64])
{
    /* mod L via iterative subtraction: in < 2^512. First reduce high 32 bytes:
       high*2^256 mod L, add to low. 2^256 mod L = 2^256 - L*16 (approx) --
       use exact long division: for i from 63 down to 32, whenever byte has
       value, subtract L*2^(8*(i-32)). Simpler exact method: binary long
       division by L over all 512 bits. */
    u8 rem[33];  /* running remainder < L < 2^253 fits 32 bytes; +1 slack */
    for (int i = 0; i < 33; i++) rem[i] = 0;
    /* bit-by-bit: rem = rem*2 + bit; if rem >= L: rem -= L (256-bit ops) */
    for (int i = 511; i >= 0; i--) {
        /* rem <<= 1 */
        u32 carry = (in[i >> 3] >> (i & 7)) & 1;
        for (int j = 0; j < 33; j++) {
            u32 nc = rem[j] >> 7;
            rem[j] = (u8)((rem[j] << 1) | carry);
            carry = nc;
        }
        /* if rem >= L subtract L. rem is at most 33 bytes; compare top byte */
        if (rem[32] || cmp_ge(rem, ED_L)) {
            u32 borrow = 0;
            for (int j = 0; j < 32; j++) {
                int dv = (int)rem[j] - (int)ED_L[j] - (int)borrow;
                if (dv < 0) { dv += 256; borrow = 1; } else borrow = 0;
                rem[j] = (u8)dv;
            }
            rem[32] -= (u8)borrow;
        }
    }
    for (int i = 0; i < 32; i++) out[i] = rem[i];
}

int ed25519_keypair(u8 pk[32], u8 sk[64], const u8 seed[32])
{
    /* RFC 8032: h=SHA512(seed); a=clamp(h[0..31]); A=[a]B; sk=seed||h[32..63] */
    u8 h[64];
    sha512(seed, 32, h);
    u8 a[32];
    for (int i = 0; i < 32; i++) a[i] = h[i];
    a[0] &= 248; a[31] &= 63; a[31] |= 64;
    for (int i = 0; i < 32; i++) { sk[i] = seed[i]; sk[32+i] = h[32+i]; }
    ge A; ge_scalarmult_base(&A, a);
    ge_tobytes(pk, &A);
    return 0;
}

int ed25519_sign(u8 sig[64], const u8 *m, u32 mlen, const u8 sk[64])
{
    /* RFC 8032: sk = seed||prefix */
    u8 h[64]; sha512(sk, 32, h);
    u8 a[32];
    for (int i = 0; i < 32; i++) a[i] = h[i];
    a[0] &= 248; a[31] &= 63; a[31] |= 64;
    u8 pk[32];
    { ge A; ge_scalarmult_base(&A, a); ge_tobytes(pk, &A); }
    /* RFC 8032 5.1.6 step 2: r = H(prefix || M) mod L */
    static u8 rbuf[8192];
    u32 rl = 32 + mlen;
    if (rl > sizeof(rbuf)) return -1;
    for (int i = 0; i < 32; i++) rbuf[i] = sk[32 + i];
    for (u32 i = 0; i < mlen; i++) rbuf[32 + i] = m[i];
    u8 rb[64]; sha512(rbuf, rl, rb);
    scalar_reduce(rb, rb);
    ge R; ge_scalarmult_base(&R, rb);
    u8 Rb[32]; ge_tobytes(Rb, &R);
    /* k = H(R || A || M) mod L */
    u8 *hin = (u8 *)0;
    u32 hl = 64 + mlen;
    /* small-stack fallback: cap at 8 KB messages (pairing payloads are tiny) */
    static u8 hbuf[8192];
    if (hl <= sizeof(hbuf)) hin = hbuf; else return -1;
    for (int i = 0; i < 32; i++) { hin[i] = Rb[i]; hin[32 + i] = pk[i]; }
    for (u32 i = 0; i < mlen; i++) hin[64 + i] = m[i];
    u8 hh[64]; sha512(hin, hl, hh);
    u8 k[32]; scalar_reduce(k, hh);
    /* RFC 8032 5.1.6 step 5: S = (r + k * s) mod L where s is the clamped
       secret scalar. 256x256 -> 512 schoolbook, add r, reduce. */
    u8 prod[64];
    for (int i = 0; i < 64; i++) prod[i] = 0;
    for (int i = 0; i < 32; i++) {
        u32 carry = 0;
        for (int j = 0; j < 32; j++) {
            u32 x = (u32)a[i] * (u32)k[j] + prod[i + j] + carry;
            prod[i + j] = (u8)x;
            carry = x >> 8;
        }
        u32 v = prod[i + 32] + carry;
        prod[i + 32] = (u8)v;
        if (v >> 8) prod[i + 33] += (u8)(v >> 8);
    }
    /* prod += rb (r) with carry */
    u32 carry = 0;
    for (int i = 0; i < 64; i++) {
        u32 v = (u32)prod[i] + (i < 32 ? (u32)rb[i] : 0) + carry;
        prod[i] = (u8)v;
        carry = v >> 8;
    }
    u8 S[32]; scalar_reduce(S, prod);
    for (int i = 0; i < 32; i++) { sig[i] = Rb[i]; sig[32 + i] = S[i]; }
    return 0;
}

/* field equality on canonical encodings (limbs are only reduced to < 2^256,
 * so two equal field elements can differ limb-wise; this was the bug that
 * made ed25519_verify reject roughly half of all valid public keys) */
static u32 fe_eq(const fe a, const fe b)
{
    u8 x[32], y[32];
    fe_tobytes(x, a); fe_tobytes(y, b);
    u32 d = 0;
    for (int i = 0; i < 32; i++) d |= (u32)(x[i] ^ y[i]);
    return d == 0;
}

/* point decode: y from pk bytes, recover x = sqrt((y^2-1)/(d y^2+1)) with
 * sign bit from pk[31]>>7 */
static int ge_frombytes(ge *p, const u8 pk[32])
{
    u8 yb[32];
    for (int i = 0; i < 32; i++) yb[i] = pk[i];
    u32 sign = (yb[31] >> 7) & 1;
    yb[31] &= 0x7f;
    fe y; fe_frombytes(y, yb);
    fe d; fe_frombytes(d, ED_D_BYTES);
    fe one; fe_setone(one);
    fe num; fe_mul(num, y, y); fe_sub(num, num, one);      /* y^2 - 1 */
    fe dy2; fe_mul(dy2, d, y); fe_mul(dy2, dy2, y); fe_add(dy2, dy2, one); /* d y^2 + 1 */
    fe dy2inv; fe_inv(dy2inv, dy2);
    fe x2; fe_mul(x2, num, dy2inv);
    /* x = x2^((p+3)/8) ; if x^2 != x2: x *= 2^((p-1)/4) ; if still: fail */
    fe x; fe_setone(x);
    fe b; fe_copy(b, x2);
    u8 e[32] = {0xfe,[31]=0x0f};  /* (p+3)/8 = 0x0fff...fe (LE) */
    for (int i = 1; i < 31; i++) e[i] = 0xff;
    for (int i = 255; i >= 0; i--) {
        fe_mul(x, x, x);
        if ((e[i >> 3] >> (i & 7)) & 1) fe_mul(x, x, b);
    }
    fe chk; fe_mul(chk, x, x);
    u32 ok = fe_eq(chk, x2);
    if (!ok) {
        /* multiply by sqrt(-1) = 2^((p-1)/4) */
        fe sqrtm1; fe_setone(sqrtm1);
        fe two; fe_setzero(two); two[0] = 2;
        fe bb; fe_copy(bb, two);
        u8 e2[32];
        e2[0] = 0xfb; e2[31] = 0x1f;
        for (int i = 1; i < 31; i++) e2[i] = 0xff;  /* (p-1)/4 */
        for (int i = 255; i >= 0; i--) {   /* (p-1)/4 has 253 bits; loop used to start at 250 and dropped the top 2 */
            fe_mul(sqrtm1, sqrtm1, sqrtm1);
            if ((e2[i >> 3] >> (i & 7)) & 1) fe_mul(sqrtm1, sqrtm1, bb);
        }
        fe_mul(x, x, sqrtm1);
        fe_mul(chk, x, x);
        ok = fe_eq(chk, x2);
        if (!ok) return -1;
    }
    /* choose parity */
    u8 xb[32]; fe_tobytes(xb, x);
    if ((u32)(xb[0] & 1) != sign) {
        fe_sub(p->X, one, x);   /* p - x  (since 0 - x mod p) */
        fe zero; fe_setzero(zero);
        fe_sub(p->X, zero, x);
    } else {
        fe_copy(p->X, x);
    }
    fe_copy(p->Y, y);
    return 0;
}

int ed25519_verify(const u8 sig[64], const u8 *m, u32 mlen, const u8 pk[32])
{
    ge A;
    if (ge_frombytes(&A, pk) != 0) return -1;
    u8 Rb[32], S[32];
    for (int i = 0; i < 32; i++) { Rb[i] = sig[i]; S[i] = sig[32 + i]; }
    /* RFC 8032 5.1.7: reject S >= L (malleability) */
    {
        int lt = 0;
        for (int i = 31; i >= 0; i--) {
            if (S[i] < ED_L[i]) { lt = 1; break; }
            if (S[i] > ED_L[i]) break;
        }
        if (!lt) return -1;
    }
    /* k = H(R || A || M) mod L */
    static u8 hbuf[8192];
    u32 hl = 64 + mlen;
    if (hl > sizeof(hbuf)) return -1;
    for (int i = 0; i < 32; i++) { hbuf[i] = Rb[i]; hbuf[32 + i] = pk[i]; }
    for (u32 i = 0; i < mlen; i++) hbuf[64 + i] = m[i];
    u8 hh[64]; sha512(hbuf, hl, hh);
    u8 k[32]; scalar_reduce(k, hh);
    /* check [S]B == R + [k]A  =>  compute [S]B + [L-k]A == R ... simplest:
       compute R' = [S]B - [k]A and compare encodings (negate: -P = (-x, y)) */
    ge SB, kA;
    ge_scalarmult_base(&SB, S);
    ge_scalarmult(&kA, k, &A);
    /* negate kA: x -> -x */
    fe zero; fe_setzero(zero);
    fe_sub(kA.X, zero, kA.X);
    ge R2; ge_add(&R2, &SB, &kA);
    u8 enc[32]; ge_tobytes(enc, &R2);
    for (int i = 0; i < 32; i++) if (enc[i] != Rb[i]) return -1;
    return 0;
}
