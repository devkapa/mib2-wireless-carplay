/* Link layer tests: (1) byte vectors from the stock driver log, (2) engine<->engine over a hostile channel. */
#include "harness.h"

/* ---- 1. vectors from work/captures/2026-10-08_w2-trial3/wcar/w2/iap2_01_3453051.log ---- */
static void vectors(void)
{
    /* car SYN, log line 28 */
    static const uint8_t car_syn[29] = {0xFF,0x5A,0x00,0x1D,0x80,0xEB,0x00,0x00,0x1F,
        0x01,0x01,0x10,0x00,0x07,0xD0,0x00,0x16,0x1E,0x01,0x01,0x00,0x02,0x02,0x01,0x01,0x03,0x02,0x01,0xD5};
    /* phone SYN+ACK, log line 29 */
    static const uint8_t ph_synack[29] = {0xFF,0x5A,0x00,0x1D,0xC0,0x77,0xEB,0x00,0x68,
        0x01,0x7F,0xFF,0xFF,0x07,0xD0,0x00,0x16,0x1E,0x01,0x01,0x00,0x02,0x02,0x01,0x01,0x03,0x02,0x01,0x69};
    static const uint8_t car_ack[9]    = {0xFF,0x5A,0x00,0x09,0x40,0xEB,0x77,0x00,0xFC};
    static const uint8_t ph_startid[9] = {0xFF,0x5A,0x00,0x10,0x40,0x78,0xEB,0x01,0xF3};   /* header of 1D00 packet */
    static const uint8_t car_ident[9]  = {0xFF,0x5A,0x01,0xB0,0x40,0xEC,0x78,0x01,0x51};   /* header of 1D01, len 432 */
    static const uint8_t car_cert[9]   = {0xFF,0x5A,0x03,0xA0,0x40,0xED,0x7A,0x01,0x5C};   /* header of AA01, len 928 */
    uint8_t out[64], pl[32];
    iap2_params p;
    size_t n;

    printf("[vectors from stock log]\n");
    CHECK(iap2_cksum(car_syn, 8) == car_syn[8]);
    CHECK(iap2_cksum(ph_synack, 8) == ph_synack[8]);
    CHECK(iap2_cksum(car_syn + 9, 19) == car_syn[28]);
    CHECK(iap2_cksum(ph_synack + 9, 19) == ph_synack[28]);

    memset(&p, 0, sizeof(p));
    p.max_out = 1; p.max_len = 0x1000; p.retx_ms = 2000; p.ack_ms = 22; p.max_retx = 30; p.max_ack = 1; p.nsess = 3;
    p.sess[0].id = 1; p.sess[0].kind = 0; p.sess[0].ver = 2;
    p.sess[1].id = 2; p.sess[1].kind = 1; p.sess[1].ver = 1;
    p.sess[2].id = 3; p.sess[2].kind = 2; p.sess[2].ver = 1;
    n = iap2_syn_payload(pl, &p);
    CHECK(n == 19);
    n = iap2_pkt_build(out, IAP2_SYN, 0xEB, 0, 0, pl, n);
    CHECK(n == 29 && memcmp(out, car_syn, 29) == 0);

    CHECK(iap2_syn_parse(ph_synack + 9, 19, &p) == 0);
    CHECK(p.max_out == 0x7F && p.max_len == 0xFFFF && p.retx_ms == 2000 && p.ack_ms == 22 && p.max_retx == 30 && p.max_ack == 1);
    CHECK(p.nsess == 3 && p.sess[0].id == 1 && p.sess[0].kind == 0 && p.sess[2].kind == 2);

    n = iap2_pkt_build(out, IAP2_ACK, 0xEB, 0x77, 0, 0, 0);
    CHECK(n == 9 && memcmp(out, car_ack, 9) == 0);
    {   /* 1D00 StartIdentification: 40 40 00 06 1D 00 */
        static const uint8_t csm[6] = {0x40,0x40,0x00,0x06,0x1D,0x00};
        n = iap2_pkt_build(out, IAP2_ACK, 0x78, 0xEB, 1, csm, 6);
        CHECK(n == 16 && memcmp(out, ph_startid, 9) == 0);   /* log: n=16 */
    }
    {   /* header-only check of the two big car packets: len field = 9 + csm + 1 */
        CHECK(iap2_cksum(car_ident, 8) == car_ident[8]);
        CHECK(iap2_cksum(car_cert, 8) == car_cert[8]);
        CHECK(((car_ident[2] << 8) | car_ident[3]) == 9 + 422 + 1);
        CHECK(((car_cert[2] << 8) | car_cert[3]) == 9 + 918 + 1);
    }
    {   /* CSM size arithmetic confirmed by the log: flag n=4, u8 param n=5, str "en" n=7 */
        uint8_t b[64];
        csm_w w;
        csm_begin(&w, b, sizeof(b), 0x4E0A);
        csm_str(&w, 0, "en");
        CHECK(csm_end(&w) == 6 + 7);                       /* log: DeviceLanguageUpdate n=13 */
        csm_begin(&w, b, sizeof(b), 0xAE03);
        csm_u16(&w, 0, 1000); csm_u8(&w, 1, 1);
        CHECK(csm_end(&w) == 17);                          /* log: PowerSourceUpdate n=17, AvailableCurrent 03 E8 */
        CHECK(b[10] == 0x03 && b[11] == 0xE8);
    }
}

/* ---- 2. two engines over a hostile channel ---- */
typedef struct {
    iap2_link l;
    chan *out;
    uint32_t *clock;
    int up, down_reason, downs;
    int next_expected;        /* messages carry a counter in bytes 0..3 */
    int got, bad;
    int total_len;
} side;

static void s_tx(void *u, const uint8_t *d, size_t n) { side *s = (side *)u; chan_send(s->out, d, n); }
static void s_up(void *u) { ((side *)u)->up = 1; }
static void s_down(void *u, int r) { side *s = (side *)u; s->up = 0; s->downs++; s->down_reason = r; }
static void s_msg(void *u, uint8_t sess, const uint8_t *d, size_t n)
{
    side *s = (side *)u;
    uint32_t id;
    size_t i;
    (void)sess;
    if (n < 6) { s->bad++; return; }
    id = ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) | ((uint32_t)d[2] << 8) | d[3];
    if ((int)id != s->next_expected) { s->bad++; return; }
    for (i = 4; i < n; i++) if (d[i] != (uint8_t)(id * 7 + i)) { s->bad++; return; }
    s->next_expected++;
    s->got++;
    s->total_len += (int)n;
}
static void s_rx(void *u, const uint8_t *d, size_t n) { side *s = (side *)u; iap2_link_feed(&s->l, d, n, *s->clock); }

static void side_init(side *s, chan *out, uint32_t *clock, int initiator, uint8_t seq, uint8_t win)
{
    iap2_link_cfg c;
    memset(s, 0, sizeof(*s));
    memset(&c, 0, sizeof(c));
    s->out = out; s->clock = clock;
    c.initiator = initiator; c.init_seq = seq;
    iap2_default_params(&c.params);
    c.params.max_out = win;
    c.params.retx_ms = 300; c.params.ack_ms = 40; c.params.max_retx = 30; c.params.max_ack = 2;
    c.user = s; c.tx = s_tx; c.on_up = s_up; c.on_down = s_down; c.on_msg = s_msg;
    iap2_link_init(&s->l, &c, *clock);
}

static void mk(uint8_t *b, uint32_t id, size_t n)
{
    size_t i;
    b[0] = (uint8_t)(id >> 24); b[1] = (uint8_t)(id >> 16); b[2] = (uint8_t)(id >> 8); b[3] = (uint8_t)id;
    for (i = 4; i < n; i++) b[i] = (uint8_t)(id * 7 + i);
}

static int g_quiet;

static void run_scenario(const char *name, int loss, int dup, int reorder, int corrupt, uint32_t seed, int nmsg)
{
    uint32_t clock = 1000;
    chan ab, ba;
    side *A = (side *)calloc(1, sizeof(side)), *B = (side *)calloc(1, sizeof(side));
    int sent_a = 0, sent_b = 0, steps = 0;
    uint8_t buf[IAP2_TX_MAX];

    if (!g_quiet) printf("[%s loss=%d%% dup=%d%% reorder=%d%% corrupt=%d%% seed=%u]\n", name, loss, dup, reorder, corrupt, seed);
    g_rng = seed;
    chan_init(&ab, &clock); chan_init(&ba, &clock);
    ab.loss = ba.loss = loss; ab.dup = ba.dup = dup; ab.reorder = ba.reorder = reorder; ab.corrupt = ba.corrupt = corrupt;
    side_init(A, &ab, &clock, 1, 0xEB, 5);
    side_init(B, &ba, &clock, 0, 0x77, 3);

    while (steps++ < 200000 && (A->got < nmsg || B->got < nmsg)) {
        clock += 5;
        chan_deliver(&ab, s_rx, B);
        chan_deliver(&ba, s_rx, A);
        iap2_link_tick(&A->l, clock);
        iap2_link_tick(&B->l, clock);
        if (A->up && B->up) {
            if (sent_a < nmsg) {
                size_t n = 6 + rnd() % (IAP2_TX_MAX - 6);
                if (rnd() % 3 == 0) n = 6 + rnd() % 40;
                mk(buf, (uint32_t)sent_a, n);
                if (iap2_link_send(&A->l, A->l.ctrl_sess, buf, n, clock) == 0) sent_a++;
            }
            if (sent_b < nmsg && (rnd() & 1)) {
                size_t n = 6 + rnd() % 300;
                mk(buf, (uint32_t)sent_b, n);
                if (iap2_link_send(&B->l, B->l.ctrl_sess, buf, n, clock) == 0) sent_b++;
            }
        }
    }
    if (!g_quiet) printf("  steps=%d virtual=%ums  A->B %d/%d  B->A %d/%d  retx A=%u B=%u dup A=%u B=%u ooo A=%u B=%u eakTx A=%u B=%u eakRx A=%u B=%u badhdr A=%u B=%u badpl A=%u B=%u  chan dropped %u+%u\n",
           steps, clock - 1000, B->got, nmsg, A->got, nmsg, A->l.n_retx, B->l.n_retx, A->l.n_dup, B->l.n_dup,
           A->l.n_ooo, B->l.n_ooo, A->l.n_eak_tx, B->l.n_eak_tx, A->l.n_eak_rx, B->l.n_eak_rx,
           A->l.n_bad_hdr, B->l.n_bad_hdr, A->l.n_bad_payload, B->l.n_bad_payload, ab.dropped, ba.dropped);
    CHECK(B->got == nmsg && A->got == nmsg);          /* every message exactly once, in order */
    CHECK(A->bad == 0 && B->bad == 0);                /* no corruption, duplication or reordering delivered */
    CHECK(A->downs == 0 && B->downs == 0);
    chan_free(&ab); chan_free(&ba);
    free(A); free(B);
}

static void failure_modes(void)
{
    uint32_t clock = 1000;
    chan ab, ba;
    side *A = (side *)calloc(1, sizeof(side)), *B = (side *)calloc(1, sizeof(side));
    uint8_t buf[64];
    int i;

    printf("[failure modes]\n");
    g_rng = 99;
    chan_init(&ab, &clock); chan_init(&ba, &clock);
    side_init(A, &ab, &clock, 1, 0x10, 5);
    side_init(B, &ba, &clock, 0, 0x20, 5);
    for (i = 0; i < 400 && !(A->up && B->up); i++) {
        clock += 5; chan_deliver(&ab, s_rx, B); chan_deliver(&ba, s_rx, A);
        iap2_link_tick(&A->l, clock); iap2_link_tick(&B->l, clock);
    }
    CHECK(A->up && B->up);
    CHECK(A->l.ctrl_sess == IAP2_SESS_CONTROL && B->l.ctrl_sess == IAP2_SESS_CONTROL);

    /* oversize and not-up rejections */
    CHECK(iap2_link_send(&A->l, A->l.ctrl_sess, buf, IAP2_TX_MAX + 1, clock) == -2);
    CHECK(iap2_link_send(&A->l, A->l.ctrl_sess, buf, 0, clock) == -2);

    /* black hole: sender must give up after max_retx and report it */
    ab.blackhole = 1;
    mk(buf, 0, 16);
    CHECK(iap2_link_send(&A->l, A->l.ctrl_sess, buf, 16, clock) == 0);
    for (i = 0; i < 20000 && A->up; i++) {
        clock += 5; chan_deliver(&ab, s_rx, B); chan_deliver(&ba, s_rx, A);
        iap2_link_tick(&A->l, clock); iap2_link_tick(&B->l, clock);
    }
    CHECK(!A->up && A->down_reason == IAP2_DOWN_RETX);
    CHECK(A->l.n_retx >= 30);
    CHECK(A->l.state == IAP2_ST_DETECT);                 /* falls back to detect and starts over */

    /* link recovers when the channel is back: A (initiator) renegotiates, B sees the peer SYN while up and resyncs */
    ab.blackhole = 0;
    B->next_expected = 0; A->next_expected = 0;
    for (i = 0; i < 3000 && !(A->up && B->up && A->l.state == IAP2_ST_UP && B->l.state == IAP2_ST_UP); i++) {
        clock += 5; chan_deliver(&ab, s_rx, B); chan_deliver(&ba, s_rx, A);
        iap2_link_tick(&A->l, clock); iap2_link_tick(&B->l, clock);
    }
    CHECK(A->l.state == IAP2_ST_UP && B->l.state == IAP2_ST_UP);
    mk(buf, 0, 20);
    CHECK(iap2_link_send(&A->l, A->l.ctrl_sess, buf, 20, clock) == 0);
    for (i = 0; i < 400; i++) {
        clock += 5; chan_deliver(&ab, s_rx, B); chan_deliver(&ba, s_rx, A);
        iap2_link_tick(&A->l, clock); iap2_link_tick(&B->l, clock);
    }
    CHECK(B->got >= 1);

    /* garbage, a truncated header and a fake detect prefix before valid traffic must not wedge the parser */
    {
        uint8_t junk[40], pk[24];
        int before = A->got;
        memset(junk, 0xFF, sizeof(junk));
        junk[7] = 0x5A; junk[20] = 0x55; junk[21] = 0x02;
        iap2_link_feed(&A->l, junk, sizeof(junk), clock);
        mk(pk, (uint32_t)A->next_expected, 12);
        CHECK(iap2_link_send(&B->l, B->l.ctrl_sess, pk, 12, clock) == 0);
        for (i = 0; i < 200; i++) {
            clock += 5; chan_deliver(&ab, s_rx, B); chan_deliver(&ba, s_rx, A);
            iap2_link_tick(&A->l, clock); iap2_link_tick(&B->l, clock);
        }
        CHECK(A->got == before + 1);
    }
    chan_free(&ab); chan_free(&ba);
    free(A); free(B);
}

int main(void)
{
    vectors();
    run_scenario("clean", 0, 0, 0, 0, 1, 300);
    run_scenario("loss", 10, 0, 0, 0, 2, 300);
    run_scenario("heavy loss", 30, 0, 0, 0, 3, 200);
    run_scenario("dup+reorder", 0, 20, 30, 0, 4, 300);
    run_scenario("corrupt", 0, 0, 0, 8, 5, 200);
    run_scenario("everything", 15, 10, 25, 5, 6, 300);
    run_scenario("everything seed 7", 15, 10, 25, 5, 7, 300);
    run_scenario("everything seed 8", 20, 15, 30, 8, 8, 300);
    failure_modes();
    {   /* soak: 60 more seeds of the hostile channel */
        uint32_t sd;
        int f0 = g_fails;
        g_quiet = 1;
        for (sd = 100; sd < 160; sd++) run_scenario("soak", 5 + (int)(sd % 20), (int)(sd % 15), (int)(sd % 35), (int)(sd % 9), sd, 80);
        g_quiet = 0;
        printf("[soak: 60 seeds, loss 5-24%%, dup 0-14%%, reorder 0-34%%, corrupt 0-8%%] %s\n", g_fails == f0 ? "all delivered exactly once, in order" : "FAILURES");
    }
    printf("\ntest_link: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
