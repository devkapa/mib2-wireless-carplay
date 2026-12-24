#include "srp3072.h"
#include "srp3072_n.h"

static void h_cat(u8 out[64], const u8 *a, u32 al, const u8 *b, u32 bl,
                  const u8 *c, u32 cl)
{
    /* up to 3 parts; max total 384+384+64 */
    static u8 buf[384 + 384 + 64 + 64];
    u32 n = 0;
    for (u32 i = 0; i < al; i++) buf[n++] = a[i];
    for (u32 i = 0; i < bl; i++) buf[n++] = b[i];
    for (u32 i = 0; i < cl; i++) buf[n++] = c[i];
    sha512(buf, n, out);
}

static int ct_eq(const u8 *a, const u8 *b, u32 n)
{
    u32 d = 0;
    for (u32 i = 0; i < n; i++) d |= (u32)(a[i] ^ b[i]);
    return d == 0;
}

void srp_group_init(srp_group *g)
{
    bn n;
    bn_from_bytes(&n, SRP3072_N, BN_BYTES);
    bn_mont_init(&g->m, &n);
    bn_set_u32(&g->g, 5);
    /* k = H(N | PAD(g)) */
    u8 pad_g[BN_BYTES];
    for (u32 i = 0; i < BN_BYTES; i++) pad_g[i] = 0;
    pad_g[BN_BYTES - 1] = 5;
    u8 kh[64];
    h_cat(kh, SRP3072_N, BN_BYTES, pad_g, BN_BYTES, 0, 0);
    bn_from_bytes(&g->k, kh, 64);
    g->ready = 1;
}

void srp_calc_x(u8 x[64], const u8 *salt, const u8 *I, u32 Ilen, const u8 *P, u32 Plen)
{
    u8 buf[32 + 1 + 64];
    u32 n = 0;
    for (u32 i = 0; i < Ilen && n < 32; i++) buf[n++] = I[i];
    buf[n++] = ':';
    for (u32 i = 0; i < Plen && n < sizeof(buf); i++) buf[n++] = P[i];
    u8 inner[64];
    sha512(buf, n, inner);
    h_cat(x, salt, SRP_SALT_BYTES, inner, 64, 0, 0);
}

/* K = H(S minimal bytes) */
static void calc_K(u8 K[64], const bn *S)
{
    u8 sb[BN_BYTES];
    u32 n = bn_to_bytes_min(sb, S);
    sha512(sb, n, K);
}

/* M1 = H( H(N) xor H(g) | H(I) | s | A | B | K ) */
static void calc_M1(u8 M1[64], const u8 *salt, const u8 *I, u32 Ilen,
                    const u8 A[BN_BYTES], const u8 B[BN_BYTES], const u8 K[64])
{
    static u8 buf[64 + 64 + SRP_SALT_BYTES + BN_BYTES + BN_BYTES + 64];
    u8 hN[64], hg[64], hI[64], gb = 5;
    sha512(SRP3072_N, BN_BYTES, hN);
    sha512(&gb, 1, hg);
    sha512(I, Ilen, hI);
    u32 n = 0;
    for (int i = 0; i < 64; i++) buf[n++] = hN[i] ^ hg[i];
    for (int i = 0; i < 64; i++) buf[n++] = hI[i];
    for (int i = 0; i < SRP_SALT_BYTES; i++) buf[n++] = salt[i];
    for (int i = 0; i < BN_BYTES; i++) buf[n++] = A[i];
    for (int i = 0; i < BN_BYTES; i++) buf[n++] = B[i];
    for (int i = 0; i < 64; i++) buf[n++] = K[i];
    sha512(buf, n, M1);
}

static void calc_M2(u8 M2[64], const u8 A[BN_BYTES], const u8 M1[64], const u8 K[64])
{
    static u8 buf[BN_BYTES + 64 + 64];
    u32 n = 0;
    for (int i = 0; i < BN_BYTES; i++) buf[n++] = A[i];
    for (int i = 0; i < 64; i++) buf[n++] = M1[i];
    for (int i = 0; i < 64; i++) buf[n++] = K[i];
    sha512(buf, n, M2);
}

static void calc_u(bn *u, const u8 A[BN_BYTES], const u8 B[BN_BYTES])
{
    u8 uh[64];
    h_cat(uh, A, BN_BYTES, B, BN_BYTES, 0, 0);
    bn_from_bytes(u, uh, 64);
}

/* ---------------- server ---------------- */

void srp_server_start(srp_server *s, const srp_group *g, const u8 salt[SRP_SALT_BYTES],
                      const u8 *I, u32 Ilen, const u8 *P, u32 Plen, const u8 b[SRP_PRIV_BYTES])
{
    u8 x[64];
    for (int i = 0; i < SRP_SALT_BYTES; i++) s->salt[i] = salt[i];
    s->Ilen = Ilen > 32 ? 32 : Ilen;
    for (u32 i = 0; i < s->Ilen; i++) s->I[i] = I[i];
    for (int i = 0; i < SRP_PRIV_BYTES; i++) s->b[i] = b[i];
    srp_calc_x(x, salt, s->I, s->Ilen, P, Plen);
    bn_modexp(&s->v, &g->g, x, 64, &g->m);                 /* v = g^x */
    bn gb, kv, B;
    bn_modexp(&gb, &g->g, s->b, SRP_PRIV_BYTES, &g->m);    /* g^b */
    bn_modmul(&kv, &g->k, &s->v, &g->m);
    bn_modadd(&B, &kv, &gb, &g->m);
    bn_to_bytes(s->B, &B);
    s->have_A = 0;
    for (int i = 0; i < 64; i++) x[i] = 0;
}

int srp_server_set_A(srp_server *s, const srp_group *g, const u8 *A, u32 Alen)
{
    bn a, u, vu, avu, S, B;
    if (Alen != BN_BYTES) return -1;
    bn_from_bytes(&a, A, Alen);
    if (bn_cmp(&a, &g->m.n) >= 0 || bn_is_zero(&a)) return -1;   /* A mod N == 0 */
    for (int i = 0; i < BN_BYTES; i++) s->A[i] = A[i];
    calc_u(&u, s->A, s->B);
    u8 ub[BN_BYTES];
    u32 un = bn_to_bytes_min(ub, &u);
    bn_modexp(&vu, &s->v, ub, un, &g->m);                  /* v^u */
    bn_modmul(&avu, &a, &vu, &g->m);
    bn_modexp(&S, &avu, s->b, SRP_PRIV_BYTES, &g->m);      /* (A v^u)^b */
    if (bn_is_zero(&S)) return -1;
    (void)B;
    calc_K(s->K, &S);
    s->have_A = 1;
    return 0;
}

int srp_server_check_M1(srp_server *s, const u8 *M1, u32 M1len)
{
    u8 want[64];
    if (!s->have_A || M1len != 64) return -1;
    calc_M1(want, s->salt, s->I, s->Ilen, s->A, s->B, s->K);
    if (!ct_eq(want, M1, 64)) return -1;
    for (int i = 0; i < 64; i++) s->M1[i] = want[i];
    calc_M2(s->M2, s->A, s->M1, s->K);
    return 0;
}

/* ---------------- client ---------------- */

void srp_client_start(srp_client *c, const srp_group *g, const u8 salt[SRP_SALT_BYTES],
                      const u8 *I, u32 Ilen, const u8 a[SRP_PRIV_BYTES])
{
    for (int i = 0; i < SRP_SALT_BYTES; i++) c->salt[i] = salt[i];
    c->Ilen = Ilen > 32 ? 32 : Ilen;
    for (u32 i = 0; i < c->Ilen; i++) c->I[i] = I[i];
    for (int i = 0; i < SRP_PRIV_BYTES; i++) c->a[i] = a[i];
    bn A;
    bn_modexp(&A, &g->g, c->a, SRP_PRIV_BYTES, &g->m);
    bn_to_bytes(c->A, &A);
}

int srp_client_set_B(srp_client *c, const srp_group *g, const u8 *B, u32 Blen,
                     const u8 *P, u32 Plen)
{
    bn b, u, x, gx, kgx, base, e, ux, S;
    u8 xb[64];
    if (Blen != BN_BYTES) return -1;
    bn_from_bytes(&b, B, Blen);
    if (bn_cmp(&b, &g->m.n) >= 0 || bn_is_zero(&b)) return -1;
    for (int i = 0; i < BN_BYTES; i++) c->B[i] = B[i];
    srp_calc_x(xb, c->salt, c->I, c->Ilen, P, Plen);
    bn_from_bytes(&x, xb, 64);
    calc_u(&u, c->A, c->B);
    bn_modexp(&gx, &g->g, xb, 64, &g->m);
    bn_modmul(&kgx, &g->k, &gx, &g->m);
    bn_modsub(&base, &b, &kgx, &g->m);                      /* B - k g^x */
    bn a;
    bn_from_bytes(&a, c->a, SRP_PRIV_BYTES);
    if (bn_mul_int(&ux, &u, &x) != 0) return -1;            /* u*x < 2^1024 */
    if (bn_add_int(&e, &a, &ux) != 0) return -1;            /* a + u*x */
    u8 eb[BN_BYTES];
    u32 en = bn_to_bytes_min(eb, &e);
    bn_modexp(&S, &base, eb, en, &g->m);
    calc_K(c->K, &S);
    calc_M1(c->M1, c->salt, c->I, c->Ilen, c->A, c->B, c->K);
    calc_M2(c->M2, c->A, c->M1, c->K);
    return 0;
}

int srp_client_check_M2(const srp_client *c, const u8 *M2, u32 M2len)
{
    return (M2len == 64 && ct_eq(c->M2, M2, 64)) ? 0 : -1;
}
