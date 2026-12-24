/* test_timing.c - host test of the NTP timing codec + client state machine (Track B item 1).
 * Acceptance (handoff): "the timing responder answers simulated timing packets and tracks
 * a known offset." No sockets: the send function is injected and captured. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "plat.h"
#include "timing.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) fails++;
}

/* captured sends */
static u8 cap[64]; static u32 cap_n; static int cap_fd = 7;
static u8 cap_to[32]; static socklen_t cap_tl;      /* where the last packet was sent (D-060) */
static int cap_send(int fd, const u8 *b, u32 n, const struct sockaddr *to, socklen_t tl)
{
    cap_tl = tl;
    memcpy(cap_to, to, tl < sizeof(cap_to) ? tl : sizeof(cap_to));
    cap_fd = fd;
    memcpy(cap, b, n < sizeof(cap) ? n : sizeof(cap));
    cap_n = n;
    return (int)n;
}
static u64 be64(const u8 *p) { u64 v = 0; for (int i = 0; i < 8; i++) v = (v << 8) | p[i]; return v; }
static void put64(u8 *p, u64 v) { for (int i = 7; i >= 0; i--) { p[i] = (u8)(v & 0xff); v >>= 8; } }

int main(void)
{
    timing_init(0);
    timing_set_send(cap_send);

    /* ---- the responder: format pinned from the stock NTPClock handler (0x7a738) ---- */
    u8 req[32];
    memset(req, 0, sizeof(req));
    req[0] = 0x80; req[1] = 0xd2; req[2] = 0x00; req[3] = 0x07;
    put64(req + 24, 0x1234567890abcdefULL);              /* the phone's send time */
    struct sockaddr_in from;
    memset(&from, 0, sizeof(from));
    from.sin_family = AF_INET;
    from.sin_port = htons(6001);
    from.sin_addr.s_addr = htonl(0x0a01a8c0);
    cap_n = 0;
    u64 before = timing_local_ntp_now();
    check(timing_input(cap_fd, req, 32, (struct sockaddr *)&from, sizeof(from)) == 1, "a 32-byte 80 d2 request is answered");
    check(cap_n == 32, "the response is 32 bytes");
    check(cap[0] == 0x80 && cap[1] == 0xd3 && cap[2] == 0x00 && cap[3] == 0x07, "response header 80 d3 00 07");
    check(be64(cap + 8) == 0x1234567890abcdefULL, "bytes 8..15 echo the request's send time");
    u64 after = timing_local_ntp_now();
    check(be64(cap + 16) >= before && be64(cap + 16) <= after, "bytes 16..23 carry our receive time");
    check(be64(cap + 24) >= before && be64(cap + 24) <= after, "bytes 24..31 carry our transmit time");
    check(timing_peer_known(), "the peer address was learned from the request");

    /* not a request: ignored */
    u8 junk[32]; memset(junk, 0, sizeof(junk)); junk[0] = 0x80; junk[1] = 0x60;
    cap_n = 0;
    check(timing_input(cap_fd, junk, 32, (struct sockaddr *)&from, sizeof(from)) == 0, "non-timing packets are ignored");
    u8 short_pkt[16]; memset(short_pkt, 0, sizeof(short_pkt));
    check(timing_input(cap_fd, short_pkt, 16, (struct sockaddr *)&from, sizeof(from)) == 0, "short packets are ignored");

    /* ---- the client: sends to the peer port and tracks a known offset ---- */
    timing_set_peer_port(6011);
    cap_n = 0;
    timing_tick(5, 0);
    check(cap_n == 32 && cap[1] == 0xd2, "first tick sends a request once the peer is known");
    cap_n = 0;
    timing_tick(5, 500);
    check(cap_n == 0, "tick before the 1 s start-up cadence sends nothing more (D-064: first 5 samples every 1 s)");
    timing_tick(5, 1500);
    check(cap_n == 32 && cap[1] == 0xd2, "tick after 1 s sends the next request while fewer than 5 samples");
    u64 t1 = be64(cap + 24);
    check(t1 != 0, "the request carries our send time at bytes 24..31");

    /* a response with a known offset: phone is exactly +1.5 s ahead of us */
    u64 phone_off = 1500000ULL * 4294967296ULL / 1000000ULL;   /* 1.5 s in NTP fraction units */
    /* flight is implied by the response arriving after our request; see 'want' below */
    u8 resp[32];
    memset(resp, 0, sizeof(resp));
    resp[0] = 0x80; resp[1] = 0xd3; resp[2] = 0x00; resp[3] = 0x07;
    put64(resp + 8, t1);                                  /* echo */
    put64(resp + 16, t1 + phone_off);                     /* phone recv */
    put64(resp + 24, t1 + phone_off);                     /* phone xmit */
    check(timing_input(cap_fd, resp, 32, (struct sockaddr *)&from, sizeof(from)) == 1, "the response is accepted");
    check(timing_have_offset() && timing_samples() == 1, "offset tracked after one sample");
    s64 got = timing_offset_ntp();
    s64 want = (s64)phone_off;                            /* symmetric instant phone timestamps */
    s64 tol = 400000;                                     /* NTP fraction units (~93 us) of measured real flight */
    check(got > want - tol && got < want + tol, "offset value tracks the known +1.5 s");

    /* a response that does not echo our send time is dropped */
    put64(resp + 8, t1 + 99);
    check(timing_input(cap_fd, resp, 32, (struct sockaddr *)&from, sizeof(from)) == 0, "mismatched echo is dropped");

    /* ---- PTS mapping: monotonic, anchored, offset-applied ---- */
    u64 base = timing_local_ntp_now() + (u64)got;         /* "phone" clock now */
    s64 a = timing_phone_ntp_to_local_us(base);
    s64 b = timing_phone_ntp_to_local_us(base + 40ULL * 4294967296ULL);      /* +40 s of phone time */
    check(b - a > 39000000LL && b - a < 41000000LL, "phone NTP maps to local us with the offset applied (+40 s -> +40 s)");
    /* ---- D-073 frame pacing: the phone frame time as a delay on our clock (signed, offset applied) ---- */
    {
        int ok = 0;
        u64 ln = timing_local_ntp_now();
        u64 ph = ln + (u64)got;                                          /* the phone's "now" */
        s64 d0 = timing_phone_ntp_delay_us(ph, ln, &ok);
        check(ok && d0 > -1000 && d0 < 1000, "pacing: the phone's now is due now");
        s64 d1 = timing_phone_ntp_delay_us(ph + (40ULL * 4294967296ULL) / 1000ULL, ln, &ok);   /* +40 ms */
        check(ok && d1 > 39000 && d1 < 41000, "pacing: +40 ms of phone time is due in 40 ms");
        s64 d2 = timing_phone_ntp_delay_us(ph - (25ULL * 4294967296ULL) / 1000ULL, ln, &ok);   /* -25 ms */
        check(ok && d2 < -24000 && d2 > -26000, "pacing: 25 ms in the past is late by 25 ms (negative)");
        timing_phone_ntp_delay_us(0, ln, &ok);
        check(!ok, "pacing: a frame without a header time is not mapped");
    }

    /* ---- D-078: the trial-31 clocks - the phone on its uptime (~90 233 s), ours with the NTP 1900 epoch ---- */
    {
        u64 t1 = timing_local_ntp_now();
        u64 ph = 0x00016078ec444391ULL;                     /* trial-31 frame-1 header time */
        u64 t4 = t1 + (5ULL * 4294967296ULL) / 1000ULL;     /* 5 ms round trip */
        u8 r[32]; memset(r, 0, 32); r[0] = 0x80; r[1] = 0xd3; r[3] = 0x07;
        put64(r + 8, t1); put64(r + 16, ph); put64(r + 24, ph);
        s64 off; u64 rtt;
        check(timing_parse_response(r, 32, t1, t4, &off, &rtt) == 1, "clock gap: the response parses");
        u64 want = ph - (t1 + (t4 - t1) / 2);               /* phone - ours at the midpoint, mod 2^64 */
        u64 diff = (u64)off - want;
        check(diff + 4295ULL < 2 * 4295ULL, "clock gap: offset = phone - ours (mod 2^64), no signed overflow (was garbage)");

        /* the EWMA through the real client path converges on the new offset without overflow */
        for (int i = 0; i < 40; i++) {
            cap_n = 0;
            if (!timing_request_now(cap_fd, 2000000L + i * 2000L) || cap_n != 32) { check(0, "clock gap: request sent"); break; }
            u64 q1 = be64(cap + 24);
            u8 rr[32]; memset(rr, 0, 32); rr[0] = 0x80; rr[1] = 0xd3; rr[3] = 0x07;
            u64 phnow = q1 + want;                          /* the phone clock at our send time */
            put64(rr + 8, q1); put64(rr + 16, phnow); put64(rr + 24, phnow);
            if (timing_input(cap_fd, rr, 32, (struct sockaddr *)&from, sizeof(from)) != 1) { check(0, "clock gap: response accepted"); break; }
        }
        u64 e = (u64)timing_offset_ntp() - want;
        check(e + 4294967ULL < 2 * 4294967ULL, "clock gap: the averaged offset converges within 1 ms");
        int ok = 0;
        u64 ln = timing_local_ntp_now();
        s64 dd = timing_phone_ntp_delay_us(ln + want + (40ULL * 4294967296ULL) / 1000ULL, ln, &ok);
        check(ok && dd > 38000 && dd < 42000, "clock gap: a frame stamped 40 ms ahead on the phone clock is due in 40 ms");
        dd = timing_phone_ntp_delay_us(ln + want - (30ULL * 4294967296ULL) / 1000ULL, ln, &ok);
        check(ok && dd < -28000 && dd > -32000, "clock gap: a frame stamped 30 ms ago is 30 ms late (not 'beyond 500 ms')");
    }

    /* ---- D-060: an IPv6 peer (trial 19: the phone runs the session over its fe80 address) ---- */
    {
        struct w_sockaddr_in6 f6;
        memset(&f6, 0, sizeof(f6));
        W_SIN6_SETLEN(f6); f6.sin6_family = (u8)W_AF_INET6;
        f6.sin6_port = htons(50999);
        f6.sin6_addr[0] = 0xfe; f6.sin6_addr[1] = 0x80; f6.sin6_addr[15] = 0x90;
        f6.sin6_scope_id = 5;                                   /* uap0's ifindex on the unit */
        u8 rq[32]; memset(rq, 0, 32); rq[0] = 0x80; rq[1] = 0xd2; rq[3] = 0x07;
        cap_n = 0; cap_fd = 7;
        check(timing_input(9, rq, 32, (const struct sockaddr *)(void *)&f6, sizeof(f6)) == 1, "IPv6: request answered");
        check(cap_fd == 9 && cap_n == 32 && cap_tl == sizeof(f6), "IPv6: answer goes out on the v6 socket to the v6 peer");
        check(timing_peer_is_v6(), "IPv6: peer family remembered");
        timing_set_peer_port(51318);
        cap_n = 0;
        timing_tick(9, 1000000L);
        const struct w_sockaddr_in6 *t6 = (const struct w_sockaddr_in6 *)(const void *)cap_to;
        check(cap_n == 32 && cap_tl == sizeof(f6) && t6->sin6_family == (u8)W_AF_INET6, "IPv6: our request is sent as IPv6");
        check(t6->sin6_port == htons(51318) && t6->sin6_addr[0] == 0xfe && t6->sin6_addr[15] == 0x90 && t6->sin6_scope_id == 5,
              "IPv6: to the phone's timingPort, same fe80 address and scope id");
    }

    printf("%s\n", fails ? "TEST_FAILED" : "ALL PASS");
    return fails ? 1 : 0;
}
