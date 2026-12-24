/* SRP-3072 offline validation.
 *  1. the embedded prime equals the RFC 3526 group-15 prime re-derived from its
 *     definition (2^3072 - 2^3008 - 1 + 2^64*(floor(2^2942*pi)+1690314)),
 *     which the generator also proves is a safe prime;
 *  2. 3072-bit modular exponentiation matches python big-integer pow();
 *  3. a full SRP-6a exchange (both roles) reproduces python's A, B, x, v, K,
 *     M1, M2 byte for byte, and a wrong password / degenerate A is rejected. */
#include "t.h"
#include "vectors_gen.h"
#include "srp3072.h"
#include "srp3072_n.h"
#ifndef T_NO_STDIO
#include <time.h>
#define T_CLOCK() clock()
#define T_CPS CLOCKS_PER_SEC
#else
#define T_CLOCK() 0
#define T_CPS 1
#endif

int main(void)
{
    static srp_group grp;
    static srp_server srv;
    static srp_client cli;
    long t0 = (long)T_CLOCK();

    T_EQ(SRP3072_N, VEC_N, 384, "N != RFC 3526 group 15 prime");
    srp_group_init(&grp);

    /* modexp */
    for (unsigned i = 0; i < sizeof(BN_VECS) / sizeof(BN_VECS[0]); i++) {
        bn base, r; u8 out[384];
        bn_from_bytes(&base, BN_VECS[i].base, 384);
        bn_modexp(&r, &base, BN_VECS[i].exp, BN_VECS[i].exp_len, &grp.m);
        bn_to_bytes(out, &r);
        T_EQ(out, BN_VECS[i].want, 384, "modexp case %u", i);
    }
    /* g^x mod p for the RFC group, exactly the 'proof' g^x: x from the generator */
    {
        bn r, g5; u8 out[384];
        bn_set_u32(&g5, 5);
        bn_modexp(&r, &g5, SRP_X, 64, &grp.m);
        bn_to_bytes(out, &r);
        T_EQ(out, SRP_V, 384, "v = g^x mod N");
    }
    /* modmul / modadd / modsub sanity vs identities */
    {
        bn a, b, s, d, back; u8 nb[384];
        bn_from_bytes(&a, SRP_A_PUB, 384); bn_from_bytes(&b, SRP_B_PUB, 384);
        bn_modadd(&s, &a, &b, &grp.m); bn_modsub(&d, &s, &b, &grp.m);
        T_OK(bn_cmp(&d, &a) == 0, "(a+b)-b != a");
        bn_modsub(&back, &a, &a, &grp.m); T_OK(bn_is_zero(&back), "a-a != 0");
        bn_modsub(&d, &b, &a, &grp.m); bn_modadd(&back, &d, &a, &grp.m);
        T_OK(bn_cmp(&back, &b) == 0, "(b-a)+a != b");
        bn_to_bytes(nb, &grp.m.n); (void)nb;
    }

    /* full exchange against the python reference */
    u8 x[64];
    srp_calc_x(x, SRP_SALT, (const u8 *)"Pair-Setup", 10, (const u8 *)SRP_CODE, 4);
    T_EQ(x, SRP_X, 64, "x");
    srp_server_start(&srv, &grp, SRP_SALT, (const u8 *)"Pair-Setup", 10, (const u8 *)SRP_CODE, 4, SRP_B_PRIV);
    T_EQ(srv.B, SRP_B_PUB, 384, "B");
    srp_client_start(&cli, &grp, SRP_SALT, (const u8 *)"Pair-Setup", 10, SRP_A_PRIV);
    T_EQ(cli.A, SRP_A_PUB, 384, "A");
    T_OK(srp_client_set_B(&cli, &grp, srv.B, 384, (const u8 *)SRP_CODE, 4) == 0, "client set_B");
    T_OK(srp_server_set_A(&srv, &grp, cli.A, 384) == 0, "server set_A");
    T_EQ(srv.K, SRP_K, 64, "server K"); T_EQ(cli.K, SRP_K, 64, "client K");
    T_EQ(cli.M1, SRP_M1, 64, "client M1");
    T_OK(srp_server_check_M1(&srv, cli.M1, 64) == 0, "server rejected valid M1");
    T_EQ(srv.M2, SRP_M2, 64, "server M2");
    T_OK(srp_client_check_M2(&cli, srv.M2, 64) == 0, "client rejected valid M2");

    /* wrong password: client derives a different K/M1, server must reject */
    {
        static srp_client bad;
        srp_client_start(&bad, &grp, SRP_SALT, (const u8 *)"Pair-Setup", 10, SRP_A_PRIV);
        srp_client_set_B(&bad, &grp, srv.B, 384, (const u8 *)"0000", 4);
        static srp_server s2;
        srp_server_start(&s2, &grp, SRP_SALT, (const u8 *)"Pair-Setup", 10, (const u8 *)SRP_CODE, 4, SRP_B_PRIV);
        srp_server_set_A(&s2, &grp, bad.A, 384);
        T_OK(srp_server_check_M1(&s2, bad.M1, 64) != 0, "wrong PIN accepted");
    }
    /* degenerate A: 0, N, 2N-style (A mod N == 0) */
    {
        u8 z[384]; memset(z, 0, 384);
        T_OK(srp_server_set_A(&srv, &grp, z, 384) != 0, "A=0 accepted");
        T_OK(srp_server_set_A(&srv, &grp, SRP3072_N, 384) != 0, "A=N accepted");
        T_OK(srp_server_set_A(&srv, &grp, SRP_A_PUB, 383) != 0, "short A accepted");
    }
    printf("SRP-3072: RFC 3526 prime, modexp, full exchange vs python reference (%.2f s host)\n",
           (double)((long)T_CLOCK() - t0) / T_CPS);
    return t_done("selftest_srp");
}
