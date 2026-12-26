/* libwirednav.so -- CarPlay directions on the cluster over the cable (D-101).
 *
 * Preloaded into the stock mm-ipod (see mm-ipod.sh). The stock iAP2 driver never asks the phone for route guidance;
 * this library declares it in the identification, asks for it, decodes the answers with the wireless engine's own code
 * (iap2_acc.c) and writes /dev/shmem/wcar_rgw.txt for the stage-H jar.
 * Trace, design, rollback: research/notes/2026-12-24_K4525_WIRED_CLUSTER_NAV_DESIGN.md
 *
 * Rules:
 *  - nothing is changed unless both stock modules are exactly the known ones (symbol distances + SHA-256 of their code);
 *  - only writable tables are changed, never code; every stock function still runs and its result is passed on;
 *  - the receive tap only copies bytes: it runs under the driver's link lock and must neither wait nor send;
 *  - if the phone refuses the additions they are dropped and the next starts are stock (wcar_rgw.off);
 *  - road names, positions and serial numbers never reach the log. */
#include "../../iap2-engine/src/iap2_acc.c"
#include "plat.h"
#include "../../iap2-engine/src/rg_text.h"
#include "../../btstack-inject/src/sha256_min.h"

#ifndef WN_DIR
#define WN_DIR "/dev/shmem/"
#endif
#define WN_OUT  WN_DIR "wcar_rgw.txt"
#define WN_LOG  WN_DIR "wcar_rgw.log"
#define WN_OFF  WN_DIR "wcar_rgw.off"
#define WN_COMP 0x5200                    /* component id: the stock identification uses 1, 2 and 1234 */
#define WN_DEFAULT ((void *)-2)           /* QNX 6.5 RTLD_DEFAULT */
#define WN_TICK_MS 40
#define LOG_MAX 60000

int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
#define barrier() __sync_synchronize()

/* ---- the known stock modules (K4525) ---- */
#define DRV_NAME "ipod-drvr-iap2.so"
#define TSP_NAME "ipod-transport-usbdevice.so"
#define DRV_FUNCS  0xa9af0u               /* ident_info_funcs: 24 x {parameter id, builder} */
#define DRV_TABLE  0xace80u               /* iap2_ctrl_msg_table: 256 x {group name, entries, count} */
#define DRV_RAW    0x113a8u               /* link_send_raw_message(ctx, message, length) */
#define DRV_BLOB   0x1e2c4u               /* packet_addparam_blob(ctx, packet, id, data, length) */
#define DRV_TEXT   0x4d54u
#define DRV_TEXTSZ 0x1d210u
#define TSP_RECV   0x1260u
#define TSP_IFACE  0x4070u
#define TSP_TEXT   0x116cu
#define TSP_TEXTSZ 0x1838u
static const unsigned char DRV_SHA[32] = { WN_DRV_SHA };
static const unsigned char TSP_SHA[32] = { WN_TSP_SHA };

typedef int (*build_fn)(void *ctx, void *pkt);
typedef int (*raw_fn)(void *ctx, const void *msg, unsigned len);
typedef int (*blob_fn)(void *ctx, void *pkt, int id, const void *data, unsigned len);
typedef int (*recv_fn)(void *self, void *buf, int len, int tmo, int x);
struct msg_entry { const char *name; unsigned short flags, reply; const void *params; };
struct msg_group { const char *name; struct msg_entry *entry; unsigned count; };

static raw_fn  s_raw;
static blob_fn s_blob;
static recv_fn s_recv;
static build_fn s_b6, s_b7, s_blast;

/* ---- state shared by the driver's threads and ours: words, written by one side each ---- */
static void *volatile g_ctx;
static volatile int g_shed;               /* our additions were refused: never again in this process */
static volatile int g_added;              /* bit 0 list 6, bit 1 list 7, bit 2 component, in the last identification */
static volatile int g_ident_ok, g_auth_ok, g_rejects;
static volatile unsigned g_epoch;         /* one more for every new link */

/* ---- log ---- */
static void say(const char *fmt, int a, int b)
{
    static unsigned used;
    char t[200];
    int n = snprintf(t, sizeof t, fmt, a, b), fd;
    if (n <= 0 || used > LOG_MAX) return;
    if (n > (int)sizeof t - 1) n = (int)sizeof t - 1;
    used += (unsigned)n;
    fd = open(WN_LOG, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    if (write(fd, t, (size_t)n) < 0) { /* nothing to do about it */ }
    close(fd);
}

/* ---- identification ---- */
static unsigned rd16(const unsigned char *p) { return (unsigned)(p[0] << 8 | p[1]); }

/* The stock builder has just appended the list as the last parameter: make that parameter longer. 0 = no room. */
static int extend_list(void *pkt, int id, unsigned before, const unsigned char *ids, unsigned n)
{
    unsigned char *k = (unsigned char *)pkt, *msg = *(unsigned char **)(void *)(k + 0x24), *par;
    unsigned short *used = (unsigned short *)(void *)(k + 0x28);
    unsigned *total = (unsigned *)(void *)(k + 0x1c), size = *(unsigned *)(void *)(k + 0x20), plen;
    if (!msg || *used < before + 4 || *used + n + 160 > size) return 0;
    par = msg + 6 + before;
    plen = rd16(par);
    if (plen != *used - before || rd16(par + 2) != (unsigned)id) return 0;
    memcpy(par + plen, ids, n);
    plen += n;
    par[0] = (unsigned char)(plen >> 8);
    par[1] = (unsigned char)plen;
    *used = (unsigned short)(*used + n);
    *total += n;
    return 1;
}

static unsigned used_of(void *pkt)
{
    unsigned char *k = (unsigned char *)pkt;
    return *(unsigned char **)(void *)(k + 0x24) ? *(unsigned short *)(void *)(k + 0x28) : 0;
}

static int build6(void *ctx, void *pkt)
{
    static const unsigned char ids[4] = { 0x52, 0x00, 0x52, 0x03 };
    unsigned before = used_of(pkt);
    int r = s_b6(ctx, pkt);
    g_ctx = ctx;
    g_added = 0;
    if (r != -1 && !g_shed && extend_list(pkt, 6, before, ids, sizeof ids)) g_added = 1;
    return r;
}

static int build7(void *ctx, void *pkt)
{
    static const unsigned char ids[6] = { 0x52, 0x01, 0x52, 0x02, 0x52, 0x04 };
    unsigned before = used_of(pkt);
    int r = s_b7(ctx, pkt);
    if (r != -1 && g_added == 1 && extend_list(pkt, 7, before, ids, sizeof ids)) g_added |= 2;
    return r;
}

static int build_last(void *ctx, void *pkt)
{
    int r = s_blast(ctx, pkt);
    if (r != -1 && g_added == 3) {
        unsigned char b[96];
        csm_w w;
        csm_begin(&w, b, sizeof b, 0);
        csm_u16(&w, 0, WN_COMP);
        csm_str(&w, 1, "Cluster");
        csm_u16(&w, 2, 128);
        csm_u16(&w, 3, 128);
        csm_u16(&w, 4, 128);
        csm_u16(&w, 5, 128);
        csm_u16(&w, 6, 0);
        csm_u16(&w, 7, 64);
        csm_u16(&w, 8, IAP2_LANE_CAP);
        if (!w.err && s_blob(ctx, pkt, 30, b + 6, (unsigned)(w.len - 6)) == 0) g_added |= 4;
    }
    return r;
}

/* ---- receive tap -> worker: whole control messages through a one-way ring ---- */
#define RING 131072u          /* D-125: a whole route arrives at once */
static unsigned char g_ring[RING];
static volatile unsigned g_wr, g_rd;
static volatile unsigned g_lost;

static void ring_put(const unsigned char *d, unsigned n)
{
    unsigned w = g_wr, i;
    if (RING - (w - g_rd) < n + 2) { g_lost++; return; }
    g_ring[w++ % RING] = (unsigned char)(n >> 8);
    g_ring[w++ % RING] = (unsigned char)n;
    for (i = 0; i < n; i++) g_ring[w++ % RING] = d[i];
    barrier();
    g_wr = w;
}

static unsigned ring_get(unsigned char *d, unsigned cap)
{
    unsigned r = g_rd, n, i;
    if (r == g_wr) return 0;
    barrier();
    n = (unsigned)g_ring[r % RING] << 8 | g_ring[(r + 1) % RING];
    for (i = 0; i < n && i < cap; i++) d[i] = g_ring[(r + 2 + i) % RING];
    barrier();
    g_rd = r + 2 + n;
    return n < cap ? n : cap;
}

/* does the phone's 1D03 name something of ours? */
static int blames_us(const csm_msg *m)
{
    const uint8_t *p = m->params, *end = p + m->plen;
    csm_param c;
    size_t i;
    while ((p = csm_next(p, end, &c)) != 0) {
        if (c.id == 30) return 1;
        if (c.id == 6 || c.id == 7) {
            if (!c.len) return 1;                                     /* the list, without saying which message */
            for (i = 0; i + 1 < c.len; i += 2) if (c.val[i] == 0x52) return 1;
        }
    }
    return 0;
}

static void on_message(const unsigned char *d, unsigned n)
{
    csm_msg m;
    if (csm_parse(d, n, &m) != 0) return;
    if (m.msgid == M_IDENT_OK) g_ident_ok = 1;
    else if (m.msgid == M_AUTH_OK) g_auth_ok = 1;
    else if (m.msgid == M_IDENT_REJ) {                                /* the driver identifies again right after this */
        g_rejects++;
        if (g_added && (blames_us(&m) || g_rejects >= 2)) g_shed = 1;
    } else if (m.msgid == M_RG_UPDATE || m.msgid == M_RG_MAN || m.msgid == M_RG_LANES) ring_put(d, (unsigned)m.total);
}

/* passive reader of the link frames: FF 5A | length | control | seq | ack | session | checksum | payload | checksum */
#define FRAME_MAX 4096u
static struct { unsigned char b[FRAME_MAX]; unsigned n, skip; int have; unsigned char seq; } R;

static int sum0(const unsigned char *p, unsigned n)
{
    unsigned s = 0;
    while (n--) s += *p++;
    return (s & 0xff) == 0;
}

static void frame(const unsigned char *f, unsigned len)
{
    if (f[4] & (IAP2_SYN | IAP2_RST)) {                               /* a new link */
        R.have = 1;
        R.seq = f[5];
        g_ident_ok = g_auth_ok = g_rejects = 0;
        g_epoch++;
        return;
    }
    if (len <= 10 || !sum0(f + 9, len - 9)) return;
    if (R.have) {
        unsigned char d = (unsigned char)(f[5] - R.seq);
        if (d == 0 || d >= 0x80) return;                              /* sent again */
    }
    R.have = 1;
    R.seq = f[5];
    if (f[9] == 0x40 && f[10] == 0x40) on_message(f + 9, len - 10);
}

static void tap(const unsigned char *d, unsigned n)
{
    while (n) {
        unsigned k, len;
        if (R.skip) {                                                 /* inside a frame too long to matter */
            k = R.skip < n ? R.skip : n;
            R.skip -= k; d += k; n -= k;
            continue;
        }
        R.b[R.n++] = *d++; n--;
        for (;;) {                                                    /* resynchronise on the first bad byte */
            if (R.n >= 1 && R.b[0] != 0xff) goto drop;
            if (R.n >= 2 && R.b[1] != 0x5a) goto drop;
            if (R.n >= 9 && (!sum0(R.b, 9) || rd16(R.b + 2) < 9)) goto drop;
            break;
drop:       memmove(R.b, R.b + 1, --R.n);
        }
        if (R.n < 9) continue;
        len = rd16(R.b + 2);
        if (len > FRAME_MAX) { R.skip = len - R.n; R.n = 0; continue; }
        k = len - R.n < n ? len - R.n : n;
        memcpy(R.b + R.n, d, k);
        R.n += k; d += k; n -= k;
        if (R.n == len) { frame(R.b, len); R.n = 0; }
    }
}

static int recv_hook(void *self, void *buf, int len, int tmo, int x)
{
    int r = s_recv(self, buf, len, tmo, x);
    if (r > 0 && r <= len) tap((const unsigned char *)buf, (unsigned)r);
    return r;
}

/* ---- worker ---- */
static iap2_acc A;                        /* only its route guidance state is used */
static unsigned g_seq, g_routes;

static void publish(void *user, const iap2_rg *rg)
{
    static char out[3400];
    const iap2_rg_man *m[3];
    int fd, ok, n = rg_text(out, sizeof out, rg, ++g_seq, "wirednav-1", m);
    (void)user;
    if (n <= 0) return;
    if (n >= (int)sizeof out) n = (int)sizeof out - 1;
    fd = open(WN_OUT ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    ok = write(fd, out, (size_t)n) == (ssize_t)n;
    close(fd);
    if (!ok || rename(WN_OUT ".tmp", WN_OUT) != 0) unlink(WN_OUT ".tmp");
}

static void drain(void)
{
    static unsigned char d[FRAME_MAX];
    static int told = -1, state = -1;
    unsigned n;
    csm_msg m;
    while ((n = ring_get(d, sizeof d)) != 0) {
        if (csm_parse(d, n, &m) != 0) continue;
        g_routes++;
        if (m.msgid == M_RG_UPDATE) on_rg_update(&A, &m);
        else if (m.msgid == M_RG_MAN) on_rg_maneuver(&A, &m);
        else on_rg_lanes(&A, &m);
        if (g_routes == 1) say("the phone answers (first message 0x%x)\n", m.msgid, 0);
        if (A.rg.state != state) say("route state %d, app reports turns: %d\n", state = A.rg.state, A.rg.app_supp);
    }
    if (told != (int)g_lost && g_lost) say("%d messages lost (ring full)\n", told = (int)g_lost, 0);
}

static int ask(void)
{
    unsigned char b[32];
    csm_w w;
    int n;
    csm_begin(&w, b, sizeof b, M_RG_START);
    csm_u16(&w, 0, WN_COMP);
    csm_flag(&w, 1);
    csm_flag(&w, 2);
    csm_flag(&w, 3);
    n = csm_end(&w);
    return n > 0 ? s_raw(g_ctx, b, (unsigned)n) : -1;
}

/* one step of WN_TICK_MS */
static void tick(void)
{
    static unsigned epoch, wait, asked, at;
    static int shed, added = -1;
    A.now += WN_TICK_MS;
    if (g_shed && !shed) {
        int fd = open(WN_OFF, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
        shed = 1;
        say("the phone refused route guidance: off until the next ignition cycle (refusals %d)\n", g_rejects, 0);
    }
    if (g_epoch != epoch) {
        epoch = g_epoch;
        wait = asked = at = 0;
        added = -1;
        g_rd = g_wr;                                                  /* leftovers of the old link */
        g_routes = 0;
        rg_clear(&A);
    }
    drain();
    if (!g_ident_ok || !g_auth_ok) return;
    if (added != g_added) say("identification accepted, route guidance %d (7 = complete)\n", added = g_added, 0);
    if (g_added != 7 || g_shed || g_routes || !g_ctx || asked >= 15) return;
    if (++wait < at + 500 / WN_TICK_MS) return;
    wait = 0;
    asked++;
    at = asked < 5 ? 1500 / WN_TICK_MS : 29500 / WN_TICK_MS;          /* 2 s apart, later 30 s */
    say("asked for route guidance (%d), result %d\n", (int)asked, ask());
}

/* ---- finding and checking the stock modules ---- */
static int code_is(const unsigned char *base, unsigned off, unsigned len, const unsigned char *want)
{
    struct sha256 c;
    unsigned char h[32];
    sha256_init(&c);
    sha256_absorb(&c, base + off, len);
    sha256_digest(&c, h);
    return memcmp(h, want, 32) == 0;
}

static void *find(void *h, const char *name)
{
    void *volatile p = dlsym(h, name);    /* not a tail call: dlsym picks the scope by its caller */
    return p;
}

static unsigned char *driver_base(void *h)
{
    unsigned char *f = (unsigned char *)find(h, "ident_info_funcs"), *b;
    if (!f) return 0;
    b = f - DRV_FUNCS;
    return find(h, "iap2_ctrl_msg_table") == b + DRV_TABLE && find(h, "link_send_raw_message") == b + DRV_RAW &&
           find(h, "packet_addparam_blob") == b + DRV_BLOB ? b : (unsigned char *)1;
}

/* 1 armed, 0 not the known modules */
static int arm(unsigned char *drv, unsigned char *tsp)
{
    static struct msg_entry e[5] = {
        { "StartRouteGuidanceUpdate", 0, 0, 0 }, { "RouteGuidanceUpdate", 0, 0, 0 },
        { "RouteGuidanceManeuverUpdate", 0, 0, 0 }, { "StopRouteGuidanceUpdate", 0, 0, 0 },
        { "LaneGuidanceInformation", 0, 0, 0 } };
    unsigned *f = (unsigned *)(void *)(drv + DRV_FUNCS), *t = (unsigned *)(void *)(tsp + TSP_IFACE);
    struct msg_group *g = (struct msg_group *)(void *)(drv + DRV_TABLE) + 0x52;
    unsigned d = (unsigned)(size_t)drv, u = (unsigned)(size_t)tsp;
    if (!code_is(drv, DRV_TEXT, DRV_TEXTSZ, DRV_SHA) || !code_is(tsp, TSP_TEXT, TSP_TEXTSZ, TSP_SHA)) return 0;
    if (f[12] != 6 || f[13] != d + 0xc454 || f[14] != 7 || f[15] != d + 0xbd48 || f[46] != 24 || f[47] != d + 0xabf8) return 0;
    if (g->name || g->entry || g->count || t[11] != u + TSP_RECV) return 0;
    s_raw = (raw_fn)(size_t)(d + DRV_RAW);
    s_blob = (blob_fn)(size_t)(d + DRV_BLOB);
    s_b6 = (build_fn)(size_t)f[13];
    s_b7 = (build_fn)(size_t)f[15];
    s_blast = (build_fn)(size_t)f[47];
    s_recv = (recv_fn)(size_t)t[11];
    g->entry = e;
    g->name = "Route Guidance";
    barrier();
    g->count = 5;
    barrier();
    t[11] = (unsigned)(size_t)recv_hook;                              /* the tap first: it must see a refusal */
    barrier();
    f[47] = (unsigned)(size_t)build_last;
    f[15] = (unsigned)(size_t)build7;
    f[13] = (unsigned)(size_t)build6;
    barrier();
    return 1;
}

static void prepare(void)
{
    A.ops.route_guidance = publish;
    A.rg.updates = 1;                     /* so that rg_clear writes the empty snapshot */
    rg_clear(&A);
}

static void *worker(void *arg)
{
    void *hd = WN_DEFAULT, *ht = WN_DEFAULT;
    unsigned char *d = 0, *t = 0;
    int i;
    (void)arg;
    prepare();
    for (i = 0; i < 6000 && !(d && t); i++) {                         /* 30 s */
        if (i == 400) {                                               /* 2 s without them in the global scope */
            if (!d) hd = dlopen(DRV_NAME, 0x100);
            if (!t) ht = dlopen(TSP_NAME, 0x100);
        }
        if (!d && hd) d = driver_base(hd);
        if (!t && ht) t = (unsigned char *)find(ht, "usbdevice_data_recv");
        if (!(d && t)) usleep(5000);
    }
    if (!d || !t) { say("stock modules not found (driver %d, transport %d): nothing changed\n", d != 0, t != 0); return 0; }
    if (d == (unsigned char *)1 || !arm(d, t - TSP_RECV)) { say("not the known stock modules: nothing changed\n", 0, 0); return 0; }
    say("armed after %d ms\n", i * 5, 0);
    for (;;) { usleep(WN_TICK_MS * 1000); tick(); }
}

#ifndef WCAR_HOST
__attribute__((constructor))
#endif
static void start(void)
{
    unsigned long th;
    if (pthread_create(&th, 0, worker, 0) != 0) say("no thread: nothing changed\n", 0, 0);
}
