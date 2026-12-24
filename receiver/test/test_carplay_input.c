/* Host test for the Route-B input seam reader (carplay_input.c): parsing + poll dispatch via a temp
 * seam file, including the owner forward hook and the change-only dedup. */
#include "plat.h"
#include "carplay_input.h"
#include <assert.h>
#include <stdio.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int last_kind, last_a, last_b, last_c, fwd_calls;
static int rec_forward(int kind, int a, int b, int c) {
    last_kind = kind; last_a = a; last_b = b; last_c = c; fwd_calls++;
    return 0;
}

static void silent_log(const char *fmt, ...) { (void) fmt; }

static const char *PATH = "/tmp/wcar_input_test.txt";
static void put(const char *line) {
    FILE *f = fopen(PATH, "w");
    if (f) { fputs(line, f); fclose(f); }
}

int main(void) {
    int k, a, b, c;
    /* ---- parser */
    CHECK(cpin_parse("K 10 1\n", &k, &a, &b, &c) == 1 && k == 'K' && a == 10 && b == 1 && c == 0);
    CHECK(cpin_parse("T 100 40 0\n", &k, &a, &b, &c) == 1 && k == 'T' && a == 100 && b == 40 && c == 0);
    CHECK(cpin_parse("R -1\n", &k, &a, &b, &c) == 1 && k == 'R' && a == -1);
    CHECK(cpin_parse("K 10\n", &k, &a, &b, &c) == 0);        /* missing edge */
    CHECK(cpin_parse("Z 1 2\n", &k, &a, &b, &c) == 0);        /* unknown kind */
    CHECK(cpin_parse("", &k, &a, &b, &c) == 0);

    /* ---- poll dispatch */
    cpin_set_forward(rec_forward);
    cpin_init(silent_log, PATH);
    long t = 0;
    put("K 7 1\n");
    cpin_poll(t);
    CHECK(fwd_calls == 1 && last_kind == 'K' && last_a == 7 && last_b == 1);

    /* same content, later tick -> not re-dispatched (change-only) */
    t += 100;
    cpin_poll(t);
    CHECK(fwd_calls == 1);

    /* new event -> dispatched */
    put("R 1\n");
    t += 100;
    cpin_poll(t);
    CHECK(fwd_calls == 2 && last_kind == 'R' && last_a == 1);

    /* rate limit: a change within 50 ms of the last poll is not read yet */
    put("K 9 1\n");
    cpin_poll(t + 10);
    CHECK(fwd_calls == 2);
    cpin_poll(t + 100);
    CHECK(fwd_calls == 3 && last_kind == 'K' && last_a == 9);

    /* D-068: a line still being written in place (no newline yet) waits for the next poll */
    t += 200;
    put("T 1234 5");
    cpin_poll(t);
    CHECK(fwd_calls == 3);
    put("T 1234 567 1\n");
    cpin_poll(t + 100);
    CHECK(fwd_calls == 4 && last_kind == 'T' && last_a == 1234 && last_b == 567 && last_c == 1);

    /* ---- D-073 event stream: optional "<seq> <ms>" tail */
    long sq, ms;
    CHECK(cpin_parse_ext("T 10 20 1 7 1234\n", &k, &a, &b, &c, &sq, &ms) == 1 && k == 'T' && a == 10 && b == 20 && c == 1 && sq == 7 && ms == 1234);
    CHECK(cpin_parse_ext("T 10 20 1\n", &k, &a, &b, &c, &sq, &ms) == 1 && sq == -1 && ms == -1);
    CHECK(cpin_parse_ext("K 15 1 3 99\n", &k, &a, &b, &c, &sq, &ms) == 1 && k == 'K' && a == 15 && b == 1 && sq == 3 && ms == 99);
    CHECK(cpin_parse_ext("R -1 4\n", &k, &a, &b, &c, &sq, &ms) == 1 && k == 'R' && a == -1 && sq == 4 && ms == -1);

    /* ---- D-073 UDP: every line forwarded in order, identical lines kept, file seam quiet afterwards */
    int port = 0, ufd = -1;
    for (int p = 47290; p < 47310 && ufd < 0; p++) { ufd = cpin_udp_open(p); port = p; }
    CHECK(ufd >= 0);
    if (ufd >= 0) {
        int s = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in to;
        static const u8 lo[4] = { 127, 0, 0, 1 };
        u32 abe; memcpy(&abe, lo, 4);
        make_sockaddr(&to, abe, (u16) port);
        const char *d1 = "T 5 6 0 1 100\nT 7 8 1 2 108\n", *d2 = "T 7 8 1 3 116\n", *d3 = "T 9 9 2 5 120\n";
        sendto(s, d1, strlen(d1), 0, (const struct sockaddr *) &to, sizeof(to));
        sendto(s, d2, strlen(d2), 0, (const struct sockaddr *) &to, sizeof(to));
        sendto(s, d3, strlen(d3), 0, (const struct sockaddr *) &to, sizeof(to));
        int before = fwd_calls;
        for (int i = 0; i < 50 && fwd_calls - before < 4; i++) { cpin_udp_readable(ufd, t); if (fwd_calls - before < 4) usleep(2000); }
        CHECK(fwd_calls - before == 4 && last_kind == 'T' && last_a == 9 && last_b == 9 && last_c == 2);
        /* the file seam is off once the stream is live: a new file line is not dispatched */
        before = fwd_calls;
        put("K 10 1\n");
        cpin_poll(t + 1000);
        CHECK(fwd_calls == before);
        close(s);
        close(ufd);
    }

    printf(fails ? "CARPLAY-INPUT: %d FAIL\n" : "CARPLAY-INPUT TEST PASS\n", fails);
    return fails ? 1 : 0;
}
