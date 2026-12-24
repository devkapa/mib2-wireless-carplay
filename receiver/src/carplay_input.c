/* carplay_input.c - daemon side of the Route-B input seam (see carplay_input.h). Plumbing only:
 * read the HMI's published event, parse it, hand it to the owner-registered forward hook. */
#include "plat.h"
#include "carplay_input.h"

static void (*ilog)(const char *, ...);
static const char *ipath = "/dev/shmem/wcar_input.txt";
static cpin_forward_fn forward;
static int forward_warned;
static long last_poll_ms;
static char last_seen[64];
static int udp_live;                       /* D-073: a datagram arrived - the file seam is no longer read */

/* parse a signed integer at *p, advancing *p past it; returns 1 if at least one digit was read */
static int rd_int(const char **p, int *out) {
    const char *s = *p;
    while (*s == ' ') s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    int v = 0, any = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; any = 1; }
    if (!any) return 0;
    *out = neg ? -v : v;
    *p = s;
    return 1;
}

int cpin_parse(const char *line, int *kind, int *a, int *b, int *c) {
    if (!line || !line[0]) return 0;
    char k = line[0];
    const char *p = line + 1;
    *a = *b = *c = 0;
    if (k == 'K') {
        if (!rd_int(&p, a) || !rd_int(&p, b)) return 0;
        *kind = 'K';
        return 1;
    }
    if (k == 'T') {
        if (!rd_int(&p, a) || !rd_int(&p, b) || !rd_int(&p, c)) return 0;
        *kind = 'T';
        return 1;
    }
    if (k == 'R') {
        if (!rd_int(&p, a)) return 0;
        *kind = 'R';
        return 1;
    }
    return 0;
}

int cpin_parse_ext(const char *line, int *kind, int *a, int *b, int *c, long *seq, long *ms) {
    *seq = *ms = -1;
    if (!cpin_parse(line, kind, a, b, c)) return 0;
    /* skip the kind and its fixed fields, then read the optional "<seq> <ms>" */
    const char *p = line + 1;
    int nfix = *kind == 'T' ? 3 : *kind == 'K' ? 2 : 1, v;
    for (int i = 0; i < nfix; i++) if (!rd_int(&p, &v)) return 1;
    int sq, t;
    if (rd_int(&p, &sq)) { *seq = sq; if (rd_int(&p, &t)) *ms = t; }
    return 1;
}

static int stub_forward(int kind, int a, int b, int c) {
    (void) a; (void) b; (void) c;
    if (!forward_warned && ilog) {
        forward_warned = 1;
        ilog("carplay-input: forward not registered - '%c' events are captured but not sent "
             "(CarPlay control plane is owner-side; see carplay_input.h)\n", kind);
    }
    return -1;
}

void cpin_set_forward(cpin_forward_fn fn) {
    forward = fn;
}

void cpin_init(void (*log)(const char *, ...), const char *path) {
    ilog = log;
    if (path && path[0]) ipath = path;
    if (!forward) forward = stub_forward;
    last_seen[0] = 0;
    last_poll_ms = -1000000L;   /* ensure the first poll is never rate-limited out */
}

void cpin_poll(long now_ms) {
    if (udp_live) return;
    if (now_ms - last_poll_ms < 50 && now_ms >= last_poll_ms) return;
    last_poll_ms = now_ms;
    int fd = open(ipath, 0 /* O_RDONLY */);
    if (fd < 0) return;
    char buf[64];
    int n = (int) read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    /* D-068: the HMI overwrites the file in place when /dev/shmem refuses its rename; a line without its newline
     * is still being written - read it again at the next poll */
    int eol = 0;
    for (int i = 0; i < n; i++) if (buf[i] == '\n' || buf[i] == '\r') { buf[i] = 0; eol = 1; break; }
    if (!eol || !buf[0]) return;
    /* the HMI publishes one latest event (atomic overwrite); dispatch only when it changed so a
     * held/repeated file content is not re-sent every tick */
    if (strcmp(buf, last_seen) == 0) return;
    for (unsigned i = 0; i < sizeof(last_seen) - 1; i++) { last_seen[i] = buf[i]; if (!buf[i]) break; }
    last_seen[sizeof(last_seen) - 1] = 0;
    int kind, a, b, c;
    if (!cpin_parse(buf, &kind, &a, &b, &c)) {
        if (ilog) ilog("carplay-input: unparseable seam line (ignored)\n");
        return;
    }
    if (!forward) forward = stub_forward;
    forward(kind, a, b, c);
}

/* ------------------------------------------------------------------ D-073: the UDP event stream */
/* touch diagnostics: the first lines verbatim (coordinates vs the icon positions in screen_dump.h264), then one
 * summary per gesture (down/up point, duration, moves, largest gap between two points, lost datagrams) */
static struct {
    unsigned lines, gestures, lost;
    long last_seq;
    int down, x0, y0, x, y, moves;
    long t0, tl, maxgap, hmi0;
} g_tg = { .last_seq = -1 };

static void touch_note(int a, int b, int c, long seq, long hms, long now) {
    if (g_tg.lines < 40 && ilog) ilog("touch: T %d %d %d (seq %ld, hmi %ld ms) -> HID now\n", a, b, c, seq, hms);
    g_tg.lines++;
    long t = hms >= 0 ? hms : now;          /* the HMI's own clock when it sent one: the gaps the user made */
    if (c == 0) {
        g_tg.down = 1; g_tg.x0 = g_tg.x = a; g_tg.y0 = g_tg.y = b; g_tg.moves = 0;
        g_tg.t0 = g_tg.tl = t; g_tg.maxgap = 0; g_tg.hmi0 = now;
        return;
    }
    if (!g_tg.down) return;
    long gap = t - g_tg.tl;
    if (gap > g_tg.maxgap) g_tg.maxgap = gap;
    g_tg.tl = t; g_tg.x = a; g_tg.y = b;
    if (c == 1) { g_tg.moves++; return; }
    g_tg.down = 0;
    g_tg.gestures++;
    if (ilog && (g_tg.gestures <= 40 || g_tg.gestures % 10 == 0))
        ilog("touch: gesture #%u down (%d,%d) up (%d,%d) d=(%d,%d) in %ld ms, %d move(s), max gap %ld ms, %u lost so far\n",
             g_tg.gestures, g_tg.x0, g_tg.y0, g_tg.x, g_tg.y, g_tg.x - g_tg.x0, g_tg.y - g_tg.y0, t - g_tg.t0,
             g_tg.moves, g_tg.maxgap, g_tg.lost);
}

int cpin_udp_open(int port) {
    if (port <= 0 || port > 65535) return -1;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    static const u8 lo[4] = { 127, 0, 0, 1 };          /* network order; no inet_addr in the ARM link set */
    u32 abe;
    memcpy(&abe, lo, 4);
    struct sockaddr_in a;
    make_sockaddr(&a, abe, (u16) port);
    if (bind(s, (const struct sockaddr *) &a, sizeof(a)) < 0) { close(s); return -1; }
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    return s;
}

void cpin_udp_readable(int fd, long now_ms) {
    static char buf[512];
    for (int guard = 0; guard < 64; guard++) {          /* drain what is queued; each line goes out at once */
        int n = (int) recv(fd, buf, sizeof(buf) - 1, 0);
        if (n <= 0) return;
        buf[n] = 0;
        if (!udp_live) {
            udp_live = 1;
            if (ilog) ilog("carplay-input: event stream live on UDP (127.0.0.1) - every touch point forwarded as it arrives; file seam off\n");
        }
        if (!forward) forward = stub_forward;
        char *line = buf;
        while (*line) {
            char *e = line;
            while (*e && *e != '\n' && *e != '\r') e++;
            char keep = *e; *e = 0;
            int kind, a, b, c; long seq, ms;
            if (line[0] && cpin_parse_ext(line, &kind, &a, &b, &c, &seq, &ms)) {
                if (seq >= 0) {
                    if (g_tg.last_seq >= 0 && seq > g_tg.last_seq + 1) g_tg.lost += (unsigned) (seq - g_tg.last_seq - 1);
                    g_tg.last_seq = seq;
                }
                forward(kind, a, b, c);
                if (kind == 'T') touch_note(a, b, c, seq, ms, now_ms);
            } else if (line[0] && ilog) {
                ilog("carplay-input: unparseable datagram line (ignored)\n");
            }
            if (!keep) break;
            line = e + 1;
        }
    }
}
