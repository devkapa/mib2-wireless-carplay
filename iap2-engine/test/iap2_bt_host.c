/* Host demo: the accessory engine behind a TCP socket (stand-in for the RFCOMM channel).
 *   iap2_bt_host <port> [--simplified] [--passive] [--fast] [--timeout S]
 * Listens, accepts one client (the Python phone simulator, later possibly a real RFCOMM fd) and runs the
 * engine until the Wi-Fi hand-over (and 4301 when --simplified) is complete. Test credentials only.
 * Exit 0 = hand-over complete, 2 = timeout. Nothing here touches Bluetooth hardware or the car. */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "../src/iap2.h"

#define TEST_PASS "TESTPASS-do-not-use-1234"

static int g_fd = -1;
static iap2_acc g_acc;
static int g_simplified;

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static void h_tx(void *u, const uint8_t *d, size_t n)
{
    size_t off = 0;
    (void)u;
    while (off < n) {
        ssize_t w = write(g_fd, d + off, n - off);
        if (w <= 0) return;
        off += (size_t)w;
    }
}
static int h_cert(void *u, uint8_t *o, size_t cap)
{
    size_t i, n = 918 > cap ? cap : 918;
    (void)u;
    for (i = 0; i < n; i++) o[i] = (uint8_t)(i * 13);
    o[0] = 0x30; o[1] = 0x82;
    return (int)n;
}
static int h_sign(void *u, const uint8_t *c, size_t n, uint8_t *o, size_t cap)
{
    size_t i;
    (void)u;
    if (cap < 128 || !n) return -1;
    for (i = 0; i < 128; i++) o[i] = (uint8_t)(c[i % n] ^ (0xA5 + i));
    return 128;
}
static int h_wifi(void *u, iap2_wifi *w)
{
    (void)u;
    memset(w, 0, sizeof(*w));
    strcpy(w->ssid, "VW_WLAN_TEST"); strcpy(w->passphrase, TEST_PASS); w->security = 2; w->channel = 36;
    return 0;
}
static int h_start(void *u, iap2_start *s)
{
    (void)u;
    memset(s, 0, sizeof(*s));
    strcpy(s->ip, "fe80::1"); s->port = 5100; strcpy(s->device_id, "02:00:5E:00:B3:01");
    strcpy(s->public_key, "PUBKEY-PLACEHOLDER"); strcpy(s->source_version, "320.17.3");
    return 0;
}
static void h_event(void *u, int e, const char *t) { (void)u; printf("event %2d: %s\n", e, t); fflush(stdout); }
static void h_log(void *u, const char *t) { (void)u; printf("log: %s\n", t); fflush(stdout); }

int main(int argc, char **argv)
{
    int port, ls, i, passive = 0, fast = 0, timeout_s = 60, linger = 0;   /* linger: hand-over complete */
    struct sockaddr_in sa;
    iap2_acc_cfg cfg;
    iap2_acc_ops ops;
    uint32_t t0, t_done = 0;
    uint8_t buf[2048];

    if (argc < 2) { fprintf(stderr, "usage: %s <port> [--simplified] [--passive] [--fast] [--timeout S]\n", argv[0]); return 64; }
    port = atoi(argv[1]);
    for (i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--simplified")) g_simplified = 1;
        else if (!strcmp(argv[i], "--passive")) passive = 1;
        else if (!strcmp(argv[i], "--fast")) fast = 1;
        else if (!strcmp(argv[i], "--timeout") && i + 1 < argc) timeout_s = atoi(argv[++i]);
    }
    signal(SIGPIPE, SIG_IGN);
    ls = socket(AF_INET, SOCK_STREAM, 0);
    { int one = 1; setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)); }
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port); sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(ls, 1) < 0) { perror("bind/listen"); return 1; }
    printf("listening 127.0.0.1:%d simplified=%d passive=%d\n", port, g_simplified, passive);
    fflush(stdout);
    g_fd = accept(ls, 0, 0);
    if (g_fd < 0) { perror("accept"); return 1; }

    memset(&cfg, 0, sizeof(cfg));
    strcpy(cfg.name, "Test Car"); strcpy(cfg.model, "TESTMODEL"); strcpy(cfg.manufacturer, "TESTMFG");
    strcpy(cfg.serial, "0001"); strcpy(cfg.fw, "1.0.0"); strcpy(cfg.hw, "1.0");
    { static const uint8_t mac[6] = {0x00, 0x1A, 0x7D, 0xDA, 0x71, 0x13}; memcpy(cfg.bt_mac, mac, 6); }
    strcpy(cfg.bt_comp_name, "blue"); cfg.bt_comp_id = 0; cfg.wcp_comp_id = 1; strcpy(cfg.wcp_comp_name, "VW_WLAN_TEST");
    cfg.with_location = 1; cfg.simplified_flow = g_simplified; cfg.send_power_updates = 1;
    memset(&ops, 0, sizeof(ops));
    ops.tx = h_tx; ops.mfi_cert = h_cert; ops.mfi_sign = h_sign; ops.wifi_get = h_wifi; ops.start_get = h_start;
    ops.event = h_event; ops.log = h_log;
    t0 = now_ms();
    iap2_acc_init(&g_acc, &cfg, &ops, !passive, t0);
    if (fast) { g_acc.link.cfg.params.retx_ms = 400; g_acc.link.cfg.params.ack_ms = 100; }

    for (;;) {
        fd_set rs;
        struct timeval tv;
        uint32_t t = now_ms(), dl = iap2_link_next_deadline(&g_acc.link, t);
        int r;
        if (dl > 50) dl = 50;
        FD_ZERO(&rs); FD_SET(g_fd, &rs);
        tv.tv_sec = 0; tv.tv_usec = (suseconds_t)dl * 1000;
        r = select(g_fd + 1, &rs, 0, 0, &tv);
        t = now_ms();
        if (r > 0 && FD_ISSET(g_fd, &rs)) {
            ssize_t n = read(g_fd, buf, sizeof(buf));
            if (n <= 0) {
                printf("peer closed\n");
                if (g_acc.wifi_sent_n && g_acc.wcp_status >= 0 && (!g_simplified || g_acc.start_sent)) linger = 1;
                break;
            }
            iap2_acc_feed(&g_acc, buf, (size_t)n, t);
        }
        iap2_acc_tick(&g_acc, t);
        if (!t_done && g_acc.wifi_sent_n && g_acc.wcp_status >= 0 && (!g_simplified || g_acc.start_sent) &&
            g_acc.link.win_n == 0 && g_acc.link.pend_n == 0) t_done = t;     /* everything we sent is acknowledged */
        if (t_done && (int32_t)(t - t_done) > 500) { linger = 1; break; }
        if ((int32_t)(t - t0) > timeout_s * 1000) { printf("TIMEOUT\n"); return 2; }
    }
    printf("HOST DONE handover=%d wcp_status=%d wifi_sent=%d start_sent=%d tx=%u rx=%u retx=%u\n", linger, g_acc.wcp_status,
           g_acc.wifi_sent_n, g_acc.start_sent, g_acc.link.n_tx_pkts, g_acc.link.n_rx_pkts, g_acc.link.n_retx);
    close(g_fd);
    return linger ? 0 : 2;
}
