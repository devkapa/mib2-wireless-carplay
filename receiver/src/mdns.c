#include "mdns.h"

#define MLOG(...) do { if (g_o.log) g_o.log(__VA_ARGS__); } while (0)
#define MEV(s, d) do { if (g_o.event) g_o.event((s), (d)); } while (0)

/* ---- dns_sd C ABI (public dns_sd.h; refs are opaque pointers) ---- */
typedef void *DNSServiceRef;
typedef u32 DNSServiceFlags;
typedef int DNSServiceErrorType;
typedef void (*reg_cb_t)(DNSServiceRef, DNSServiceFlags, DNSServiceErrorType, const char *, const char *, const char *, void *);
typedef void (*browse_cb_t)(DNSServiceRef, DNSServiceFlags, u32, DNSServiceErrorType, const char *, const char *, const char *, void *);
typedef void (*resolve_cb_t)(DNSServiceRef, DNSServiceFlags, u32, DNSServiceErrorType, const char *, const char *, u16, u16, const u8 *, void *);
typedef void (*addr_cb_t)(DNSServiceRef, DNSServiceFlags, u32, DNSServiceErrorType, const char *, const struct sockaddr *, u32, void *);

static DNSServiceErrorType (*f_register)(DNSServiceRef *, DNSServiceFlags, u32, const char *, const char *, const char *, const char *, u16, u16, const void *, reg_cb_t, void *);
static DNSServiceErrorType (*f_browse)(DNSServiceRef *, DNSServiceFlags, u32, const char *, const char *, browse_cb_t, void *);
static DNSServiceErrorType (*f_resolve)(DNSServiceRef *, DNSServiceFlags, u32, const char *, const char *, const char *, resolve_cb_t, void *);
static DNSServiceErrorType (*f_getaddr)(DNSServiceRef *, DNSServiceFlags, u32, u32, const char *, addr_cb_t, void *);
static int (*f_sockfd)(DNSServiceRef);
static DNSServiceErrorType (*f_process)(DNSServiceRef);
static void (*f_dealloc)(DNSServiceRef);
static unsigned int (*f_ifindex)(const char *);

#define kDNSServiceFlagsAdd 0x2
#define kDNSServiceProtocol_IPv4 0x1

static mdns_opts g_o;
static u32 g_if;
static u8 g_txt[256]; static u32 g_txtlen;
static DNSServiceRef r_reg, r_browse, r_resolve, r_addr;
static int g_registered;
static long g_last_reg_try = -100000, g_last_browse_try = -100000, g_now;
/* the phone's control service */
static struct {
    int present; char name[128]; u32 ifidx;
    char host[256]; u16 port;            /* port in host order */
    u8 addr[4]; int have_addr;
    long last_try; int attempts; int resolving;
} g_ph;

static const char *dnserr(int e)
{
    switch (e) {
    case 0: return "NoError";
    case -65537: return "Unknown";
    case -65540: return "BadParam";
    case -65541: return "BadReference";
    case -65542: return "BadState";
    case -65544: return "Unsupported";
    case -65545: return "NotInitialized";
    case -65547: return "AlreadyRegistered";
    case -65548: return "NameConflict";
    case -65552: return "BadInterfaceIndex";
    case -65553: return "Refused";
    case -65563: return "ServiceNotRunning (mdnsd not up)";
    default: return "?";
    }
}

static void dealloc(DNSServiceRef *r) { if (*r) { f_dealloc(*r); *r = 0; } }

/* ------------------------------------------------------------------ TXT */
static u32 txt_put(u8 *o, u32 n, u32 cap, const char *k, const char *v)
{
    u32 kl = 0, vl = 0;
    while (k[kl]) kl++;
    while (v[vl]) vl++;
    if (kl + 1 + vl > 255 || n + 1 + kl + 1 + vl > cap) return n;
    o[n++] = (u8)(kl + 1 + vl);
    for (u32 i = 0; i < kl; i++) o[n++] = (u8)k[i];
    o[n++] = '=';
    for (u32 i = 0; i < vl; i++) o[n++] = (u8)v[i];
    return n;
}
static void hex32(char *o, u32 v, int upper)
{
    const char *hx = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char t[8]; int k = 0;
    if (!v) t[k++] = '0';
    while (v) { t[k++] = hx[v & 15]; v >>= 4; }
    o[0] = '0'; o[1] = 'x';
    int p = 2;
    while (k) o[p++] = t[--k];
    o[p] = 0;
}

u32 mdns_build_txt(const wcar_cfg *c, u8 *out, u32 cap)
{
    char feat[24], fl[12];
    u32 n = 0;
    n = txt_put(out, n, cap, "deviceid", c->devid);
    hex32(feat, c->features_lo, 1);
    u32 fp = 0; while (feat[fp]) fp++;
    feat[fp++] = ',';
    hex32(feat + fp, c->features_hi, 1);                 /* "0x%X,0x%X" (MIB3 0x24175) */
    n = txt_put(out, n, cap, "features", feat);
    if (c->status_flags) { hex32(fl, c->status_flags, 0); n = txt_put(out, n, cap, "flags", fl); }   /* "0x%x" */
    n = txt_put(out, n, cap, "model", c->model);
    n = txt_put(out, n, cap, "pi", c->pi);
    n = txt_put(out, n, cap, "srcvers", c->srcvers);
    if (c->protovers[0]) n = txt_put(out, n, cap, "protovers", c->protovers);   /* D-067 (LIVI bonjour.rs) */
    if (!c->legacy_wire) {
        /* D-083: the accessory's Ed25519 key as 64 lower-case hex digits, as LIVI bonjour.rs and Apple's receivers publish
         * it (/info no longer carries pk; the phone also gets it in iAP2 0x4301) */
        char pk[65];
        for (int i = 0; i < 32; i++) { pk[2 * i] = "0123456789abcdef"[c->pk[i] >> 4]; pk[2 * i + 1] = "0123456789abcdef"[c->pk[i] & 15]; }
        pk[64] = 0;
        n = txt_put(out, n, cap, "pk", pk);
    }
    return n;
}

const u8 *mdns_txt(u32 *len) { *len = g_txtlen; return g_txtlen ? g_txt : 0; }

static void log_txt(const char *who, const u8 *t, u32 n)
{
    char line[400]; u32 k = 0, i = 0;
    while (i < n && k + 4 < sizeof(line)) {
        u32 l = t[i++];
        if (i + l > n) break;
        if (k) { line[k++] = ' '; }
        for (u32 j = 0; j < l && k + 2 < sizeof(line); j++) { u8 c = t[i + j]; line[k++] = (c >= 0x20 && c < 0x7f) ? (char)c : '.'; }
        i += l;
    }
    line[k] = 0;
    MLOG("mdns: %s TXT: %s\n", who, line);
}

/* ------------------------------------------------------------ callbacks */
static void reg_cb(DNSServiceRef r, DNSServiceFlags fl, DNSServiceErrorType err, const char *name, const char *type, const char *dom, void *ctx)
{
    (void)r; (void)fl; (void)ctx;
    if (err) {
        MLOG("mdns: registration of %s FAILED: %d %s - retrying in 5 s\n", g_o.regtype, err, dnserr(err));
        dealloc(&r_reg); g_registered = 0;
        return;
    }
    g_registered = 1;
    MLOG("mdns: REGISTERED \"%s\".%s%s port %u on %s (ifindex %u)\n", name ? name : "?", type ? type : "?", dom ? dom : "",
         g_o.cfg->port, g_o.cfg->ifname, g_if);
    MEV("ADVERTISED", name ? name : g_o.cfg->name);
}

static void ctrlint_try(void);

static void addr_cb(DNSServiceRef r, DNSServiceFlags fl, u32 ifidx, DNSServiceErrorType err, const char *host, const struct sockaddr *sa, u32 ttl, void *ctx)
{
    (void)r; (void)ttl; (void)ctx;
    if (err) { MLOG("mdns: address lookup for %s failed: %d %s\n", host ? host : "?", err, dnserr(err)); return; }
    if (!(fl & kDNSServiceFlagsAdd) || !sa) return;
    const u8 *b = (const u8 *)sa;
    if (b[1] != 2) { MLOG("mdns: %s has non-IPv4 address family %u (ignored)\n", host ? host : "?", b[1]); return; }
    for (int i = 0; i < 4; i++) g_ph.addr[i] = b[4 + i];
    g_ph.have_addr = 1; g_ph.resolving = 0;
    MLOG("mdns: phone %s = %u.%u.%u.%u (ifindex %u)\n", host ? host : "?", b[4], b[5], b[6], b[7], ifidx);
    dealloc(&r_addr);
    ctrlint_try();
}

static void resolve_cb(DNSServiceRef r, DNSServiceFlags fl, u32 ifidx, DNSServiceErrorType err, const char *full, const char *host, u16 port_be, u16 txtlen, const u8 *txt, void *ctx)
{
    (void)r; (void)fl; (void)ctx;
    if (err) { MLOG("mdns: resolve failed: %d %s\n", err, dnserr(err)); g_ph.resolving = 0; dealloc(&r_resolve); return; }
    const u8 *pb = (const u8 *)&port_be;
    g_ph.port = (u16)((pb[0] << 8) | pb[1]);
    u32 i = 0;
    for (; host && host[i] && i + 1 < sizeof(g_ph.host); i++) g_ph.host[i] = host[i];
    g_ph.host[i] = 0;
    MLOG("mdns: resolved %s -> host %s port %u ifindex %u\n", full ? full : "?", g_ph.host, g_ph.port, ifidx);
    if (txt && txtlen) log_txt("phone _carplay-ctrl", txt, txtlen);
    dealloc(&r_resolve);
    if (f_getaddr) {
        int e = f_getaddr(&r_addr, 0, ifidx, kDNSServiceProtocol_IPv4, g_ph.host, addr_cb, 0);
        MLOG("mdns: GetAddrInfo(%s, IPv4) -> %d %s\n", g_ph.host, e, dnserr(e));
        if (e) { r_addr = 0; g_ph.resolving = 0; }
    } else {
        MLOG("mdns: DNSServiceGetAddrInfo missing - cannot turn %s into an address\n", g_ph.host);
        g_ph.resolving = 0;
    }
}

static void start_resolve(void)
{
    if (!f_resolve || g_ph.resolving) return;
    dealloc(&r_resolve); dealloc(&r_addr);
    int e = f_resolve(&r_resolve, 0, g_ph.ifidx, g_ph.name, "_carplay-ctrl._tcp", "local.", resolve_cb, 0);
    MLOG("mdns: resolve \"%s\" -> %d %s\n", g_ph.name, e, dnserr(e));
    if (e) r_resolve = 0; else g_ph.resolving = 1;
}

static void browse_cb(DNSServiceRef r, DNSServiceFlags fl, u32 ifidx, DNSServiceErrorType err, const char *name, const char *type, const char *dom, void *ctx)
{
    (void)r; (void)ctx; (void)type; (void)dom;
    if (err) { MLOG("mdns: _carplay-ctrl browse error %d %s\n", err, dnserr(err)); return; }
    if (fl & kDNSServiceFlagsAdd) {
        MLOG("mdns: PHONE ADVERTISES _carplay-ctrl._tcp: \"%s\" (ifindex %u)\n", name ? name : "?", ifidx);
        u32 i = 0;
        for (; name && name[i] && i + 1 < sizeof(g_ph.name); i++) g_ph.name[i] = name[i];
        g_ph.name[i] = 0;
        g_ph.present = 1; g_ph.ifidx = ifidx; g_ph.have_addr = 0; g_ph.attempts = 0; g_ph.last_try = g_now; g_ph.resolving = 0;
        MEV("PHONE_FOUND", g_ph.name);
        start_resolve();
    } else {
        MLOG("mdns: _carplay-ctrl record removed: \"%s\"\n", name ? name : "?");
        g_ph.present = 0;
    }
}

/* ------------------------------------------------------ ctrl-int connect */
static u32 put(char *o, u32 n, u32 cap, const char *s) { while (*s && n + 1 < cap) o[n++] = *s++; o[n] = 0; return n; }

static int wait_fd(int fd, int for_write, int ms)
{
    fd_set s; FD_ZERO(&s); FD_SET(fd, &s);
    wtimeval tv; tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000;
    return select(fd + 1, for_write ? 0 : &s, for_write ? &s : 0, 0, &tv);
}

static void ctrlint_try(void)
{
    if (!g_o.ctrlint || !g_ph.present || !g_ph.have_addr) return;
    g_ph.attempts++; g_ph.last_try = g_now;
    char ip[20];
    snprintf(ip, sizeof(ip), "%u.%u.%u.%u", g_ph.addr[0], g_ph.addr[1], g_ph.addr[2], g_ph.addr[3]);
    MLOG("ctrl-int: attempt %d: connecting to %s:%u (%s)\n", g_ph.attempts, ip, g_ph.port, g_ph.host);
    MEV("CONNECTING", "ctrl-int connect");
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { MLOG("ctrl-int: socket failed\n"); return; }
    struct sockaddr_in a;
    u32 abe = 0;
    u8 *ap = (u8 *)&abe;
    for (int i = 0; i < 4; i++) ap[i] = g_ph.addr[i];
    make_sockaddr(&a, abe, g_ph.port);
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    int r = connect(s, (const struct sockaddr *)&a, sizeof(a));
    if (r != 0) {
        if (wait_fd(s, 1, 2000) <= 0) { MLOG("ctrl-int: connect timeout (2 s)\n"); close(s); return; }
        int soerr = 0; socklen_t sl = sizeof(soerr);
        getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl);
        if (soerr) { MLOG("ctrl-int: connect failed, SO_ERROR=%d\n", soerr); close(s); return; }
    }
    /* request shape: MIB3 320.17.3 _CarPlayControlClientSendCommand (0x1e300..0x1e3c8):
       GET /ctrl-int/1/connect HTTP/1.1, Host, User-Agent AirPlay/320.17.3, AirPlay-Receiver-Device-ID %llu */
    char req[400]; u32 n = 0;
    n = put(req, n, sizeof(req), "GET /ctrl-int/1/connect HTTP/1.1\r\nHost: ");
    n = put(req, n, sizeof(req), g_ph.host[0] ? g_ph.host : ip);
    n = put(req, n, sizeof(req), "\r\nUser-Agent: AirPlay/320.17.3\r\nAirPlay-Receiver-Device-ID: ");
    n = put(req, n, sizeof(req), g_o.cfg->devid_dec);
    n = put(req, n, sizeof(req), "\r\n\r\n");
    int w = (int)send(s, req, n, 0);
    MLOG("ctrl-int: sent %d/%u bytes: GET /ctrl-int/1/connect, AirPlay-Receiver-Device-ID: %s (= %s)\n", w, n, g_o.cfg->devid_dec, g_o.cfg->devid);
    char resp[512]; int got = 0;
    if (wait_fd(s, 0, 2000) > 0) got = (int)recv(s, resp, sizeof(resp) - 1, 0);
    if (got > 0) {
        resp[got] = 0;
        for (int i = 0; i < got; i++) if (resp[i] == '\r' || resp[i] == '\n') resp[i] = '|'; else if ((u8)resp[i] < 0x20 || (u8)resp[i] >= 0x7f) resp[i] = '.';
        MLOG("ctrl-int: response (%d bytes): %s\n", got, resp);
    } else {
        MLOG("ctrl-int: no response within 2 s (%d)\n", got);
    }
    close(s);
}

/* ------------------------------------------------------------------ API */
static int do_register(void)
{
    g_last_reg_try = g_now;
    dealloc(&r_reg);
    u8 pb[2]; pb[0] = (u8)(g_o.cfg->port >> 8); pb[1] = (u8)g_o.cfg->port;
    u16 port_be; memcpy(&port_be, pb, 2);
    int e = f_register(&r_reg, 0, g_if, g_o.cfg->name, g_o.regtype, 0, 0, port_be, (u16)g_txtlen, g_txt, reg_cb, 0);
    MLOG("mdns: DNSServiceRegister(\"%s\", %s, ifindex %u, port %u, TXT %u bytes) -> %d %s\n",
         g_o.cfg->name, g_o.regtype, g_if, g_o.cfg->port, g_txtlen, e, dnserr(e));
    if (e) r_reg = 0;
    return e;
}

/* the browse is retried exactly like the registration: the stock dio_manager stops mdnsd when a wired
   CarPlay session ends (trial 2: browse dropped at 283 s, never re-established) - which is exactly when the
   phone, holding the hotspot credentials, would start advertising _carplay-ctrl._tcp */
static int do_browse(void)
{
    g_last_browse_try = g_now;
    dealloc(&r_browse);
    int e = f_browse(&r_browse, 0, g_if, "_carplay-ctrl._tcp", "local.", browse_cb, 0);
    MLOG("mdns: browse _carplay-ctrl._tcp on ifindex %u -> %d %s\n", g_if, e, dnserr(e));
    if (e) r_browse = 0;
    return e;
}

int mdns_start(const mdns_opts *o)
{
    g_o = *o;
    if (!g_o.regtype) g_o.regtype = "_airplay._tcp";
    void *h;
#ifdef WCAR_HOST
    h = RTLD_DEFAULT;                          /* macOS: dns_sd lives in libSystem */
#else
    h = dlopen("libdns_sd.so.1", RTLD_LAZY | RTLD_GLOBAL);
    if (!h) { MLOG("mdns: dlopen libdns_sd.so.1 failed: %s\n", dlerror()); return -1; }
#endif
    f_register = (void *)dlsym(h, "DNSServiceRegister");
    f_browse = (void *)dlsym(h, "DNSServiceBrowse");
    f_resolve = (void *)dlsym(h, "DNSServiceResolve");
    f_getaddr = (void *)dlsym(h, "DNSServiceGetAddrInfo");
    f_sockfd = (void *)dlsym(h, "DNSServiceRefSockFD");
    f_process = (void *)dlsym(h, "DNSServiceProcessResult");
    f_dealloc = (void *)dlsym(h, "DNSServiceRefDeallocate");
#ifdef WCAR_HOST
    f_ifindex = if_nametoindex;
#else
    f_ifindex = (void *)dlsym(h, "if_nametoindex");              /* path proven on the car (v0.6: uap0 -> 5) */
    if (!f_ifindex) f_ifindex = (void *)dlsym(RTLD_DEFAULT, "if_nametoindex");
    if (!f_ifindex) f_ifindex = (void *)dlsym(RTLD_DEFAULT, "_if_nametoindex");
#endif
    if (!f_register || !f_sockfd || !f_process || !f_dealloc) {
        MLOG("mdns: dns_sd API incomplete (Register=%p SockFD=%p Process=%p Dealloc=%p)\n",
             (void *)f_register, (void *)f_sockfd, (void *)f_process, (void *)f_dealloc);
        return -1;
    }
    g_if = 0;
    if (g_o.cfg->ifname[0] && strcmp(g_o.cfg->ifname, "any") != 0) {
        g_if = f_ifindex ? f_ifindex(g_o.cfg->ifname) : 0;
        if (!g_if) MLOG("mdns: if_nametoindex(%s) = 0 - advertising on all interfaces instead\n", g_o.cfg->ifname);
    }
    g_txtlen = mdns_build_txt(g_o.cfg, g_txt, sizeof(g_txt));
    log_txt("own _airplay._tcp", g_txt, g_txtlen);
    do_register();
    if (g_o.ctrlint) {
        if (!f_browse) MLOG("mdns: DNSServiceBrowse missing - no ctrl-int trigger\n");
        else do_browse();
    }
    return 0;
}

int mdns_fds(int *fds, int max)
{
    int n = 0;
    DNSServiceRef refs[4]; refs[0] = r_reg; refs[1] = r_browse; refs[2] = r_resolve; refs[3] = r_addr;
    for (int i = 0; i < 4 && n < max; i++) if (refs[i]) { int fd = f_sockfd(refs[i]); if (fd >= 0) fds[n++] = fd; }
    return n;
}

void mdns_process(int fd)
{
    DNSServiceRef *refs[4]; refs[0] = &r_reg; refs[1] = &r_browse; refs[2] = &r_resolve; refs[3] = &r_addr;
    for (int i = 0; i < 4; i++) {
        if (*refs[i] && f_sockfd(*refs[i]) == fd) {
            int e = f_process(*refs[i]);
            if (e) {
                MLOG("mdns: ProcessResult(ref %d) -> %d %s; dropping that request\n", i, e, dnserr(e));
                dealloc(refs[i]);
                if (i == 0) g_registered = 0;
                if (i == 1) { g_ph.present = 0; g_ph.resolving = 0; if (g_o.ctrlint && f_browse) do_browse(); }
                if (i == 2) g_ph.resolving = 0;
            }
            return;
        }
    }
}

/* D-062: the user tapped the remembered phone in the App-Connect list. Connect now instead of on the 10 s
   pacing, and lift the 30-attempt cap (a tap is a fresh user request). A phone that is not (yet) on the car's
   Wi-Fi cannot be reached from here: re-browse so it is reported the moment it joins. */
const char *mdns_kick(long now_ms)
{
    g_now = now_ms;
    if (!f_register) return "mdns unavailable";
    if (!g_o.ctrlint) return "ctrl-int off";
    if (g_ph.present) {
        g_ph.attempts = 0;
        if (g_ph.have_addr) { ctrlint_try(); return "phone is on the car's Wi-Fi - connect sent"; }
        g_ph.last_try = now_ms;
        start_resolve();
        return "phone is on the car's Wi-Fi - resolving its address";
    }
    if (f_browse) do_browse();
    return "phone not seen on the car's Wi-Fi - browsing again";
}

void mdns_tick(long now_ms, int session_active)
{
    g_now = now_ms;
    if (!f_register) return;
    if (!r_reg && now_ms - g_last_reg_try > 5000) do_register();
    if (g_o.ctrlint && f_browse && !r_browse && now_ms - g_last_browse_try > 5000) do_browse();
    if (!g_o.ctrlint || !g_ph.present || session_active) return;
    if (now_ms - g_ph.last_try < 10000 || g_ph.attempts >= 30) return;
    if (g_ph.have_addr && (g_ph.attempts % 3) != 2) ctrlint_try();
    else { g_ph.last_try = now_ms; g_ph.attempts++; start_resolve(); }
}
