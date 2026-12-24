/* btiap.c -- LD_PRELOAD module for the stock K4525 btstack: adds an iAP2 RFCOMM service
 * through the stock Blue SDK 4.3.1 and bridges the RFCOMM payload to iap2btd over an
 * AF_LOCAL socket.
 *
 * Design: research/notes/2026-10-08_K4525_BTSTACK_IAP2_INJECTION_DESIGN.md
 * Pinned addresses/ABIs: src/btiap_syms.h (all FACT-ARTIFACT, binary dd80ce8f…).
 *
 * Safety invariants:
 *   - HASH GATE: nothing is registered unless /eso/bin/apps/btstack hashes to the
 *     expected SHA-256 (the pinned private addresses are only valid for that binary).
 *   - ACTIVATION GATE: DRY-RUN unless BTIAP_ACTIVATE=1 (set by the wrapper only when
 *     install.sh created the marker). DRY-RUN logs and never touches the stack.
 *   - LOCK DISCIPLINE: only the public API wrappers (which take OSAPI::lockStack
 *     themselves) are called, exactly like the stock ESO services call them; the same
 *     wrappers are proven callable from inside the RFCOMM callback (HfRfCallback does it).
 *   - STACK-THREAD SAFETY: the event callback only memcpys into a ring, releases TX
 *     slots and calls the stock wrappers; every blocking operation lives on the
 *     module's own threads.
 *   - TX SAFETY (O5 fix, 2026-10-09): 8 static BtPackets with per-slot ownership. A
 *     slot is claimed before RF_SendData and released ONLY on the RFE_TX_DONE packet-
 *     returned event (or a DLC open/close reset). Frames below the 23-byte floor the
 *     wrapper enforces are staged, coalesced and padded only in idempotent ways (probe
 *     repetition, cumulative-ACK duplication); anything else is dropped whole for the
 *     iAP2 retransmit cycle -- never a truncated frame, never a zeroed queued packet.
 *   - REVERSIBLE: this is a preload; removing it and restarting btstack restores stock.
 *
 * Portability constants used (universal Unix values, no QNX-specific flags):
 *   O_RDONLY=0, O_WRONLY=1, SEEK_END=2, AF_UNIX=1, SOCK_STREAM=1.
 */
#include "btiap_syms.h"
#include "sdp_record.h"

#include <stdint.h>
#include <stddef.h>

/* ---- freestanding libc surface (resolved against the process's libc.so.3/libsocket.so.3;
 *        both are in btstack's process: btstack itself imports socket/connect and its
 *        NEEDED set pulls libsocket.so.3, and pthread_create is in btstack's imports).
 *        A host unit test compiles this file with BTIAP_HOST_TEST and uses the host
 *        headers instead (the macOS secure-string macros would mangle the externs). ---- */
#ifdef BTIAP_HOST_TEST
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>
#include <time.h>
#else
struct timespec { long tv_sec; long tv_nsec; };          /* QNX 6.5 ARM: 32-bit time_t + long */
extern int    clock_gettime(int, struct timespec *);     /* btstack imports it: in the unit libc */
extern void  *memcpy(void *, const void *, size_t);
extern void  *memmove(void *, const void *, size_t);
extern void  *memset(void *, int, size_t);
extern long   lseek(int, long, int);
extern int    open(const char *, int, ...);
extern int    close(int);
extern long   read(int, void *, unsigned long);
extern long   write(int, const void *, unsigned long);
extern int    unlink(const char *);
extern int    usleep(unsigned);
extern char  *getenv(const char *);
extern int    pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
extern int    socket(int, int, int);
extern int    bind(int, const void *, unsigned);
extern int    listen(int, int);
extern int    accept(int, void *, void *);
extern int    select(int, void *, void *, void *, void *);   /* unit libc.so.3 exports it
                                                              * (wcard_v2 imports the same) */
#endif

/* QNX 6.5 sockaddr_un: BSD layout (len byte, 1-byte family, path) — matches the unit's
 * socket ABI (see the v2 tree's plat.h, proven on-car). */
struct btiap_sockaddr_un { uint8_t len; uint8_t family; char path[104]; };

#define BTIAP_AF_LOCAL    1   /* AF_UNIX, universal */
#define BTIAP_SOCK_STREAM 1   /* universal */

/* ---- pinned private addresses (see btiap_syms.h for the evidence per entry) ---- */
static const struct btiap_private_addrs P = BTIAP_PRIVATE_ADDRS_INIT;

static int g_hash_ok, g_active;
static int g_log_fd = -1;
static volatile int g_registered, g_connected;
/* D-078: wcard_v2 writes this RAM file when the phone sends disableBluetooth (trial option W2_BTCLOSE=1) and removes
 * it when the session ends. While it exists our iAP2 DLC is closed (RF_CloseChannel), as LIVI drops the phone's whole
 * Bluetooth link: iAP2 now runs inside the CarPlay session (tunnel), and the car must not hold Bluetooth open. */
#ifndef BTIAP_CLOSE_REQ
#define BTIAP_CLOSE_REQ "/dev/shmem/wcar_btclose.req"
#endif
#define BTIAP_CLOSE_MAX 3                                   /* closes per request (the phone may reopen) */
static int g_close_seen, g_close_pending;
static unsigned g_close_calls;
static volatile unsigned g_dlc_closes;                      /* OI-1: RFE_CLOSED count (a refused client open) */
static volatile int g_listen_fd = -1, g_client_fd = -1;
static unsigned g_rx_drop, g_tx_drop, g_rx_pkts, g_tx_pkts;
static unsigned g_tx_done, g_tx_stale, g_tx_pad, g_tx_minlen;
static unsigned g_tx_nolink, g_tx_nolink_logged;   /* TX bytes dropped while no DLC is open (trial-7 fix) */
static unsigned g_disc_asserts;                    /* D-041 (defined with the discoverable code) */

/* ---- RX ring: filled by the stack-thread callback, drained by the rx pump thread ---- */
#define RX_RING 32
#define RX_INIT_CREDITS 7                  /* seeded on OPENED; stock piggyback cap is 7 */
#define RX_CHUNK 1000                      /* our channel maxFrameSize; negotiated frames
                                            * can never exceed it (see worker()) */
struct rx_slot { volatile unsigned len; uint8_t data[RX_CHUNK]; };
static struct rx_slot rx_ring[RX_RING];
static volatile unsigned rx_head, rx_tail;

/* ---- TX slots: a slot belongs to the stack from the moment RF_SendData accepts it
 * (returns 2 = BT_STATUS_PENDING; 2026-10-15 corrected contract) until RFE_TX_DONE hands
 * the BtPacket back, or the DLC closes/open resets (the queue is destroyed then). The
 * real RF_SendData (0x277210) rewrites the packet's list node (+0/+4) and owner field
 * (+0x14) when it queues it, so a slot must never be reused while queued -- ownership is
 * tracked per slot. ---- */
#define TX_RING 8
struct tx_slot_s {
    volatile unsigned in_use;              /* written by the worker, cleared on the stack
                                            * thread (event 6/2/4); word-aligned, atomic */
    uint8_t raw[BTP_SIZE];
    uint8_t buf[RX_CHUNK];
};
static struct tx_slot_s tx_ring[TX_RING] __attribute__((aligned(8)));
static unsigned tx_hint;                   /* next slot to try */

/* ---- TX staging (backpressure buffer ONLY, 2026-10-15). The 2026-10-09 "O6" claim that
 * RF_SendData rejects frames of 1..22 bytes came from misreading the client-open wrapper
 * (0x2774dc); the real RF_SendData (0x277210) has NO minimum length -- stock HF sends short
 * AT commands this way constantly. Bytes stage only while every TX slot is in flight, and
 * flush as soon as a slot frees. The old floor-driven padding/duplication/tail-drop paths
 * (g_tx_pad, g_tx_minlen) are retired; the counters stay in the disconnect log so trial
 * logs remain column-comparable. ---- */
#define TX_CHUNK_MAX 1000
#define TX_IDLE_MS   200                   /* bridge poll period; also retries a blocked flush */
#define STAGE_MAX    4096
static uint8_t tx_stage[STAGE_MAX];
static unsigned tx_staged;                 /* bytes currently staged */

static uint8_t g_chan[RFC_SIZE] __attribute__((aligned(8)));  /* the RfChannel */
static uint8_t g_scn;                                                /* allocated server channel */

/* BtPacket field access at the TARGET's pointer width: fData is a U8* at +8 (4 bytes
 * on ARM32) immediately followed by fDataLen at +0xc. On a 64-bit host build the
 * pointer cannot live in those 4 bytes, so the host keeps a small pointer registry
 * and stores the index instead -- same wire layout, real host pointers. */
#ifdef BTIAP_HOST_TEST
static void *btp_fdata_reg[256];
static void btp_set_fdata(uint8_t *pkt, const void *p)
{
    for (unsigned i = 0; i < 256; i++) {                   /* dedup: the same buffer
                                              * re-registers as the same handle */
        if (btp_fdata_reg[i] == p) { *(uint32_t *)(pkt + BTP_DATA) = i + 1; return; }
    }
    for (unsigned i = 0; i < 256; i++) {
        if (btp_fdata_reg[i] == 0) { btp_fdata_reg[i] = (void *)p; *(uint32_t *)(pkt + BTP_DATA) = i + 1; return; }
    }
    *(uint32_t *)(pkt + BTP_DATA) = 0;                     /* registry full: NULL */
}
static void *btp_get_fdata(uint8_t *pkt)
{
    uint32_t h = *(uint32_t *)(pkt + BTP_DATA);
    return h && h <= 256 ? btp_fdata_reg[h - 1] : 0;
}
#else
static void btp_set_fdata(uint8_t *pkt, const void *p)
{ *(uint8_t **)(pkt + BTP_DATA) = (uint8_t *)p; }
__attribute__((unused)) static void *btp_get_fdata(uint8_t *pkt)
{ return *(uint8_t **)(pkt + BTP_DATA); }
#endif

/* ---- logging (no stdio; fixed small lines, own strlen) ---------------------------- */
static size_t strlen_(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
/* trial 11: every "[btiap]" line carries "+s.mmm" since module load (monotonic) so the log lines up
 * with events.txt and the unit's slog; continuation fragments are written as-is */
#ifndef BTIAP_HOST_TEST
#define BTIAP_CLOCK_MONOTONIC 2                              /* QNX <time.h> */
#else
#define BTIAP_CLOCK_MONOTONIC CLOCK_MONOTONIC
#endif
static long g_t0_ms = -1;
static long now_ms_(void)
{
    struct timespec ts;
    if (clock_gettime(BTIAP_CLOCK_MONOTONIC, &ts) != 0) return 0;
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}
static void lg_raw(const char *s) { if (g_log_fd >= 0) (void)write(g_log_fd, s, strlen_(s)); }
static void lg(const char *s)
{
    if (s[0] == '[' && s[1] == 'b' && s[2] == 't' && s[3] == 'i') {
        long ms = now_ms_();
        if (g_t0_ms < 0) g_t0_ms = ms;
        ms -= g_t0_ms;
        if (ms < 0) ms = 0;
        char b[24]; unsigned i = sizeof b - 1; b[i] = 0;
        b[--i] = ' '; b[--i] = ']';
        unsigned long v = (unsigned long)ms;
        for (int k = 0; k < 3; k++) { b[--i] = (char)('0' + v % 10); v /= 10; }
        b[--i] = '.';
        do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v && i > 2);
        b[--i] = '+'; b[--i] = '[';
        lg_raw(b + i);
    }
    lg_raw(s);
}
static void lg2(const char *a, const char *b) { lg(a); lg(b); }
static void lg_u32(const char *pfx, uint32_t v)
{
    char b[11];
    unsigned i = 10;
    b[10] = 0;
    if (!v) b[--i] = '0';
    while (v && i) { b[--i] = '0' + (v % 10); v /= 10; }
    lg(pfx); lg(b + i); lg("\n");
}
static void lg_dec(uint32_t v)                               /* no newline, no timestamp */
{
    char b[11]; unsigned i = 10; b[10] = 0;
    if (!v) b[--i] = '0';
    while (v && i) { b[--i] = (char)('0' + v % 10); v /= 10; }
    lg_raw(b + i);
}
static void lg_hex(const uint8_t *p, unsigned n)
{
    static const char hx[] = "0123456789abcdef";
    char b[3]; b[2] = 0;
    for (unsigned i = 0; i < n; i++) { b[0] = hx[p[i] >> 4]; b[1] = hx[p[i] & 15]; lg_raw(b); }
}
/* trial 11 trace budgets: enough to see a whole link bring-up, bounded so a long session
 * cannot flood the log */
#define EV_TRACE_MAX  96
#define RX_TRACE_MAX  24
#define TX_TRACE_MAX  48
static unsigned g_ev_trace, g_rx_trace, g_tx_trace;

/* ---- SHA-256 (FIPS 180-4): the hash-gate digest, factored to src/sha256_min.h so a host
 * known-answer test (test/sha_kat.c) exercises this exact routine. ------------------ */
#include "sha256_min.h"

/* ---- hash gate --------------------------------------------------------------------- */
static int btstack_hash_ok(void)
{
    static uint8_t buf[16384];
    struct sha256 c; uint8_t dig[32];
    static const char want[65] =
        "dd80ce8f6d95589cc4db6674150a595b8412d132e2d9e689fbfe9f72e5789251";
    int fd = open(BTSTACK_PATH, 0 /* O_RDONLY */);
    if (fd < 0) return 0;
    sha256_init(&c);
    long n;
    while ((n = read(fd, buf, sizeof buf)) > 0) sha256_absorb(&c, buf, (size_t)n);
    close(fd);
    if (n < 0) return 0;
    sha256_digest(&c, dig);
    for (int i = 0; i < 32; i++) {
        int hi = (dig[i] >> 4) & 0xf, lo = dig[i] & 0xf;
        char h = hi < 10 ? '0' + hi : 'a' + hi - 10, l = lo < 10 ? '0' + lo : 'a' + lo - 10;
        if (want[2*i] != h || want[2*i+1] != l) return 0;
    }
    return 1;
}

/* RfCallbackParms union read (RFP_UNION): a pointer at +0xc -- 4 bytes and 4-aligned
 * on the ARM32 target; memcpy on the 64-bit host test build where the parms buffer
 * the test builds is only 4-aligned. */
static void *rfp_ptr(const void *parms)
{
#ifdef BTIAP_HOST_TEST
    void *v; memcpy(&v, (const uint8_t *)parms + RFP_UNION, sizeof v); return v;
#else
    return *(void *const volatile *)((const uint8_t *)parms + RFP_UNION);
#endif
}

/* ---- RFCOMM event callback (runs on the stack thread; keep it tiny) ---------------- */
static void iap_rf_event(void *chan, void *parms)
{
    uint8_t ev = *(volatile uint8_t *)((uint8_t *)parms + RFP_EVENT);
    if (g_ev_trace < EV_TRACE_MAX) {                         /* every event, raw fields */
        g_ev_trace++;
        lg("[btiap] ev# code="); lg_dec(ev);
        lg_raw(" a="); lg_dec(*(volatile uint16_t *)((uint8_t *)parms + RFP_U16_A));
        lg_raw(" b="); lg_dec(*(volatile uint16_t *)((uint8_t *)parms + RFP_U16_B));
        lg_raw(" len="); lg_dec(*(volatile uint16_t *)((uint8_t *)parms + RFP_LEN));
        lg_raw("\n");
    }
    switch (ev) {
    case RFE_OPEN_IND:
        /* Accept exactly like the stock services do (the locking wrapper is proven
         * callable from inside the callback: HfRfCallback calls it on this event). */
        (void)P.RF_AcceptChannel(chan, 1);
        lg("[btiap] ev OPEN_IND -> accepted\n");
        break;
    case RFE_OPENED:
        g_connected = 1;
        /* fresh DLC: the previous queue is gone; nothing of ours can be in flight */
        for (unsigned i = 0; i < TX_RING; i++) tx_ring[i].in_use = 0;
        tx_staged = 0;
        if (g_client_fd < 0) rx_tail = rx_head;              /* no reader yet: drop a previous
                                                              * link's leftovers (lazy bridge) */
        lg("[btiap] ev OPENED (channel up)\n");
        {
            /* RX-path RE (2026-10-14) rank 2: in credit mode a first frame arriving with no peer
             * credit makes the stack drop the DLC ("Data received from device with no credit").
             * Seed credits now, before the phone's first frame; harmless if the stack already
             * seeded them (capped at 0xff), a safe no-op when credit FC was not negotiated. */
            BtStatus cs = P.RF_AdvanceCredit(chan, RX_INIT_CREDITS);
            lg_u32("[btiap] initial credits granted, ret=", cs);
        }
        break;
    case RFE_CLOSED:
        g_connected = 0;
        g_close_pending = 0;                                 /* D-078: our DISC (if any) completed */
        g_dlc_closes++;                                      /* OI-1: also ends a client open early */
        /* the DLC queue is destroyed with the channel: pending packets are never
         * reported on RFE_TX_DONE, so all slots return to us now */
        for (unsigned i = 0; i < TX_RING; i++) tx_ring[i].in_use = 0;
        tx_staged = 0;
        lg("[btiap] ev CLOSED (channel down)\n");
        break;
    case RFE_DATA_IND: {
        unsigned len = *(volatile uint16_t *)((uint8_t *)parms + RFP_LEN);
        const uint8_t *data = (const uint8_t *)rfp_ptr(parms);
        int tr = g_rx_trace < RX_TRACE_MAX;
        if (tr) {
            /* step trace: if btstack dies inside this event, the last line names the step */
            g_rx_trace++;
            lg("[btiap] ev DATA_IND len="); lg_dec(len);
            lg_raw(" ptr="); lg_dec((uint32_t)(uintptr_t)data); lg_raw("\n");
            if (data && len) { lg("[btiap] rx head="); lg_hex(data, len < 12 ? len : 12); lg_raw("\n"); }
        }
        if (len > RX_CHUNK) {
            /* cannot happen while maxFrameSize is RX_CHUNK; drop whole frames rather
             * than truncate -- the iAP2 link retransmits, corruption would be worse */
            g_rx_drop++;
            break;
        }
        unsigned next = (rx_head + 1) % RX_RING;
        if (next == rx_tail) {
            g_rx_drop++;
        } else {
            struct rx_slot *s = &rx_ring[rx_head];
            memcpy(s->data, data, len);
            s->len = len;                                    /* publish: len before head */
            rx_head = next;
            g_rx_pkts++;
        }
        if (tr) lg("[btiap] rx queued; credit call\n");
        BtStatus cs = P.RF_AdvanceCredit(chan, 1);           /* stock HF grants +1 per packet */
        if (tr) lg_u32("[btiap] rx credit ret=", cs);
        break;
    }
    case RFE_TX_DONE: {
        /* "Transmit Complete": parms+0xc is the BtPacket pointer the stack returns to
         * us (FACT-ARTIFACT: OBEX server/client log this event by name and hand the
         * packet at exactly this offset back to their pool). */
        uint8_t *pkt = (uint8_t *)rfp_ptr(parms);
        /* status at parms+2 is ignored: the slot is free either way (a failed packet
         * is not re-queued by the stack) */
        int freed = 0;
        for (unsigned i = 0; i < TX_RING; i++) {
            if (tx_ring[i].raw == pkt) {
                tx_ring[i].in_use = 0;
                freed = 1;
                break;
            }
        }
        if (freed) g_tx_done++;
        else g_tx_stale++;
        if (g_tx_trace < TX_TRACE_MAX) {
            g_tx_trace++;
            lg("[btiap] ev TX_DONE status="); lg_dec(*(volatile uint16_t *)((uint8_t *)parms + RFP_U16_A));
            lg_raw(freed ? " slot freed\n" : " stale\n");
        }                                   /* completion for a slot we had
                                                            * already reclaimed (CLOSED reset) */
        break;
    }
    default:
        break;                                               /* event 3 unused (stock no-op) */
    }
}

/* ---- TX: staged socket bytes -> RFCOMM frames -------------------------------------- */

/* send one chunk (<= TX_CHUNK_MAX, >= 1 byte) through a free slot; returns bytes sent */
static unsigned tx_send_chunk(const uint8_t *data, unsigned len)
{
    if (!g_connected) return 0;   /* belt-and-suspenders: never RF_SendData without an open DLC */
    int slot = -1;
    for (unsigned i = 0; i < TX_RING; i++) {
        unsigned idx = (tx_hint + i) % TX_RING;
        if (!tx_ring[idx].in_use) { slot = idx; break; }
    }
    if (slot < 0) return 0;                  /* every slot in flight; caller retries */

    uint8_t *pkt = tx_ring[slot].raw;        /* safe: the slot is ours */
    memset(pkt, 0, BTP_SIZE);
    memcpy(tx_ring[slot].buf, data, len);
    btp_set_fdata(pkt, tx_ring[slot].buf);
    *(uint16_t *)(pkt + BTP_LEN)  = (uint16_t)len;
    *(uint8_t *)(pkt + BTP_PRI)   = 7;
    tx_ring[slot].in_use = 1;                /* claimed BEFORE the call: a completion that
                                              * beats our return must find it taken */
    /* 2026-10-15 corrected pin/contract: the real RF_SendData is 0x277210(chan, pkt) and
     * returns 2 = PENDING as its ONLY accepted value (stock OBEX tests exactly r0==2).
     * The old 4-arg call reached the client-open wrapper and died at its L2CAP_Connect
     * with the constant st=17 seen in trial 13. */
    BtStatus st = P.RF_SendData(g_chan, pkt);
    if (g_tx_trace < TX_TRACE_MAX) {
        g_tx_trace++;
        lg("[btiap] tx send len="); lg_dec(len); lg_raw(" st="); lg_dec(st);
        lg_raw(" head="); lg_hex(data, len < 8 ? len : 8); lg_raw("\n");
    }
    if (st == 2) {                           /* BT_STATUS_PENDING: accepted, the stack owns
                                              * the packet until RFE_TX_DONE */
        g_tx_pkts++;
        tx_hint = (slot + 1) % TX_RING;
        return len;
    }
    tx_ring[slot].in_use = 0;                /* refused (1 = not open, 0x12 = bad parms):
                                              * not queued, slot is ours again */
    return 0;
}

/* the frame the stack accepts: 1..RF_FrameSize. The old 23-byte floor is gone (it was an
 * artifact of the mispinned wrapper). 2026-10-15 review: RF_FrameSize (0x27708c) is
 * maxFrame (chan+0xc) - 1 when the mux runs credit-based flow control (mux flag 0x80, set
 * by the PN handler 0x20abf4 -- iOS always negotiates it), and RF_SendData (0x2772e4)
 * refuses len == maxFrame with 0x12 in that mode. A refused chunk is retried at the same
 * size, so capping at maxFrame stalled TX for good on any >= maxFrame burst. maxFrame - 1
 * is accepted in both modes; every stock sender caps with RF_FrameSize the same way. */
static unsigned tx_frame_cap(void)
{
    unsigned mf = *(volatile uint16_t *)(g_chan + RFC_MAXFRAME);
    /* unset/insane -> our configured value; a PN-lowered value is honoured */
    if (mf < 2 || mf > RX_CHUNK) mf = RX_CHUNK;
    return mf - 1;
}

/* flush as many whole frames as both the staging buffer and free slots allow */
static void tx_flush_frames(void)
{
    while (tx_staged > 0) {
        unsigned take = tx_staged > TX_CHUNK_MAX ? TX_CHUNK_MAX : tx_staged;
        unsigned mf = tx_frame_cap();
        if (take > mf) take = mf;
        if (tx_send_chunk(tx_stage, take) != take) return;   /* no free slot (or refused):
                                                              * retry on the next pass */
        tx_staged -= take;
        memmove(tx_stage, tx_stage + take, tx_staged);       /* regions can overlap when a
                                                              * 4 KB stage drains slowly */
    }
}

/* bridge-idle tick: staged bytes can only exist because every slot was in flight when
 * they arrived -- retry the flush now (a TX_DONE may have freed slots since) */
static void tx_stage_idle(void)
{
    if (tx_staged) tx_flush_frames();
}

/* socket bytes enter here */
static void bridge_tx(const uint8_t *data, unsigned len)
{
    /* 2026-10-14 (trial 7, THE crash): iap2btd is a link initiator and sends the iAP2 detect
     * bytes as soon as it connects to the bridge, before any phone has opened the RFCOMM channel.
     * Forwarding those to RF_SendData on a server channel with NO open DLC crashed btstack (3
     * restarts in 15 s, broke HFP). Drop all TX until a DLC is actually open (g_connected, set on
     * RFE_OPENED); iap2btd resends detect every ~1 s, so nothing is lost once the phone connects. */
    if (!g_connected) {
        g_tx_nolink += len;
        if (g_tx_nolink_logged < 1) { g_tx_nolink_logged = 1; lg("[btiap] holding iap2btd TX until a phone opens the RFCOMM link (no DLC yet)\n"); }
        return;
    }
    while (len) {
        unsigned room = STAGE_MAX - tx_staged;
        if (room == 0) { tx_flush_frames(); room = STAGE_MAX - tx_staged; }
        if (room == 0) { g_tx_drop++; break; }   /* frames stuck: all slots in flight */
        unsigned take = len > room ? room : len;
        memcpy(tx_stage + tx_staged, data, take);
        tx_staged += take;
        data += take; len -= take;
        tx_flush_frames();
    }
}

/* D-078: once a second from the rx pump - while the close request exists, close an open iAP2 DLC (bare call, the
 * wrapper locks the stack itself, exactly like RF_SendData); at most BTIAP_CLOSE_MAX per request */
static void btiap_close_tick(void)
{
    int fd = open(BTIAP_CLOSE_REQ, 0);
    int req = fd >= 0;
    if (fd >= 0) close(fd);
    if (!req) {
        if (g_close_seen) lg("[btiap] close request cleared (session over): the phone may reconnect iAP2\n");
        g_close_seen = 0;
        g_close_calls = 0;
        return;
    }
    if (!g_close_seen) {
        g_close_seen = 1;
        lg("[btiap] close request: the phone moved iAP2 into the CarPlay session\n");
    }
    if (!g_connected || g_close_pending || !P.RF_CloseChannel) return;
    if (g_close_calls >= BTIAP_CLOSE_MAX) return;
    BtStatus st = P.RF_CloseChannel(g_chan);
    g_close_calls++;
    if (st == 2) g_close_pending = 1;
    lg_u32("[btiap] RF_CloseChannel(iAP2 DLC) st=", st);
}

/* ---- OI-1 (2026-10-27): the accessory-initiated iAP2 connect. On a car-initiated ACL iOS
 * never opens iAP2 itself (trial 37), and the MFi reconnect rule makes reconnection the
 * ACCESSORY's job: page the known phone, SDP-query its iAP2 client record (…cafe) and open
 * the RFCOMM client channel. Everything here replicates the stock HFP/SIM connect-out chain
 * pin-for-pin (evidence and contracts: research/notes/2026-10-27_WCAR_OI1_CONNECT_OUT_RE.md,
 * pins in btiap_syms.h above):
 *   CMGR_RegisterHandler once at init (our 0x7c-byte handler, memset by the call itself);
 *   per request: CMGR_CreateDataLink(handler, bdaddr) -- 0 = ACL already up, 2 = paging
 *   (event 1 + status 0 continues); SDP_Query(type-6 token, …cafe uuid128 pattern); on event
 *   0x46 SDP_ParseAttributes{attrib 4, selector 3} -> the phone's server channel (0x18 =
 *   continuation, re-query like stock); RF_OpenChannel(remDev, channel, g_chan, 7).
 * The DLC then lands on g_chan and RFE_OPENED sets g_connected: the existing bridge, credits
 * and the D-078 close work unchanged on a client DLC (stock HF uses one channel object for
 * both roles the same way).
 *
 * Gates: hash gate + BTIAP_ACTIVATE as always, PLUS BTIAP_CONNECT=1 (the wrapper sets it only
 * when install.sh created the marker -- the W2_BTCLOSE pattern) and the one-shot request file
 * /dev/shmem/wcar_btconnect.req (one line, 12 hex chars, BD_ADDR display order AABBCCDDEEFF;
 * consumed by unlink on accept). Without any of these the tick never calls a pin.
 *
 * Stack-thread discipline: the CMGR callback only publishes a sequence counter and the
 * event/status words. The SDP callback ALSO parses (D-089, trial 39): the answer is a pointer
 * into the received packet (token+0x30/+0x34), valid only while the callback runs, so it calls
 * SDP_ParseAttributes there exactly like HF/SIM and keeps the result plus a copy of the raw
 * answer; parsing a second later on the tick read a reused buffer ("not found" 3 times). Every
 * other pinned call happens on the rx-pump thread, at most 1 s after the event (stock calls
 * SDP_Query inside its CMGR callback; waiting for our tick is the conservative deviation -- CMGR
 * holds the ACL meanwhile). ------------------------------------------------------------- */
#ifndef BTIAP_CONNECT_REQ
#define BTIAP_CONNECT_REQ "/dev/shmem/wcar_btconnect.req"
#endif
#define CO_TIMEOUT_TICKS 20        /* 1 Hz ticks per wait state: 20 s page / query / open */
#define CO_MAX_CONT     5          /* SDP continuation rounds before giving up            */
enum { CO_IDLE = 0, CO_ACL_WAIT, CO_QUERY_WAIT, CO_OPEN_WAIT, CO_DONE };
static uint8_t g_cmgr[CMGR_HANDLER_SIZE] __attribute__((aligned(8)));
static uint8_t g_sdp_token[SDP_TOKEN_SIZE] __attribute__((aligned(8)));
static volatile int g_cmgr_registered;
static volatile int g_connect_env;                    /* BTIAP_CONNECT=1 (install.sh arm) */
static int g_co_state = CO_IDLE;
static unsigned g_co_ticks, g_co_conts;
static uint8_t g_co_addr[6];                         /* HCI order (LSB first)            */
/* the …cafe query: seq{ uuid128 iAP2-device service } 00 64(=maxByteCount 100)
 * seq{ attrId 4 (ProtocolDescriptorList), attrId 9 } 00 -- same shape as the stock HF
 * pattern at 0x2b2f98. The UUID is the big-endian SDP order of sdp_record.h
 * IAP2_ACCESSORY_UUID128 with the last byte fe (…cafe = the phone's iAP2 client service).
 * token+0x14 = bytes through the attr-sequence end = 19 + 2 + 8 = 29, the trailing 00 NOT
 * counted: the SDP client sends exactly token+0x14 pattern bytes and appends its own
 * continuation state from token+0x1c (ParameterLength = +0x14 + +0x2d, 0x1cfab4..0x1cfb28),
 * as HF counts 27 of its 28 bytes and SIM 18. Counting the 00 would send one stray byte
 * after the continuation state. */
static const uint8_t g_cafe_pattern[30] = {
    0x35,0x11,0x1c, 0x00,0x00,0x00,0x00,0xde,0xca,0xfa,0xde,0xde,0xca,0xde,0xaf,0xde,0xca,0xca,0xfe,
    0x00,
    0x64,
    0x35,0x06, 0x09,0x00,0x04, 0x09,0x00,0x09,
    0x00
};
#define CO_PATTERN_LEN 29

/* published by the stack-thread callbacks, consumed here */
static volatile unsigned g_cmgr_seq, g_cmgr_evt, g_cmgr_sts;
static volatile unsigned g_sdp_seq, g_sdp_evt;
/* the token is queued inside the SDP client from a PENDING SDP_Query until its callback:
 * never rebuild (memset) it in between, or the client's queue node is overwritten */
static volatile int g_sdp_busy;
/* the event counts seen when the current wait started: an event from an earlier request (a
 * late SDP timeout, the CMGR link-down after a DONE) must not end the next request's wait */
static unsigned g_co_cmgr_seen, g_co_sdp_seen, g_co_closes_seen;

/* D-089: what the SDP callback took from the answer while it was valid */
#define CO_RAW_MAX 256
static volatile unsigned g_sdp_pst, g_sdp_count, g_sdp_vlen, g_sdp_rsplen, g_sdp_rawlen;
static uint8_t g_sdp_val[8];                         /* the parsed value (the channel byte) */
static uint8_t g_sdp_raw[CO_RAW_MAX];                /* the answer's first bytes, for the log */

static void cmgr_event_cb(void *handler, unsigned evt, BtStatus sts)   /* stack thread */
{
    (void)handler;
    g_cmgr_evt = evt; g_cmgr_sts = sts; g_cmgr_seq++;
}

static void *sdpt_get_ptr(unsigned off);
static void sdp_query_cb(void *ev)                                     /* stack thread */
{
    /* BtEvent: eType at +0 (the token pointer at +8 is our own static token) */
    unsigned e = *(volatile unsigned char *)ev;
    if (e == SDE_QUERY_RSP) {
        /* the answer is valid only now: copy its first bytes, then parse {attrib 4, selector 3}
         * here, as HF 0x2472b4 / SIM 0x24b6c8 do (the parser locks the stack itself; the lock is
         * recursive and stock calls it from this same callback) */
        const uint8_t *rsp = (const uint8_t *)sdpt_get_ptr(SDPT_RSP);
        unsigned rl = *(volatile uint16_t *)(g_sdp_token + SDPT_RSPLEN);
        unsigned n = rsp ? (rl < CO_RAW_MAX ? rl : CO_RAW_MAX) : 0;
        for (unsigned i = 0; i < n; i++) g_sdp_raw[i] = rsp[i];
        g_sdp_rsplen = rl;
        g_sdp_rawlen = n;
        *(uint16_t *)(g_sdp_token + SDPT_ATTRIB) = 4;    /* HF 0x24700c / SIM 0x24b5bc set the same */
        *(uint16_t *)(g_sdp_token + SDPT_INDEX) = 3;     /* the RFCOMM channel byte selector       */
        BtStatus st = P.SDP_ParseAttributes(g_sdp_token);
        *(uint8_t *)(g_sdp_token + SDPT_PMODE) = st == 0x18 ? 2 : 0;   /* SIM 0x24b674 / 0x24b5ac */
        g_sdp_pst = st;
        g_sdp_count = g_sdp_vlen = 0;
        if (st == 0) {
            unsigned vl = *(volatile uint16_t *)(g_sdp_token + SDPT_LEN);
            const uint8_t *v = (const uint8_t *)sdpt_get_ptr(SDPT_VALUE);
            g_sdp_count = *(volatile uint16_t *)(g_sdp_token + SDPT_COUNT);
            g_sdp_vlen = vl;
            for (unsigned i = 0; v && i < vl && i < sizeof g_sdp_val; i++) g_sdp_val[i] = v[i];
        }
    }
    g_sdp_evt = e;
    __sync_synchronize();                            /* the results above before the seq the tick reads */
    g_sdp_busy = 0;
    g_sdp_seq++;
}

/* token pointer fields at the TARGET's 4-byte width (same host-registry trick as BTP_DATA) */
#ifdef BTIAP_HOST_TEST
static void *sdpt_reg[16];
unsigned btiap_sdpt_regraw(const void *p);            /* test hook: handle for a pointer */
unsigned btiap_sdpt_regraw(const void *p)
{
    for (unsigned i = 0; i < 16; i++)
        if (sdpt_reg[i] == p) return i + 1;
    for (unsigned i = 0; i < 16; i++)
        if (!sdpt_reg[i]) { sdpt_reg[i] = (void *)p; return i + 1; }
    return 0;
}
static void sdpt_set_ptr(unsigned off, const void *p)
{ *(uint32_t *)(g_sdp_token + off) = btiap_sdpt_regraw(p); }
static void *sdpt_get_ptr(unsigned off)
{
    uint32_t h = *(volatile uint32_t *)(g_sdp_token + off);
    return h && h <= 16 ? sdpt_reg[h - 1] : 0;
}
#else
static void sdpt_set_ptr(unsigned off, const void *p)
{ *(uint8_t **)(g_sdp_token + off) = (uint8_t *)p; }
static void *sdpt_get_ptr(unsigned off)
{ return *(void *volatile *)(g_sdp_token + off); }
#endif

static void co_fail(const char *why)
{
    lg2("[btiap] connect_out aborted: ", why);
    lg_raw(" (state/step logged above)\n");
    g_co_state = CO_IDLE;
}

/* issue SDP_Query for the phone's …cafe record (fresh or continuation) */
static void co_query(uint8_t cont)
{
    void *rm = P.CMGR_GetRemoteDevice(g_cmgr);
    if (!rm) { co_fail("no remote device"); return; }
    if (g_sdp_busy) { co_fail("the previous SDP query is still pending"); return; }
    if (!cont) {                                     /* fresh: (re)build the token */
        memset(g_sdp_token, 0, SDP_TOKEN_SIZE);
        sdpt_set_ptr(SDPT_RMDEV, rm);
        *(uint8_t *)(g_sdp_token + SDPT_TYPE) = 6;   /* service+attribute search (HF shape) */
        sdpt_set_ptr(SDPT_PATTERN, g_cafe_pattern);
        *(uint16_t *)(g_sdp_token + SDPT_PATLEN) = CO_PATTERN_LEN;
        sdpt_set_ptr(SDPT_CB, (const void *)sdp_query_cb);
        g_co_conts = 0;
    }
    g_co_sdp_seen = g_sdp_seq;
    g_sdp_busy = 1;                                  /* before the call: the callback clears it */
    BtStatus st = P.SDP_Query(g_sdp_token, cont);
    lg2(cont ? "[btiap] SDP_Query continuation " : "[btiap] SDP_Query(…cafe) ", "st=");
    lg_dec(st); lg_raw("\n");
    if (st == 2 || st == 1) {                        /* PENDING / already queued: wait */
        g_co_state = CO_QUERY_WAIT;
        g_co_ticks = 0;
    } else {
        g_sdp_busy = 0;                              /* refused: never queued */
        co_fail("SDP_Query refused");
    }
}

/* event 0x46 arrived: the SDP callback already parsed attr 4 (ProtocolDescriptorList) while the
 * answer was valid; log it and open the client DLC. Returns 1 when the state machine advanced
 * (stays busy), 0 when it went idle. */
static int co_parse_and_open(void)
{
    BtStatus st = g_sdp_pst;
    lg("[btiap] sdp answer "); lg_dec(g_sdp_rsplen); lg_raw(" bytes");
    if (g_sdp_rawlen) { lg_raw(": "); lg_hex(g_sdp_raw, g_sdp_rawlen); }
    if (g_sdp_rawlen < g_sdp_rsplen) lg_raw(" ...");
    lg_raw("\n");
    lg_u32("[btiap] SDP_ParseAttributes (in the callback) st=", st);
    if (st == 0x18) {                                /* continuation state: query again */
        if (++g_co_conts >= CO_MAX_CONT) { co_fail("too many SDP continuations"); return 0; }
        co_query(1);
        return 1;
    }
    if (st != 0) { co_fail("…cafe record not found in the answer above (is CarPlay enabled on the phone?)"); return 0; }
    unsigned count = g_sdp_count;
    unsigned len   = g_sdp_vlen;
    if (count != 1 || len != 1) {
        /* the phone's PDL is not the expected seq{L2CAP}{RFCOMM u8}: log it raw, never guess */
        lg2("[btiap] unexpected …cafe PDL: count=", "");
        lg_dec(count); lg_raw(" len="); lg_dec(len);
        if (len && len <= sizeof g_sdp_val) { lg_raw(" value="); lg_hex(g_sdp_val, len); }
        lg_raw("\n");
        co_fail("PDL shape not the stock channel form");
        return 0;
    }
    uint8_t channel = g_sdp_val[0];
    void *rm = P.CMGR_GetRemoteDevice(g_cmgr);
    if (!rm) { co_fail("no remote device"); return 0; }
    lg("[btiap] phone …cafe RFCOMM channel ");
    lg_dec(channel); lg_raw(" -> opening the client DLC\n");
    g_co_closes_seen = g_dlc_closes;
    BtStatus ost = P.RF_OpenChannel(rm, channel, g_chan, 7);   /* stock: credits 7 (HF+SIM) */
    lg_u32("[btiap] RF_OpenChannel st=", ost);
    if (ost == 2) {
        g_co_state = CO_OPEN_WAIT;                   /* RFE_OPENED on g_chan finishes it */
        g_co_ticks = 0;
    } else {
        co_fail("RF_OpenChannel refused");
    }
    return 1;
}

static int co_hex4(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* one-line request file -> 6 BD_ADDR bytes in HCI order (LSB first). display order on the
 * line (AABBCCDDEEFF), the same order the local address is logged and the DSI data carries. */
static int co_read_request(uint8_t hci[6])
{
    int fd = open(BTIAP_CONNECT_REQ, 0 /* O_RDONLY */);
    if (fd < 0) return 0;
    char line[13];
    long n = read(fd, line, 12);
    close(fd);
    (void)unlink(BTIAP_CONNECT_REQ);                 /* one shot per write */
    if (n != 12) { lg_u32("[btiap] connect_out request too short: ", (uint32_t)(n < 0 ? 0 : n)); return 0; }
    uint8_t disp[6];
    for (int i = 0; i < 6; i++) {
        int hi = co_hex4(line[2*i]), lo = co_hex4(line[2*i + 1]);
        if (hi < 0 || lo < 0) { lg("[btiap] connect_out request is not 12 hex digits\n"); return 0; }
        disp[i] = (uint8_t)((hi << 4) | lo);
    }
    for (int i = 0; i < 6; i++) hci[i] = disp[5 - i];
    return 1;
}

/* 1 Hz from the rx pump, next to btiap_close_tick */
static void btiap_connect_tick(void)
{
    if (!g_registered) return;
    switch (g_co_state) {
    case CO_IDLE:
        if (!g_cmgr_registered || !g_connect_env) return;
        if (g_connected || g_close_seen) {
            /* a live iAP2 link, or the D-078 close request (iAP2 moved into the CarPlay session):
             * nothing to open. Drop the request now -- kept, it would reopen Bluetooth iAP2 the
             * moment the D-078 close takes the link down. */
            int fd = open(BTIAP_CONNECT_REQ, 0);
            if (fd < 0) return;
            close(fd);
            (void)unlink(BTIAP_CONNECT_REQ);
            lg(g_connected ? "[btiap] connect_out: request dropped (an iAP2 link is already up)\n"
                           : "[btiap] connect_out: request dropped (close request: iAP2 is in the CarPlay session)\n");
            return;
        }
        if (!co_read_request(g_co_addr)) return;
        lg("[btiap] connect_out: request for the paired phone\n");
        g_co_cmgr_seen = g_cmgr_seq;                 /* only an event after this call counts */
        BtStatus st = P.CMGR_CreateDataLink(g_cmgr, g_co_addr);
        lg_u32("[btiap] CMGR_CreateDataLink st=", st);
        if (st == 0) co_query(0);                    /* ACL already up (the usual case)  */
        else if (st == 2) { g_co_state = CO_ACL_WAIT; g_co_ticks = 0; }
        else co_fail("CMGR_CreateDataLink refused");
        break;
    case CO_ACL_WAIT:
        if (g_cmgr_seq != g_co_cmgr_seen) {
            g_co_cmgr_seen = g_cmgr_seq;
            lg("[btiap] cmgr event ");
            lg_dec(g_cmgr_evt); lg_raw(" status "); lg_dec(g_cmgr_sts); lg_raw("\n");
            if (g_cmgr_evt == CMGR_EVENT_DATA_LINK_CON && g_cmgr_sts == 0) co_query(0);
            else co_fail("ACL did not come up");
        } else if (++g_co_ticks > CO_TIMEOUT_TICKS) {
            co_fail("ACL wait timeout");
        }
        break;
    case CO_QUERY_WAIT:
        if (g_sdp_seq != g_co_sdp_seen) {
            g_co_sdp_seen = g_sdp_seq;
            lg_u32("[btiap] sdp event ", g_sdp_evt);
            if (g_sdp_evt == SDE_QUERY_RSP) { if (!co_parse_and_open()) return; }
            else co_fail("SDP query error/timeout");
        } else if (++g_co_ticks > CO_TIMEOUT_TICKS) {
            co_fail("SDP wait timeout");             /* g_sdp_busy stays set until the callback */
        }
        break;
    case CO_OPEN_WAIT:
        if (g_connected) {
            lg("[btiap] connect_out: iAP2 client DLC is up (…cafe open)\n");
            g_co_state = CO_DONE;
        } else if (g_dlc_closes != g_co_closes_seen) {
            co_fail("the phone refused or dropped the RFCOMM open (ev CLOSED)");
        } else if (++g_co_ticks > CO_TIMEOUT_TICKS) {
            co_fail("RFCOMM open timeout");
        }
        break;
    default:                                         /* CO_DONE: until the link closes */
        if (!g_connected) {
            lg("[btiap] connect_out: the iAP2 link closed; ready for the next request\n");
            g_co_state = CO_IDLE;
        }
        break;
    }
}

/* ---- rx pump: ring -> client socket (blocking writes are fine on our thread) ------- */
static void btiap_disc_tick(unsigned *ticks);               /* D-041 discoverable re-assert */
static void *rx_pump(void *arg)
{
    (void)arg;
    unsigned disc_ticks = 0;
    long hb_last = now_ms_(), close_last = hb_last;
    for (;;) {
        btiap_disc_tick(&disc_ticks);
        long hb_now = now_ms_();
        if (hb_now - close_last >= 1000 || hb_now < close_last) {   /* D-078 close request, 1 Hz */
            close_last = hb_now;
            if (g_registered) {
                btiap_close_tick();
                btiap_connect_tick();                   /* OI-1 connect_out, same 1 Hz cadence */
            }
        }
        if (hb_now - hb_last >= 10000) {                     /* trial 11: 10 s heartbeat */
            hb_last = hb_now;
            lg("[btiap] hb link="); lg_dec((uint32_t)g_connected);
            lg_raw(" client="); lg_dec(g_client_fd >= 0);
            lg_raw(" rx="); lg_dec(g_rx_pkts); lg_raw(" rxdrop="); lg_dec(g_rx_drop);
            lg_raw(" tx="); lg_dec(g_tx_pkts); lg_raw(" txdone="); lg_dec(g_tx_done);
            lg_raw(" txdrop="); lg_dec(g_tx_drop); lg_raw(" nolink="); lg_dec(g_tx_nolink);
            lg_raw(" disc="); lg_dec(g_disc_asserts); lg_raw("\n");
        }
        int fd = g_client_fd;
        if (fd < 0 || rx_tail == rx_head) { usleep(10000); continue; }
        struct rx_slot *s = &rx_ring[rx_tail];
        unsigned len = s->len;
        long w = write(fd, s->data, len);
        if (w < 0 && fd == g_client_fd) {
            /* buffer full: keep the slot, retry after a pause */
            usleep(50000);
            continue;
        }
        rx_tail = (rx_tail + 1) % RX_RING;
    }
    return 0;
}

/* ---- the car's own Bluetooth address (trial-4 finding: /var/bdaddr is absent on this
 * unit, so install.sh cannot learn it from a file). Read-only copy of bt+0x1b4c (HCI
 * order, see BT_BDADDR_OFF), logged in display order as
 *   "[btiap] local BD_ADDR AA:BB:CC:DD:EE:FF ..."
 * install.sh greps that line to fill the Apple IE TLV 6, the iap2.cfg [bluetooth] MAC and
 * iap2btd --btmac. Returns 1 when a usable address was logged. ---------------------- */
static int fmt_bdaddr(const uint8_t hci[6], char out[18])
{
    static const char hx[] = "0123456789ABCDEF";
    int any_set = 0, any_clear = 0;
    for (int i = 0; i < 6; i++) {
        uint8_t b = hci[5 - i];                              /* LSB first -> display order */
        out[3 * i]     = hx[b >> 4];
        out[3 * i + 1] = hx[b & 15];
        out[3 * i + 2] = (i < 5) ? ':' : 0;
        if (b) any_set = 1;
        if (b != 0xff) any_clear = 1;
    }
    return any_set && any_clear;                             /* reject all-zero / all-FF */
}

#ifndef BDADDR_TRIES
#define BDADDR_TRIES 10                                      /* valid at readiness; allow 5 s */
#endif
static int log_local_bdaddr(void)
{
    char a[18];
    uint8_t snap[6];
    for (int tries = 0; tries < BDADDR_TRIES; tries++) {
        for (int i = 0; i < 6; i++) snap[i] = ((volatile uint8_t *)bt)[BT_BDADDR_OFF + i];
        if (fmt_bdaddr(snap, a)) {
            lg2("[btiap] local BD_ADDR ", a);
            /* the Marvell factory default would mean btstack is about to randomise it
             * (it writes /var/bdaddr then); the address would change at the next start */
            if (snap[0] == 0x02 && snap[1] == 0xFE && snap[2] == 0x02 &&
                snap[3] == 0x43 && snap[4] == 0x50 && snap[5] == 0x00)
                lg(" WARNING Marvell default address");
            lg(" (bt+0x1b4c, HCI order reversed)\n");
            return 1;
        }
        usleep(500000);
    }
    lg("[btiap] local BD_ADDR unavailable (bt+0x1b4c all-zero/all-FF after readiness)\n");
    return 0;
}

/* ---- the car's Bluetooth name (what the iPhone lists; the iAP2 identification Name should
 * equal it). Copied under the stack lock from the pointer ME_SetLocalDeviceName stored
 * (BT_NAME_PTR_OFF/BT_NAME_LEN_OFF), logged once as "[btiap] local name: <name>" with
 * control bytes replaced by '?'. The stock bluetooth service may set it some seconds after
 * the radio is ready, so this polls (on our worker thread, never the stack thread). ---- */
#ifdef BTIAP_HOST_TEST
static const uint8_t *host_name_reg[4];
#endif
static char g_local_name[249];     /* captured Bluetooth name (= iAP2 identification Name) */
static unsigned g_local_name_len;  /* for the EIR advertisement (F2) */

/* Build the Extended Inquiry Response the iPhone needs to recognise a wireless-CarPlay accessory
 * BEFORE pairing (F2, 2026-10-14 spec research/notes/2026-10-14_WCAR_F2_BT_TRIGGER_SPEC.md):
 *   AD1  complete 128-bit service UUID list (type 0x07) = the iAP2 accessory UUID …caff,
 *        LITTLE-ENDIAN (the SDP UUID reversed; single source of truth = IAP2_ACCESSORY_UUID128)
 *   AD2  complete local name (type 0x09) = the Bluetooth name, which must equal the iAP2 Name
 *   AD3  TX power level (type 0x0A), one nominal octet (the controller's real value is not read back)
 * Writes into a 240-byte buffer (the HCI Write_Extended_Inquiry_Response field; the FEC octet is a
 * separate ME_SetExtInquiryRsp argument). Returns the used length. Pure -> staging_test case 16. */
#define BTIAP_EIR_LEN 240
__attribute__((unused)) static unsigned btiap_build_eir(const char *name, unsigned namelen, uint8_t *out, unsigned cap)
{
    if (cap < BTIAP_EIR_LEN) return 0;
    memset(out, 0, cap);
    unsigned o = 0;
    out[o++] = 0x11; out[o++] = 0x07;                          /* 1 + 16 */
    for (int i = 0; i < 16; i++) out[o++] = IAP2_ACCESSORY_UUID128[15 - i];   /* big-endian -> LE */
    if (namelen > (unsigned)(BTIAP_EIR_LEN - o - 2 - 3)) namelen = BTIAP_EIR_LEN - o - 2 - 3;
    if (namelen) {
        out[o++] = (uint8_t)(1 + namelen); out[o++] = 0x09;
        for (unsigned i = 0; i < namelen; i++) out[o++] = (uint8_t)name[i];
    }
    out[o++] = 0x02; out[o++] = 0x0A; out[o++] = 0x04;         /* nominal +4 dBm */
    return o;
}

/* our advertisement, kept so the rx-pump thread can re-assert it against the stock EIR regen */
static uint8_t g_eir[BTIAP_EIR_LEN];
static unsigned g_eir_len;
static volatile int g_eir_ready;

/* set the HCI Scan Enable (discoverable + connectable); replicates MeHandleAccessModeOp's own
 * send (stage bt+0x153, MeSendHciCommand(0x0c1a,1)) but with the discoverable bit the stock never
 * sets. Under the stack lock, as the stock does. */
static void btiap_set_scan(uint8_t scan)
{
    if (!P.MeSendHciCommand) return;
    if (P.OSAPI_lockStack) P.OSAPI_lockStack();
    bt[BT_HCI_PARAM_OFF] = scan;
    (void)P.MeSendHciCommand(HCI_WRITE_SCAN_ENABLE, 1);
    if (P.OSAPI_unlockStack) P.OSAPI_unlockStack();
}

/* set the Extended Inquiry Response to our 240-byte buffer; replicates the stock ME EIR send at
 * 0x1d5b00 (FEC at bt+0x153, 240 bytes at bt+0x154, MeSendHciCommand(0x0c52,0xf1)) with our bytes. */
__attribute__((unused)) static void btiap_set_eir(const uint8_t *eir240)
{
    if (!P.MeSendHciCommand) return;
    if (P.OSAPI_lockStack) P.OSAPI_lockStack();
    bt[BT_HCI_PARAM_OFF] = 0;                                  /* FEC not required */
    memcpy(bt + BT_HCI_PARAM_OFF + 1, eir240, BTIAP_EIR_LEN);  /* 240 EIR bytes at bt+0x154 */
    (void)P.MeSendHciCommand(HCI_WRITE_EIR, 0xf1);
    if (P.OSAPI_unlockStack) P.OSAPI_unlockStack();
}

/* read-only capture of the live EIR (*(bt+0x144)+0xd, 240 bytes): logs the first bytes and whether
 * the iAP2 …caff UUID (little-endian FF CA CA DE …) is already advertised. Zero crash risk; this
 * answers on the next trial whether the stock regen emits the 128-bit UUID (B5). */
static void btiap_log_eir(const char *tag)
{
#ifndef BTIAP_HOST_TEST
    uint8_t buf[48];
    int have = 0;
    const uint8_t *src;
    if (P.OSAPI_lockStack) P.OSAPI_lockStack();
    src = *(const uint8_t *const volatile *)(bt + BT_EIR_SRC_PTR_OFF);
    if (src) { for (int i = 0; i < 48; i++) buf[i] = src[0xd + i]; have = 1; }
    if (P.OSAPI_unlockStack) P.OSAPI_unlockStack();
    if (!have) { lg2("[btiap] EIR ", tag); lg(": source not available\n"); return; }
    int caff = 0;
    for (int i = 0; i + 4 <= 48; i++)
        if (buf[i] == 0xFF && buf[i+1] == 0xCA && buf[i+2] == 0xCA && buf[i+3] == 0xDE) { caff = 1; break; }
    lg2("[btiap] EIR ", tag);
    lg(caff ? ": iAP2 UUID (…caff) PRESENT; first48=" : ": iAP2 UUID absent; first48=");
    for (int i = 0; i < 48; i++) {
        static const char hx[] = "0123456789abcdef";
        char b[3]; b[0] = hx[buf[i] >> 4]; b[1] = hx[buf[i] & 15]; b[2] = 0; lg(b);
    }
    lg("\n");
#else
    (void)tag;
#endif
}

/* advertise CarPlay (EIR) + go discoverable, from the built g_eir; used at bring-up and re-asserted */
__attribute__((unused)) static void btiap_assert_adv(void)
{
    if (g_eir_ready && g_eir_len) btiap_set_eir(g_eir);
    btiap_set_scan(BT_SCAN_DISC_CONN);
}

/* D-041 (trial 10): discoverable, scan only. The stock accessible-mode job only ever asserts page
 * scan (0x02), so the unit never answers inquiries even with the owner's "Visible" setting on
 * (trials 5 + 9: the car never appeared in the phone's Bluetooth list). Trial 9 showed btstack is
 * stable without iap2btd, and the trial 6-8 crash loop follows iap2btd, not this call. When
 * install.sh arms it (W2_BTDISC=1 -> BTIAP_DISC_MARKER), assert inquiry+page scan (0x03) at
 * bring-up and re-assert it every ~5 s (the stock job drops the inquiry bit on its own events)
 * until a phone opens the iAP2 link. No EIR injection: the stock EIR already carries …caff. */
#ifndef BTIAP_DISC_MARKER
#define BTIAP_DISC_MARKER "/dev/shmem/btiap.discoverable"
#endif
#define DISC_REASSERT_TICKS 500                              /* rx-pump ticks of 10 ms = ~5 s */
#define DISC_LOG_EVERY      12                               /* one log line per ~1 min */
static volatile int g_disc;
static unsigned g_disc_asserts;

static int btiap_disc_armed(void)
{
    int fd = open(BTIAP_DISC_MARKER, 0 /* O_RDONLY */);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

static void btiap_disc_assert(void)
{
    btiap_set_scan(BT_SCAN_DISC_CONN);
    g_disc_asserts++;
    if (g_disc_asserts % DISC_LOG_EVERY == 0) lg_u32("[btiap] discoverable re-asserted, count ", g_disc_asserts);
}

/* called once per rx-pump tick: re-assert while armed and no iAP2 link is open */
static void btiap_disc_tick(unsigned *ticks)
{
    if (!g_disc || g_connected) { *ticks = 0; return; }
    if (++*ticks < DISC_REASSERT_TICKS) return;
    *ticks = 0;
    btiap_disc_assert();
}

#ifndef BTNAME_TRIES
#define BTNAME_TRIES 60                                      /* 1 s apart */
#endif
static int log_local_name(void)
{
    static char nm[256];
    for (int tries = 0; tries < BTNAME_TRIES; tries++) {
        unsigned len = 0;
        if (P.OSAPI_lockStack) P.OSAPI_lockStack();
#ifdef BTIAP_HOST_TEST
        /* the target pointer is 4 bytes (the length byte follows at +4); the 64-bit host
         * keeps a 32-bit handle there instead, as for BtPacket fData */
        uint32_t h; memcpy(&h, bt + BT_NAME_PTR_OFF, sizeof h);
        const uint8_t *src = (h && h <= 4) ? host_name_reg[h - 1] : 0;
#else
        const uint8_t *src = *(const uint8_t *const volatile *)(bt + BT_NAME_PTR_OFF);
#endif
        len = ((volatile uint8_t *)bt)[BT_NAME_LEN_OFF];
        if (src && len) {
            if (len > 248) len = 248;
            for (unsigned i = 0; i < len; i++) nm[i] = (char)src[i];
        } else len = 0;
        if (P.OSAPI_unlockStack) P.OSAPI_unlockStack();
        while (len && nm[len - 1] == 0) len--;               /* the stored length includes the NUL */
        if (len) {
            for (unsigned i = 0; i < len; i++) {
                unsigned char c = (unsigned char)nm[i];
                if (c < 0x20 || c == 0x7f) nm[i] = '?';      /* one log line, shell-safe to read */
            }
            nm[len] = 0;
            for (unsigned i = 0; i <= len && i < sizeof g_local_name; i++) g_local_name[i] = nm[i];
            g_local_name_len = len < sizeof g_local_name ? len : sizeof g_local_name - 1;
            lg2("[btiap] local name: ", nm);
            lg("\n");
            return 1;
        }
        usleep(1000000);
    }
    lg("[btiap] local name not set within the poll window\n");
    return 0;
}

/* bind + listen the AF_LOCAL bridge on an already-created socket fd; 0 = listening, -1 = failed.
 * 2026-10-14 (trial-5 F1): bind EXACTLY ONCE on success. The earlier inline form ran the fallback
 * bind() UNCONDITIONALLY, so when the first bind succeeded the socket was bound a second time and
 * the already-bound AF_UNIX socket returned an error -> the working bridge was torn down (btiap.log
 * "bind/listen failed" while install.sh's -S test still saw the node the first bind had created).
 * Only retry the alternate sockaddr_un layout when the first bind actually failed. Factored out so
 * the host test can exercise the call counts (staging_test case 15). */
static int btiap_bridge_bind(int fd)
{
    struct btiap_sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.family = BTIAP_AF_LOCAL;
    for (int i = 0; i < 104 && BTIAP_BRIDGE_SOCKET[i]; i++) sa.path[i] = BTIAP_BRIDGE_SOCKET[i];
    { size_t pl = 0; while (pl < 104 && sa.path[pl]) pl++; sa.len = (uint8_t)(2 + pl); }
    int bound = (bind(fd, &sa, sizeof sa) == 0);
    if (!bound) {
        /* Layout insurance (O6): QNX 6.5 sockaddr_un is believed to be the BSD form
         * ({len, family, path}, as assumed above); if bind refuses it, retry with the
         * no-length-byte form ({family u16, path}) before declaring the bridge down. */
        memset(&sa, 0, sizeof sa);
        *(uint16_t *)&sa.len = BTIAP_AF_LOCAL;             /* family u16 at offset 0 */
        for (int i = 0; i < 102 && BTIAP_BRIDGE_SOCKET[i]; i++) sa.path[i + 2] = BTIAP_BRIDGE_SOCKET[i];
        lg("[btiap] bind retry with no-length sockaddr_un layout\n");
        bound = (bind(fd, &sa, sizeof sa) == 0);
    }
    return (bound && listen(fd, 1) == 0) ? 0 : -1;
}

/* ---- worker thread: readiness, registration, bridge listener, client TX ------------ */
/* 1 = readable, 0 = timeout, -1 = error. fd numbers >= 256 do not fit the 32-byte fd set:
 * report readable so the caller falls back to a blocking call (only the idle timer is lost). */
static int wait_readable(int fd, unsigned ms)
{
    if (fd >= 256) return 1;
    /* fd_set is scanned 32-bit word-wise by the unit's select(); on strict-alignment QNX/ARM a
     * byte-aligned buffer here (sp+2) faults with SIGBUS/BUS_ADRALN inside select (trial-12 core:
     * libc select+0x108 ldr on si_addr 2-mod-4). Force >=4-byte alignment. */
    unsigned char fds_r[32] __attribute__((aligned(8)));
    memset(fds_r, 0, sizeof fds_r);
    fds_r[fd / 8] |= (unsigned char)(1u << (fd % 8));
    struct { unsigned long sec; unsigned long usec; } tv;
    tv.sec = ms / 1000; tv.usec = (ms % 1000) * 1000;
    int r = select(fd + 1, (void *)fds_r, 0, 0, (void *)&tv);
    return r < 0 ? -1 : (r > 0 ? 1 : 0);
}

static void *worker(void *arg)
{
    (void)arg;
    int ready = 0;
    for (int i = 0; i < 600 && !ready; i++) {                /* up to 10 min */
        if (bt[BT_READY_OFF] == 1) ready = 1;
        else usleep(1000000);
    }
    if (!ready) { lg("[btiap] stack never became ready; staying inert\n"); return 0; }
    (void)log_local_bdaddr();                                /* before registration: install.sh
                                                              * waits for this line */
    lg("[btiap] stack ready; registering iAP2 service\n");

    /* RfChannel construction, mirroring the stock ESO setup at 0x2463c8: zeroed
     * channel, callback at +8, scn=0 auto. maxFrameSize is OUR choice (stock uses
     * 0x13ab); RX_CHUNK (1000) is used instead so a negotiated frame can never
     * exceed an RX ring slot, and TX stays within the iAP2 ~1000-byte BT guidance. */
    memset(g_chan, 0, RFC_SIZE);
    *(void **)(g_chan + RFC_CALLBACK) = (void *)iap_rf_event;
    *(uint16_t *)(g_chan + RFC_MAXFRAME) = RX_CHUNK;

    BtStatus st = 1;
    for (int attempt = 0; attempt < 24 && st != 0; attempt++) {
        g_scn = 0;
        st = P.RF_RegisterServerChannel(g_chan, &g_scn, 7);
        if (st != 0) usleep(5000000);
    }
    if (st != 0) { lg_u32("[btiap] RF_RegisterServerChannel failed st=", st); return 0; }
    lg_u32("[btiap] RFCOMM server channel registered scn=", g_scn);

    btiap_sdp_record_init();
    sdp_av_pdl[SDP_PDL_SCN_OFF] = g_scn;
    for (int attempt = 0; attempt < 24; attempt++) {
        st = P.SDP_AddRecord(&btiap_sdp_record);
        if (st == 0) break;
        usleep(5000000);
    }
    if (st != 0) { lg_u32("[btiap] SDP_AddRecord failed st=", st); return 0; }
    lg("[btiap] SDP record added (iAP2 UUID128, RFCOMM scn patched)\n");
    g_registered = 1;
    (void)log_local_name();                                  /* install.sh reads it for
                                                              * the identification Name */

    /* OI-1: register our CMGR handler once, exactly like a stock profile at init (HF/SIM do
     * this when their services start). The call memsets the 0x7c bytes itself; retries cover
     * a CMGR that is not up yet. Failure only disables connect_out -- everything else works. */
    BtStatus cst = 1;
    for (int attempt = 0; attempt < 24 && cst != 0; attempt++) {
        cst = P.CMGR_RegisterHandler(g_cmgr, (void *)cmgr_event_cb);
        if (cst != 0) usleep(5000000);
    }
    if (cst == 0) {
        g_cmgr_registered = 1;
        lg(g_connect_env ? "[btiap] CMGR handler registered; connect_out ARMED (BTIAP_CONNECT=1)\n"
                         : "[btiap] CMGR handler registered; connect_out off (BTIAP_CONNECT not 1)\n");
    } else {
        lg_u32("[btiap] CMGR_RegisterHandler failed st=", cst);
    }

    /* F2 (2026-10-14): read-only capture of the live EIR only. Trial 6 proved the stock EIR
     * ALREADY carries the iAP2 …caff UUID once our SDP record exists (see the "EIR stock" line),
     * so no EIR injection is needed. The HCI-injection attempt (btiap_set_eir/btiap_set_scan via
     * MeSendHciCommand) DESTABILISED btstack (3 restarts in 15 s, broke the phone's HFP) and is
     * disabled; discoverability is done the stock way (the owner's add-device screen). */
    btiap_log_eir("stock");
    if (btiap_disc_armed()) {
        lg("[btiap] discoverable ARMED: inquiry+page scan 0x03 now, re-asserted ~5 s until a link opens\n");
        btiap_disc_assert();
        g_disc = 1;
    }

    /* trial 11 (lazy bridge): the AF_LOCAL bridge exists ONLY while a phone holds the iAP2 RFCOMM
     * link open. Trials 6-8 crash-looped btstack each time iap2btd attached to the always-listening
     * bridge with no phone link (mechanism not identified; trials 9/10 never had that state and were
     * stable until the phone opened the link), and a bridge without a phone link has nothing to
     * carry. iap2btd retries its connect every <= 200 ms, so it attaches right after the phone opens
     * the link; the phone's first bytes wait in the RX ring meanwhile. When the phone link closes
     * the bridge is torn down, which also resets iap2btd's link state for the next connection. */
    static uint8_t rbuf[RX_CHUNK];
    for (;;) {
        while (!g_connected) usleep(20000);
        (void)unlink(BTIAP_BRIDGE_SOCKET);
        g_listen_fd = socket(BTIAP_AF_LOCAL, BTIAP_SOCK_STREAM, 0);
        if (g_listen_fd < 0) { lg("[btiap] AF_LOCAL socket() failed; retrying in 1 s\n"); usleep(1000000); continue; }
        if (btiap_bridge_bind(g_listen_fd) != 0) {
            lg("[btiap] bind/listen failed; retrying in 1 s (BT service still up)\n");
            close(g_listen_fd); g_listen_fd = -1;
            usleep(1000000);
            continue;
        }
        lg2("[btiap] bridge listening on " BTIAP_BRIDGE_SOCKET " (phone link up)\n", "");
        int c = -1;
        while (g_connected && c < 0) {
            if (wait_readable(g_listen_fd, 200) > 0) c = accept(g_listen_fd, 0, 0);
        }
        if (c >= 0) {
            g_client_fd = c;
            tx_staged = 0;
            lg("[btiap] iap2btd connected\n");
            unsigned nreads = 0;
            for (;;) {
                if (!g_connected) { lg("[btiap] phone link closed: dropping the bridge client\n"); break; }
                /* TX_IDLE_MS poll: a zero return means iap2btd was quiet; use the tick to
                 * retry a flush that previously stalled on all-slots-in-flight */
                int sr = wait_readable(c, TX_IDLE_MS);
                if (sr < 0) { lg("[btiap] bridge wait error\n"); break; }
                if (sr == 0) {
                    tx_stage_idle();
                    continue;
                }
                long n = read(c, rbuf, sizeof rbuf);
                if (n <= 0) break;
                if (nreads < 32) { nreads++; lg_u32("[btiap] bridge read ", (uint32_t)n); }
                bridge_tx(rbuf, (unsigned)n);
            }
            lg2("[btiap] iap2btd disconnected; rx dropped ", "");
            lg_u32("", g_rx_drop);
            lg2("; tx done/pad/drop/minlen ", "");
            lg_u32("", g_tx_done);
            lg_u32("", g_tx_pad);
            lg_u32("", g_tx_drop);
            lg_u32("", g_tx_minlen);
            if (g_client_fd == c) g_client_fd = -1;
            close(c);
        }
        close(g_listen_fd); g_listen_fd = -1;
        (void)unlink(BTIAP_BRIDGE_SOCKET);
        lg("[btiap] bridge closed\n");
        /* still linked (iap2btd went away)? loop and listen again; else wait for the next link */
    }
    return 0;
}

/* ---- module constructor ------------------------------------------------------------ */
__attribute__((constructor))
static void btiap_init(void)
{
    /* Append to the log without QNX-specific O_ flags: open O_WRONLY then seek to end. */
    g_log_fd = open(BTIAP_LOG_PATH, 1 /* O_WRONLY */);
    if (g_log_fd >= 0) (void)lseek(g_log_fd, 0, 2 /* SEEK_END */);
    lg("[btiap] preload loaded into btstack\n");

    char *act = getenv("BTIAP_ACTIVATE");
    g_active = (act && act[0] == '1');
    if (!g_active) lg("[btiap] DRY-RUN (BTIAP_ACTIVATE not 1): observing only\n");

    /* OI-1 connect_out arm: the wrapper sets this only when install.sh created the connect
     * marker (the W2_BTCLOSE pattern). Off = the connect tick never calls a pin. */
    char *con = getenv("BTIAP_CONNECT");
    g_connect_env = (con && con[0] == '1');

    g_hash_ok = btstack_hash_ok();
    if (!g_hash_ok) {
        lg("[btiap] HASH GATE CLOSED: btstack is not the pinned build; staying inert\n");
        return;
    }
    lg("[btiap] hash gate passed\n");
    if (!P.RF_RegisterServerChannel || !P.SDP_AddRecord || !P.RF_SendData || !P.RF_AcceptChannel ||
        !P.RF_AdvanceCredit) {
        lg("[btiap] address table incomplete; staying inert\n");
        return;
    }
    if (!g_active) return;                                   /* DRY-RUN stops here */

    static unsigned long t1, t2;
    if (pthread_create(&t1, 0, worker, 0) != 0) {
        lg("[btiap] pthread_create(worker) failed; staying inert\n");
        return;
    }
    if (pthread_create(&t2, 0, rx_pump, 0) != 0)
        lg("[btiap] pthread_create(rx_pump) failed; RX bridging disabled\n");
    lg("[btiap] threads started (worker + rx pump)\n");
}
