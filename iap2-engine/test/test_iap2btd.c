/* test_iap2btd.c -- host end-to-end test of the iap2btd daemon (PIECE 2).
 *
 * Topology (all real code paths, only the phone and the MFi chip are faked):
 *
 *   scripted C phone (iap2_link responder like a real iPhone + handcrafted CSM, modelled on test_acc.c)
 *        |  AF_LOCAL socket (the same transport libbtiap.so serves on the car)
 *   iap2btd_run()  ->  iAP2 engine  ->  op_mfi_cert/op_mfi_sign  ->  mock ACP
 *                     (config from a written .cfg file)             (register semantics
 *                                                                      of the real chip)
 *
 * Checks:
 *   T1  config parse + defaults (incl. [bluetooth] mac)
 *   T2  full flow: ident -> MFi cert (from the mock, right length/DER head) ->
 *       signature (mock, right value) -> 5703 carries the config SSID/channel/security
 *   T3  the mock's register-access order equals the stock driver's observed order
 *   T4  passphrase never appears in the daemon log file
 *   T5  mm-ipod guard: with the guard file at "1" MFi is refused and auth cannot finish;
 *       after clearing it the flow completes
 *   T8  --tunnel (D-071, iAP2 over the CarPlay iAP DataStream; LIVI run_tunnel): per relay connection a fresh
 *       session; detect + the exact LIVI-profile SYN at once (no echo awaited); a zero-ack phone -> no
 *       retransmission window, no cumulative ACKs; identification (BT + WirelessCarPlay components) -> MFi
 *       cert + signature from the mock -> AUTH_OK; "[tun] " log lines, src=tun status; reconnect = new
 *       session; a phone that negotiates a non-zero link gets ACKs/retransmission as usual
 *   T9  --mfi-lock: a held lock delays the chip ops until released; a stale lock is broken; released after use
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/select.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <time.h>

#include "../src/iap2.h"
#include "../src/iap2btd.h"
#include "../src/plat.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- mock ACP: the real chip's register semantics ---- */
#define MOCK_CERT_LEN 908
#define MOCK_SIG_LEN 128
static uint8_t mock_cert[MOCK_CERT_LEN];
static uint8_t mock_status[4] = { 3, 1, 2, 0 };
static uint8_t mock_caps[4] = { 0, 0, 2, 0 };
static uint8_t mock_challenge[64];
static unsigned mock_chal_len;
static int mock_sig_ready;
static char mock_seq[512];            /* register-access order, "r30 w20 ..." */
static int mock_guard_active;

static void mock_reset(void)
{
    for (unsigned i = 0; i < MOCK_CERT_LEN; i++)
        mock_cert[i] = (uint8_t)(i == 0 ? 0x30 : (i * 7 + 3));
    mock_chal_len = 0;
    mock_sig_ready = 0;
    mock_seq[0] = 0;
    mock_guard_active = 0;
}
static void mock_note(const char *op, unsigned reg)
{
    char e[16];
    snprintf(e, sizeof e, "%s%x ", op, reg);
    strncat(mock_seq, e, sizeof(mock_seq) - strlen(mock_seq) - 1);
}
static void fake_sign(const uint8_t *c, size_t n, uint8_t *out, size_t outn)
{
    for (size_t i = 0; i < outn; i++) out[i] = (uint8_t)(c[i % n] ^ (0xA5 + i));
}
int iap2btd_mock_write(unsigned reg, const uint8_t *d, unsigned n)
{
    if (mock_guard_active) return -1;
    mock_note("w", reg);
    if (reg == 0x20 && n >= 2) {
        mock_chal_len = (unsigned)((d[0] << 8) | d[1]);
        if (mock_chal_len > sizeof mock_challenge) mock_chal_len = sizeof mock_challenge;
        memcpy(mock_challenge, d + 2, mock_chal_len);
    } else if (reg == 0x10 && n == 1 && d[0] == 1) {
        mock_sig_ready = 1;
    }
    return 0;
}
int iap2btd_mock_read(unsigned reg, uint8_t *buf, unsigned n)
{
    if (mock_guard_active) return -1;
    mock_note("r", reg);
    if (reg == 0x00 && n == 4) { memcpy(buf, mock_status, 4); return 0; }
    if (reg == 0x04 && n == 4) { memcpy(buf, mock_caps, 4); return 0; }
    if (reg == 0x10 && n == 1) { buf[0] = mock_sig_ready ? 0x10 : 0x00; return 0; }
    if (reg == 0x11 && n == 2) { buf[0] = MOCK_SIG_LEN >> 8; buf[1] = MOCK_SIG_LEN & 0xff; return 0; }
    if (reg == 0x12 && n <= MOCK_SIG_LEN) { fake_sign(mock_challenge, mock_chal_len, buf, n); return 0; }
    if (reg == 0x30 && n == 2) { buf[0] = MOCK_CERT_LEN >> 8; buf[1] = MOCK_CERT_LEN & 0xff; return 0; }
    if (reg >= 0x31 && reg <= 0x38) {
        unsigned off = (reg - 0x31) * 128;
        if (off + n > MOCK_CERT_LEN) return -1;
        memcpy(buf, mock_cert + off, n);
        return 0;
    }
    return -1;
}

/* ---- the scripted phone (link layer + CSM, after test_acc.c) ---- */
typedef struct {
    iap2_link l;
    int fd;
    int stage;
    int cert_ok, sig_ok, auth_done, got_5703;
    char ssid_seen[40];
    uint8_t channel_seen, security_seen;
    int send_4300, got_4301;
    int tunnel_flow;                      /* T8: nothing after AE00 (no 5702 over the tunnel) */
    int ident_bt_mac_ok, ident_has_wcp;   /* 1D01: component 17 with the car MAC, component 24 present */
    /* what the 4301 carried (simplified flow, D-058) */
    char st_ssid[40], st_ip[64], st_devid[40], st_srcvers[20];
    uint8_t st_channel; unsigned st_port, st_pk_len; int st_has_security, st_has_pass;
} phone;

static void phone_send_raw(void *user, const uint8_t *d, size_t n)
{
    phone *p = (phone *)user;
    write(p->fd, d, n);
}
static void phone_send(phone *p, uint16_t id, const uint8_t *params, size_t pn)
{
    uint8_t b[IAP2_TX_MAX];
    size_t n = 6 + pn;
    b[0] = 0x40; b[1] = 0x40; b[2] = (uint8_t)(n >> 8); b[3] = (uint8_t)n; b[4] = (uint8_t)(id >> 8); b[5] = (uint8_t)id;
    if (pn) memcpy(b + 6, params, pn);
    iap2_link_send(&p->l, p->l.ctrl_sess, b, n, (uint32_t)now_ms());
}
static void p_msg(void *u, uint8_t sess, const uint8_t *d, size_t n)
{
    phone *p = (phone *)u;
    csm_msg m;
    csm_param c;
    (void)sess;
    if (csm_parse(d, n, &m) < 0) return;
    switch (m.msgid) {
    case 0x1D01: {
        csm_param g, f;
        static const uint8_t car_mac[6] = { 0x02, 0x00, 0x5E, 0x00, 0xB3, 0x01 };
        if (csm_find(m.params, m.plen, 17, &g) == 0 && csm_find(g.val, g.len, 3, &f) == 0)
            p->ident_bt_mac_ok = f.len == 6 && memcmp(f.val, car_mac, 6) == 0;
        p->ident_has_wcp = csm_find(m.params, m.plen, 24, &g) == 0;
        phone_send(p, 0x1D02, 0, 0); phone_send(p, 0xAA00, 0, 0);
        break;
    }
    case 0xAA01:
        p->cert_ok = (csm_find(m.params, m.plen, 0, &c) == 0 && c.len == MOCK_CERT_LEN && c.val[0] == 0x30);
        {
            uint8_t b[24];
            for (int i = 0; i < 20; i++) b[4 + i] = (uint8_t)(i * 11 + 3);
            b[0] = 0; b[1] = 24; b[2] = 0; b[3] = 0;
            phone_send(p, 0xAA02, b, 24);
        }
        break;
    case 0xAA03: {
        uint8_t want[MOCK_SIG_LEN];
        uint8_t chal[20];
        for (int i = 0; i < 20; i++) chal[i] = (uint8_t)(i * 11 + 3);
        fake_sign(chal, 20, want, MOCK_SIG_LEN);
        p->sig_ok = (csm_find(m.params, m.plen, 0, &c) == 0 && c.len == MOCK_SIG_LEN && memcmp(c.val, want, MOCK_SIG_LEN) == 0);
        phone_send(p, 0xAA05, 0, 0);
        p->auth_done = 1;
        break;
    }
    case 0xAE00:
        if (!p->tunnel_flow) phone_send(p, 0x5702, 0, 0);   /* the phone asks for Wi-Fi credentials */
        else {                                /* tunnel: an unanswered notification (4E0D status 1) */
            static const uint8_t st[5] = { 0, 5, 0, 0, 1 };
            phone_send(p, 0x4E0D, st, sizeof st);
        }
        break;
    case 0x5703:
        p->got_5703 = 1;
        if (csm_find(m.params, m.plen, 1, &c) == 0 && c.len < sizeof p->ssid_seen) {
            memcpy(p->ssid_seen, c.val, c.len); p->ssid_seen[c.len] = 0;
        }
        if (csm_find(m.params, m.plen, 4, &c) == 0 && c.len == 1) p->channel_seen = c.val[0];
        if (csm_find(m.params, m.plen, 3, &c) == 0 && c.len == 1) p->security_seen = c.val[0];
        phone_send(p, 0x4E0A, 0, 0);
        if (p->send_4300) {                   /* CarPlayAvailability {1: {0: available, 1: phone BT id}} */
            uint8_t b[40];
            size_t k = 0;
            b[k++] = 0; b[k++] = 0; b[k++] = 0; b[k++] = 1;           /* group header, length patched */
            b[k++] = 0; b[k++] = 5; b[k++] = 0; b[k++] = 0; b[k++] = 1;
            b[k++] = 0; b[k++] = 22; b[k++] = 0; b[k++] = 1;
            memcpy(b + k, "AA:BB:CC:DD:EE:FF", 18); k += 18;
            b[1] = (uint8_t)k;
            phone_send(p, 0x4300, b, k);
        }
        break;
    case 0x4301: {
        csm_param w, f;
        p->got_4301 = 1;
        if (csm_find(m.params, m.plen, 1, &w) == 0) {
            if (csm_find(w.val, w.len, 0, &f) == 0 && f.len < sizeof p->st_ssid) { memcpy(p->st_ssid, f.val, f.len); p->st_ssid[f.len] = 0; }
            p->st_has_pass = csm_find(w.val, w.len, 1, &f) == 0;
            if (csm_find(w.val, w.len, 2, &f) == 0 && f.len == 1) p->st_channel = f.val[0];
            if (csm_find(w.val, w.len, 3, &f) == 0 && f.len < sizeof p->st_ip) { memcpy(p->st_ip, f.val, f.len); p->st_ip[f.len] = 0; }
            p->st_has_security = csm_find(w.val, w.len, 4, &f) == 0;
        }
        if (csm_find(m.params, m.plen, 2, &f) == 0 && f.len == 4) p->st_port = ((unsigned)f.val[0] << 24) | ((unsigned)f.val[1] << 16) | ((unsigned)f.val[2] << 8) | f.val[3];
        if (csm_find(m.params, m.plen, 3, &f) == 0 && f.len < sizeof p->st_devid) { memcpy(p->st_devid, f.val, f.len); p->st_devid[f.len] = 0; }
        if (csm_find(m.params, m.plen, 4, &f) == 0) p->st_pk_len = f.len;
        if (csm_find(m.params, m.plen, 5, &f) == 0 && f.len < sizeof p->st_srcvers) { memcpy(p->st_srcvers, f.val, f.len); p->st_srcvers[f.len] = 0; }
        break;
    }
    default: break;
    }
}
static void p_up(void *u) { phone *p = (phone *)u; phone_send(p, 0x1D00, 0, 0); }
static void p_down(void *u, int r) { (void)u; (void)r; }
static void p_log(void *u, const char *l) { (void)u; (void)l; }

/* ---- daemon thread ---- */
static struct btd g_btd;
static char g_bridge_path[128];
static int g_run_ms;
static void *daemon_thread(void *arg)
{
    (void)arg;
    iap2btd_run(&g_btd, g_bridge_path, g_run_ms);
    return 0;
}

/* pump: move bytes fd<->phone link, tick both sides */
static void pump(phone *p, int ms)
{
    long t0 = now_ms();
    while (now_ms() - t0 < ms) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(p->fd, &rd);
        struct timeval tv = { 0, 20000 };
        if (select(p->fd + 1, &rd, 0, 0, &tv) > 0) {
            static uint8_t buf[2048];
            ssize_t n = read(p->fd, buf, sizeof buf);
            if (n > 0) iap2_link_feed(&p->l, buf, (size_t)n, (uint32_t)now_ms());
        }
        iap2_link_tick(&p->l, (uint32_t)now_ms());
    }
}

/* ---- T8 sniffer: classifies what the daemon writes (daemon -> phone) ---- */
typedef struct {
    uint8_t buf[16384]; size_t n;
    uint8_t first[64]; size_t first_n;
    int detects, syns, synacks, bare_acks, data, eaks, rsts;
} sniff;
static void sniff_feed(sniff *s, const uint8_t *d, size_t n)
{
    size_t k = 0;
    while (s->first_n < sizeof s->first && k < n) s->first[s->first_n++] = d[k++];
    if (s->n + n > sizeof s->buf) return;
    memcpy(s->buf + s->n, d, n); s->n += n;
    for (;;) {
        if (s->n < 2) return;
        if (s->buf[0] == 0xFF && s->buf[1] == 0x55) {
            if (s->n < 6) return;
            s->detects++; memmove(s->buf, s->buf + 6, s->n - 6); s->n -= 6; continue;
        }
        if (s->buf[0] == 0xFF && s->buf[1] == 0x5A) {
            if (s->n < 9) return;
            size_t len = ((size_t)s->buf[2] << 8) | s->buf[3];
            if (len < 9) len = 9;
            if (s->n < len) return;
            uint8_t c = s->buf[4];
            if (c & 0x10) s->rsts++;
            else if ((c & 0xC0) == 0xC0) s->synacks++;
            else if (c & 0x80) s->syns++;
            else if (c & 0x20) s->eaks++;
            else if (len == 9) s->bare_acks++;
            else s->data++;
            memmove(s->buf, s->buf + len, s->n - len); s->n -= len; continue;
        }
        memmove(s->buf, s->buf + 1, s->n - 1); s->n--;
    }
}
static void pump_sniff(phone *p, sniff *sn, int ms)
{
    long t0 = now_ms();
    while (now_ms() - t0 < ms) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(p->fd, &rd);
        struct timeval tv = { 0, 20000 };
        if (select(p->fd + 1, &rd, 0, 0, &tv) > 0) {
            static uint8_t buf[4096];
            ssize_t n = read(p->fd, buf, sizeof buf);
            if (n > 0) { sniff_feed(sn, buf, (size_t)n); iap2_link_feed(&p->l, buf, (size_t)n, (uint32_t)now_ms()); }
        }
        iap2_link_tick(&p->l, (uint32_t)now_ms());
    }
}

static void write_file_str(const char *path, const char *s)
{
    FILE *f = fopen(path, "w");
    fputs(s, f);
    fclose(f);
}

static int listen_at(const char *path)
{
    unlink(path);
    int lst = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strcpy(sa.sun_path, path);
    if (bind(lst, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(lst, 2) != 0) { close(lst); return -1; }
    return lst;
}
static char *slurp(const char *path)
{
    static char lb[262144];
    int fd = open(path, O_RDONLY);
    int n = fd >= 0 ? (int)read(fd, lb, sizeof lb - 1) : -1;
    if (fd >= 0) close(fd);
    lb[n > 0 ? n : 0] = 0;
    return lb;
}
/* phone side of one tunnel session: zero = 1 -> LIVI zero-ack link parameters in its SYN+ACK */
static void tunnel_phone_init(phone *ph, int fd, int zero)
{
    iap2_link_cfg lc;
    memset(ph, 0, sizeof *ph);
    ph->fd = fd;
    ph->tunnel_flow = 1;
    memset(&lc, 0, sizeof lc);
    lc.initiator = 0;                                   /* the phone answers the accessory's SYN */
    lc.tunnel = 1;
    if (zero) iap2_tunnel_params(&lc.params);
    else {
        lc.params.max_out = 5; lc.params.max_len = 2048; lc.params.retx_ms = 300; lc.params.ack_ms = 200;
        lc.params.max_retx = 10; lc.params.max_ack = 3;
    }
    lc.tx = phone_send_raw; lc.on_msg = p_msg; lc.on_up = p_up; lc.on_down = p_down; lc.log = p_log;
    lc.user = ph;
    iap2_link_init(&ph->l, &lc, (uint32_t)now_ms());
}
/* read the daemon's first bytes WITHOUT answering (no detect echo reaches it) */
static size_t read_first(int fd, uint8_t *out, size_t want, int ms)
{
    size_t got = 0;
    long t0 = now_ms();
    while (got < want && now_ms() - t0 < ms) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(fd, &rd);
        struct timeval tv = { 0, 20000 };
        if (select(fd + 1, &rd, 0, 0, &tv) > 0) {
            ssize_t n = read(fd, out + got, want - got);
            if (n > 0) got += (size_t)n;
        }
    }
    return got;
}

int main(void)
{
    static char dir[128];
    snprintf(dir, sizeof dir, "/tmp/iap2btd_test_%d", (int)getpid());
    mkdir(dir, 0777);
    char cfg_path[160], log_path[160], guard_path[160];
    snprintf(cfg_path, sizeof cfg_path, "%s/iap2.cfg", dir);
    snprintf(log_path, sizeof log_path, "%s/iap2btd1.log", dir);
    snprintf(guard_path, sizeof guard_path, "%s/mmipod", dir);
    snprintf(g_bridge_path, sizeof g_bridge_path, "%s/bridge.sock", dir);

    /* T1: config + defaults */
    write_file_str(cfg_path,
        "[WiFi]\nssid=VW_WLAN_TEST\npassphrase=TESTPASS-secret-99\nsecuritytype=2\nchannel=36\n"
        "[bluetooth]\nmac=02:00:5E:00:B3:01\n"
        "[iap2btd]\nname=TestCar\nmodel=TESTMODEL\n");
    write_file_str(guard_path, "0\n");
    memset(&g_btd, 0, sizeof g_btd);
    g_btd.bridge_fd = -1;
    btd_load_config(&g_btd, cfg_path);
    btd_defaults(&g_btd);
    CHECK(!strcmp(g_btd.cfg.ssid, "VW_WLAN_TEST"));
    CHECK(!strcmp(g_btd.cfg.passphrase, "TESTPASS-secret-99"));
    CHECK(g_btd.cfg.channel == 36 && g_btd.cfg.security == 2);
    CHECK(g_btd.cfg.have_bt_mac && g_btd.cfg.bt_mac[0] == 0x02 && g_btd.cfg.bt_mac[5] == 0x01);
    CHECK(!strcmp(g_btd.cfg.manufacturer, "HARMAN"));     /* default applied */
    CHECK(!strcmp(g_btd.cfg.name, "TestCar"));            /* override kept */
    memcpy(g_btd.cfg.guard_path, guard_path, strlen(guard_path) + 1);

    /* T1c (D-090): the communications snapshot for stage H - cleared form, then the carrier + signal */
    {
        char cp[160], got[256];
        snprintf(cp, sizeof cp, "%s/comm.txt", dir);
        memcpy(g_btd.comm_path, cp, strlen(cp) + 1);
        btd_comm_write(&g_btd, 0);
        int fd = open(cp, O_RDONLY);
        ssize_t n = fd >= 0 ? read(fd, got, sizeof got - 1) : -1;
        if (fd >= 0) close(fd);
        got[n > 0 ? n : 0] = 0;
        CHECK(strstr(got, "proto=1\nseq=1\nlive=0\ncarrier=\nsignal=-1\n") != 0 && strstr(got, "version=iap2btd-comm-1\n") != 0);
        iap2_comm cm;
        memset(&cm, 0, sizeof cm);
        strcpy(cm.carrier, "Circles"); cm.signal = 4; cm.reg = 4; cm.airplane = 0; cm.updates = 1;
        btd_comm_write(&g_btd, &cm);
        fd = open(cp, O_RDONLY);
        n = fd >= 0 ? read(fd, got, sizeof got - 1) : -1;
        if (fd >= 0) close(fd);
        got[n > 0 ? n : 0] = 0;
        CHECK(strstr(got, "seq=2\nlive=1\ncarrier=Circles\nsignal=4\nreg=4\nairplane=0\n") != 0);
        g_btd.comm_path[0] = 0;
        /* D-097: the phone snapshot + the request mailbox (taken once, incomplete left alone) */
        {
            char tp[300], rq[300], num[48], got2[4096];
            static iap2_tel tl;
            snprintf(tp, sizeof tp, "%s/tel.txt", dir); snprintf(rq, sizeof rq, "%s/tel.req", dir);
            CHECK(strlen(tp) < sizeof g_btd.tel_path && strlen(rq) < sizeof g_btd.tel_req);
            strcpy(g_btd.tel_path, tp); strcpy(g_btd.tel_req, rq);
            tl.updates = 1; tl.nrec = 2;
            tl.call[1].used = 1; tl.call[1].status = 4; tl.call[1].dir = 2;
            strcpy(tl.call[1].uuid, "U"); strcpy(tl.call[1].num, "12"); strcpy(tl.call[1].name, "N");
            tl.rec[0].used = 1; tl.rec[0].type = 3; tl.rec[0].when = 1700000000; strcpy(tl.rec[0].num, "34");
            tl.rec[1].used = 1;                                   /* withheld number: left out */
            tl.battery = 64; tl.charging = 1;
            tl.fav[2].used = 1; strcpy(tl.fav[2].num, "56"); strcpy(tl.fav[2].name, "F"); tl.fav[3].used = 1;
            btd_tel_write(&g_btd, &tl);
            FILE *tf = fopen(tp, "r"); size_t tn = tf ? fread(got2, 1, sizeof got2 - 1, tf) : 0;
            if (tf) fclose(tf);
            got2[tn] = 0;
            CHECK(strstr(got2, "live=1\nrecents=2\ncall=4\t2\tU\t12\tN\nrec=3\t1700000000\t34\t\nfav=56\tF\nbattery=64\ncharging=1\nversion=iap2btd-tel-1\n") != 0);
            CHECK(btd_tel_take(&g_btd, num, sizeof num) == IAP2_TEL_NONE);
            tf = fopen(rq, "w"); fputs("proto=1\nop=dial\nnum=123\n", tf); fclose(tf);
            CHECK(btd_tel_take(&g_btd, num, sizeof num) == IAP2_TEL_NONE);
            tf = fopen(rq, "w"); fputs("proto=1\nop=dial\nnum=123\nversion=1\n", tf); fclose(tf);
            CHECK(btd_tel_take(&g_btd, num, sizeof num) == IAP2_TEL_DIAL && strcmp(num, "123") == 0);
            CHECK(btd_tel_take(&g_btd, num, sizeof num) == IAP2_TEL_NONE);
            g_btd.tel_path[0] = g_btd.tel_req[0] = 0;
        }
        {   /* D-100: the lanes on the screen + the exit; only the selected set, only while the phone shows it */
            char rp[300], got3[4096];
            static iap2_rg rg;
            FILE *rf; size_t rn; int pass;
            snprintf(rp, sizeof rp, "%s/rg.txt", dir);
            CHECK(strlen(rp) < sizeof g_btd.rg_path);
            strcpy(g_btd.rg_path, rp);
            rg.updates = 1; rg.state = 1; rg.cur = 5; rg.lane_sel = 7;
            for (pass = 0; pass < IAP2_RG_MAN; pass++) rg.man[pass].idx = -1;
            rg.man[3].idx = 5; strcpy(rg.man[3].exit, "12A");
            rg.lanes[1].idx = 6; rg.lanes[1].n = 1;
            rg.lanes[4].idx = 7; rg.lanes[4].n = 2;
            rg.lanes[4].lane[0].hl = IAP2_RG_NOANGLE; rg.lanes[4].lane[0].nang = 2; rg.lanes[4].lane[0].ang[0] = -90;
            rg.lanes[4].lane[1].pos = 1; rg.lanes[4].lane[1].status = 2; rg.lanes[4].lane[1].hl = 90;
            for (pass = 0; pass < 2; pass++) {
                rg.lane_show = pass;
                btd_rg_write(&g_btd, &rg);
                rf = fopen(rp, "r"); rn = rf ? fread(got3, 1, sizeof got3 - 1, rf) : 0;
                if (rf) fclose(rf);
                got3[rn] = 0;
                CHECK(strstr(got3, pass ? "\nlanes=0,0,-32768,-90/0;1,2,90,\nm1_exit=12A\nroad=" : "\nlanes=\nm1_exit=12A\nroad=") != 0);
                CHECK(strstr(got3, "\nversion=iap2btd-rg-1\n") != 0);
            }
            g_btd.rg_path[0] = 0;
        }
    }

    /* T1d (D-092): the 5703 channel follows the --apch file (the lab moves the AP after the config was read) */
    {
        char ap[160];
        snprintf(ap, sizeof ap, "%s/apch.txt", dir);
        CHECK(btd_wifi_channel(&g_btd) == 36);                       /* no --apch: the config's */
        memcpy(g_btd.cfg.apch_file, ap, strlen(ap) + 1);
        CHECK(btd_wifi_channel(&g_btd) == 36);                       /* file absent */
        write_file_str(ap, "149\n"); CHECK(btd_wifi_channel(&g_btd) == 149);
        write_file_str(ap, "11");     CHECK(btd_wifi_channel(&g_btd) == 11);
        write_file_str(ap, "0\n");    CHECK(btd_wifi_channel(&g_btd) == 36);   /* out of range */
        write_file_str(ap, "197\n");  CHECK(btd_wifi_channel(&g_btd) == 36);
        write_file_str(ap, "3x\n");   CHECK(btd_wifi_channel(&g_btd) == 36);   /* not a number */
        write_file_str(ap, "\n");     CHECK(btd_wifi_channel(&g_btd) == 36);
        write_file_str(ap, "1234567\n"); CHECK(btd_wifi_channel(&g_btd) == 36);
        g_btd.cfg.apch_file[0] = 0;
    }

    /* T1b: no car BT address -> the daemon refuses to run (would identify with 00:00:00:00:00:00) */
    {
        static struct btd nomac;
        memset(&nomac, 0, sizeof nomac);
        nomac.bridge_fd = -1;
        btd_defaults(&nomac);
        CHECK(iap2btd_run(&nomac, "/nonexistent/wcar_iap2_bt", 10) == 3);
    }

    /* T5a: guard active -> auth cannot finish */
    mock_reset();
    mock_guard_active = 1;
    write_file_str(guard_path, "1\n");
    {
        unlink(g_bridge_path);
        int lst = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un sa;
        memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX;
        strcpy(sa.sun_path, g_bridge_path);
        CHECK(bind(lst, (struct sockaddr *)&sa, sizeof sa) == 0);
        CHECK(listen(lst, 1) == 0);
        int log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        g_log_fd = log_fd;
        pthread_t th;
        g_run_ms = 1500;
        pthread_create(&th, 0, daemon_thread, 0);
        int cfd = accept(lst, 0, 0);
        CHECK(cfd >= 0);
        phone ph;
        memset(&ph, 0, sizeof ph);
        ph.fd = cfd;
        iap2_link_cfg lc;
        memset(&lc, 0, sizeof lc);
        lc.initiator = 0;                                  /* a real iPhone answers the accessory SYN */
        lc.params.max_out = 5; lc.params.max_len = 2048; lc.params.retx_ms = 300; lc.params.ack_ms = 200;
        lc.params.max_retx = 10; lc.params.max_ack = 20;
        lc.tx = phone_send_raw; lc.on_msg = p_msg; lc.on_up = p_up; lc.on_down = p_down; lc.log = p_log;
        lc.user = &ph;
        iap2_link_init(&ph.l, &lc, (uint32_t)now_ms());
        pump(&ph, 1600);
        CHECK(ph.cert_ok == 0 && ph.sig_ok == 0);         /* MFi blocked by the guard */
        pthread_join(th, 0);
        close(cfd);
        close(log_fd);
        /* T4 (partial, guarded run): passphrase must not be in the log even though the
         * config was loaded; wifi was never requested in this run */
        {
            char lb[65536];
            int fd = open(log_path, O_RDONLY);
            int n = fd >= 0 ? (int)read(fd, lb, sizeof lb - 1) : -1;
            if (n >= 0) lb[n] = 0;
            CHECK(n < 0 || !strstr(lb, "TESTPASS-secret-99"));
            if (n >= 0) CHECK(strstr(lb, "blocked, stock mm-ipod running"));
            if (fd >= 0) close(fd);
        }
    }

    /* T2/T3/T4: the guard opens 1 s after the phone came (D-110) -> full flow on the same link, no chip access before */
    mock_reset();
    snprintf(log_path, sizeof log_path, "%s/iap2btd2.log", dir);
    write_file_str(guard_path, "1\n");
    {
        unlink(g_bridge_path);
        int lst = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un sa;
        memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX;
        strcpy(sa.sun_path, g_bridge_path);
        CHECK(bind(lst, (struct sockaddr *)&sa, sizeof sa) == 0);
        CHECK(listen(lst, 1) == 0);
        int log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        g_log_fd = log_fd;
        pthread_t th;
        g_run_ms = 4500;
        pthread_create(&th, 0, daemon_thread, 0);
        int cfd = accept(lst, 0, 0);
        CHECK(cfd >= 0);
        phone ph;
        memset(&ph, 0, sizeof ph);
        ph.fd = cfd;
        iap2_link_cfg lc;
        memset(&lc, 0, sizeof lc);
        lc.initiator = 0;                                  /* a real iPhone answers the accessory SYN */
        lc.params.max_out = 5; lc.params.max_len = 2048; lc.params.retx_ms = 300; lc.params.ack_ms = 200;
        lc.params.max_retx = 10; lc.params.max_ack = 20;
        lc.tx = phone_send_raw; lc.on_msg = p_msg; lc.on_up = p_up; lc.on_down = p_down; lc.log = p_log;
        lc.user = &ph;
        iap2_link_init(&ph.l, &lc, (uint32_t)now_ms());
        pump(&ph, 1000);
        CHECK(!ph.cert_ok && mock_seq[0] == 0);
        write_file_str(guard_path, "0\n");
        pump(&ph, 3600);
        CHECK(ph.cert_ok);
        CHECK(ph.sig_ok);
        CHECK(ph.auth_done);
        CHECK(ph.got_5703);
        CHECK(!strcmp(ph.ssid_seen, "VW_WLAN_TEST"));
        CHECK(ph.channel_seen == 36);
        CHECK(ph.security_seen == 2);
        CHECK(g_btd.ev_mask & (1u << IAP2_EV_IDENT_ACCEPTED));
        CHECK(g_btd.ev_mask & (1u << IAP2_EV_AUTH_OK));
        CHECK(g_btd.ev_mask & (1u << IAP2_EV_WIFI_SENT));
        pthread_join(th, 0);
        close(cfd);
        close(log_fd);
        /* T3: register-access order matches the stock driver's observed sequence */
        CHECK(strstr(mock_seq, "r30 r31 r32 r33 r34 r35 r36 r37 r38 r4 "));
        CHECK(strstr(mock_seq, "w20 w10 r10 r11 r12"));
        /* T4: passphrase never logged */
        {
            static char lb[65536];
            int fd = open(log_path, O_RDONLY);
            int n = fd >= 0 ? (int)read(fd, lb, sizeof lb - 1) : -1;
            if (n >= 0) lb[n] = 0;
            CHECK(n < 0 || !strstr(lb, "TESTPASS-secret-99"));
            CHECK(n >= 0 && strstr(lb, "signature read complete"));
            if (fd >= 0) close(fd);
        }
    }

    /* T7 (D-058): simplified flow through the real daemon path. The phone sends 4300 before the
     * receiver has published its start file; iap2btd must retry (not answer garbage), then send a
     * 4301 built from the file once it appears: live SSID, no security param for WPA2 (LIVI), the
     * file's ip/port/deviceid/publickey/srcvers. */
    mock_reset();
    snprintf(log_path, sizeof log_path, "%s/iap2btd3.log", dir);
    write_file_str(guard_path, "0\n");
    {
        char start_path[192];
        snprintf(start_path, sizeof start_path, "%s/wcar_start.txt", dir);
        unlink(start_path);
        memcpy(g_btd.cfg.start_file, start_path, strlen(start_path) + 1);
        g_btd.cfg.have_start = 1;
        g_btd.start_incomplete_logged = 0;
        g_btd.ev_mask = 0;
        unlink(g_bridge_path);
        int lst = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un sa;
        memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX;
        strcpy(sa.sun_path, g_bridge_path);
        CHECK(bind(lst, (struct sockaddr *)&sa, sizeof sa) == 0);
        CHECK(listen(lst, 1) == 0);
        int log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        g_log_fd = log_fd;
        pthread_t th;
        g_run_ms = 4500;
        pthread_create(&th, 0, daemon_thread, 0);
        int cfd = accept(lst, 0, 0);
        CHECK(cfd >= 0);
        phone ph;
        memset(&ph, 0, sizeof ph);
        ph.fd = cfd;
        ph.send_4300 = 1;
        iap2_link_cfg lc;
        memset(&lc, 0, sizeof lc);
        lc.initiator = 0;
        lc.params.max_out = 5; lc.params.max_len = 2048; lc.params.retx_ms = 300; lc.params.ack_ms = 200;
        lc.params.max_retx = 10; lc.params.max_ack = 20;
        lc.tx = phone_send_raw; lc.on_msg = p_msg; lc.on_up = p_up; lc.on_down = p_down; lc.log = p_log;
        lc.user = &ph;
        iap2_link_init(&ph.l, &lc, (uint32_t)now_ms());
        pump(&ph, 2500);
        CHECK(ph.got_5703 && !ph.got_4301);                /* 4300 answered with a retry, not a 4301 */
        write_file_str(start_path,
            "ip=fe80::0:5eff:fe00:b301\nport=5100\ndeviceid=02:00:5E:00:B3:01\n"
            "publickey=00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\nsrcvers=320.17.3\n");
        pump(&ph, 1500);
        CHECK(ph.got_4301);
        CHECK(!strcmp(ph.st_ssid, "VW_WLAN_TEST") && ph.st_has_pass && ph.st_channel == 36);
        CHECK(!strcmp(ph.st_ip, "fe80::0:5eff:fe00:b301"));
        CHECK(!ph.st_has_security);                        /* WPA2: the 4301 security param is omitted */
        CHECK(ph.st_port == 5100 && !strcmp(ph.st_devid, "02:00:5E:00:B3:01"));
        CHECK(ph.st_pk_len == 65 && !strcmp(ph.st_srcvers, "320.17.3"));   /* 64 hex + NUL */
        CHECK(g_btd.ev_mask & (1u << IAP2_EV_START_SENT));
        pthread_join(th, 0);
        close(cfd);
        close(log_fd);
        {
            static char lb[65536];
            int fd = open(log_path, O_RDONLY);
            int n = fd >= 0 ? (int)read(fd, lb, sizeof lb - 1) : -1;
            if (n >= 0) lb[n] = 0;
            CHECK(n >= 0 && strstr(lb, "4301: start data incomplete"));
            CHECK(n >= 0 && strstr(lb, "4301: start data ip=fe80::0:5eff:fe00:b301 port=5100"));
            CHECK(n < 0 || !strstr(lb, "TESTPASS-secret-99"));
            if (fd >= 0) close(fd);
        }
        g_btd.cfg.have_start = 0; g_btd.cfg.start_file[0] = 0;
    }

    /* T8 (D-071): --tunnel = a fresh LIVI-profile iAP2 session per relay connection */
    mock_reset();
    snprintf(log_path, sizeof log_path, "%s/iap2btd_tun.log", dir);
    write_file_str(guard_path, "0\n");
    {
        /* the exact first bytes: detect, then the LIVI run_tunnel SYN (FACT-UPSTREAM iap2-link LinkEngine::new
         * with max_outgoing 4, control_version 2, zero_ack): 01 04 FFFF 0000 0000 00 00 0A0002 0B0201 0C0102 */
        static const uint8_t livi_lsp[19] = { 0x01, 0x04, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0,
                                              0x0A, 0x00, 0x02, 0x0B, 0x02, 0x01, 0x0C, 0x01, 0x02 };
        static const uint8_t detect[6] = { 0xFF, 0x55, 0x02, 0x00, 0xEE, 0x10 };
        uint8_t want[64];
        size_t wn;
        memcpy(want, detect, 6);
        wn = 6 + iap2_pkt_build(want + 6, 0x80, 0x41, 0, 0, livi_lsp, sizeof livi_lsp);
        {
            iap2_params tp; uint8_t pl[40];
            iap2_tunnel_params(&tp);
            CHECK(iap2_syn_payload(pl, &tp) == sizeof livi_lsp && !memcmp(pl, livi_lsp, sizeof livi_lsp));
        }
        char tun_status[192];
        snprintf(tun_status, sizeof tun_status, "%s/wcar_tun.txt", dir);
        unlink(tun_status);
        g_btd.tunnel = 1;
        g_btd.ev_mask = 0;
        memcpy(g_btd.status_path, tun_status, strlen(tun_status) + 1);
        strcpy(g_btd.run_id, "R8");
        g_btd.stage = 0; g_btd.seq = 0; g_btd.err[0] = 0;
        int lst = listen_at(g_bridge_path);
        CHECK(lst >= 0);
        int log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        g_log_fd = log_fd;
        pthread_t th;
        g_run_ms = 9000;
        pthread_create(&th, 0, daemon_thread, 0);

        /* session 1: zero-ack phone */
        int cfd = accept(lst, 0, 0);
        CHECK(cfd >= 0);
        uint8_t first[64];
        size_t fn = read_first(cfd, first, wn, 1500);
        CHECK(fn == wn && !memcmp(first, want, wn));       /* detect + SYN without waiting for an echo */
        phone ph;
        sniff sn;
        tunnel_phone_init(&ph, cfd, 1);
        memset(&sn, 0, sizeof sn);
        sniff_feed(&sn, first, fn);
        iap2_link_feed(&ph.l, first, fn, (uint32_t)now_ms());
        pump_sniff(&ph, &sn, 2000);
        CHECK(ph.l.state == IAP2_ST_UP && ph.l.no_retx && ph.l.no_ack);
        CHECK(g_btd.acc.link.state == IAP2_ST_UP);
        CHECK(g_btd.acc.link.no_retx && g_btd.acc.link.no_ack);   /* negotiated zero-ack */
        CHECK(g_btd.acc.link.ctrl_sess == 10);
        CHECK(ph.ident_bt_mac_ok && ph.ident_has_wcp);   /* identification as over Bluetooth (LIVI) */
        CHECK(ph.cert_ok);
        CHECK(ph.sig_ok);
        CHECK(ph.auth_done);
        CHECK(!ph.got_5703 && !ph.got_4301);             /* nothing unsolicited */
        CHECK(g_btd.ev_mask & (1u << IAP2_EV_IDENT_ACCEPTED));
        CHECK(g_btd.ev_mask & (1u << IAP2_EV_AUTH_OK));
        CHECK(g_btd.ev_mask & (1u << IAP2_EV_WCP_UPDATE));   /* the unanswered 4E0D arrived ... */
        CHECK(sn.detects == 1 && sn.syns >= 1);
        CHECK(sn.bare_acks == 1);                         /* ... and only the SYN+ACK was ACKed: no cumulative ACKs */
        CHECK(sn.eaks == 0 && sn.rsts == 0);
        CHECK(sn.data >= 4);                              /* 1D01 AA01 AA03 AE00 */
        CHECK(g_btd.acc.link.n_retx == 0 && ph.l.n_retx == 0);
        CHECK(g_btd.acc.link.win_n == 0);
        CHECK(strstr(mock_seq, "r30 r31 r32 r33 r34 r35 r36 r37 r38 r4 ") && strstr(mock_seq, "w20 w10 r10 r11 r12"));
        {
            char *st = slurp(tun_status);
            CHECK(strstr(st, "proto=2\nsrc=tun\nrun=R8\n") && strstr(st, "stage=3\n"));
        }
        /* session 2: the relay closes (session over) and a new one opens -> a fresh session from detect */
        close(cfd);
        mock_reset();
        cfd = accept(lst, 0, 0);
        CHECK(cfd >= 0);
        fn = read_first(cfd, first, wn, 1500);
        CHECK(fn == wn && !memcmp(first, want, wn));
        tunnel_phone_init(&ph, cfd, 1);
        memset(&sn, 0, sizeof sn);
        sniff_feed(&sn, first, fn);
        iap2_link_feed(&ph.l, first, fn, (uint32_t)now_ms());
        pump_sniff(&ph, &sn, 2000);
        CHECK(ph.cert_ok && ph.sig_ok && ph.auth_done);
        CHECK(sn.bare_acks == 1 && g_btd.acc.link.no_ack);
        /* session 3: a phone that answers with a non-zero (Bluetooth-like) link -> ACKs + retransmission as usual */
        close(cfd);
        mock_reset();
        cfd = accept(lst, 0, 0);
        CHECK(cfd >= 0);
        tunnel_phone_init(&ph, cfd, 0);
        memset(&sn, 0, sizeof sn);
        pump_sniff(&ph, &sn, 2500);
        CHECK(ph.l.state == IAP2_ST_UP && !ph.l.no_ack && !ph.l.no_retx);
        CHECK(!g_btd.acc.link.no_retx && !g_btd.acc.link.no_ack);
        CHECK(ph.cert_ok && ph.sig_ok && ph.auth_done);
        CHECK(sn.bare_acks >= 1);
        CHECK(g_btd.acc.link.win_n == 0 && ph.l.win_n == 0);   /* ACKs flow again: both windows drained */
        CHECK(ph.l.n_retx == 0);
        pthread_join(th, 0);
        close(cfd);
        close(lst);
        close(log_fd);
        {
            char *lb = slurp(log_path);
            CHECK(strstr(lb, "] [tun] iap2btd: init TUNNEL"));
            CHECK(strstr(lb, "] [tun] tunnel: connected to the receiver's iAP relay - fresh iAP2 session"));
            CHECK(strstr(lb, "] [tun] ev LINK_UP link up"));
            CHECK(strstr(lb, "] [tun] ev AUTH_OK"));
            CHECK(strstr(lb, "] [tun] mfi: signature read complete"));
            CHECK(strstr(lb, "] [tun] tunnel: relay closed (session over)"));
            CHECK(strstr(lb, "] [tun] ev LINK_DOWN link down: tunnel relay closed"));
            {   /* every daemon line carries the tag right after the timestamp */
                int lines = 0, tagged = 0;
                for (char *q = lb; *q; ) {
                    char *e = strchr(q, '\n'), *ts = strstr(q, "] ");
                    if (ts && (!e || ts < e)) { lines++; if (!strncmp(ts + 2, "[tun] ", 6)) tagged++; }
                    if (!e) break;
                    q = e + 1;
                }
                CHECK(lines > 20 && tagged == lines);
            }
            CHECK(!strstr(lb, "TESTPASS-secret-99"));
        }
        g_btd.status_path[0] = 0;
    }

    /* T9: --mfi-lock (two instances share the chip): held -> wait, released -> proceed; stale -> broken */
    for (int scen = 0; scen < 2; scen++) {
        char lock_path[192];
        snprintf(lock_path, sizeof lock_path, "%s/mfi.lock", dir);
        snprintf(log_path, sizeof log_path, "%s/iap2btd_lock%d.log", dir, scen);
        mock_reset();
        memcpy(g_btd.cfg.mfi_lock, lock_path, strlen(lock_path) + 1);
        g_btd.ev_mask = 0;
        if (scen == 0) {                                  /* held by the other instance right now */
            char t[32];
            snprintf(t, sizeof t, "%ld\n", (long)time(0));
            write_file_str(lock_path, t);
        } else {
            write_file_str(lock_path, "1\n");             /* a holder that died long ago */
        }
        int lst = listen_at(g_bridge_path);
        CHECK(lst >= 0);
        int log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        g_log_fd = log_fd;
        pthread_t th;
        g_run_ms = 3500;
        pthread_create(&th, 0, daemon_thread, 0);
        int cfd = accept(lst, 0, 0);
        CHECK(cfd >= 0);
        phone ph;
        sniff sn;
        tunnel_phone_init(&ph, cfd, 1);
        memset(&sn, 0, sizeof sn);
        if (scen == 0) {
            pump_sniff(&ph, &sn, 1200);
            CHECK(!ph.cert_ok);                           /* waiting for the lock */
            CHECK(strstr(mock_seq, "r30") == 0);          /* the chip was not touched */
            unlink(lock_path);                            /* the other instance finished */
        }
        pump_sniff(&ph, &sn, 1800);
        CHECK(ph.cert_ok && ph.sig_ok && ph.auth_done);
        pthread_join(th, 0);
        close(cfd);
        close(lst);
        close(log_fd);
        struct stat stt;
        CHECK(stat(lock_path, &stt) != 0);                /* released after each op */
        char *lb = slurp(log_path);
        if (scen == 0) CHECK(strstr(lb, "[tun] mfi: chip busy (the other iap2btd instance holds the lock), waiting") && strstr(lb, "[tun] mfi: chip lock taken after"));
        else CHECK(strstr(lb, "[tun] mfi: breaking a stale chip lock"));
        unlink(lock_path);
    }
    g_btd.cfg.mfi_lock[0] = 0;
    g_btd.tunnel = 0;

    /* T6: status v2 producer - stage/err mapping and a complete snapshot (version= last) */
    {
        static struct btd sb;
        memset(&sb, 0, sizeof sb);
        sb.bridge_fd = -1;
        char sp[256];
        snprintf(sp, sizeof sp, "%s/wcar_bt.txt", dir);
        strcpy(sb.status_path, sp);   /* direct: no CLI in this harness (bounded paths) */
        strcpy(sb.run_id, "R9");
        sb.stage = 1;
        btd_status_write(&sb, 1);
        char fb[512];
        int fd = open(sp, O_RDONLY);
        int n = fd >= 0 ? (int)read(fd, fb, sizeof fb - 1) : -1;
        if (n >= 0) fb[n] = 0;
        CHECK(n > 0 && strstr(fb, "proto=2\nsrc=bt\nrun=R9\n"));
        CHECK(strstr(fb, "stage=1\nerr=\n"));
        CHECK(fb[n - 1] == '\n' && strstr(fb, "version=iap2btd-1.4\n"));
        size_t fl = strlen(fb);
        CHECK(fl > 20 && !strcmp(fb + fl - 20, "version=iap2btd-1.4\n"));   /* the file ends with the version line */
        if (fd >= 0) close(fd);

        btd_status_event(&sb, IAP2_EV_LINK_UP, 0);
        CHECK(sb.stage == 2 && !sb.err[0]);
        btd_status_event(&sb, IAP2_EV_AUTH_OK, 0);
        CHECK(sb.stage == 3);
        btd_status_event(&sb, IAP2_EV_WIFI_SENT, 0);
        CHECK(sb.stage == 4 && sb.seq == 4);
        btd_status_event(&sb, IAP2_EV_LINK_DOWN, 0);        /* after stage 4: keep the stage */
        CHECK(sb.stage == 4 && !strcmp(sb.ev_name, "LINK_DOWN") && !sb.err[0]);
        btd_status_event(&sb, IAP2_EV_AUTH_FAIL, 0);
        CHECK(!strcmp(sb.err, "auth_failed"));
        fd = open(sp, O_RDONLY);
        n = fd >= 0 ? (int)read(fd, fb, sizeof fb - 1) : -1;
        if (n >= 0) fb[n] = 0;
        CHECK(n > 0 && strstr(fb, "err=auth_failed\n"));
        if (fd >= 0) close(fd);
        btd_status_event(&sb, IAP2_EV_LINK_UP, 0);          /* a new attempt clears the error */
        CHECK(sb.stage == 2 && !sb.err[0]);
        btd_status_event(&sb, IAP2_EV_LINK_DOWN, 0);        /* before stage 4 now: bt_link_lost */
        CHECK(sb.stage == 1 && !strcmp(sb.err, "bt_link_lost"));
        btd_status_event(&sb, IAP2_EV_ERROR, "access point not ready after 30 s");
        CHECK(!strcmp(sb.err, "ap_not_ready"));
        sb.tunnel = 1;                                      /* the tunnel instance names its own link */
        btd_status_event(&sb, IAP2_EV_LINK_UP, 0);
        btd_status_event(&sb, IAP2_EV_LINK_DOWN, 0);
        CHECK(sb.stage == 1 && !strcmp(sb.err, "tun_link_lost"));
        fd = open(sp, O_RDONLY);
        n = fd >= 0 ? (int)read(fd, fb, sizeof fb - 1) : -1;
        if (n >= 0) fb[n] = 0;
        CHECK(n > 0 && strstr(fb, "proto=2\nsrc=tun\n") && strstr(fb, "err=tun_link_lost\n"));
        if (fd >= 0) close(fd);
    }

    {   /* D-079: the raw fix from stage H -> $GPGGA + $GPRMC with the phone's UTC (DeviceTimeUpdate) */
        static struct btd gb;
        char gps[160], out[400];
        uint32_t sq = 0;
        memset(&gb, 0, sizeof gb);
        snprintf(gps, sizeof gps, "%s/wcar_gps.txt", dir);
        snprintf(gb.gps_path, sizeof gb.gps_path, "%s", gps);
        FILE *gf = fopen(gps, "w");
        fprintf(gf, "proto=1\nseq=42\nfix=1\nlat_e7=-352500000\nlon_e7=1491250000\nsats=7\nhdop_x10=10\nversion=1\n");
        fclose(gf);
        CHECK(btd_loc_read(&gb, out, sizeof out, &sq) < 0);           /* no device time yet: nothing */
        gb.acc.have_dev_utc = 1;
        gb.acc.dev_utc_s = 1792586096LL;                               /* 2026-10-21 12:34:56 UTC */
        gb.acc.dev_utc_at = (uint32_t)now_ms();
        int gn = btd_loc_read(&gb, out, sizeof out, &sq);
        printf("  nmea (fake position): %s", gn > 0 ? out : "-\n");
        CHECK(gn > 0 && sq == 42);
        { const char *pg = "$GPGGA,123456.00,3515.000000,S,14907.500000,E,1,07,1.0,,M,,M,,*"; CHECK(strncmp(out, pg, strlen(pg)) == 0); }
        char *r = strstr(out, "\n$GPRMC,");
        { const char *pr = "$GPRMC,123456.00,A,3515.000000,S,14907.500000,E,,,211026,,,A*"; CHECK(r && strncmp(r + 1, pr, strlen(pr)) == 0); }
        if (gn > 0 && r) {
            CHECK(iap2_nmea_ok(out, (size_t)(r - out)));
            CHECK(iap2_nmea_ok(r + 1, strlen(r + 1) - 1));
        }
        gf = fopen(gps, "w");
        fprintf(gf, "proto=1\nseq=43\nfix=6\nlat_e7=-352500000\nlon_e7=1491250000\nsats=0\nhdop_x10=0\nversion=1\n");
        fclose(gf);
        gn = btd_loc_read(&gb, out, sizeof out, &sq);
        CHECK(gn > 0 && strstr(out, ",E,6,00,,,M") != 0 && strstr(out, ",,,E*") != 0);   /* dead reckoning: q 6, mode E */
        /* D-082: speed (cm/s) and course (0.01 deg) from stage H -> RMC speed over ground (knots) and course */
        gf = fopen(gps, "w");
        fprintf(gf, "proto=1\nseq=45\nfix=1\nlat_e7=-352500000\nlon_e7=1491250000\nsats=7\nhdop_x10=10\nspeed_cms=1389\ncourse_cdeg=27050\nversion=1\n");
        fclose(gf);
        gn = btd_loc_read(&gb, out, sizeof out, &sq);
        r = gn > 0 ? strstr(out, "\n$GPRMC,") : 0;
        { const char *pr = "$GPRMC,1234"; CHECK(r && strncmp(r + 1, pr, strlen(pr)) == 0); }
        CHECK(r && strstr(r, ",E,27.0,270.5,") != 0);                /* 13.89 m/s = 50 km/h = 27.0 kn; 270.5 deg */
        if (r) CHECK(iap2_nmea_ok(r + 1, strlen(r + 1) - 1));
        gf = fopen(gps, "w");                                          /* out of range -> empty fields, still a fix */
        fprintf(gf, "proto=1\nseq=46\nfix=1\nlat_e7=-352500000\nlon_e7=1491250000\nspeed_cms=-5\ncourse_cdeg=36000\nversion=1\n");
        fclose(gf);
        gn = btd_loc_read(&gb, out, sizeof out, &sq);
        r = gn > 0 ? strstr(out, "\n$GPRMC,") : 0;
        CHECK(r && strstr(r, ",E,,,") != 0);
        gf = fopen(gps, "w");
        fprintf(gf, "proto=1\nseq=44\nfix=0\nlat_e7=0\nlon_e7=0\nversion=1\n");
        fclose(gf);
        CHECK(btd_loc_read(&gb, out, sizeof out, &sq) < 0);           /* no fix: nothing */
        gf = fopen(gps, "w");
        fprintf(gf, "proto=1\nseq=45\nfix=1\nlat_e7=-352500000\n");     /* incomplete snapshot */
        fclose(gf);
        CHECK(btd_loc_read(&gb, out, sizeof out, &sq) < 0);
        unlink(gps);
    }
    printf("test_iap2btd: %d checks, %d failed\n", g_checks, g_fails);
    if (getenv("IAP2BTD_KEEP")) printf("kept %s\n", dir); else {
    char cmd[256];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) {} }
    return g_fails ? 1 : 0;
}
