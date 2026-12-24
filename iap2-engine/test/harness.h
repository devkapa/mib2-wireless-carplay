/* Test harness: virtual clock, lossy/reordering/corrupting byte channel, tiny check macros. */
#ifndef HARNESS_H
#define HARNESS_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/iap2.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint32_t g_rng = 12345;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5; return g_rng; }
static int chance(int percent) { return (int)(rnd() % 100) < percent; }

typedef struct { uint32_t at; size_t n; uint8_t d[IAP2_RX_MAX + 16]; } chunk;
#define CHAN_Q 4096
typedef struct {
    chunk *q; int head, tail;
    int loss, dup, reorder, corrupt;   /* percent */
    int blackhole;
    uint32_t pkts, dropped;
    uint32_t *clock;
} chan;

static void chan_init(chan *c, uint32_t *clock)
{
    memset(c, 0, sizeof(*c));
    c->q = (chunk *)calloc(CHAN_Q, sizeof(chunk));
    c->clock = clock;
}
static void chan_free(chan *c) { free(c->q); }

static void chan_put(chan *c, const uint8_t *d, size_t n, uint32_t extra)
{
    chunk *k;
    if (c->tail - c->head >= CHAN_Q - 2) return;
    k = &c->q[c->tail++ % CHAN_Q];
    k->at = *c->clock + 5 + extra;
    k->n = n;
    memcpy(k->d, d, n);
    if (c->corrupt && chance(c->corrupt)) k->d[rnd() % n] ^= (uint8_t)(1u << (rnd() % 8));
}

static void chan_send(chan *c, const uint8_t *d, size_t n)
{
    c->pkts++;
    if (c->blackhole || (c->loss && chance(c->loss))) { c->dropped++; return; }
    chan_put(c, d, n, (c->reorder && chance(c->reorder)) ? 10 + rnd() % 60 : 0);
    if (c->dup && chance(c->dup)) chan_put(c, d, n, rnd() % 30);
}

/* pops every chunk due now (in arrival-time order) into fn */
static void chan_deliver(chan *c, void (*fn)(void *, const uint8_t *, size_t), void *u)
{
    for (;;) {
        int i, best = -1;
        for (i = c->head; i < c->tail; i++) {
            chunk *k = &c->q[i % CHAN_Q];
            if (k->n && (int32_t)(*c->clock - k->at) >= 0 && (best < 0 || (int32_t)(k->at - c->q[best % CHAN_Q].at) < 0)) best = i;
        }
        if (best < 0) break;
        {
            chunk *k = &c->q[best % CHAN_Q];
            size_t n = k->n;
            static uint8_t tmp[IAP2_RX_MAX + 16];
            memcpy(tmp, k->d, n);
            k->n = 0;
            while (c->head < c->tail && c->q[c->head % CHAN_Q].n == 0) c->head++;
            fn(u, tmp, n);
        }
    }
}
#endif
