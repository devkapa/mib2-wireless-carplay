/* timing.c - see timing.h. The packet codec is pure (host-testable); the socket glue uses
 * recvfrom/sendto on the timing socket the daemon already owns. */
#include "timing.h"

static void (*tlog)(const char *, ...) = 0;
static int (*tsend)(int, const u8 *, u32, const struct sockaddr *, socklen_t) = 0;

/* peer state */
/* the phone's address as its requests carried it: sockaddr_in or w_sockaddr_in6 (with the link-local
 * scope id the kernel filled in). BSD layout: port at bytes 2-3 in both (D-060). */
static u8 peer_sa[32] __attribute__((aligned(8)));
static socklen_t peer_len;
static int peer_v6;
static u16 peer_port;                 /* the phone's timingPort from SETUP */
static u16 peer_seen_port;            /* source port of its requests */
static int peer_addr_known;

/* client state */
static long last_req_ms = -1000000L;
static u64 outstanding_t1;            /* send timestamp of our unanswered request */
static int outstanding;
static u64 epoch_us;                  /* local NTP timestamp at start (for local-us mapping) */

/* offset estimate (phone_ntp - local_ntp), NTP fraction units */
static s64 offset_ewma;
static int offset_have;
static u32 samples, dropped, requests;

static u64 be64(const u8 *p)
{
    u64 v = 0;
    for (int i = 0; i < 8; i++) v = (v << 8) | p[i];
    return v;
}
static void put_be64(u8 *p, u64 v)
{
    for (int i = 7; i >= 0; i--) { p[i] = (u8)(v & 0xff); v >>= 8; }
}

s64 timing_phone_ntp_delay_us(u64 phone_ntp, u64 local_now_ntp, int *ok)
{
    *ok = offset_have && phone_ntp;
    if (!*ok) return 0;
    s64 d = (s64)(phone_ntp - (u64)offset_ewma - local_now_ntp);      /* NTP 32.32 units, signed */
    s64 neg = d < 0;
    u64 m = neg ? (u64)(-d) : (u64)d;
    s64 us = (s64)((m >> 32) * 1000000ULL + (((m & 0xffffffffULL) * 1000000ULL) >> 32));
    return neg ? -us : us;
}

s64 timing_local_us(void)
{
    wtimeval tv;
    gettimeofday(&tv, 0);
    return (s64)tv.tv_sec * 1000000LL + (s64)tv.tv_usec;
}

u64 timing_local_ntp_now(void)
{
    wtimeval tv;
    gettimeofday(&tv, 0);
    u64 sec = (u64)tv.tv_sec + 2208988800ULL;             /* Unix -> NTP epoch */
    u64 frac = ((u64)tv.tv_usec << 32) / 1000000ULL;
    return (sec << 32) | frac;
}

int timing_build_response(const u8 *in, int n, u8 out[32], u64 local_ntp)
{
    if (n != 32 || (in[0] >> 6) != 2 || in[1] != 0xd2) return 0;
    memset(out, 0, 32);
    out[0] = 0x80;
    out[1] = 0xd3;
    out[2] = 0x00;
    out[3] = 0x07;
    memcpy(out + 8, in + 24, 8);                           /* echo the sender's send time */
    put_be64(out + 16, local_ntp);                         /* our receive time */
    put_be64(out + 24, local_ntp);                         /* our transmit time */
    return 1;
}

int timing_parse_response(const u8 *in, int n, u64 t1_sent, u64 t4_recv, s64 *offset, u64 *rtt)
{
    if (n != 32 || (in[0] >> 6) != 2 || in[1] != 0xd3) return 0;
    u64 t1 = be64(in + 8);                                 /* our send time, echoed */
    u64 t2 = be64(in + 16);                                /* phone receive time */
    u64 t3 = be64(in + 24);                                /* phone transmit time */
    if (t1 != t1_sent) return 0;                           /* not the request we sent */
    if (t4_recv < t1 || t3 < t2) return 0;                 /* nonsense clocks */
    /* classic NTP offset ((t2 - t1) + (t3 - t4)) / 2, wrap-safe (D-078). The phone answers on its uptime clock
     * (trial 31: ~90 000 s) and ours carries the NTP 1900 epoch (~2.2e9 s), so each difference is about -9.5e18 in
     * 32.32 units - past the s64 range - and the signed sum overflowed: the offset was garbage, every paced frame
     * came out "beyond 500 ms" (F8). Offsets live modulo 2^64; only the small half-difference is signed. */
    u64 d1 = t2 - t1, d2 = t3 - t4_recv;
    *offset = (s64)(d1 + (u64)((s64)(d2 - d1) / 2));
    *rtt = (t4_recv - t1) - (t3 - t2);
    return 1;
}

void timing_init(void (*log)(const char *, ...))
{
    tlog = log;
    epoch_us = now_ms() * 1000ULL;   /* local-us domain anchor (monotonic enough for PTS) */
    if (tlog) tlog("timing: responder ready (format 80 d2/80 d3 00 07, 32-byte packets)\n");
}

void timing_set_send(int (*fn)(int, const u8 *, u32, const struct sockaddr *, socklen_t))
{
    tsend = fn;
}

static int send_pkt(int fd, const u8 *buf, u32 len, const struct sockaddr *to, socklen_t tlen)
{
    if (tsend) return tsend(fd, buf, len, to, tlen);
    return (int)sendto(fd, buf, len, 0, to, tlen);
}

void timing_set_peer_port(u16 port)
{
    if (port && port != peer_port) {
        peer_port = port;
        if (tlog) tlog("timing: phone timingPort %u recorded (client role)\n", port);
    }
}

int timing_peer_is_v6(void) { return peer_addr_known && peer_v6; }

int timing_peer_known(void)
{
    return peer_addr_known && (peer_port || peer_seen_port);
}

int timing_input(int fd, const u8 *buf, int n, const struct sockaddr *from, socklen_t flen)
{
    u8 out[32];
    if (n == 32 && buf[1] == 0xd2) {
        /* the phone's request: answer, remember its address for our own client role */
        u64 now = timing_local_ntp_now();
        if (!timing_build_response(buf, n, out, now)) return 0;
        int fam = from->sa_family;
        socklen_t need = fam == AF_INET ? (socklen_t)sizeof(struct sockaddr_in)
                       : fam == W_AF_INET6 ? (socklen_t)sizeof(struct w_sockaddr_in6) : 0;
        if (need && flen >= need && need <= (socklen_t)sizeof(peer_sa)) {
            memcpy(peer_sa, from, need);
            peer_len = need;
            peer_v6 = fam == W_AF_INET6;
            peer_seen_port = (u16)((peer_sa[2] << 8) | peer_sa[3]);
            peer_addr_known = 1;
        }
        send_pkt(fd, out, 32, from, flen);
        if (samples < 3 && tlog)
            tlog("timing: answered request from port %u (their send time %u.%06u)\n",
                 peer_seen_port, (u32)(be64(buf + 24) >> 32), (u32)(((be64(buf + 24) & 0xffffffffULL) * 1000000ULL) >> 32));
        return 1;
    }
    if (n == 32 && buf[1] == 0xd3 && outstanding) {
        u64 t4 = timing_local_ntp_now();
        s64 off; u64 rtt;
        if (timing_parse_response(buf, n, outstanding_t1, t4, &off, &rtt)) {
            outstanding = 0;
            samples++;
            if (!offset_have) { offset_ewma = off; offset_have = 1; }
            else {
                /* D-078: averaged on the (small) difference, modulo 2^64; a jump past 1 s (another phone, a new
                 * clock domain) re-seeds instead of creeping there by quarters */
                s64 step = (s64)((u64)off - (u64)offset_ewma);
                if (step > (s64)4294967296LL || step < -(s64)4294967296LL) {
                    offset_ewma = off;
                    if (tlog) tlog("timing: the phone clock moved by more than 1 s - offset re-seeded\n");
                } else {
                    offset_ewma = (s64)((u64)offset_ewma + (u64)(step / 4));
                }
            }
            if (tlog && (samples <= 3 || (samples % 20) == 0))
                tlog("timing: offset %08x.%08x (phone - ours, NTP mod 2^64; rtt %lu us, sample %u)\n",
                     (unsigned)((u64)offset_ewma >> 32), (unsigned)((u64)offset_ewma & 0xffffffffULL),
                     (unsigned long)(rtt / 4295ULL), samples);
            return 1;
        }
        dropped++;
        return 0;
    }
    return 0;
}

/* D-064: the ACCESSORY is the NTP client and starts towards the phone during SETUP (stock K4525
 * AirPlayReceiverSessionSetup@0x24058: SockAddrCopy(control-connection peer) + SockAddrSetPort(timingPort) +
 * connect, then the timing thread). Trial 20: the phone never sends us a request, so the address must come from
 * the control connection - waiting for the phone's request (the old rule) meant no clock sync at all. */
void timing_set_peer_addr(const struct sockaddr *sa, socklen_t len)
{
    int fam = sa ? sa->sa_family : 0;
    socklen_t need = fam == AF_INET ? (socklen_t)sizeof(struct sockaddr_in)
                   : fam == W_AF_INET6 ? (socklen_t)sizeof(struct w_sockaddr_in6) : 0;
    if (!need || len < need || need > (socklen_t)sizeof(peer_sa)) {
        if (tlog) tlog("timing: control-connection address unusable (family %d, len %u)\n", fam, (unsigned)len);
        return;
    }
    memcpy(peer_sa, sa, need);
    peer_len = need;
    peer_v6 = fam == W_AF_INET6;
    peer_addr_known = 1;
    outstanding = 0;
    last_req_ms = -1000000L;               /* the next tick asks at once */
    if (tlog) tlog("timing: phone address taken from the control connection (%s) - we run the clock sync (client role)\n",
                   peer_v6 ? "IPv6" : "IPv4");
}

/* one request to the phone's timingPort now; 1 if it went out */
int timing_request_now(int fd, long now_ms)
{
    if (!peer_addr_known || fd < 0) return 0;
    if (!peer_port && !peer_seen_port) return 0;
    last_req_ms = now_ms;
    u8 req[32];
    memset(req, 0, sizeof(req));
    req[0] = 0x80; req[1] = 0xd2; req[2] = 0x00; req[3] = 0x07;
    outstanding_t1 = timing_local_ntp_now();
    put_be64(req + 24, outstanding_t1);
    static u8 to[32] __attribute__((aligned(8)));
    memcpy(to, peer_sa, sizeof(to));
    u16 p = peer_port ? peer_port : peer_seen_port;
    to[2] = (u8)(p >> 8); to[3] = (u8)(p & 0xff);   /* sin_port / sin6_port, big-endian, byte stores */
    if (send_pkt(fd, req, 32, (const struct sockaddr *)(void *)to, peer_len) == 32) {
        outstanding = 1;
        requests++;
        if (tlog && requests <= 3) tlog("timing: request %u sent to the phone's port %u (%s)\n", requests, p, peer_v6 ? "IPv6" : "IPv4");
        return 1;
    }
    if (tlog) tlog("timing: request send failed (errno %d)\n", errno);
    return 0;
}

void timing_tick(int fd, long now_ms)
{
    if (!peer_addr_known || fd < 0) return;
    long iv = samples < 5 ? 1000L : 3000L;   /* a quick first few samples, then the steady 3 s */
    if (now_ms - last_req_ms < iv && now_ms >= last_req_ms) return;
    timing_request_now(fd, now_ms);
}

int timing_have_offset(void) { return offset_have; }
s64  timing_offset_ntp(void) { return offset_have ? offset_ewma : 0; }
u32  timing_samples(void) { return samples; }

s64 timing_phone_ntp_to_local_us(u64 phone_ntp)
{
    /* phone-domain -> local-domain NTP (offset only when measured; 0 = pass-through), then
     * to microseconds and re-anchored on the first frame so the value the decoder sees is
     * small and monotonic even if the EWMA shifts slightly later (media note 9.3: the ts is
     * a pass-through PTS - monotonic is the requirement, absolute epoch is not). */
    u64 local_ntp = phone_ntp - (u64)offset_ewma;
    s64 us = (s64)((local_ntp >> 32) * 1000000ULL)
           + (s64)(((local_ntp & 0xffffffffULL) * 1000000ULL) >> 32);
    static s64 anchor = -1;
    if (anchor < 0 || us < anchor) anchor = us;   /* first frame (or clock jump back): re-anchor */
    return us - anchor;
}
