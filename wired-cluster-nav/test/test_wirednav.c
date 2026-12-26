/* Host test of the parts of libwirednav that need no stock module: frame reader, refusal rules, asking, snapshot. */
#define WN_DIR "out/"
#include "../src/wirednav.c"
static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("  FAIL %d: %s\n", __LINE__, #c); } } while (0)

static int sent; static unsigned char last[64]; static unsigned lastn;
static int raw(void *c, const void *m, unsigned n) { (void)c; sent++; memcpy(last, m, n); lastn = n; return 0; }
static unsigned char seqno;
static unsigned mk(unsigned char *f, unsigned char ctl, const unsigned char *p, unsigned n)
{
    unsigned len = n ? 10 + n : 9, i, s = 0;
    f[0] = 0xff; f[1] = 0x5a; f[2] = (unsigned char)(len >> 8); f[3] = (unsigned char)len; f[4] = ctl; f[5] = seqno; f[6] = 0; f[7] = n ? 1 : 0;
    for (i = 0; i < 8; i++) s += f[i];
    f[8] = (unsigned char)-s;
    for (s = 0, i = 0; i < n; i++) s += f[9 + i] = p[i];
    if (n) f[9 + n] = (unsigned char)-s;
    return len;
}
static unsigned msg(unsigned char *f, csm_w *w) { int n = csm_end(w); seqno++; return mk(f, 0x40, w->buf, (unsigned)n); }
static unsigned simple(unsigned char *f, unsigned short id) { unsigned char b[32]; csm_w w; csm_begin(&w, b, sizeof b, id); return msg(f, &w); }
static unsigned update(unsigned char *f, int state, unsigned man, const char *road)
{
    unsigned char b[256]; csm_w w;
    csm_begin(&w, b, sizeof b, M_RG_UPDATE);
    csm_u16(&w, 0, WN_COMP); csm_u8(&w, 1, (unsigned char)state); csm_str(&w, 3, road); csm_u32(&w, 10, man); csm_u16(&w, 13, 0);
    return msg(f, &w);
}
static unsigned turn(unsigned char *f, unsigned idx, unsigned type)
{
    unsigned char b[256]; csm_w w;
    csm_begin(&w, b, sizeof b, M_RG_MAN);
    csm_u16(&w, 0, WN_COMP); csm_u16(&w, 1, (unsigned short)idx); csm_u8(&w, 3, (unsigned char)type); csm_str(&w, 4, "Second Street");
    return msg(f, &w);
}
static void in(const unsigned char *f, unsigned n, unsigned step) { while (n) { unsigned k = n < step ? n : step; tap(f, k); f += k; n -= k; } }
static char *slurp(const char *p) { static char t[8192]; FILE *f = fopen(p, "r"); size_t n = f ? fread(t, 1, sizeof t - 1, f) : 0; if (f) fclose(f); t[n] = 0; return t; }
static int has(const char *s) { return strstr(slurp(WN_OUT), s) != 0; }
static void syn(void) { unsigned char f[64], p[4] = { 1, 2, 3, 4 }; seqno = (unsigned char)(rand() & 0xff); in(f, mk(f, 0x80, p, 4), 64); tick(); /* authentication takes far longer than one step */ }

int main(void)
{
    static unsigned char f[70000], big[66000];
    unsigned n, i;
    int k;
    s_raw = raw; g_ctx = f;
    unlink(WN_OUT); unlink(WN_LOG); unlink(WN_OFF);
    prepare();
    CHECK(has("live=0\n") && has("version=wirednav-1\n"));

    /* handshake: nothing is asked before both answers, then once after half a second */
    syn(); g_added = 7;
    in(f, simple(f, 0xAA05), 3);
    for (k = 0; k < 100; k++) tick();
    CHECK(sent == 0);
    in(f, simple(f, 0x1D02), 1);
    for (k = 0; k < 11; k++) tick();
    CHECK(sent == 0);
    for (k = 0; k < 3; k++) tick();
    CHECK(sent == 1 && lastn == 24 && last[4] == 0x52 && last[5] == 0 && last[10] == 0x52 && last[11] == 0);
    for (k = 0; k < 160; k++) tick();
    CHECK(sent == 4);
    for (k = 0; k < 60000; k++) tick();
    CHECK(sent == 15);                                    /* 5 quick ones, 10 slow ones, then silence */

    /* the same bytes in every cut give the same result */
    for (i = 1; i < 40; i++) {
        syn();
        in(f, simple(f, 0xAA05), i); in(f, simple(f, 0x1D02), i);
        in(f, turn(f, 0, 2), i); in(f, update(f, 1, 1200 + i, "First Street"), i);
        tick();
        char t[40]; snprintf(t, sizeof t, "man_dist_m=%u\n", 1200 + i);
        CHECK(has(t) && has("road=First Street\n") && has("m1_type=2\n") && has("m1_after=Second Street\n") && has("live=1\n"));
    }
    sent = 0;
    for (k = 0; k < 2000; k++) tick();
    CHECK(sent == 0);                                     /* it answers: no more asking */

    /* garbage, a damaged frame, a repeated frame, an oversized one */
    in((const unsigned char *)"\xff\x55\x02\x00\xee\x10\xff\xff\x5a\x00", 10, 10);
    n = update(f, 1, 900, "X"); in(f, n, 7); tick(); CHECK(has("man_dist_m=900\n"));
    n = update(f, 1, 800, "X"); f[n - 3] ^= 1; in(f, n, 50); tick(); CHECK(has("man_dist_m=900\n"));
    f[n - 3] ^= 1; in(f, n, 50); tick(); CHECK(has("man_dist_m=800\n"));
    { unsigned char old[400]; unsigned on = n; memcpy(old, f, n);
      n = update(f, 1, 700, "X"); in(f, n, 50); in(old, on, 50); tick(); CHECK(has("man_dist_m=700\n")); }
    for (i = 0; i < 60000; i++) big[i] = (unsigned char)(rand() >> 3);
    seqno++; n = mk(f, 0x40, big, 60000); in(f, n, 512);
    n = update(f, 1, 600, "X"); in(f, n, 512); tick(); CHECK(has("man_dist_m=600\n"));

    /* sequence numbers wrap, the ring wraps, nothing is lost at 25 messages per step */
    for (k = 0; k < 1500; k++) { n = update(f, 1, 5000 + (unsigned)k, "A road with a long name so that the ring wraps often"); in(f, n, 100); if (k % 25 == 24) tick(); }
    CHECK(has("man_dist_m=6499\n") && g_lost == 0);
    for (k = 0; k < (int)(RING / 20); k++) { n = update(f, 1, 1, "full"); in(f, n, 512); }    /* more than the ring holds */
    CHECK(g_lost > 0);
    tick(); n = update(f, 1, 77, "after"); in(f, n, 512); tick(); CHECK(has("man_dist_m=77\n"));

    /* the route ends; the link restarts */
    n = update(f, 0, 0, ""); in(f, n, 512); tick(); CHECK(has("state=0\n"));
    syn(); tick(); CHECK(has("live=0\n"));

    /* refusals: not ours -> stay; ours -> out for good; a second one of any kind -> out */
    { unsigned char b[64]; csm_w w; struct { int id, val, len, shed; } t[] = {
          { 10, 0, 0, 0 }, { 6, 0x4154, 2, 0 }, { 6, 0x5200, 2, 1 }, { 7, 0x5204, 2, 1 }, { 6, 0, 0, 1 }, { 30, 0, 0, 1 } };
      for (i = 0; i < sizeof t / sizeof t[0]; i++) {
          g_shed = 0; syn(); g_added = 7;
          csm_begin(&w, b, sizeof b, M_IDENT_REJ);
          if (t[i].len) csm_u16(&w, (unsigned short)t[i].id, (unsigned short)t[i].val); else csm_flag(&w, (unsigned short)t[i].id);
          in(f, msg(f, &w), 512);
          CHECK(g_shed == t[i].shed);
      }
      g_shed = 0; syn(); g_added = 7;
      for (i = 0; i < 2; i++) { csm_begin(&w, b, sizeof b, M_IDENT_REJ); csm_flag(&w, 10); in(f, msg(f, &w), 512); }
      CHECK(g_shed == 1);
      CHECK(slurp(WN_OFF)[0] == 0 && access(WN_OFF, F_OK) != 0);
      tick(); CHECK(access(WN_OFF, F_OK) == 0);
      sent = 0; in(f, simple(f, 0xAA05), 9); in(f, simple(f, 0x1D02), 9);
      for (k = 0; k < 500; k++) tick();
      CHECK(sent == 0); }

    /* random bytes never crash the reader */
    for (k = 0; k < 3000; k++) { for (i = 0; i < 700; i++) f[i] = (unsigned char)(rand() % 5 ? rand() : i % 2 ? 0x5a : 0xff); in(f, 700, 1 + (unsigned)rand() % 600); if (k % 9 == 0) tick(); }
    { char *l = slurp(WN_LOG); CHECK(!strstr(l, "Street") && !strstr(l, "road")); }
    printf("test_wirednav: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
