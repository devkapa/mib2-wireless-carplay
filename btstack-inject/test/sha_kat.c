/* sha_kat.c -- host known-answer test for the btstack hash-gate SHA-256 (src/sha256_min.h).
 *
 * This is the test that was missing: the module's hash gate is what decides whether libbtiap.so
 * activates on the car, and its digest routine never ran anywhere on host before. A length-%64
 * bug here silently inverts the gate (it computed a wrong hash for the 1,846,503-byte btstack and
 * so could never match the pinned value). We check:
 *   1. NIST FIPS 180-4 vectors ("" and "abc") and a multi-block vector, byte-exact.
 *   2. Every length class 0..130 against a trusted reference (so no block boundary regresses).
 *   3. If the real btstack is present, that the routine reproduces the pinned gate hash.
 *
 * Build/run: cc -std=c11 -Wall -Wextra -Werror -O2 test/sha_kat.c -o out/sha_kat && out/sha_kat
 * (wired into build.sh). Exit 0 = all pass.
 */
#include <string.h>   /* provides memcpy for sha256_min.h */
#include <stdio.h>
#include <stdlib.h>
#include "../src/sha256_min.h"
#include "../src/btiap_syms.h"   /* BTSTACK_EXPECT_SHA256 (the pinned gate hash) */

static void hexof(const uint8_t d[32], char out[65])
{
    static const char *hx = "0123456789abcdef";
    for (int i = 0; i < 32; i++) { out[2*i] = hx[d[i] >> 4]; out[2*i+1] = hx[d[i] & 0xf]; }
    out[64] = 0;
}
static void hash(const uint8_t *p, size_t n, char out[65])
{
    struct sha256 c; uint8_t d[32];
    sha256_init(&c); sha256_absorb(&c, p, n); sha256_digest(&c, d); hexof(d, out);
}

/* a tiny independent reference SHA-256 (distinct code) for the length-sweep cross-check */
#define RR(x,n) (((x)>>(n))|((x)<<(32-(n))))
static void ref_sha256(const uint8_t *m, size_t len, char out[65])
{
    static const uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
    uint32_t H[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    size_t padded = ((len + 8) / 64 + 1) * 64;
    uint8_t *b = calloc(padded, 1);
    memcpy(b, m, len); b[len] = 0x80;
    uint64_t bl = (uint64_t)len << 3;
    for (int i = 0; i < 8; i++) b[padded - 1 - i] = (uint8_t)(bl >> (8 * i));
    for (size_t o = 0; o < padded; o += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = (b[o+4*i]<<24)|(b[o+4*i+1]<<16)|(b[o+4*i+2]<<8)|b[o+4*i+3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = RR(w[i-15],7)^RR(w[i-15],18)^(w[i-15]>>3);
            uint32_t s1 = RR(w[i-2],17)^RR(w[i-2],19)^(w[i-2]>>10);
            w[i] = w[i-16]+s0+w[i-7]+s1;
        }
        uint32_t a=H[0],bb=H[1],cc=H[2],d=H[3],e=H[4],f=H[5],g=H[6],h=H[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = h+(RR(e,6)^RR(e,11)^RR(e,25))+((e&f)^(~e&g))+K[i]+w[i];
            uint32_t t2 = (RR(a,2)^RR(a,13)^RR(a,22))+((a&bb)^(a&cc)^(bb&cc));
            h=g;g=f;f=e;e=d+t1;d=cc;cc=bb;bb=a;a=t1+t2;
        }
        H[0]+=a;H[1]+=bb;H[2]+=cc;H[3]+=d;H[4]+=e;H[5]+=f;H[6]+=g;H[7]+=h;
    }
    free(b);
    uint8_t dg[32];
    for (int i = 0; i < 8; i++) { dg[4*i]=H[i]>>24;dg[4*i+1]=H[i]>>16;dg[4*i+2]=H[i]>>8;dg[4*i+3]=H[i]; }
    hexof(dg, out);
}

static int fails;
static void expect(const char *what, const char *got, const char *want)
{
    if (strcmp(got, want) == 0) { printf("  ok   %s\n", what); }
    else { printf("  FAIL %s\n        got  %s\n        want %s\n", what, got, want); fails++; }
}

int main(void)
{
    char h[65];
    hash((const uint8_t *)"", 0, h);
    expect("NIST empty string", h, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    hash((const uint8_t *)"abc", 3, h);
    expect("NIST \"abc\"", h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    hash((const uint8_t *)"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, h);
    expect("NIST 2-block (56B)", h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    /* length sweep 0..130: catches any block-boundary / padding regression */
    static uint8_t buf[130];
    for (int i = 0; i < 130; i++) buf[i] = (uint8_t)(i * 37 + 11);
    int sweep_ok = 1;
    for (int n = 0; n <= 130; n++) {
        char a[65], b[65];
        hash(buf, (size_t)n, a); ref_sha256(buf, (size_t)n, b);
        if (strcmp(a, b)) { printf("  FAIL length sweep n=%d: %s != %s\n", n, a, b); fails++; sweep_ok = 0; }
    }
    if (sweep_ok) printf("  ok   length sweep 0..130 bytes vs independent reference\n");

    /* if the real target is present, prove the routine reproduces the pinned gate hash */
    FILE *f = fopen(BTSTACK_PATH, "rb");
    if (!f) f = fopen("../../../work/scratch/k4525-btstack/eso/bin/apps/btstack", "rb");
    if (f) {
        struct sha256 c; uint8_t d[32]; static uint8_t rd[16384]; size_t n;
        sha256_init(&c);
        while ((n = fread(rd, 1, sizeof rd, f)) > 0) sha256_absorb(&c, rd, n);
        fclose(f);
        sha256_digest(&c, d); hexof(d, h);
        expect("real btstack == pinned gate hash", h, BTSTACK_EXPECT_SHA256);
    } else {
        printf("  skip real btstack hash (binary not present on this host)\n");
    }

    printf("%s: %d failure(s)\n", fails ? "SHA KAT FAIL" : "SHA KAT PASS", fails);
    return fails ? 1 : 0;
}
