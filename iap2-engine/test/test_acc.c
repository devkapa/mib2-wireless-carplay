/* Accessory state machine vs a scripted C "iPhone" (link layer in responder role) over a channel.
 * The independent byte-level cross-check against a separately written Python phone is test/phone_sim.py. */
#include "harness.h"
#include "../src/rg_text.h"

#define TEST_PASS "TESTPASS-do-not-use-1234"
#define TEST_SSID "VW_WLAN_TEST"

typedef struct {
    iap2_link l;
    chan *out;
    uint32_t *clock;
    int reject_location;        /* answer first 1D01 with 1D03 flagging param 22 */
    int reject_rg;              /* D-100: answer the first N 1D01s with 1D03 flagging param 30 */
    int reject_lists;           /* answer the first N 1D01s with 1D03 flagging params 6 and 7,
                                 * byte-for-byte what the real phone sent in trial 14 */
    int send_4300;
    int stage;
    uint8_t ident[IAP2_TX_MAX]; size_t ident_n; int ident_count;
    uint8_t chal[20];
    int cert_ok, sig_ok, auth_done, got_ae00, got_5703, got_4301, n5703;
    uint8_t wifi[256]; size_t wifi_n;
    uint8_t start[512]; size_t start_n;
    int up;
    /* D-073 Now Playing */
    int np_reply, got_5000;
    uint8_t np_req[96]; size_t np_req_n;
    /* D-079 route guidance + location */
    int nav_reply, got_5200, n_fffb, stop_after;
    uint8_t rg_req[32]; size_t rg_req_n;
    char fffb[8][96];
    /* D-090 communications */
    int comm_reply, got_4157;
    uint8_t comm_req[32]; size_t comm_req_n;
} phone;

typedef struct {
    iap2_acc a;
    chan *out;
    uint32_t *clock;
    int ap_ready;
    char log[16384]; size_t logn;
    int ev[64]; int nev;
    int np_calls;
    iap2_np np;
    int rg_calls;                 /* D-079 */
    iap2_rg rg;
    int comm_calls;               /* D-090 */
    iap2_comm comm;
    uint32_t loc_seq;
    const char *loc_text;
} car;

static int has_id(const uint8_t *list, size_t n, uint16_t id);

static void phone_send(phone *p, uint16_t id, const uint8_t *params, size_t pn)
{
    uint8_t b[IAP2_TX_MAX];
    size_t n = 6 + pn;
    b[0] = 0x40; b[1] = 0x40; b[2] = (uint8_t)(n >> 8); b[3] = (uint8_t)n; b[4] = (uint8_t)(id >> 8); b[5] = (uint8_t)id;
    if (pn) memcpy(b + 6, params, pn);
    iap2_link_send(&p->l, p->l.ctrl_sess, b, n, *p->clock);
}

static void fake_sign(const uint8_t *c, size_t n, uint8_t *out, size_t outn)
{
    size_t i;
    for (i = 0; i < outn; i++) out[i] = (uint8_t)(c[i % n] ^ (0xA5 + i));
}

static void p_msg(void *u, uint8_t sess, const uint8_t *d, size_t n)
{
    phone *p = (phone *)u;
    csm_msg m;
    csm_param c;
    (void)sess;
    if (csm_parse(d, n, &m) < 0) return;
    switch (m.msgid) {
    case 0x1D01:
        p->ident_count++;
        memcpy(p->ident, d, m.total); p->ident_n = m.total;
        if (p->reject_location && p->ident_count == 1) {
            uint8_t f[4] = {0, 4, 0, 22};
            phone_send(p, 0x1D03, f, 4);
        } else if (p->ident_count <= p->reject_rg) {
            uint8_t f[8] = {0, 4, 0, 7, 0, 4, 0, 30};
            phone_send(p, 0x1D03, f, 8);
        } else if (p->ident_count <= p->reject_lists) {
            uint8_t f[8] = {0, 4, 0, 6, 0, 4, 0, 7};
            phone_send(p, 0x1D03, f, 8);
        } else {
            phone_send(p, 0x1D02, 0, 0);
            phone_send(p, 0xAA00, 0, 0);
        }
        break;
    case 0xAA01:
        p->cert_ok = (csm_find(m.params, m.plen, 0, &c) == 0 && c.len > 800 && c.val[0] == 0x30);
        {
            uint8_t b[24];
            size_t i;
            for (i = 0; i < 20; i++) p->chal[i] = (uint8_t)(i * 11 + 3);
            b[0] = 0; b[1] = 24; b[2] = 0; b[3] = 0;
            memcpy(b + 4, p->chal, 20);
            phone_send(p, 0xAA02, b, 24);
        }
        break;
    case 0xAA03: {
        uint8_t want[128];
        fake_sign(p->chal, 20, want, 128);
        p->sig_ok = (csm_find(m.params, m.plen, 0, &c) == 0 && c.len == 128 && memcmp(c.val, want, 128) == 0);
        phone_send(p, 0xAA05, 0, 0);
        p->auth_done = 1;
        {   /* an accessory that declared no power updates gets 5702 right after AA05 (the BT
             * order in the CPC200 / HaToan / LIVI captures, research/notes/2026-10-08_WCAR_IOS_
             * TRIGGER_RESEARCH.md); otherwise the phone waits for AE00 as below */
            csm_msg im;
            csm_param l6;
            if (csm_parse(p->ident, p->ident_n, &im) == 0 && csm_find(im.params, im.plen, 6, &l6) == 0 &&
                !has_id(l6.val, l6.len, 0xAE00))
                phone_send(p, 0x5702, 0, 0);
        }
        break;
    }
    case 0xAE00:
        p->got_ae00 = 1;
        phone_send(p, 0x5702, 0, 0);          /* iPhone asks for Wi-Fi after StartPowerUpdates */
        break;
    case 0x5703:
        p->got_5703 = 1; p->n5703++;
        memcpy(p->wifi, m.params, m.plen); p->wifi_n = m.plen;
        {
            uint8_t lang[7] = {0, 7, 0, 0, 'e', 'n', 0};
            uint8_t st[5] = {0, 5, 0, 0, 1};
            uint8_t mac[10] = {0, 10, 0, 0, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
            phone_send(p, 0x4E0A, lang, 7);
            phone_send(p, 0x4E0D, st, 5);
            phone_send(p, 0x4E0E, mac, 10);
            if (p->send_4300) {
                uint8_t b[64];
                size_t k = 0;
                /* param 1 (wireless_attributes) { 0: available=1, 1: "AA:BB:CC:DD:EE:FF" } */
                size_t g = k; b[k++] = 0; b[k++] = 0; b[k++] = 0; b[k++] = 1;
                b[k++] = 0; b[k++] = 5; b[k++] = 0; b[k++] = 0; b[k++] = 1;
                b[k++] = 0; b[k++] = 21; b[k++] = 0; b[k++] = 1;
                memcpy(b + k, "AA:BB:CC:DD:EE:FF", 17); k += 17; b[k++] = 0;
                b[g] = 0; b[g + 1] = (uint8_t)(k - g);
                phone_send(p, 0x4300, b, k);
            }
        }
        break;
    case 0x5000: {
        p->got_5000 = 1;
        if (m.plen <= sizeof(p->np_req)) { memcpy(p->np_req, m.params, m.plen); p->np_req_n = m.plen; }
        if (p->np_reply) {
            /* a full update (title carries a newline: it must not break the line-based file), then a partial
             * one with only the playback status - the car keeps the rest (merge) */
            uint8_t b[256];
            csm_w w;
            size_t g;
            int n;
            csm_begin(&w, b, sizeof(b), 0x5001);
            g = csm_group_begin(&w, 0);
            csm_str(&w, 1, "Night\nDrive");
            csm_u32(&w, 4, 180000);
            csm_str(&w, 6, "Album X");
            csm_str(&w, 12, "Artist Y");
            csm_group_end(&w, g);
            g = csm_group_begin(&w, 1);
            csm_u8(&w, 0, 1);
            csm_u32(&w, 1, 1500);
            csm_str(&w, 7, "Music");
            csm_group_end(&w, g);
            n = csm_end(&w);
            if (n > 6) phone_send(p, 0x5001, b + 6, (size_t)n - 6);
            csm_begin(&w, b, sizeof(b), 0x5001);
            g = csm_group_begin(&w, 1);
            csm_u8(&w, 0, 2);
            csm_group_end(&w, g);
            n = csm_end(&w);
            if (n > 6) phone_send(p, 0x5001, b + 6, (size_t)n - 6);
        }
        break;
    }
    case 0x4157: {   /* D-090: the phone's network: a full update, then a partial one (only the signal changes) */
        p->got_4157 = 1;
        if (m.plen <= sizeof(p->comm_req)) { memcpy(p->comm_req, m.params, m.plen); p->comm_req_n = m.plen; }
        if (p->comm_reply) {
            uint8_t b[96];
            csm_w w;
            int n;
            csm_begin(&w, b, sizeof(b), 0x4158);
            csm_u8(&w, 0, 4);                    /* signal 4 of 5 */
            csm_u8(&w, 1, 4);                    /* registered, home network */
            csm_u8(&w, 2, 0);                    /* airplane mode off */
            csm_u8(&w, 3, 0);                    /* TTY status */
            csm_str(&w, 4, "Circles");
            n = csm_end(&w);
            if (n > 6) phone_send(p, 0x4158, b + 6, (size_t)n - 6);
            csm_begin(&w, b, sizeof(b), 0x4158);
            csm_u8(&w, 0, 2);
            n = csm_end(&w);
            if (n > 6) phone_send(p, 0x4158, b + 6, (size_t)n - 6);
        }
        break;
    }
    case 0x5200: {   /* D-079: a Waze route: guidance update, one maneuver, then the location subscription */
        p->got_5200 = 1;
        if (m.plen <= sizeof(p->rg_req)) { memcpy(p->rg_req, m.params, m.plen); p->rg_req_n = m.plen; }
        if (p->nav_reply) {
            uint8_t b[256];
            csm_w w;
            int n;
            uint8_t cur[2] = {0x00, 0x05};
            csm_begin(&w, b, sizeof(b), 0x5201);
            csm_u16(&w, 0, 3);
            csm_u8(&w, 1, 1);                    /* route set */
            csm_str(&w, 3, "Main Street");
            csm_str(&w, 4, "Home");
            csm_u32(&w, 7, 12500);
            csm_u8(&w, 9, 0);
            csm_u32(&w, 10, 350);
            csm_u8(&w, 12, 2);
            csm_bytes(&w, 13, cur, 2);
            csm_str(&w, 19, "Waze");
            csm_u8(&w, 20, 1);
            n = csm_end(&w);
            if (n > 6) phone_send(p, 0x5201, b + 6, (size_t)n - 6);
            csm_begin(&w, b, sizeof(b), 0x5202);
            csm_u16(&w, 0, 3);
            csm_u16(&w, 1, 5);
            csm_str(&w, 2, "Turn right");
            csm_u8(&w, 3, 2);                    /* right */
            csm_str(&w, 4, "Side Road");
            csm_u8(&w, 8, 1);                    /* left-hand traffic (AU) */
            csm_u8(&w, 9, 0);
            csm_u16(&w, 11, (uint16_t)(int16_t)-90);
            n = csm_end(&w);
            if (n > 6) phone_send(p, 0x5202, b + 6, (size_t)n - 6);
            csm_begin(&w, b, sizeof(b), 0xFFFA);
            csm_u32(&w, 0, 250);
            csm_flag(&w, 1);
            csm_flag(&w, 2);
            n = csm_end(&w);
            if (n > 6) phone_send(p, 0xFFFA, b + 6, (size_t)n - 6);
        }
        break;
    }
    case 0xFFFB: {
        csm_param c;
        if (csm_find(m.params, m.plen, 0, &c) == 0 && p->n_fffb < 8 && c.len < 96) {
            memcpy(p->fffb[p->n_fffb], c.val, c.len);
            p->fffb[p->n_fffb][c.len] = 0;
        }
        p->n_fffb++;
        if (p->stop_after && p->n_fffb == p->stop_after) phone_send(p, 0xFFFC, 0, 0);
        break;
    }
    case 0x4301:
        p->got_4301 = 1;
        memcpy(p->start, m.params, m.plen); p->start_n = m.plen;
        break;
    default: break;
    }
}
static void p_up(void *u) { phone *p = (phone *)u; p->up = 1; phone_send(p, 0x1D00, 0, 0); }
static void p_tx(void *u, const uint8_t *d, size_t n) { phone *p = (phone *)u; chan_send(p->out, d, n); }
static void p_rx(void *u, const uint8_t *d, size_t n) { phone *p = (phone *)u; iap2_link_feed(&p->l, d, n, *p->clock); }

static void c_tx(void *u, const uint8_t *d, size_t n) { car *c = (car *)u; chan_send(c->out, d, n); }
static void c_rx(void *u, const uint8_t *d, size_t n) { car *c = (car *)u; iap2_acc_feed(&c->a, d, n, *c->clock); }
static uint32_t g_cert_free, g_sign_free;    /* D-110: the chip may be used from this time on (0 = always) */
static int g_mfi_final, g_mfi_tries;
static int c_cert(void *u, uint8_t *o, size_t cap)
{
    size_t i, n = 918 > cap ? cap : 918;
    g_mfi_tries++;
    if (g_mfi_final) return -1;
    if (*((car *)u)->clock < g_cert_free) return IAP2_MFI_HELD;
    for (i = 0; i < n; i++) o[i] = (uint8_t)(i * 13);
    o[0] = 0x30; o[1] = 0x82;
    return (int)n;
}
static int c_sign(void *u, const uint8_t *ch, size_t n, uint8_t *o, size_t cap)
{
    if (*((car *)u)->clock < g_sign_free) return IAP2_MFI_HELD;
    if (cap < 128) return -1;
    fake_sign(ch, n, o, 128);
    return 128;
}
static int c_wifi(void *u, iap2_wifi *w)
{
    (void)u;
    memset(w, 0, sizeof(*w));
    strcpy(w->ssid, TEST_SSID); strcpy(w->passphrase, TEST_PASS); w->security = 2; w->channel = 36;
    return 0;
}
static int c_start(void *u, iap2_start *s)
{
    car *c = (car *)u;
    if (!c->ap_ready) return -1;
    memset(s, 0, sizeof(*s));
    strcpy(s->ip, "fe80::1"); s->port = 5100; strcpy(s->device_id, "02:00:5E:00:B3:01");
    strcpy(s->public_key, "PUBKEY-PLACEHOLDER"); strcpy(s->source_version, "320.17.3");
    return 0;
}
static void c_log_add(car *c, const char *s)
{
    size_t n = strlen(s);
    if (c->logn + n + 2 < sizeof(c->log)) { memcpy(c->log + c->logn, s, n); c->logn += n; c->log[c->logn++] = '\n'; c->log[c->logn] = 0; }
}
static void c_event(void *u, int e, const char *t) { car *c = (car *)u; if (c->nev < 64) c->ev[c->nev++] = e; c_log_add(c, t); }
static void c_logf(void *u, const char *t) { c_log_add((car *)u, t); }
static void c_np(void *u, const iap2_np *np) { car *c = (car *)u; c->np_calls++; c->np = *np; }
static void c_rg(void *u, const iap2_rg *rg) { car *c = (car *)u; c->rg_calls++; c->rg = *rg; }
static void c_comm(void *u, const iap2_comm *cm) { car *c = (car *)u; c->comm_calls++; c->comm = *cm; }
static int c_loc(void *u, char *out, size_t cap, uint32_t *seq)
{
    car *c = (car *)u;
    size_t n = c->loc_text ? strlen(c->loc_text) : 0;
    if (!n || n >= cap) return -1;
    memcpy(out, c->loc_text, n + 1);
    *seq = c->loc_seq;
    return (int)n;
}

static int has_id(const uint8_t *list, size_t n, uint16_t id)
{
    size_t i;
    for (i = 0; i + 1 < n; i += 2) if (((list[i] << 8) | list[i + 1]) == id) return 1;
    return 0;
}
static int has_ev(const car *c, int e) { int i; for (i = 0; i < c->nev; i++) if (c->ev[i] == e) return 1; return 0; }

static void check_ident(const phone *p, int simplified, int location, int shed)
{
    csm_msg m;
    csm_param c, g, s;
    static const uint8_t mac[6] = {0x00, 0x1A, 0x7D, 0xDA, 0x71, 0x13};
    CHECK(csm_parse(p->ident, p->ident_n, &m) == 0 && m.msgid == 0x1D01 && m.total == p->ident_n);
    CHECK(csm_find(m.params, m.plen, 0, &c) == 0 && c.len == strlen("Test Car") + 1 && memcmp(c.val, "Test Car", 8) == 0);
    CHECK(csm_find(m.params, m.plen, 6, &s) == 0 && has_id(s.val, s.len, 0x5703));
    CHECK(csm_find(m.params, m.plen, 6, &s) == 0 && has_id(s.val, s.len, 0x4301) == simplified);
    CHECK(csm_find(m.params, m.plen, 7, &c) == 0 && has_id(c.val, c.len, 0x5702) && has_id(c.val, c.len, 0x4E0D) &&
          has_id(c.val, c.len, 0x4E0E) && has_id(c.val, c.len, 0x4300) == simplified);
    CHECK(csm_find(m.params, m.plen, 7, &c) == 0 && has_id(c.val, c.len, 0xFFFA) == location);
    /* never EA00/EA01 without an EA protocol (trial-14 1D03 suspect) */
    CHECK(csm_find(m.params, m.plen, 7, &c) == 0 && !has_id(c.val, c.len, 0xEA00) && !has_id(c.val, c.len, 0xEA01));
    CHECK(csm_find(m.params, m.plen, 10, &g) < 0);
    /* the list-rejection ladder: 1st retry sheds 4E0A, 2nd also power (AE00/AE02/AE01) + 4E0B */
    CHECK(csm_find(m.params, m.plen, 7, &c) == 0 && has_id(c.val, c.len, 0x4E0A) == (shed < 1));
    CHECK(csm_find(m.params, m.plen, 7, &c) == 0 && has_id(c.val, c.len, 0x4E0B) == (shed < 2));
    CHECK(csm_find(m.params, m.plen, 7, &c) == 0 && has_id(c.val, c.len, 0xAE01) == (shed < 2));
    CHECK(csm_find(m.params, m.plen, 6, &s) == 0 && has_id(s.val, s.len, 0xAE00) == (shed < 2) &&
          has_id(s.val, s.len, 0xAE02) == (shed < 2));
    /* BluetoothTransportComponent (17): id, name "blue", iAP2 flag, 6-byte MAC */
    CHECK(csm_find(m.params, m.plen, 17, &g) == 0);
    CHECK(csm_find(g.val, g.len, 0, &c) == 0 && c.len == 2);
    CHECK(csm_find(g.val, g.len, 1, &c) == 0 && memcmp(c.val, "blue", 5) == 0);
    CHECK(csm_find(g.val, g.len, 2, &c) == 0 && c.len == 0);
    CHECK(csm_find(g.val, g.len, 3, &c) == 0 && c.len == 6 && memcmp(c.val, mac, 6) == 0);
    /* WirelessCarPlayTransportComponent (24): iAP2 flag and CarPlay flag */
    CHECK(csm_find(m.params, m.plen, 24, &g) == 0);
    CHECK(csm_find(g.val, g.len, 1, &c) == 0 && memcmp(c.val, TEST_SSID, strlen(TEST_SSID) + 1) == 0);
    CHECK(csm_find(g.val, g.len, 2, &c) == 0 && csm_find(g.val, g.len, 4, &c) == 0);
    CHECK((csm_find(m.params, m.plen, 22, &g) == 0) == location);
    /* no USB component over Bluetooth */
    CHECK(csm_find(m.params, m.plen, 16, &g) < 0);
}

static void run(const char *name, int simplified, int reject_loc, int reject_lists, int loss, uint32_t seed)
{
    uint32_t clock = 5000;
    chan c2p, p2c;
    car *C = (car *)calloc(1, sizeof(car));
    phone *P = (phone *)calloc(1, sizeof(phone));
    iap2_acc_cfg cfg;
    iap2_acc_ops ops;
    iap2_link_cfg lc;
    int i;

    printf("[%s simplified=%d reject_location=%d reject_lists=%d loss=%d%%]\n", name, simplified, reject_loc, reject_lists, loss);
    g_rng = seed;
    chan_init(&c2p, &clock); chan_init(&p2c, &clock);
    c2p.loss = p2c.loss = loss; c2p.dup = p2c.dup = loss ? 5 : 0; c2p.reorder = p2c.reorder = loss ? 15 : 0;
    C->out = &c2p; C->clock = &clock;
    memset(&cfg, 0, sizeof(cfg));
    strcpy(cfg.name, "Test Car"); strcpy(cfg.model, "TESTMODEL"); strcpy(cfg.manufacturer, "TESTMFG");
    strcpy(cfg.serial, "0001"); strcpy(cfg.fw, "1.0.0"); strcpy(cfg.hw, "1.0");
    { static const uint8_t mac[6] = {0x00, 0x1A, 0x7D, 0xDA, 0x71, 0x13}; memcpy(cfg.bt_mac, mac, 6); }
    strcpy(cfg.bt_comp_name, "blue"); cfg.bt_comp_id = 0; cfg.wcp_comp_id = 1; strcpy(cfg.wcp_comp_name, TEST_SSID);
    cfg.with_location = 1; cfg.simplified_flow = simplified; cfg.send_power_updates = 1;
    memset(&ops, 0, sizeof(ops));
    ops.user = C; ops.tx = c_tx; ops.mfi_cert = c_cert; ops.mfi_sign = c_sign; ops.wifi_get = c_wifi; ops.start_get = c_start;
    ops.event = c_event; ops.log = c_logf;
    iap2_acc_init(&C->a, &cfg, &ops, 1, clock);

    P->out = &p2c; P->clock = &clock; P->reject_location = reject_loc; P->reject_lists = reject_lists; P->send_4300 = simplified;
    memset(&lc, 0, sizeof(lc));
    lc.initiator = 0; lc.init_seq = 0x77;
    iap2_default_params(&lc.params);
    lc.params.max_out = 0x7F; lc.params.retx_ms = 400; lc.params.ack_ms = 30; lc.params.max_ack = 1; lc.params.max_retx = 30;
    lc.user = P; lc.tx = p_tx; lc.on_up = p_up; lc.on_msg = p_msg;
    iap2_link_init(&P->l, &lc, clock);

    for (i = 0; i < 30000; i++) {
        clock += 5;
        chan_deliver(&c2p, p_rx, P);
        chan_deliver(&p2c, c_rx, C);
        iap2_acc_tick(&C->a, clock);
        iap2_link_tick(&P->l, clock);
        if (clock == 5000 + 5 * 400 && simplified) C->ap_ready = 1;   /* AP becomes ready 2 s in... */
        if (!simplified) C->ap_ready = 1;
        if (P->got_5703 && P->n5703 >= 1 && (!simplified || P->got_4301) && C->a.wcp_status >= 0 && C->a.have_phone_mac) break;
    }
    printf("  finished at +%ums, retx car=%u phone=%u\n", clock - 5000, C->a.link.n_retx, P->l.n_retx);
    if (reject_lists > 2) {
        /* the ladder is exhausted after three refusals: a clear error, no 4th 1D01, no auth */
        CHECK(P->ident_count == 3);
        CHECK(has_ev(C, IAP2_EV_ERROR) && strstr(C->log, "refused even at the core") != 0);
        CHECK(!C->a.ident_accepted && !P->cert_ok && !P->got_ae00);
        chan_free(&c2p); chan_free(&p2c);
        free(C); free(P);
        return;
    }

    CHECK(P->cert_ok);
    CHECK(P->sig_ok);
    CHECK(P->auth_done && C->a.authed && C->a.ident_accepted);
    CHECK(P->got_ae00 == (reject_lists < 2));     /* never send an undeclared AE00 */
    CHECK(P->ident_count == (reject_loc ? 2 : 1) + reject_lists);
    check_ident(P, simplified, !reject_loc, reject_lists);
    {   /* D-073: without cfg.now_playing the identification is the trial-27 one (no 5000/5002/5001) */
        csm_msg im; csm_param l6, l7;
        CHECK(csm_parse(P->ident, P->ident_n, &im) == 0 && csm_find(im.params, im.plen, 6, &l6) == 0 &&
              csm_find(im.params, im.plen, 7, &l7) == 0 && !has_id(l6.val, l6.len, 0x5000) &&
              !has_id(l6.val, l6.len, 0x5002) && !has_id(l7.val, l7.len, 0x5001));
        CHECK(!P->got_5000);
    }
    if (reject_lists) CHECK(strstr(C->log, "1D01 sent sent=") != 0 && strstr(C->log, " recv=") != 0);
    {   /* 5703 contents: 1 ssid, 2 passphrase, 3 security u8, 4 channel u8 */
        csm_param c;
        CHECK(P->got_5703);
        CHECK(csm_find(P->wifi, P->wifi_n, 1, &c) == 0 && memcmp(c.val, TEST_SSID, strlen(TEST_SSID) + 1) == 0);
        CHECK(csm_find(P->wifi, P->wifi_n, 2, &c) == 0 && memcmp(c.val, TEST_PASS, strlen(TEST_PASS) + 1) == 0);
        CHECK(csm_find(P->wifi, P->wifi_n, 3, &c) == 0 && c.len == 1 && c.val[0] == 2);
        CHECK(csm_find(P->wifi, P->wifi_n, 4, &c) == 0 && c.len == 1 && c.val[0] == 36);
    }
    CHECK(C->a.wcp_status == 1);
    CHECK(C->a.have_phone_mac && C->a.phone_mac[0] == 0xAA && C->a.phone_mac[5] == 0xFF);
    CHECK(has_ev(C, IAP2_EV_WCP_UPDATE) && has_ev(C, IAP2_EV_PHONE_TRANSPORT_ID) && has_ev(C, IAP2_EV_WIFI_SENT));
    if (reject_loc) CHECK(has_ev(C, IAP2_EV_IDENT_REJECTED));
    if (simplified) {
        csm_param w, c;
        CHECK(P->got_4301 && C->a.offered == 1);
        CHECK(strcmp(C->a.phone_transport, "AA:BB:CC:DD:EE:FF") == 0);
        CHECK(csm_find(P->start, P->start_n, 1, &w) == 0);
        CHECK(csm_find(w.val, w.len, 0, &c) == 0 && memcmp(c.val, TEST_SSID, strlen(TEST_SSID) + 1) == 0);
        CHECK(csm_find(w.val, w.len, 2, &c) == 0 && c.val[0] == 36);
        CHECK(csm_find(w.val, w.len, 3, &c) == 0 && memcmp(c.val, "fe80::1", 8) == 0);
        CHECK(csm_find(w.val, w.len, 4, &c) < 0);   /* WPA2: no 4301 security param (LIVI; enum is 3/4 only) */
        CHECK(csm_find(P->start, P->start_n, 2, &c) == 0 && c.len == 4 && c.val[2] == 0x13 && c.val[3] == 0xEC);   /* 5100 */
        CHECK(csm_find(P->start, P->start_n, 3, &c) == 0 && strcmp((const char *)c.val, "02:00:5E:00:B3:01") == 0);
        CHECK(csm_find(P->start, P->start_n, 5, &c) == 0 && strcmp((const char *)c.val, "320.17.3") == 0);
    } else {
        CHECK(!P->got_4301);
    }
    /* the passphrase must never reach logs or events */
    CHECK(strstr(C->log, TEST_PASS) == 0);
    CHECK(strstr(C->log, "TESTPASS") == 0);
    chan_free(&c2p); chan_free(&p2c);
    free(C); free(P);
}

/* D-073: Now Playing declared + subscribed after AA05 (LIVI bringup.rs), 5001 merged; a list refusal sheds it first */
static void run_np(const char *name, int reject_lists)
{
    uint32_t clock = 5000;
    chan c2p, p2c;
    car *C = (car *)calloc(1, sizeof(car));
    phone *P = (phone *)calloc(1, sizeof(phone));
    iap2_acc_cfg cfg;
    iap2_acc_ops ops;
    iap2_link_cfg lc;
    int i;
    csm_msg im;
    csm_param l6, l7, c;

    printf("[%s reject_lists=%d]\n", name, reject_lists);
    chan_init(&c2p, &clock); chan_init(&p2c, &clock);
    C->out = &c2p; C->clock = &clock; C->ap_ready = 1;
    memset(&cfg, 0, sizeof(cfg));
    strcpy(cfg.name, "Test Car"); strcpy(cfg.model, "TESTMODEL"); strcpy(cfg.manufacturer, "TESTMFG");
    strcpy(cfg.serial, "0001"); strcpy(cfg.fw, "1.0.0"); strcpy(cfg.hw, "1.0");
    { static const uint8_t mac[6] = {0x00, 0x1A, 0x7D, 0xDA, 0x71, 0x13}; memcpy(cfg.bt_mac, mac, 6); }
    strcpy(cfg.bt_comp_name, "blue"); cfg.wcp_comp_id = 1; strcpy(cfg.wcp_comp_name, TEST_SSID);
    cfg.simplified_flow = 1; cfg.send_power_updates = 1; cfg.tunnel = 1; cfg.now_playing = 1;
    memset(&ops, 0, sizeof(ops));
    ops.user = C; ops.tx = c_tx; ops.mfi_cert = c_cert; ops.mfi_sign = c_sign; ops.wifi_get = c_wifi; ops.start_get = c_start;
    ops.event = c_event; ops.log = c_logf; ops.now_playing = c_np;
    iap2_acc_init(&C->a, &cfg, &ops, 1, clock);
    P->out = &p2c; P->clock = &clock; P->reject_lists = reject_lists; P->send_4300 = 1; P->np_reply = 1;
    memset(&lc, 0, sizeof(lc));
    lc.initiator = 0; lc.init_seq = 0x77;
    iap2_default_params(&lc.params);
    lc.params.max_out = 0x7F; lc.params.retx_ms = 400; lc.params.ack_ms = 30; lc.params.max_ack = 1; lc.params.max_retx = 30;
    lc.user = P; lc.tx = p_tx; lc.on_up = p_up; lc.on_msg = p_msg;
    iap2_link_init(&P->l, &lc, clock);
    for (i = 0; i < 30000; i++) {
        clock += 5;
        chan_deliver(&c2p, p_rx, P);
        chan_deliver(&p2c, c_rx, C);
        iap2_acc_tick(&C->a, clock);
        iap2_link_tick(&P->l, clock);
        if (P->got_4301 && (reject_lists || C->np_calls >= 2)) break;
    }
    CHECK(C->a.authed && P->got_4301);
    CHECK(csm_parse(P->ident, P->ident_n, &im) == 0 && csm_find(im.params, im.plen, 6, &l6) == 0 &&
          csm_find(im.params, im.plen, 7, &l7) == 0);
    if (reject_lists) {
        /* the first refusal sheds Now Playing and keeps the trial-proven rest (4E0A stays) */
        CHECK(P->ident_count == 2);
        CHECK(!has_id(l6.val, l6.len, 0x5000) && !has_id(l7.val, l7.len, 0x5001) && has_id(l7.val, l7.len, 0x4E0A));
        CHECK(!P->got_5000 && C->np_calls == 0);
    } else {
        static const uint8_t want[] = {   /* LIVI subscriptions() minus artwork (MediaItem 26) */
            0x00, 0x14, 0x00, 0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x04, 0x00, 0x0C,
            0x00, 0x10, 0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x04, 0x00, 0x07 };
        CHECK(has_id(l6.val, l6.len, 0x5000) && has_id(l6.val, l6.len, 0x5002) && has_id(l7.val, l7.len, 0x5001));
        CHECK(P->got_5000 && P->np_req_n == sizeof(want) && memcmp(P->np_req, want, sizeof(want)) == 0);
        CHECK(C->np_calls == 2);
        CHECK(strcmp(C->np.title, "Night Drive") == 0 && strcmp(C->np.artist, "Artist Y") == 0 &&
              strcmp(C->np.album, "Album X") == 0 && strcmp(C->np.app, "Music") == 0);
        CHECK(C->np.status == 2 && C->np.duration_ms == 180000 && C->np.elapsed_ms == 1500 && C->np.updates == 2);
        CHECK(strstr(C->log, "5000 StartNowPlayingUpdates sent") != 0);
        CHECK(csm_find(P->start, P->start_n, 3, &c) == 0);   /* the 4301 answer is unaffected */
    }
    chan_free(&c2p); chan_free(&p2c);
    free(C); free(P);
}

/* D-079: route guidance from any CarPlay navigation app (here "Waze") and the car's GPS for the phone (tunnel profile) */
static void run_nav(const char *name, int reject_lists)
{
    uint32_t clock = 5000;
    chan c2p, p2c;
    car *C = (car *)calloc(1, sizeof(car));
    phone *P = (phone *)calloc(1, sizeof(phone));
    iap2_acc_cfg cfg;
    iap2_acc_ops ops;
    iap2_link_cfg lc;
    int i;
    csm_msg im;
    csm_param l6, l7, g, c;
    /* valid GGA + RMC (checksums computed), one corrupted sentence that must never be sent, one other type ignored */
    static const char good[] =
        "$GPGGA,123519.00,4807.038000,N,01131.000000,E,1,08,0.9,545.4,M,,M,,*7C\n"
        "$GPRMC,123519.00,A,4807.038000,N,01131.000000,E,0.0,0.0,211026,,,A*57\n"
        "$GPRMC,123519.00,A,4807.038000,N,01131.000000,E,0.0,0.0,211026,,,A*00\n"
        "$GPGSV,1,1,00*79\n";

    printf("[%s reject_lists=%d]\n", name, reject_lists);
    chan_init(&c2p, &clock); chan_init(&p2c, &clock);
    C->out = &c2p; C->clock = &clock; C->ap_ready = 1;
    C->loc_text = good; C->loc_seq = 1;
    memset(&cfg, 0, sizeof(cfg));
    strcpy(cfg.name, "Test Car"); strcpy(cfg.model, "TESTMODEL"); strcpy(cfg.manufacturer, "TESTMFG");
    strcpy(cfg.serial, "0001"); strcpy(cfg.fw, "1.0.0"); strcpy(cfg.hw, "1.0");
    { static const uint8_t mac[6] = {0x00, 0x1A, 0x7D, 0xDA, 0x71, 0x13}; memcpy(cfg.bt_mac, mac, 6); }
    strcpy(cfg.bt_comp_name, "blue"); cfg.wcp_comp_id = 1; strcpy(cfg.wcp_comp_name, TEST_SSID);
    cfg.simplified_flow = 1; cfg.send_power_updates = 1; cfg.tunnel = 1; cfg.now_playing = 1;
    cfg.route_guidance = 1; cfg.with_location = 1;
    memset(&ops, 0, sizeof(ops));
    ops.user = C; ops.tx = c_tx; ops.mfi_cert = c_cert; ops.mfi_sign = c_sign; ops.wifi_get = c_wifi; ops.start_get = c_start;
    ops.event = c_event; ops.log = c_logf; ops.now_playing = c_np; ops.route_guidance = c_rg; ops.loc_get = c_loc;
    iap2_acc_init(&C->a, &cfg, &ops, 1, clock);
    P->out = &p2c; P->clock = &clock; P->reject_lists = reject_lists; P->send_4300 = 1; P->nav_reply = 1;
    memset(&lc, 0, sizeof(lc));
    lc.initiator = 0; lc.init_seq = 0x77;
    iap2_default_params(&lc.params);
    lc.params.max_out = 0x7F; lc.params.retx_ms = 400; lc.params.ack_ms = 30; lc.params.max_ack = 1; lc.params.max_retx = 30;
    lc.user = P; lc.tx = p_tx; lc.on_up = p_up; lc.on_msg = p_msg;
    iap2_link_init(&P->l, &lc, clock);
    for (i = 0; i < 2000; i++) {             /* 10 s: authentication, the route, ~4 location rounds at 1 s minimum */
        clock += 5;
        chan_deliver(&c2p, p_rx, P);
        chan_deliver(&p2c, c_rx, C);
        iap2_acc_tick(&C->a, clock);
        iap2_link_tick(&P->l, clock);
        if (i == 1200) C->loc_seq = 2;       /* a new fix after ~6 s; before that the same snapshot stays stale */
    }
    CHECK(C->a.authed);
    CHECK(csm_parse(P->ident, P->ident_n, &im) == 0 && csm_find(im.params, im.plen, 6, &l6) == 0 &&
          csm_find(im.params, im.plen, 7, &l7) == 0);
    if (reject_lists) {
        /* the first list refusal sheds location (the newest), route guidance stays */
        CHECK(P->ident_count == 2);
        CHECK(!has_id(l7.val, l7.len, 0xFFFA) && !has_id(l6.val, l6.len, 0xFFFB) && csm_find(im.params, im.plen, 22, &g) < 0);
        CHECK(has_id(l6.val, l6.len, 0x5200) && has_id(l7.val, l7.len, 0x5201) && csm_find(im.params, im.plen, 30, &g) == 0);
        CHECK(P->got_5200 && P->n_fffb == 0);
    } else {
        static const uint8_t want5200[] = {0x00, 0x06, 0x00, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00, 0x01, 0x00, 0x04, 0x00, 0x02};
        CHECK(has_id(l6.val, l6.len, 0x5200) && has_id(l6.val, l6.len, 0x5203) && has_id(l7.val, l7.len, 0x5201) &&
              has_id(l7.val, l7.len, 0x5202) && has_id(l7.val, l7.len, 0xFFFA) && has_id(l6.val, l6.len, 0xFFFB));
        CHECK(csm_find(im.params, im.plen, 30, &g) == 0 && csm_find(g.val, g.len, 0, &c) == 0 && c.len == 2 && c.val[1] == 3);
        CHECK(csm_find(g.val, g.len, 2, &c) == 0 && csm_find(g.val, g.len, 6, &c) == 0);
        CHECK(csm_find(im.params, im.plen, 22, &g) == 0);
        CHECK(P->got_5200 && P->rg_req_n == sizeof(want5200) && memcmp(P->rg_req, want5200, sizeof(want5200)) == 0);
        CHECK(C->rg_calls == 2 && strcmp(C->rg.app, "Waze") == 0 && C->rg.app_supp == 1 && C->rg.state == 1);
        CHECK(strcmp(C->rg.road, "Main Street") == 0 && C->rg.dist_m == 12500 && C->rg.man_dist_m == 350 && C->rg.cur == 5);
        CHECK(C->rg.man[0].idx == 5 && C->rg.man[0].type == 2 && C->rg.man[0].side == 1 && C->rg.man[0].exit_angle == -90 &&
              strcmp(C->rg.man[0].after, "Side Road") == 0);
        /* location: GGA + RMC per new fix only (the bad-checksum RMC and the GSV never), stale snapshot not repeated */
        CHECK(P->n_fffb == 4);
        CHECK(strncmp(P->fffb[0], "$GPGGA,", 7) == 0 && strncmp(P->fffb[1], "$GPRMC,", 7) == 0 &&
              strncmp(P->fffb[2], "$GPGGA,", 7) == 0 && strncmp(P->fffb[3], "$GPRMC,", 7) == 0);
        CHECK(C->a.loc_bad >= 2 && C->a.loc_stale >= 2);
        CHECK(strstr(C->log, "4807") == 0);    /* a position never reaches the log */
        CHECK(strstr(C->log, "FFFA location subscribed: GGA RMC") != 0 && strstr(C->log, "5200 StartRouteGuidanceUpdate sent") != 0);
    }
    chan_free(&c2p); chan_free(&p2c);
    free(C); free(P);
}

/* D-090: communications on the tunnel identification: declared (4157/4159 sent, 4158 received), subscribed after AA05
 * with presence flags 0..3, merged across a full and a partial update; on a list refusal it is the first thing shed
 * (the location and route guidance declarations stay) */
static void run_comm(const char *name, int reject_lists)
{
    uint32_t clock = 5000;
    chan c2p, p2c;
    car *C = (car *)calloc(1, sizeof(car));
    phone *P = (phone *)calloc(1, sizeof(phone));
    iap2_acc_cfg cfg;
    iap2_acc_ops ops;
    iap2_link_cfg lc;
    int i;
    csm_msg im;
    csm_param l6, l7, g;

    printf("[%s reject_lists=%d]\n", name, reject_lists);
    chan_init(&c2p, &clock); chan_init(&p2c, &clock);
    C->out = &c2p; C->clock = &clock; C->ap_ready = 1;
    memset(&cfg, 0, sizeof(cfg));
    strcpy(cfg.name, "Test Car"); strcpy(cfg.model, "TESTMODEL"); strcpy(cfg.manufacturer, "TESTMFG");
    strcpy(cfg.serial, "0001"); strcpy(cfg.fw, "1.0.0"); strcpy(cfg.hw, "1.0");
    { static const uint8_t mac[6] = {0x00, 0x1A, 0x7D, 0xDA, 0x71, 0x13}; memcpy(cfg.bt_mac, mac, 6); }
    strcpy(cfg.bt_comp_name, "blue"); cfg.wcp_comp_id = 1; strcpy(cfg.wcp_comp_name, TEST_SSID);
    cfg.simplified_flow = 1; cfg.send_power_updates = 1; cfg.tunnel = 1; cfg.now_playing = 1;
    cfg.route_guidance = 1; cfg.with_location = 1; cfg.communications = 1;
    memset(&ops, 0, sizeof(ops));
    ops.user = C; ops.tx = c_tx; ops.mfi_cert = c_cert; ops.mfi_sign = c_sign; ops.wifi_get = c_wifi; ops.start_get = c_start;
    ops.event = c_event; ops.log = c_logf; ops.now_playing = c_np; ops.route_guidance = c_rg; ops.communications = c_comm;
    iap2_acc_init(&C->a, &cfg, &ops, 1, clock);
    CHECK(C->a.comm.signal == -1 && C->a.comm.reg == -1 && C->a.comm.airplane == -1);
    P->out = &p2c; P->clock = &clock; P->reject_lists = reject_lists; P->send_4300 = 1; P->comm_reply = 1;
    memset(&lc, 0, sizeof(lc));
    lc.initiator = 0; lc.init_seq = 0x77;
    iap2_default_params(&lc.params);
    lc.params.max_out = 0x7F; lc.params.retx_ms = 400; lc.params.ack_ms = 30; lc.params.max_ack = 1; lc.params.max_retx = 30;
    lc.user = P; lc.tx = p_tx; lc.on_up = p_up; lc.on_msg = p_msg;
    iap2_link_init(&P->l, &lc, clock);
    for (i = 0; i < 1000; i++) {
        clock += 5;
        chan_deliver(&c2p, p_rx, P);
        chan_deliver(&p2c, c_rx, C);
        iap2_acc_tick(&C->a, clock);
        iap2_link_tick(&P->l, clock);
    }
    CHECK(C->a.authed);
    CHECK(csm_parse(P->ident, P->ident_n, &im) == 0 && csm_find(im.params, im.plen, 6, &l6) == 0 &&
          csm_find(im.params, im.plen, 7, &l7) == 0);
    if (reject_lists) {
        CHECK(P->ident_count == 2);
        CHECK(!has_id(l6.val, l6.len, 0x4157) && !has_id(l6.val, l6.len, 0x4159) && !has_id(l7.val, l7.len, 0x4158));
        CHECK(has_id(l7.val, l7.len, 0xFFFA) && has_id(l6.val, l6.len, 0x5200) && csm_find(im.params, im.plen, 22, &g) == 0);
        CHECK(!P->got_4157 && C->comm_calls == 0);              /* never sends what it no longer declares */
    } else {
        static const uint8_t want4157[] = {0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x04, 0x00, 0x02,
                                           0x00, 0x04, 0x00, 0x04};
        CHECK(has_id(l6.val, l6.len, 0x4157) && has_id(l6.val, l6.len, 0x4159) && has_id(l7.val, l7.len, 0x4158));
        CHECK(P->got_4157 && P->comm_req_n == sizeof(want4157) && memcmp(P->comm_req, want4157, sizeof(want4157)) == 0);
        CHECK(C->comm_calls == 2 && strcmp(C->comm.carrier, "Circles") == 0);
        CHECK(C->comm.signal == 2 && C->comm.reg == 4 && C->comm.airplane == 0);   /* partial update merged */
        CHECK(strstr(C->log, "4157 StartCommunicationsUpdates sent") != 0);
        CHECK(strstr(C->log, "4158 params (id/len): 0/1 1/1 2/1 3/1 4/8") != 0 && strstr(C->log, "4158 params (id/len): 0/1") != 0);
    }
    chan_free(&c2p); chan_free(&p2c);
    free(C); free(P);
}

/* D-097: calls, recents and dialling. drop_lists 1 = the phone refuses the lists once: telephony goes first and nothing
 * undeclared is sent; the communications subscription stays. */
static int g_req; static char g_req_num[48];
static int c_telget(void *u, char *num, size_t cap)
{
    int r = g_req; (void)u;
    g_req = 0;
    snprintf(num, cap, "%s", g_req_num);
    return r;
}
static iap2_tel g_tel; static int g_tel_calls;
static void c_tel(void *u, const iap2_tel *t) { (void)u; g_tel = *t; g_tel_calls++; }

static void run_tel(const char *name, int reject_lists)
{
    uint32_t clock = 5000;
    chan c2p, p2c;
    car *C = (car *)calloc(1, sizeof(car));
    phone *P = (phone *)calloc(1, sizeof(phone));
    iap2_acc_cfg cfg; iap2_acc_ops ops; iap2_link_cfg lc;
    csm_msg im; csm_param l6, l7;
    uint8_t b[400]; csm_w w; size_t g; int i, n;
    printf("[%s]\n", name);
    g_req = IAP2_TEL_DIAL; strcpy(g_req_num, "0400000000");   /* left over from before the session: must be dropped */
    memset(&g_tel, 0, sizeof g_tel); g_tel_calls = 0;
    chan_init(&c2p, &clock); chan_init(&p2c, &clock);
    C->out = &c2p; C->clock = &clock; C->ap_ready = 1;
    memset(&cfg, 0, sizeof(cfg));
    strcpy(cfg.name, "Test Car"); strcpy(cfg.model, "TESTMODEL"); strcpy(cfg.manufacturer, "TESTMFG");
    strcpy(cfg.serial, "0001"); strcpy(cfg.fw, "1.0.0"); strcpy(cfg.hw, "1.0");
    cfg.bt_mac[1] = 0x1A; strcpy(cfg.bt_comp_name, "blue"); cfg.wcp_comp_id = 1; strcpy(cfg.wcp_comp_name, TEST_SSID);
    cfg.simplified_flow = 1; cfg.send_power_updates = 1; cfg.tunnel = 1; cfg.now_playing = 1;
    cfg.route_guidance = 1; cfg.with_location = 1; cfg.communications = 1; cfg.telephony = 1;
    memset(&ops, 0, sizeof(ops));
    ops.user = C; ops.tx = c_tx; ops.mfi_cert = c_cert; ops.mfi_sign = c_sign; ops.wifi_get = c_wifi; ops.start_get = c_start;
    ops.event = c_event; ops.log = c_logf; ops.communications = c_comm; ops.telephony = c_tel; ops.tel_get = c_telget;
    iap2_acc_init(&C->a, &cfg, &ops, 1, clock);
    P->out = &p2c; P->clock = &clock; P->reject_lists = reject_lists; P->send_4300 = 1; P->comm_reply = 1;
    memset(&lc, 0, sizeof(lc));
    lc.initiator = 0; lc.init_seq = 0x77;
    iap2_default_params(&lc.params);
    lc.params.max_out = 0x7F; lc.params.retx_ms = 400; lc.params.ack_ms = 30; lc.params.max_ack = 1; lc.params.max_retx = 30;
    lc.user = P; lc.tx = p_tx; lc.on_up = p_up; lc.on_msg = p_msg;
    iap2_link_init(&P->l, &lc, clock);
#define SPIN(k) for (i = 0; i < (k); i++) { clock += 5; chan_deliver(&c2p, p_rx, P); chan_deliver(&p2c, c_rx, C); \
                                            iap2_acc_tick(&C->a, clock); iap2_link_tick(&P->l, clock); }
    SPIN(1000)
    CHECK(C->a.authed);
    CHECK(strstr(C->log, "tel: request dropped (no phone session)") != 0 && strstr(C->log, "415A InitiateCall") == 0);
    CHECK(csm_parse(P->ident, P->ident_n, &im) == 0 && csm_find(im.params, im.plen, 6, &l6) == 0 &&
          csm_find(im.params, im.plen, 7, &l7) == 0);
    CHECK(P->got_4157);
    if (reject_lists) {
        CHECK(!has_id(l6.val, l6.len, 0x4154) && !has_id(l6.val, l6.len, 0x415A) && !has_id(l7.val, l7.len, 0x4171));
        CHECK(has_id(l6.val, l6.len, 0x4157) && has_id(l7.val, l7.len, 0xFFFA));
        g_req = IAP2_TEL_DIAL; SPIN(60)
        CHECK(strstr(C->log, "415A InitiateCall") == 0 && strstr(C->log, "4154 +") == 0);
        goto out;
    }
    CHECK(has_id(l6.val, l6.len, 0x4154) && has_id(l6.val, l6.len, 0x415A) && has_id(l6.val, l6.len, 0x415C) &&
          has_id(l6.val, l6.len, 0x4170) && has_id(l7.val, l7.len, 0x4155) && has_id(l7.val, l7.len, 0x4171));
    CHECK(has_id(l6.val, l6.len, 0xFFFB) && has_id(l7.val, l7.len, 0xFFFC));   /* the grown arrays kept everything */
    CHECK(strstr(C->log, "4154 + 4170 sent") != 0);
    /* the recents in two messages, then the shorter list after a deletion */
    csm_begin(&w, b, sizeof b, 0x4171);
    csm_u16(&w, 2, 2);
    g = csm_group_begin(&w, 1); csm_u16(&w, 0, 0); csm_str(&w, 1, "+61400000001"); csm_str(&w, 2, "Ann"); csm_u8(&w, 6, 3);
    csm_u32(&w, 7, 1700000000u); csm_group_end(&w, g);
    n = csm_end(&w); phone_send(P, 0x4171, b + 6, (size_t)n - 6);
    csm_begin(&w, b, sizeof b, 0x4171);
    g = csm_group_begin(&w, 1); csm_u16(&w, 0, 1); csm_str(&w, 1, "0400000002"); csm_u8(&w, 6, 2); csm_group_end(&w, g);
    g = csm_group_begin(&w, 1); csm_u16(&w, 0, 99); csm_str(&w, 1, "1"); csm_group_end(&w, g);   /* out of range */
    n = csm_end(&w); phone_send(P, 0x4171, b + 6, (size_t)n - 6);
    SPIN(60)
    CHECK(g_tel.nrec == 2 && g_tel.rec[0].used && strcmp(g_tel.rec[0].num, "+61400000001") == 0 &&
          strcmp(g_tel.rec[0].name, "Ann") == 0 && g_tel.rec[0].type == 3 && g_tel.rec[0].when == 1700000000);
    CHECK(g_tel.rec[1].used && g_tel.rec[1].type == 2 && strcmp(g_tel.rec[1].num, "0400000002") == 0);
    csm_begin(&w, b, sizeof b, 0x4171); csm_u16(&w, 2, 1); n = csm_end(&w);
    phone_send(P, 0x4171, b + 6, (size_t)n - 6);
    SPIN(60)
    CHECK(g_tel.nrec == 1 && g_tel.rec[0].used && !g_tel.rec[1].used);
    /* an incoming call: ringing, active (partial update), ended */
    csm_begin(&w, b, sizeof b, 0x4155);
    csm_str(&w, 0, "0400000003"); csm_str(&w, 1, "Bob"); csm_u8(&w, 2, 2); csm_u8(&w, 3, 1); csm_str(&w, 4, "U-1");
    n = csm_end(&w); phone_send(P, 0x4155, b + 6, (size_t)n - 6);
    SPIN(60)
    CHECK(g_tel.call[0].used && g_tel.call[0].status == 2 && g_tel.call[0].dir == 1 && strcmp(g_tel.call[0].name, "Bob") == 0);
    csm_begin(&w, b, sizeof b, 0x4155); csm_u8(&w, 2, 4); csm_str(&w, 4, "U-1"); n = csm_end(&w);
    phone_send(P, 0x4155, b + 6, (size_t)n - 6);
    SPIN(60)
    CHECK(g_tel.call[0].status == 4 && strcmp(g_tel.call[0].num, "0400000003") == 0 && !g_tel.call[1].used);
    csm_begin(&w, b, sizeof b, 0x4155); csm_u8(&w, 2, 0); csm_str(&w, 4, "U-1"); n = csm_end(&w);
    phone_send(P, 0x4155, b + 6, (size_t)n - 6);
    SPIN(60)
    CHECK(!g_tel.call[0].used);
    g_req = IAP2_TEL_DIAL; strcpy(g_req_num, "tel:123"); SPIN(60)
    CHECK(strstr(C->log, "dial request refused") != 0 && strstr(C->log, "415A InitiateCall") == 0);
    g_req = IAP2_TEL_DIAL; strcpy(g_req_num, "+61400000001"); SPIN(60)
    CHECK(strstr(C->log, "415A InitiateCall sent (number)") != 0);
    CHECK(strstr(C->log, "61400000001") == 0 && strstr(C->log, "Ann") == 0 && strstr(C->log, "Bob") == 0);
    g_req = IAP2_TEL_ACCEPT; SPIN(60)
    CHECK(strstr(C->log, "415B AcceptCall sent") != 0);
    g_req = IAP2_TEL_END; SPIN(60)
    CHECK(strstr(C->log, "415C EndCall sent") != 0);
out:
#undef SPIN
    chan_free(&c2p); chan_free(&p2c);
    free(C); free(P);
}

/* D-100: lanes, exit numbers, battery, favourites. reject 1 = the phone refuses the lists once, 2 = it refuses component
 * 30 once, 3 = component 30 twice: the lanes go first, plain route guidance and the phone functions stay (3: guidance too) */
static void run_extra(const char *name, int reject)
{
    uint32_t clock = 5000;
    chan c2p, p2c;
    car *C = (car *)calloc(1, sizeof(car));
    phone *P = (phone *)calloc(1, sizeof(phone));
    iap2_acc_cfg cfg; iap2_acc_ops ops; iap2_link_cfg lc;
    csm_msg im; csm_param l6, l7, g30, c;
    uint8_t b[600]; csm_w w; size_t g; int i, k, n;
    printf("[%s]\n", name);
    g_req = 0; memset(&g_tel, 0, sizeof g_tel); g_tel_calls = 0;
    chan_init(&c2p, &clock); chan_init(&p2c, &clock);
    C->out = &c2p; C->clock = &clock; C->ap_ready = 1;
    memset(&cfg, 0, sizeof(cfg));
    strcpy(cfg.name, "Test Car"); strcpy(cfg.model, "TESTMODEL"); strcpy(cfg.manufacturer, "TESTMFG");
    strcpy(cfg.serial, "0001"); strcpy(cfg.fw, "1.0.0"); strcpy(cfg.hw, "1.0");
    cfg.bt_mac[1] = 0x1A; strcpy(cfg.bt_comp_name, "blue"); cfg.wcp_comp_id = 1; strcpy(cfg.wcp_comp_name, TEST_SSID);
    cfg.simplified_flow = 1; cfg.send_power_updates = 1; cfg.tunnel = 1; cfg.now_playing = 1;
    cfg.route_guidance = 1; cfg.with_location = 1; cfg.communications = 1; cfg.telephony = 1; cfg.rg_extra = 1;
    memset(&ops, 0, sizeof(ops));
    ops.user = C; ops.tx = c_tx; ops.mfi_cert = c_cert; ops.mfi_sign = c_sign; ops.wifi_get = c_wifi; ops.start_get = c_start;
    ops.event = c_event; ops.log = c_logf; ops.communications = c_comm; ops.telephony = c_tel; ops.tel_get = c_telget;
    ops.route_guidance = c_rg;
    iap2_acc_init(&C->a, &cfg, &ops, 1, clock);
    P->out = &p2c; P->clock = &clock; P->reject_lists = reject == 1; P->reject_rg = reject >= 2 ? reject - 1 : 0;
    P->send_4300 = 1; P->comm_reply = 1; P->nav_reply = 1;
    memset(&lc, 0, sizeof(lc));
    lc.initiator = 0; lc.init_seq = 0x77;
    iap2_default_params(&lc.params);
    lc.params.max_out = 0x7F; lc.params.retx_ms = 400; lc.params.ack_ms = 30; lc.params.max_ack = 1; lc.params.max_retx = 30;
    lc.user = P; lc.tx = p_tx; lc.on_up = p_up; lc.on_msg = p_msg;
    iap2_link_init(&P->l, &lc, clock);
#define SPIN(k) for (i = 0; i < (k); i++) { clock += 5; chan_deliver(&c2p, p_rx, P); chan_deliver(&p2c, c_rx, C); \
                                            iap2_acc_tick(&C->a, clock); iap2_link_tick(&P->l, clock); }
#define SEND(id) do { n = csm_end(&w); phone_send(P, id, b + 6, (size_t)n - 6); SPIN(60) } while (0)
    SPIN(1000)
    CHECK(C->a.authed);
    CHECK(csm_parse(P->ident, P->ident_n, &im) == 0 && csm_find(im.params, im.plen, 6, &l6) == 0 &&
          csm_find(im.params, im.plen, 7, &l7) == 0);
    CHECK(has_id(l6.val, l6.len, 0x415A) && has_id(l7.val, l7.len, 0x4171) && has_id(l7.val, l7.len, 0x4158));
    CHECK(has_id(l7.val, l7.len, 0x5204) == (reject == 0));
    CHECK(has_id(l7.val, l7.len, 0x5201) == (reject != 3) && P->got_5200 == (reject != 3));
    CHECK((csm_find(im.params, im.plen, 30, &g30) == 0) == (reject != 3));
    if (reject != 3) {
        CHECK((csm_find(g30.val, g30.len, 7, &c) == 0) == (reject == 0) && (csm_find(g30.val, g30.len, 8, &c) == 0) == (reject == 0));
        CHECK((csm_find(P->rg_req, P->rg_req_n, 3, &c) == 0) == (reject == 0));
        CHECK(C->rg.state == 1 && C->rg.man[0].idx == 5);
    }
    {   /* the capture in the upstream spec: Apple Maps, three lanes, the third recommended, highlighted at 90 degrees */
        static const uint8_t cap[] = {0,6,0,0,0,3, 0,6,0,1,0,0,
            0,0x15,0,2, 0,6,0,0,0,0, 0,5,0,1,0, 0,6,0,2,0xff,0xa6, 0,0x15,0,2, 0,6,0,0,0,1, 0,5,0,1,0, 0,6,0,2,0,0,
            0,0x1b,0,2, 0,6,0,0,0,2, 0,5,0,1,2, 0,6,0,2,0,0, 0,6,0,3,0,0x5a};
        phone_send(P, 0x5204, cap, sizeof cap);
        SPIN(60)
    }
    if (reject) {
        CHECK(C->rg.lanes[0].n == 0 && !C->rg.lane_age);        /* not declared: not taken */
        goto out;
    }
    {
        const iap2_lane_set *s = &C->rg.lanes[0];
        CHECK(s->idx == 0 && s->n == 3 && s->lane[0].pos == 0 && s->lane[0].nang == 1 && s->lane[0].ang[0] == -90 && s->lane[0].hl == IAP2_RG_NOANGLE);
        CHECK(s->lane[2].status == 2 && s->lane[2].ang[0] == 0 && s->lane[2].hl == 90 && C->rg.lane_sel == -1);
    }
    csm_begin(&w, b, sizeof b, 0x5201); csm_u16(&w, 16, 0); csm_u8(&w, 18, 1); SEND(0x5201);
    CHECK(C->rg.lane_sel == 0 && C->rg.lane_show == 1);
    for (k = 1; k <= 12; k++) {                                /* more sets than fit: the one on the screen stays */
        csm_begin(&w, b, sizeof b, 0x5204); csm_u16(&w, 1, (uint16_t)k);
        g = csm_group_begin(&w, 2); csm_u16(&w, 0, 0); csm_u8(&w, 1, 1); csm_group_end(&w, g);
        SEND(0x5204);
    }
    for (i = k = n = 0; i < IAP2_LANE_SETS; i++) { k |= C->rg.lanes[i].idx == 0 && C->rg.lanes[i].n == 3; n |= C->rg.lanes[i].idx == 12; }
    CHECK(k && n);
    csm_begin(&w, b, sizeof b, 0x5204); csm_u16(&w, 1, 0);     /* a set that is too big is shown as none, never cut */
    for (k = 0; k <= IAP2_LANES; k++) { g = csm_group_begin(&w, 2); csm_u16(&w, 0, (uint16_t)k); csm_group_end(&w, g); }
    SEND(0x5204);
    for (i = k = 0; i < IAP2_LANE_SETS; i++) k |= C->rg.lanes[i].idx == 0 && C->rg.lanes[i].n == 0;
    CHECK(k);
    csm_begin(&w, b, sizeof b, 0x5202); csm_u16(&w, 1, 6); csm_u8(&w, 3, 23); csm_str(&w, 13, "12A"); SEND(0x5202);
    CHECK(C->rg.man[1].idx == 6 && strcmp(C->rg.man[1].exit, "12A") == 0 && C->rg.man[0].exit[0] == 0);
    k = C->rg_calls;                                           /* D-103: another, idle map app does not end this route */
    csm_begin(&w, b, sizeof b, 0x5201); csm_u8(&w, 1, 0); csm_str(&w, 19, "Maps"); SEND(0x5201);
    csm_begin(&w, b, sizeof b, 0x5201); csm_str(&w, 3, ""); csm_str(&w, 19, "Maps"); SEND(0x5201);
    CHECK(C->rg_calls == k && C->rg.state == 1 && C->rg.man[0].idx == 5 && strcmp(C->rg.app, "Waze") == 0);
    csm_begin(&w, b, sizeof b, 0x5201); csm_u8(&w, 1, 1); csm_str(&w, 19, "Waze"); SEND(0x5201);
    CHECK(C->rg_calls == k + 1);
    {   /* D-125: a long route sent at once, driven to its end; then a new route under the same numbers */
        static char txt[4096];
        const iap2_rg_man *sh[3];
        char road[32], want[48];
        int route, turns, at, bad = 0;
        for (route = 0; route < 3; route++) {
            turns = route == 2 ? 400 : 40;               /* 400 = more than we keep */
            for (at = 0; at < turns; at++) {
                snprintf(road, sizeof road, "R%d-%d", route, at);
                csm_begin(&w, b, sizeof b, 0x5202); csm_u16(&w, 1, (uint16_t)at); csm_u8(&w, 3, (uint8_t)(1 + (at + route) % 2)); csm_str(&w, 4, road);
                if (route == 0) csm_str(&w, 13, "9");    /* exits only on the first route */
                SEND(0x5202);
            }
            for (at = 0; at < turns; at++) {
                csm_begin(&w, b, sizeof b, 0x5201); csm_u8(&w, 1, 1); csm_u16(&w, 13, (uint16_t)at); csm_str(&w, 19, "Waze"); SEND(0x5201);
                rg_text(txt, sizeof txt, &C->rg, 1, "t", sh);
                snprintf(want, sizeof want, "m1_after=R%d-%d\n", route, at);
                if (at < IAP2_RG_MAN) bad += !strstr(txt, want) || sh[0]->type != 1 + (at + route) % 2 || (route && sh[0]->exit[0]);
                else bad += sh[0] != 0;                  /* not kept: nothing is shown, never another turn */
            }
            CHECK(bad == 0);
            if (route == 1) {   /* the end of the second route; the first change of route comes without any notice */
                csm_begin(&w, b, sizeof b, 0x5201); csm_u8(&w, 1, 0); csm_str(&w, 19, "Waze"); SEND(0x5201);
                rg_text(txt, sizeof txt, &C->rg, 1, "t", sh);
                CHECK(sh[0] == 0);
            }
        }
        /* the turns beyond the store arrive again later, as the passed ones leave room */
        csm_begin(&w, b, sizeof b, 0x5202); csm_u16(&w, 1, 399); csm_u8(&w, 3, 12); SEND(0x5202);
        rg_text(txt, sizeof txt, &C->rg, 1, "t", sh);
        CHECK(sh[0] && sh[0]->idx == 399 && sh[0]->type == 12);
    }
    csm_begin(&w, b, sizeof b, 0x5201); csm_u8(&w, 1, 2); csm_str(&w, 19, "Waze"); SEND(0x5201);
    CHECK(C->rg.state == 2 && C->rg.man[0].idx == -1 && C->rg.lanes[0].idx == -1 && C->rg.lane_show == -1 && C->rg.cur == -1);
    /* battery: kept back until the phone's first list, then every change */
    csm_begin(&w, b, sizeof b, 0xAE01); csm_u8(&w, 5, 0); csm_u16(&w, 6, 64); SEND(0xAE01);
    CHECK(g_tel_calls == 0 && strstr(C->log, "unhandled msg 0xAE01") == 0);
    csm_begin(&w, b, sizeof b, 0x4171);
    csm_u16(&w, 2, 0); csm_u16(&w, 7, 2);
    g = csm_group_begin(&w, 6); csm_u16(&w, 0, 0); csm_str(&w, 1, "0400000005"); csm_str(&w, 2, "Mum"); csm_group_end(&w, g);
    g = csm_group_begin(&w, 6); csm_u16(&w, 0, 1); csm_str(&w, 2, "No number"); csm_group_end(&w, g);
    g = csm_group_begin(&w, 6); csm_u16(&w, 0, 8); csm_str(&w, 1, "1"); csm_group_end(&w, g);          /* out of range */
    SEND(0x4171);
    CHECK(g_tel_calls == 1 && g_tel.battery == 64 && g_tel.charging == 0 && g_tel.nrec == 0);
    CHECK(strcmp(g_tel.fav[0].num, "0400000005") == 0 && strcmp(g_tel.fav[0].name, "Mum") == 0 && g_tel.fav[1].used && !g_tel.fav[1].num[0]);
    csm_begin(&w, b, sizeof b, 0xAE01); csm_u16(&w, 6, 63); SEND(0xAE01);
    CHECK(g_tel_calls == 2 && g_tel.battery == 63 && g_tel.charging == 0);
    csm_begin(&w, b, sizeof b, 0xAE01); csm_u16(&w, 6, 63); SEND(0xAE01);
    csm_begin(&w, b, sizeof b, 0xAE01); csm_u16(&w, 6, 101); SEND(0xAE01);
    CHECK(g_tel_calls == 2 && g_tel.battery == 63);
    csm_begin(&w, b, sizeof b, 0x4171); csm_u16(&w, 7, 0); SEND(0x4171);
    CHECK(!g_tel.fav[0].used && !g_tel.fav[1].used);
    CHECK(strstr(C->log, "Mum") == 0 && strstr(C->log, "0400000005") == 0);
out:
#undef SEND
#undef SPIN
    chan_free(&c2p); chan_free(&p2c);
    free(C); free(P);
}

static void dial_vectors(void)
{
    CHECK(iap2_dial_ok("0400000001") && iap2_dial_ok("+61400000001") && iap2_dial_ok("*100#"));
    CHECK(!iap2_dial_ok("") && !iap2_dial_ok("+") && !iap2_dial_ok("12+3") && !iap2_dial_ok("1 2") &&
          !iap2_dial_ok("00000000000000000000000000000000000000000"));
}

static void nmea_vectors(void)
{
    printf("[nmea checksum]\n");
    CHECK(iap2_nmea_ok("$GPGSV,1,1,00*79", 16));
    CHECK(!iap2_nmea_ok("$GPGSV,1,1,00*7A", 16));
    CHECK(!iap2_nmea_ok("$GPGSV,1,1,00", 13));
    CHECK(!iap2_nmea_ok("GPGSV,1,1,00*79", 15));
}

/* D-110: the chip is held when the phone asks. The kept request is answered once it is free; it ends with the link or
 * after 120 s; a final refusal is not repeated. */
static void run_held(void)
{
    int k;
    for (k = 0; k < 4; k++) {    /* 0 never free, 1 link lost while waiting, 2 final refusal, 3 a new link after 1 */
        uint32_t clock = 5000, t;
        chan c2p, p2c;
        car *C = (car *)calloc(1, sizeof(car));
        phone *P = (phone *)calloc(1, sizeof(phone));
        iap2_acc_cfg cfg; iap2_acc_ops ops; iap2_link_cfg lc;
        printf("[chip held, case %d]\n", k);
        chan_init(&c2p, &clock); chan_init(&p2c, &clock);
        C->out = &c2p; C->clock = &clock; P->out = &p2c; P->clock = &clock;
        memset(&cfg, 0, sizeof cfg); strcpy(cfg.name, "Test Car"); strcpy(cfg.wcp_comp_name, TEST_SSID); cfg.wcp_comp_id = 1;
        memset(&ops, 0, sizeof ops);
        ops.user = C; ops.tx = c_tx; ops.mfi_cert = c_cert; ops.mfi_sign = c_sign; ops.wifi_get = c_wifi; ops.start_get = c_start;
        ops.event = c_event; ops.log = c_logf;
        g_mfi_tries = 0; g_mfi_final = k == 2; g_cert_free = k == 2 ? 0 : 0xFFFFFFFFu; g_sign_free = 0;
        iap2_acc_init(&C->a, &cfg, &ops, 1, clock);
        memset(&lc, 0, sizeof lc); lc.init_seq = 0x77; iap2_default_params(&lc.params);
        lc.params.max_out = 0x7F; lc.params.retx_ms = 400; lc.params.ack_ms = 30; lc.params.max_ack = 1; lc.params.max_retx = 30;
        lc.user = P; lc.tx = p_tx; lc.on_up = p_up; lc.on_msg = p_msg;
        iap2_link_init(&P->l, &lc, clock);
        for (t = 0; t < 130000; t += 5) {
            clock += 5;
            chan_deliver(&c2p, p_rx, P); chan_deliver(&p2c, c_rx, C);
            iap2_acc_tick(&C->a, clock); iap2_link_tick(&P->l, clock);
            if ((k == 1 || k == 3) && t == 10000) { CHECK(C->a.mfi_wait == 1 && !has_ev(C, IAP2_EV_ERROR)); C->a.link.cfg.on_down(&C->a, IAP2_DOWN_RST); }
            if (k == 3 && t == 12000) { g_cert_free = 0; C->a.link.cfg.on_up(&C->a); }
        }
        CHECK(!P->cert_ok && !C->a.authed && C->a.mfi_wait == 0);
        if (k == 0) CHECK(g_mfi_tries >= 230 && g_mfi_tries <= 241 && strstr(C->log, "not free after 120 s") != 0);
        if (k == 1 || k == 3) CHECK(g_mfi_tries >= 18 && g_mfi_tries <= 21 && strstr(C->log, "not free after 120 s") == 0);
        if (k == 2) CHECK(g_mfi_tries == 1 && strstr(C->log, "certificate unavailable") != 0);
        chan_free(&c2p); chan_free(&p2c); free(C); free(P);
    }
    g_mfi_final = 0; g_cert_free = g_sign_free = 0;
}

int main(void)
{
    g_cert_free = 5000 + 9000; run("chip free 9 s after the start: certificate late", 1, 0, 0, 0, 31);
    g_cert_free = 0; g_sign_free = 5000 + 7000; run("chip held between certificate and challenge", 0, 0, 0, 0, 32);
    g_cert_free = 5000 + 4000; g_sign_free = 5000 + 8000; run("both late over a lossy link", 1, 0, 0, 15, 33);
    g_cert_free = g_sign_free = 0;
    run_held();
    run("classic flow", 0, 0, 0, 0, 11);
    run("classic flow, location rejected", 0, 1, 0, 0, 12);
    run("simplified flow, AP late", 1, 0, 0, 0, 13);
    run("simplified + rejection", 1, 1, 0, 0, 14);
    run("classic over lossy link", 0, 0, 0, 15, 15);
    run("simplified over lossy link", 1, 1, 0, 15, 16);
    run("simplified over lossy link 2", 1, 0, 0, 20, 17);
    /* trial 14: the phone refused params 6+7; each retry sheds one optional feature */
    run("lists rejected once (shed 4E0A)", 0, 0, 1, 0, 18);
    run("lists rejected twice (shed power + 4E0B)", 0, 0, 2, 0, 19);
    run("lists rejected twice over lossy link", 1, 0, 2, 15, 20);
    run("lists always rejected (ladder exhausted)", 0, 0, 99, 0, 21);
    run_np("now playing (tunnel profile)", 0);
    run_np("now playing shed on a list refusal", 1);
    run_nav("route guidance + location (tunnel, Waze)", 0);
    run_nav("location shed first on a list refusal", 1);
    run_comm("communications (tunnel, carrier name)", 0);
    run_comm("communications shed first on a list refusal", 1);
    run_tel("telephony (tunnel: calls, recents, dial/accept/end)", 0);
    run_tel("telephony shed first on a list refusal", 1);
    run_extra("lanes, exits, battery, favourites", 0);
    run_extra("lanes shed first on a list refusal", 1);
    run_extra("lanes shed first when component 30 is refused", 2);
    run_extra("component 30 refused twice: no guidance, the rest stays", 3);
    dial_vectors();
    nmea_vectors();
    printf("\ntest_acc: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
