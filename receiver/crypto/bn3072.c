#include "bn3072.h"

#define N BN_LIMBS

void bn_zero(bn *r) { for (int i = 0; i < N; i++) r->w[i] = 0; }
void bn_set_u32(bn *r, u32 v) { bn_zero(r); r->w[0] = v; }

int bn_from_bytes(bn *r, const u8 *be, u32 len)
{
    bn_zero(r);
    if (len > BN_BYTES) return -1;
    for (u32 i = 0; i < len; i++) {
        u32 pos = len - 1 - i;               /* byte significance */
        r->w[pos >> 2] |= (u32)be[i] << (8 * (pos & 3));
    }
    return 0;
}

void bn_to_bytes(u8 out[BN_BYTES], const bn *a)
{
    for (u32 i = 0; i < BN_BYTES; i++) {
        u32 pos = BN_BYTES - 1 - i;
        out[i] = (u8)(a->w[pos >> 2] >> (8 * (pos & 3)));
    }
}

u32 bn_to_bytes_min(u8 out[BN_BYTES], const bn *a)
{
    u8 full[BN_BYTES];
    bn_to_bytes(full, a);
    u32 skip = 0;
    while (skip < BN_BYTES - 1 && full[skip] == 0) skip++;
    u32 n = BN_BYTES - skip;
    for (u32 i = 0; i < n; i++) out[i] = full[skip + i];
    return n;
}

int bn_cmp(const bn *a, const bn *b)
{
    for (int i = N - 1; i >= 0; i--) {
        if (a->w[i] > b->w[i]) return 1;
        if (a->w[i] < b->w[i]) return -1;
    }
    return 0;
}

int bn_is_zero(const bn *a)
{
    u32 acc = 0;
    for (int i = 0; i < N; i++) acc |= a->w[i];
    return acc == 0;
}

/* r = a - b, returns borrow */
static u32 sub_raw(u32 *r, const u32 *a, const u32 *b)
{
    u32 borrow = 0;
    for (int i = 0; i < N; i++) {
        u64 d = (u64)a[i] - b[i] - borrow;
        r[i] = (u32)d;
        borrow = (u32)(d >> 63) & 1;
    }
    return borrow;
}

/* r = a + b, returns carry */
static u32 add_raw(u32 *r, const u32 *a, const u32 *b)
{
    u32 carry = 0;
    for (int i = 0; i < N; i++) {
        u64 s = (u64)a[i] + b[i] + carry;
        r[i] = (u32)s;
        carry = (u32)(s >> 32);
    }
    return carry;
}

/* if (top || t >= n) t -= n, branch-free on the data */
static void cond_sub_n(u32 *t, u32 top, const u32 *n)
{
    u32 d[N];
    u32 borrow = sub_raw(d, t, n);
    /* subtract is valid when top=1, or when no borrow occurred */
    u32 take = top | (borrow ^ 1);
    u32 mask = (u32)0 - take;
    for (int i = 0; i < N; i++) t[i] = (d[i] & mask) | (t[i] & ~mask);
}

void bn_mont_init(bn_mont *m, const bn *n)
{
    m->n = *n;
    /* n0inv = -n^-1 mod 2^32 by Newton iteration */
    u32 n0 = n->w[0], inv = n0;
    for (int i = 0; i < 5; i++) inv *= 2 - n0 * inv;
    m->n0inv = (u32)0 - inv;
    /* r2 = 2^(64*N) mod n by repeated modular doubling of 1 */
    u32 x[N];
    for (int i = 0; i < N; i++) x[i] = 0;
    x[0] = 1;
    for (int i = 0; i < 64 * N; i++) {
        u32 top = add_raw(x, x, x);
        cond_sub_n(x, top, n->w);
    }
    for (int i = 0; i < N; i++) m->r2.w[i] = x[i];
}

/* CIOS Montgomery product: r = a*b*R^-1 mod n */
static void mont_mul(u32 *r, const u32 *a, const u32 *b, const bn_mont *m)
{
    u32 t[N + 2];
    const u32 *n = m->n.w;
    for (int i = 0; i < N + 2; i++) t[i] = 0;
    for (int i = 0; i < N; i++) {
        u64 c = 0, s;
        for (int j = 0; j < N; j++) {
            s = (u64)t[j] + (u64)a[j] * b[i] + c;
            t[j] = (u32)s; c = s >> 32;
        }
        s = (u64)t[N] + c;
        t[N] = (u32)s; t[N + 1] = (u32)(s >> 32);
        u32 mm = t[0] * m->n0inv;
        s = (u64)t[0] + (u64)mm * n[0];
        c = s >> 32;
        for (int j = 1; j < N; j++) {
            s = (u64)t[j] + (u64)mm * n[j] + c;
            t[j - 1] = (u32)s; c = s >> 32;
        }
        s = (u64)t[N] + c;
        t[N - 1] = (u32)s;
        t[N] = t[N + 1] + (u32)(s >> 32);
    }
    for (int i = 0; i < N; i++) r[i] = t[i];
    cond_sub_n(r, t[N], n);
}

void bn_modmul(bn *r, const bn *a, const bn *b, const bn_mont *m)
{
    bn t;
    mont_mul(t.w, a->w, b->w, m);       /* a*b/R */
    mont_mul(r->w, t.w, m->r2.w, m);    /* a*b */
}

void bn_modadd(bn *r, const bn *a, const bn *b, const bn_mont *m)
{
    u32 top = add_raw(r->w, a->w, b->w);
    cond_sub_n(r->w, top, m->n.w);
}

void bn_modsub(bn *r, const bn *a, const bn *b, const bn_mont *m)
{
    u32 borrow = sub_raw(r->w, a->w, b->w);
    u32 mask = (u32)0 - borrow;
    u32 addend[N];
    for (int i = 0; i < N; i++) addend[i] = m->n.w[i] & mask;
    add_raw(r->w, r->w, addend);
}

void bn_modexp(bn *r, const bn *base, const u8 *exp, u32 explen, const bn_mont *m)
{
    static bn tab[16];                   /* base^0..15 in Montgomery form */
    bn one, acc;
    bn_set_u32(&one, 1);
    mont_mul(tab[0].w, one.w, m->r2.w, m);        /* 1 in Montgomery form */
    mont_mul(tab[1].w, base->w, m->r2.w, m);
    for (int i = 2; i < 16; i++) mont_mul(tab[i].w, tab[i - 1].w, tab[1].w, m);
    acc = tab[0];
    for (u32 i = 0; i < explen; i++) {
        for (int half = 0; half < 2; half++) {
            u32 nib = half == 0 ? (exp[i] >> 4) : (exp[i] & 15);
            for (int s = 0; s < 4; s++) mont_mul(acc.w, acc.w, acc.w, m);
            bn sel;
            bn_zero(&sel);
            for (u32 k = 0; k < 16; k++) {
                u32 mask = (u32)0 - (u32)(k == nib);
                for (int j = 0; j < N; j++) sel.w[j] |= tab[k].w[j] & mask;
            }
            mont_mul(acc.w, acc.w, sel.w, m);
        }
    }
    mont_mul(r->w, acc.w, one.w, m);     /* leave Montgomery form */
}

int bn_mul_int(bn *r, const bn *a, const bn *b)
{
    u32 t[2 * N];
    for (int i = 0; i < 2 * N; i++) t[i] = 0;
    for (int i = 0; i < N; i++) {
        u64 c = 0;
        for (int j = 0; j < N; j++) {
            u64 s = (u64)t[i + j] + (u64)a->w[i] * b->w[j] + c;
            t[i + j] = (u32)s; c = s >> 32;
        }
        t[i + N] = (u32)c;
    }
    u32 hi = 0;
    for (int i = N; i < 2 * N; i++) hi |= t[i];
    for (int i = 0; i < N; i++) r->w[i] = t[i];
    return hi ? -1 : 0;
}

int bn_add_int(bn *r, const bn *a, const bn *b)
{
    return add_raw(r->w, a->w, b->w) ? -1 : 0;
}
