/* srp3072.h - SRP-6a, 3072-bit group (RFC 3526 group 15, g=5), SHA-512.
 *
 * Conventions (HomeKit/AirPlay pair-setup profile, RFC 5054 style):
 *   x  = H(s | H(I ":" P))
 *   v  = g^x mod N
 *   k  = H(N | PAD(g))          u = H(PAD(A) | PAD(B))     PAD = left-pad to 384
 *   B  = (k*v + g^b) mod N
 *   S  = (A * v^u)^b mod N      K = H(S)   (S as minimal big-endian bytes)
 *   M1 = H( H(N) xor H(g) | H(I) | s | A | B | K )   A,B as 384-byte wire values
 *   M2 = H( A | M1 | K )
 * Both sides are implemented so the offline tests can run a complete exchange.
 * The random private values are supplied by the caller (injectable RNG). */
#ifndef SRP3072_H
#define SRP3072_H
#include "bn3072.h"

#define SRP_SALT_BYTES 16
#define SRP_PRIV_BYTES 32          /* 256-bit private exponents */

typedef struct {
    bn_mont m;
    bn g;
    bn k;
    int ready;
} srp_group;

typedef struct {
    u8 salt[SRP_SALT_BYTES];
    u8 I[32]; u32 Ilen;
    bn v;
    u8 b[SRP_PRIV_BYTES];
    u8 B[BN_BYTES];
    u8 A[BN_BYTES];
    u8 K[64];
    u8 M1[64];
    u8 M2[64];
    int have_A;
} srp_server;

typedef struct {
    u8 salt[SRP_SALT_BYTES];
    u8 I[32]; u32 Ilen;
    u8 a[SRP_PRIV_BYTES];
    u8 A[BN_BYTES];
    u8 B[BN_BYTES];
    u8 K[64];
    u8 M1[64];
    u8 M2[64];
} srp_client;

/* one-time group setup (about 6144 modular doublings; cheap) */
void srp_group_init(srp_group *g);

/* x = H(s | H(I ":" P)) as 64 bytes */
void srp_calc_x(u8 x[64], const u8 *salt, const u8 *I, u32 Ilen, const u8 *P, u32 Plen);

/* ---- accessory side ---- */
void srp_server_start(srp_server *s, const srp_group *g, const u8 salt[SRP_SALT_BYTES],
                      const u8 *I, u32 Ilen, const u8 *P, u32 Plen, const u8 b[SRP_PRIV_BYTES]);
/* feed the controller's A (384 bytes); 0 ok, -1 if A mod N == 0 or malformed */
int  srp_server_set_A(srp_server *s, const srp_group *g, const u8 *A, u32 Alen);
/* constant-time compare of controller proof; 0 if valid. Fills s->M2. */
int  srp_server_check_M1(srp_server *s, const u8 *M1, u32 M1len);

/* ---- controller side (tests / mock iPhone) ---- */
void srp_client_start(srp_client *c, const srp_group *g, const u8 salt[SRP_SALT_BYTES],
                      const u8 *I, u32 Ilen, const u8 a[SRP_PRIV_BYTES]);
/* process B and password; computes K, M1. 0 ok, -1 if B mod N == 0 */
int  srp_client_set_B(srp_client *c, const srp_group *g, const u8 *B, u32 Blen,
                      const u8 *P, u32 Plen);
int  srp_client_check_M2(const srp_client *c, const u8 *M2, u32 M2len);

#endif
