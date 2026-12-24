/* tiny host-side test harness (offline; no network) */
#ifndef T_H
#define T_H
#ifndef T_NO_STDIO
#include <stdio.h>
#include <string.h>
#endif
#include "crypto_wcar.h"

static int t_pass, t_fail;
#define T_OK(cond, ...) do { if (cond) { t_pass++; } else { t_fail++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define T_EQ(got, want, n, ...) do { if (memcmp((got), (want), (n)) == 0) { t_pass++; } else { t_fail++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static int t_done(const char *name) { printf("%s: %d passed, %d failed\n", name, t_pass, t_fail); return t_fail ? 1 : 0; }

/* Bulk differential loops (150 Ed25519 / X25519 cases) cost minutes on the
 * unit's affine Ed25519 code. The on-unit install gate runs a bounded sample
 * (t_bulk_max) under a wall-clock budget; `wcar_selftest --full` runs all. */
static int t_bulk_max = -1;                 /* -1: all cases */
static long (*t_clock)(void);               /* ms clock; NULL: no budget */
static long t_budget_ms, t_start_ms;        /* budget per bulk loop */
__attribute__((unused)) static int t_bulk_n(int full) { return (t_bulk_max < 0 || t_bulk_max > full) ? full : t_bulk_max; }
__attribute__((unused)) static void t_bulk_begin(void) { if (t_clock) t_start_ms = t_clock(); }
__attribute__((unused)) static int t_over_budget(void) { return t_clock && t_budget_ms && t_clock() - t_start_ms > t_budget_ms; }
#endif
