/* staging_test.c -- host unit test of btiap.c's TX staging / slot-ownership / RX-drop
 * logic. Includes the module source with mock Blue-SDK entry points (BTIAP_TEST_ADDRS)
 * and drives it exactly the way btstack would: bridge_tx() for socket bytes,
 * iap_rf_event() for stack callbacks, tx_stage_idle() for the select() timeout.
 *
 * Everything asserted here mirrors a FACT-ARTIFACT property of the pinned btstack
 * (dd80ce8f...), per the 2026-10-15 pin correction: RF_SendData = 0x277210(chan, pkt)
 * with NO minimum length (the old "23-byte floor" was the client-open wrapper's channel
 * maxFrame check misread), and the return contract is 2 = BT_STATUS_PENDING = accepted
 * (the ONLY accepted value; stock OBEX tests exactly r0==2), 1 = DLC not open,
 * 0x12 = invalid parms (incl. len > chan maxFrame). Event 6 = packet returned at
 * parms+0xc, event 4/2 = queue reset.
 */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

/* BTIAP_TEST_ADDRS must be defined BEFORE the first inclusion of btiap_syms.h
 * (btiap.c's static P then takes these mock entry points instead of the pinned
 * absolute addresses, which would be invalid host pointers). The casts supply
 * the fn_* types the header will have declared by the expansion point. */
static uint32_t tk_nop(void);
static uint32_t tk_RF_SendData(void *chan, void *pkt);
static uint32_t tk_RF_RegisterServerChannel(void *c, uint8_t *s, uint32_t p);
static uint32_t tk_RF_DeregisterServerChannel(void *c, uint8_t *s);
static uint32_t tk_RF_AcceptChannel(void *c, int32_t a);
static uint32_t tk_RF_AdvanceCredit(void *c, uint16_t n);
static uint32_t tk_SDP_AddRecord(void *r);
static uint32_t tk_SDP_RemoveRecord(void *r);
static uint32_t tk_MeSendHciCommand(uint16_t opcode, uint8_t nparams);
static uint32_t tk_RF_CloseChannel(void *c);
/* OI-1 connect-out mocks (contracts per the 2026-10-27 RE note) */
static uint32_t tk_CMGR_RegisterHandler(void *h, void *cb);
static uint32_t tk_CMGR_CreateDataLink(void *h, const uint8_t *bdaddr);
static void    *tk_CMGR_GetRemoteDevice(void *h);
static uint32_t tk_SDP_Query(void *token, uint8_t cont);
static uint32_t tk_SDP_ParseAttributes(void *token);
static uint32_t tk_RF_OpenChannel(void *remDev, uint8_t serverChannel, void *chan, uint8_t credit);
#define BTIAP_CLOSE_REQ "/tmp/btiap_close_test.req"
#define BTIAP_CONNECT_REQ "/tmp/btiap_connect_test.req"

/* link-time stand-ins for the unit-libc calls the untested paths reference
 * (select comes from the host <sys/select.h> that unistd.h pulls in) */
int pthread_create(unsigned long *t, const void *a, void *(*f)(void *), void *u) { (void)t;(void)a;(void)f;(void)u; return -1; }
int socket(int a, int b, int c) { (void)a;(void)b;(void)c; return -1; }
/* programmable bind/listen mocks for the bridge bind test (case 15). bind_fail_first lets the
 * first bind fail so the fallback path runs; counters prove bind is called ONCE on success. */
static int mock_bind_calls, mock_listen_calls, mock_bind_fail_first;
int bind(int a, const void *b, unsigned c) { (void)a;(void)b;(void)c; mock_bind_calls++; return (mock_bind_fail_first && mock_bind_calls == 1) ? -1 : 0; }
int listen(int a, int b) { (void)a;(void)b; mock_listen_calls++; return 0; }
int accept(int a, void *b, void *c) { (void)a;(void)b;(void)c; return -1; }

#define BTIAP_TEST_ADDRS {                       \
    (fn_OSAPI_lockStack)            tk_nop,      \
    (fn_OSAPI_unlockStack)          tk_nop,      \
    (fn_RF_RegisterServerChannel)   tk_RF_RegisterServerChannel, \
    (fn_RF_DeregisterServerChannel) tk_RF_DeregisterServerChannel, \
    (fn_RF_AcceptChannel)           tk_RF_AcceptChannel, \
    (fn_RF_AdvanceCredit)           tk_RF_AdvanceCredit, \
    (fn_RF_SendData)                tk_RF_SendData, \
    (fn_SDP_AddRecord)              tk_SDP_AddRecord, \
    (fn_SDP_RemoveRecord)           tk_SDP_RemoveRecord, \
    (fn_MeSendHciCommand)           tk_MeSendHciCommand, \
    (fn_RF_CloseChannel)            tk_RF_CloseChannel, \
    (fn_CMGR_RegisterHandler)       tk_CMGR_RegisterHandler, \
    (fn_CMGR_CreateDataLink)        tk_CMGR_CreateDataLink, \
    (fn_CMGR_GetRemoteDevice)       tk_CMGR_GetRemoteDevice, \
    (fn_SDP_Query)                  tk_SDP_Query, \
    (fn_SDP_ParseAttributes)        tk_SDP_ParseAttributes, \
    (fn_RF_OpenChannel)             tk_RF_OpenChannel, \
}
#include "../src/btiap_syms.h"          /* BtStatus, fn_* typedefs, offsets, events */
uint8_t bt[0x2000];                    /* the exported master context (readiness 0x271,
                                        * local BD_ADDR 0x1b4c) */

/* include the module under test (host headers inside, see BTIAP_HOST_TEST) */
#define BTIAP_HOST_TEST 1
#define BDADDR_TRIES 2                 /* keep the negative case fast on the host */
#define BTNAME_TRIES 1
#include "../src/btiap.c"

/* ---- harness ------------------------------------------------------------------------- */
static int fails;
#define CHECK(cond) do { \
    if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } \
} while (0)

/* the mock records every accepted frame */
static uint8_t frames[64][TX_CHUNK_MAX];
static unsigned frame_len[64];
static unsigned n_frames;
static void *frame_pkt[64];
static BtStatus send_ret;              /* what the mock returns */
static unsigned send_calls;

static uint32_t tk_nop(void) { return 0; }
static uint32_t tk_RF_RegisterServerChannel(void *c, uint8_t *s, uint32_t p) { (void)c;(void)s;(void)p; return 1; }
static uint32_t tk_RF_DeregisterServerChannel(void *c, uint8_t *s) { (void)c;(void)s; return 1; }
static uint32_t tk_RF_AcceptChannel(void *c, int32_t a) { (void)c;(void)a; return 0; }
static unsigned mock_credit_calls, mock_credit_last;
static uint32_t tk_RF_AdvanceCredit(void *c, uint16_t n) { (void)c; mock_credit_calls++; mock_credit_last = n; return 0; }
static uint32_t tk_SDP_AddRecord(void *r) { (void)r; return 1; }
static uint32_t tk_SDP_RemoveRecord(void *r) { (void)r; return 1; }
/* records the last HCI command the module sent (F2: scan enable + Write_EIR) */
static uint16_t mock_hci_opcode; static uint8_t mock_hci_nparams; static unsigned mock_hci_calls;
static uint32_t tk_MeSendHciCommand(uint16_t opcode, uint8_t nparams)
{ mock_hci_opcode = opcode; mock_hci_nparams = nparams; mock_hci_calls++; return 0; }

/* D-078: RF_CloseChannel 0x277410 - one arg (our RfChannel), 2 = DISC queued */
static int mock_close_calls; static void *mock_close_chan; static uint32_t mock_close_ret = 2;
static uint32_t tk_RF_CloseChannel(void *c) { mock_close_calls++; mock_close_chan = c; return mock_close_ret; }

/* OI-1 connect-out mocks. Each records exactly what the pinned contract says the module must
 * pass, and every return value is programmable so each stock outcome (0/2/error, 0x18, ...)
 * can be driven. */
static unsigned mock_cmgrreg_calls; static void *mock_cmgrreg_h, *mock_cmgrreg_cb; static uint32_t mock_cmgrreg_ret;
static uint32_t tk_CMGR_RegisterHandler(void *h, void *cb)
{ mock_cmgrreg_calls++; mock_cmgrreg_h = h; mock_cmgrreg_cb = cb; return mock_cmgrreg_ret; }

static unsigned mock_create_calls; static uint8_t mock_create_addr[6]; static uint32_t mock_create_ret;
static uint32_t tk_CMGR_CreateDataLink(void *h, const uint8_t *a)
{ (void)h; mock_create_calls++; memcpy(mock_create_addr, a, 6); return mock_create_ret; }

static unsigned mock_getrm_calls; static void *mock_getrm_ret;
static void *tk_CMGR_GetRemoteDevice(void *h) { (void)h; mock_getrm_calls++; return mock_getrm_ret; }

static unsigned mock_sdpq_calls; static uint8_t mock_sdpq_cont; static void *mock_sdpq_tok; static uint32_t mock_sdpq_ret = 2;
static uint32_t tk_SDP_Query(void *t, uint8_t cont)
{ mock_sdpq_calls++; mock_sdpq_cont = cont; mock_sdpq_tok = t; return mock_sdpq_ret; }

static unsigned mock_parse_calls; static uint16_t mock_parse_attrib, mock_parse_index;
static uint32_t mock_parse_ret;                       /* programmable outcome            */
static uint16_t mock_parse_count = 1, mock_parse_len = 1;
static uint8_t mock_parse_value = 3;                  /* the phone's RFCOMM channel      */
static int mock_parse_from_rsp;                       /* D-089: the value is the answer's last byte */
static unsigned mock_parse_pmode_seen;
static uint32_t tk_SDP_ParseAttributes(void *t)
{
    mock_parse_calls++;
    mock_parse_attrib = *(uint16_t *)((uint8_t *)t + SDPT_ATTRIB);
    mock_parse_index  = *(uint16_t *)((uint8_t *)t + SDPT_INDEX);
    mock_parse_pmode_seen = *(uint8_t *)((uint8_t *)t + SDPT_PMODE);
    if (mock_parse_from_rsp) {                        /* like the real parser: read the packet */
        const uint8_t *r = (const uint8_t *)sdpt_get_ptr(SDPT_RSP);
        unsigned rl = *(uint16_t *)((uint8_t *)t + SDPT_RSPLEN);
        mock_parse_value = (r && rl) ? r[rl - 1] : 0;
    }
    if (mock_parse_ret == 0) {                        /* found: publish the HF/SIM result */
        *(uint16_t *)((uint8_t *)t + SDPT_COUNT) = mock_parse_count;
        *(uint16_t *)((uint8_t *)t + SDPT_LEN)   = mock_parse_len;
        *(uint32_t *)((uint8_t *)t + SDPT_VALUE) = btiap_sdpt_regraw(&mock_parse_value);
    }
    return mock_parse_ret;
}

static unsigned mock_open_calls; static void *mock_open_rm; static uint8_t mock_open_ch;
static void *mock_open_chan; static uint8_t mock_open_credit; static uint32_t mock_open_ret = 2;
static uint32_t tk_RF_OpenChannel(void *rm, uint8_t ch, void *chan, uint8_t cr)
{ mock_open_calls++; mock_open_rm = rm; mock_open_ch = ch; mock_open_chan = chan; mock_open_credit = cr; return mock_open_ret; }

/* write a connect request file (one line, display order) */
static void co_write_req(const char *s)
{
    unlink(BTIAP_CONNECT_REQ);
    int rf = open(BTIAP_CONNECT_REQ, O_CREAT | O_WRONLY, 0600);
    CHECK(rf >= 0);
    if (rf >= 0) { (void)write(rf, s, strlen_(s)); close(rf); }
}

/* mirrors the REAL RF_SendData (0x277210): validates the packet exactly as the pinned
 * wrapper does -- NO minimum length; the length cap depends on the mux credit-flow flag
 * (bt+mux*0xaf8+0x1bc702 bit 0x80, set by the PN handler at 0x20abf4): with credit-based
 * flow control len must be < chan maxFrame (0x2772e4: cmp maxFrame,len; bgt ok), without it
 * len <= maxFrame (0x277290: blo -> 0x12); fData is checked only when len != 0 (0x2772a0).
 * 2 = PENDING is the only accepted value. */
static int mock_cfc = 1;               /* iOS negotiates credit-based flow control */
static uint32_t tk_RF_SendData(void *chan, void *pkt_)
{
    send_calls++;
    uint8_t *pkt = (uint8_t *)pkt_;
    unsigned len = *(uint16_t *)(pkt + BTP_LEN);
    unsigned mf = *(uint16_t *)((uint8_t *)chan + RFC_MAXFRAME);
    if (mock_cfc ? len >= mf : len > mf) return 0x12;
    if (len != 0 && !btp_get_fdata(pkt)) return 0x12;
    if (send_ret != 2) return send_ret;                    /* programmed refusal (1 / 0x12) */
    if (n_frames < 64) {
        memcpy(frames[n_frames], btp_get_fdata(pkt), len);
        frame_len[n_frames] = len;
        frame_pkt[n_frames] = pkt;
        n_frames++;
    }
    return 2;
}

/* deliver an RFCOMM event to the module's callback exactly as the stack thread would */
static void ev(unsigned event, void *ptr, unsigned u16a)
{
    uint8_t parms[RFP_SIZE];
    memset(parms, 0, sizeof parms);
    parms[RFP_EVENT] = (uint8_t)event;
    memcpy(parms + RFP_U16_A, (uint16_t[]){ (uint16_t)u16a }, 2);
    memcpy(parms + RFP_UNION, &ptr, sizeof ptr);
    iap_rf_event(g_chan, parms);
}

static void reset_state(void)
{
    for (unsigned i = 0; i < TX_RING; i++) tx_ring[i].in_use = 0;
    tx_hint = 0; tx_staged = 0;
    memset(g_chan, 0, RFC_SIZE);
    *(uint16_t *)(g_chan + RFC_MAXFRAME) = RX_CHUNK;
    n_frames = 0; memset(frame_len, 0, sizeof frame_len);
    send_ret = 2;                     /* BT_STATUS_PENDING = accepted (sole accepted value) */
    send_calls = 0; mock_cfc = 1;
    g_tx_pkts = g_tx_drop = g_tx_done = g_tx_stale = g_tx_pad = g_tx_minlen = 0;
    g_rx_drop = g_rx_pkts = 0;
    g_tx_nolink = g_tx_nolink_logged = 0;
    g_connected = 1;                  /* TX tests assume an open DLC (trial-7 gate requires it) */
}

/* a complete 9-byte pure cumulative ACK link packet (ctrl 0x40); the checksum bytes
 * are irrelevant to the staging decisions under test */
static void build_ack(uint8_t *o)
{
    o[0] = 0xFF; o[1] = 0x5A; o[2] = 0; o[3] = 9; o[4] = 0x40;
    o[5] = 7; o[6] = 5; o[7] = 0; o[8] = 0x11;
}

/* the 6-byte iAP2 link-detect probe iap2btd sends every second */
static const uint8_t DETECT[6] = { 0xFF,0x55,0x02,0x00,0xEE,0x10 };

int main(void)
{
    /* 1. detect probe: 6 bytes go out immediately as ONE 6-byte frame (2026-10-15: the
     *    real RF_SendData has no minimum length; the old floor padded to 24 -- 4 probes
     *    glued -- and never sent at all because the pin was wrong) */
    reset_state();
    bridge_tx(DETECT, 6);
    CHECK(n_frames == 1);
    CHECK(frame_len[0] == 6);
    CHECK(memcmp(frames[0], DETECT, 6) == 0);
    CHECK(g_tx_pad == 0);                       /* padding retired */
    /* the slot is still owned by the stack until event 6 returns the packet */
    CHECK(tx_ring[0].in_use == 1 || tx_ring[1].in_use == 1 ||
          tx_ring[2].in_use == 1 || tx_ring[3].in_use == 1);
    ev(RFE_TX_DONE, frame_pkt[0], 0);
    {
        int any = 0;
        for (unsigned i = 0; i < TX_RING; i++) any += tx_ring[i].in_use;
        CHECK(any == 0);
    }
    CHECK(g_tx_done == 1);

    /* 2. single pure cumulative ACK: 9 bytes -> one 9-byte frame, byte-exact */
    reset_state();
    uint8_t ack[9]; build_ack(ack);
    bridge_tx(ack, 9);
    CHECK(n_frames == 1);
    CHECK(frame_len[0] == 9);
    CHECK(memcmp(frames[0], ack, 9) == 0);
    CHECK(g_tx_pad == 0);                       /* duplication retired */

    /* 3. no forced coalescing: consecutive writes become their own frames (frame
     *    boundaries are irrelevant to iAP2, a stream transport over RFCOMM) */
    reset_state();
    uint8_t big[40]; for (int i = 0; i < 40; i++) big[i] = (uint8_t)(i + 1);
    bridge_tx(DETECT, 6);
    bridge_tx(big, 40);
    CHECK(n_frames == 2);
    CHECK(frame_len[0] == 6 && frame_len[1] == 40);
    CHECK(memcmp(frames[0], DETECT, 6) == 0 && memcmp(frames[1], big, 40) == 0);

    /* 4. segmentation: 2000 bytes -> 999 + 999 + 2 (RF_FrameSize = maxFrame-1 under credit
     *    flow; a full 1000-byte frame is refused with 0x12 and used to stall TX for good) */
    reset_state();
    static uint8_t two_k[2000];
    for (int i = 0; i < 2000; i++) two_k[i] = (uint8_t)(i * 7);
    bridge_tx(two_k, 2000);
    CHECK(n_frames == 3);
    CHECK(frame_len[0] == 999 && frame_len[1] == 999 && frame_len[2] == 2);
    CHECK(memcmp(frames[0], two_k, 999) == 0 && memcmp(frames[1], two_k + 999, 999) == 0 &&
          memcmp(frames[2], two_k + 1998, 2) == 0);
    CHECK(tx_staged == 0);

    /* 4b. same burst without credit flow (len <= maxFrame accepted): maxFrame-1 still flows */
    reset_state();
    mock_cfc = 0;
    bridge_tx(two_k, 2000);
    CHECK(n_frames == 3 && frame_len[0] == 999 && tx_staged == 0);

    /* 5. unknown short tail: sent whole immediately -- never truncated, never dropped
     *    (the old TX_HOLD_MS drop path is retired with the disproven floor) */
    reset_state();
    {
        const uint8_t tail[5] = { 'a','b','c','d','e' };
        bridge_tx(tail, 5);
    }
    CHECK(n_frames == 1 && frame_len[0] == 5);
    CHECK(memcmp(frames[0], "abcde", 5) == 0);
    CHECK(g_tx_drop == 0 && tx_staged == 0);

    /* 6. slot exhaustion: 9 KB with nothing returned -> exactly TX_RING frames in
     *    flight (never more), the rest staged; returning the packets via event 6
     *    unblocks the flush and every byte is eventually sent exactly once */
    reset_state();
    static uint8_t bulk9k[9000];
    for (int i = 0; i < 9000; i++) bulk9k[i] = (uint8_t)(i * 3);
    bridge_tx(bulk9k, 9000);
    CHECK(n_frames == 8);                       /* TX_RING frames accepted, no more */
    {
        unsigned sent_bytes = 0;
        for (unsigned f = 0; f < n_frames; f++) sent_bytes += frame_len[f];
        CHECK(sent_bytes + tx_staged == 9000);   /* nothing lost, nothing duplicated */
    }
    for (unsigned f = 0; f < 8; f++) ev(RFE_TX_DONE, frame_pkt[f], 0);
    tx_flush_frames();                          /* the read loop retries every pass */
    {
        unsigned sent_bytes = 0;
        for (unsigned f = 0; f < n_frames; f++) sent_bytes += frame_len[f];
        CHECK(sent_bytes == 9000);               /* the staged remainder went out too */
        CHECK(tx_staged == 0);
    }
    CHECK(g_tx_done == 8);

    /* 7. refused send (return 1 = DLC not open): slot reclaimed, bytes stay staged;
     *    a later accepted retry (2 = PENDING) flushes them */
    reset_state();
    send_ret = 1;
    bridge_tx(bulk9k, 100);
    CHECK(n_frames == 0 && g_tx_drop == 0 && tx_staged == 100);
    {
        int any = 0;
        for (unsigned i = 0; i < TX_RING; i++) any += tx_ring[i].in_use;
        CHECK(any == 0);                        /* the slot must NOT stay claimed */
    }
    send_ret = 2;
    tx_flush_frames();
    CHECK(n_frames == 1);

    /* 8. TX_DONE for a pointer we do not own -> stale counter, no crash */
    reset_state();
    static uint8_t alien[BTP_SIZE];
    bridge_tx(bulk9k, 100);
    ev(RFE_TX_DONE, alien, 0);
    CHECK(g_tx_stale == 1);
    {
        int any = 0;
        for (unsigned i = 0; i < TX_RING; i++) any += tx_ring[i].in_use;
        CHECK(any == 1);                        /* our real frame is still owned */
    }

    /* 9. CLOSED returns every slot and clears the stage (O5: the queue died) */
    reset_state();
    bridge_tx(bulk9k, 1000);
    CHECK(n_frames == 2);                       /* 999 + 1 */
    ev(RFE_CLOSED, 0, 0);
    {
        int any = 0;
        for (unsigned i = 0; i < TX_RING; i++) any += tx_ring[i].in_use;
        CHECK(any == 0);
    }
    CHECK(tx_staged == 0);

    /* 10. RX: a DATA_IND longer than a ring slot is dropped whole, not truncated */
    reset_state();
    {
        uint8_t parms[RFP_SIZE];
        static uint8_t giant[RX_CHUNK + 50];
        memset(parms, 0, sizeof parms);
        parms[RFP_EVENT] = RFE_DATA_IND;
        memcpy(parms + RFP_LEN, (uint16_t[]){ RX_CHUNK + 50 }, 2);
        memcpy(parms + RFP_UNION, &(void *){ giant }, sizeof(void *));
        iap_rf_event(g_chan, parms);
        CHECK(g_rx_drop == 1 && g_rx_pkts == 0);
        CHECK(rx_head == 0);                    /* nothing entered the ring */
    }

    /* 11. negotiated max frame below ours: chunks respect RF_FrameSize = chan+0xc - 1 (the
     *     real RF_SendData refuses len >= chan+0xc with 0x12 under credit flow) */
    reset_state();
    *(uint16_t *)(g_chan + RFC_MAXFRAME) = 200;
    static uint8_t blk[500];
    for (int i = 0; i < 500; i++) blk[i] = (uint8_t)(i ^ 0x5A);
    bridge_tx(blk, 500);
    CHECK(n_frames == 3);
    CHECK(frame_len[0] == 199 && frame_len[1] == 199 && frame_len[2] == 102);
    CHECK(tx_staged == 0);
    CHECK(memcmp(frames[0], blk, 199) == 0 && memcmp(frames[1], blk + 199, 199) == 0 &&
          memcmp(frames[2], blk + 398, 102) == 0);

    /* 12. two staged ACKs (18 bytes) go out byte-exact as one frame (no duplication) */
    reset_state();
    uint8_t acks[18]; build_ack(acks); build_ack(acks + 9);
    bridge_tx(acks, 18);
    CHECK(n_frames == 1);
    CHECK(frame_len[0] == 18);
    CHECK(memcmp(frames[0], acks, 18) == 0);

    /* 13. local BD_ADDR export (trial-4 finding: /var/bdaddr absent): bt+0x1b4c holds the
     *     Read_BD_ADDR bytes LSB first; the log line carries them reversed, upper case, in
     *     the exact form install.sh parses; all-zero is refused */
    {
        int pfd[2];
        char out[256];
        CHECK(pipe(pfd) == 0);
        g_log_fd = pfd[1];
        static const uint8_t hci[6] = { 0x01, 0xB3, 0xD9, 0xD2, 0xA9, 0x48 };
        memcpy(bt + BT_BDADDR_OFF, hci, 6);
        CHECK(log_local_bdaddr() == 1);
        memset(bt + BT_BDADDR_OFF, 0, 6);
        CHECK(log_local_bdaddr() == 0);
        g_log_fd = -1;
        close(pfd[1]);
        long n = read(pfd[0], out, sizeof out - 1);
        close(pfd[0]);
        out[n > 0 ? n : 0] = 0;
        /* trial 11: lines carry a "[+s.mmm] " prefix; install.sh matches unanchored */
        CHECK(out[0] == '[' && out[1] == '+');
        CHECK(strstr(out, "] [btiap] local BD_ADDR 02:00:5E:00:B3:01 (bt+0x1b4c") != NULL);
        CHECK(strstr(out, "] [btiap] local BD_ADDR unavailable") != NULL);
        char f[18];
        static const uint8_t ffs[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
        CHECK(fmt_bdaddr(ffs, f) == 0);
    }

    /* 14. local name read: pointer + length (incl. NUL) copied, control bytes neutralised,
     *     unset name refused; the lock pair is taken around the read */
    {
        int pfd[2];
        char out[256];
        static const char name[] = "VW BT\n123";           /* sizeof includes the NUL */
        uint32_t handle = 1;
        host_name_reg[0] = (const uint8_t *)name;
        CHECK(pipe(pfd) == 0);
        g_log_fd = pfd[1];
        memcpy(bt + BT_NAME_PTR_OFF, &handle, 4);             /* 4-byte slot, as on ARM32 */
        bt[BT_NAME_LEN_OFF] = (uint8_t)sizeof name;
        CHECK(log_local_name() == 1);
        memset(bt + BT_NAME_PTR_OFF, 0, 4);
        bt[BT_NAME_LEN_OFF] = 0;
        CHECK(log_local_name() == 0);
        g_log_fd = -1;
        close(pfd[1]);
        long n = read(pfd[0], out, sizeof out - 1);
        close(pfd[0]);
        out[n > 0 ? n : 0] = 0;
        CHECK(strstr(out, "] [btiap] local name: VW BT?123\n") != NULL);
        CHECK(strstr(out, "[btiap] local name not set") != NULL);
    }

    /* 15. bridge bind (trial-5 F1): bind EXACTLY ONCE when the first bind succeeds (the shipped bug
     *     re-bound the already-bound socket and tore the bridge down); fall back only when it fails */
    {
        mock_bind_calls = mock_listen_calls = 0; mock_bind_fail_first = 0;
        CHECK(btiap_bridge_bind(7) == 0);               /* first bind OK -> listening */
        CHECK(mock_bind_calls == 1);                    /* NOT re-bound (the F1 regression) */
        CHECK(mock_listen_calls == 1);
        mock_bind_calls = mock_listen_calls = 0; mock_bind_fail_first = 1;
        CHECK(btiap_bridge_bind(7) == 0);               /* first bind fails -> fallback binds, listens */
        CHECK(mock_bind_calls == 2);
        CHECK(mock_listen_calls == 1);
    }

    /* 16. EIR builder (F2): the exact AD bytes the iPhone needs to see a wireless-CarPlay accessory */
    {
        static const uint8_t want[] = {
            0x11,0x07, 0xFF,0xCA,0xCA,0xDE,0xAF,0xDE,0xCA,0xDE,0xDE,0xFA,0xCA,0xDE,0x00,0x00,0x00,0x00,
            0x0B,0x09, 'V','W',' ','B','T',' ','1','4','6','4',
            0x02,0x0A, 0x04,
        };
        static uint8_t eir[BTIAP_EIR_LEN];
        unsigned n = btiap_build_eir("VW BT 1464", 10, eir, sizeof eir);
        CHECK(n == sizeof want);
        CHECK(memcmp(eir, want, sizeof want) == 0);
        int zpad = 1; for (unsigned i = sizeof want; i < BTIAP_EIR_LEN; i++) if (eir[i]) zpad = 0;
        CHECK(zpad);                                           /* zero-padded to the HCI field */
        CHECK(btiap_build_eir("x", 1, eir, 100) == 0);         /* refuses a short buffer */
    }

    /* 17. F2 HCI staging: scan-enable and Write_EIR stage the right params at bt+0x153 and send
     *     the right opcode/len via MeSendHciCommand (the stock mechanism, replicated) */
    {
        mock_hci_calls = 0;
        btiap_set_scan(BT_SCAN_DISC_CONN);
        CHECK(bt[BT_HCI_PARAM_OFF] == 0x03);                   /* discoverable + connectable */
        CHECK(mock_hci_opcode == HCI_WRITE_SCAN_ENABLE && mock_hci_nparams == 1);

        static uint8_t eir[BTIAP_EIR_LEN];
        unsigned n = btiap_build_eir("VW BT 1464", 10, eir, sizeof eir);
        btiap_set_eir(eir);
        CHECK(bt[BT_HCI_PARAM_OFF] == 0);                      /* FEC octet */
        CHECK(memcmp(bt + BT_HCI_PARAM_OFF + 1, eir, BTIAP_EIR_LEN) == 0);  /* 240 EIR at bt+0x154 */
        CHECK(mock_hci_opcode == HCI_WRITE_EIR && mock_hci_nparams == 0xf1);
        CHECK(n == 33);
    }

    /* 18. no-DLC TX gate (trial-7 crash): iap2btd bytes before a phone opens the channel must NOT
     *     reach RF_SendData (that crashed btstack); they flow once g_connected is set */
    {
        reset_state();
        g_connected = 0;                                       /* no phone has opened the link yet */
        static uint8_t blk[600];
        for (int i = 0; i < 600; i++) blk[i] = (uint8_t)i;
        bridge_tx(blk, sizeof blk);
        tx_stage_idle();
        CHECK(n_frames == 0);                                  /* nothing sent to the stack */
        CHECK(send_calls == 0);                                /* RF_SendData never called */
        CHECK(g_tx_nolink == sizeof blk);
        CHECK(tx_staged == 0);                                 /* dropped, not accumulated */
        /* now a phone opens the DLC: the same bytes flow */
        g_connected = 1;
        bridge_tx(blk, 200);
        CHECK(n_frames >= 1 && send_calls >= 1);
    }

    /* 19. D-041 discoverable re-assert: unarmed -> never sends; armed + no link -> scan 0x03 every
     *     DISC_REASSERT_TICKS; an open iAP2 link stops it (and restarts the count) */
    {
        reset_state();
        unsigned t = 0;
        g_disc = 0; g_connected = 0; mock_hci_calls = 0; g_disc_asserts = 0;
        for (int i = 0; i < 3 * DISC_REASSERT_TICKS; i++) btiap_disc_tick(&t);
        CHECK(mock_hci_calls == 0);                            /* not armed: no HCI at all */
        CHECK(btiap_disc_armed() == 0);                        /* no marker on the host */

        g_disc = 1; t = 0; bt[BT_HCI_PARAM_OFF] = 0;
        for (int i = 0; i < DISC_REASSERT_TICKS - 1; i++) btiap_disc_tick(&t);
        CHECK(mock_hci_calls == 0);                            /* not yet ~5 s */
        btiap_disc_tick(&t);
        CHECK(mock_hci_calls == 1 && g_disc_asserts == 1);
        CHECK(mock_hci_opcode == HCI_WRITE_SCAN_ENABLE && mock_hci_nparams == 1);
        CHECK(bt[BT_HCI_PARAM_OFF] == BT_SCAN_DISC_CONN);      /* inquiry + page scan */
        for (int i = 0; i < 2 * DISC_REASSERT_TICKS; i++) btiap_disc_tick(&t);
        CHECK(mock_hci_calls == 3);

        g_connected = 1;                                       /* a phone opened the iAP2 link */
        for (int i = 0; i < 3 * DISC_REASSERT_TICKS; i++) btiap_disc_tick(&t);
        CHECK(mock_hci_calls == 3 && t == 0);                  /* stopped while the link is up */
        g_disc = 0;
    }

    /* 20. trial-10 fix: the RfChannel buffer covers the stack's TxSentCount write at +0xa8 (the real
     *     struct is <= 0xb0); OPENED seeds RX_INIT_CREDITS before the phone's first frame; every
     *     DATA_IND grants +1 */
    {
        CHECK(RFC_SIZE >= 0xb0 && RFC_SIZE >= RFC_TXSENT + 2);
        CHECK(sizeof g_chan == RFC_SIZE);
        reset_state();
        g_connected = 0; mock_credit_calls = 0; mock_credit_last = 0;
        ev(RFE_OPENED, 0, 0);
        CHECK(g_connected == 1);
        CHECK(mock_credit_calls == 1 && mock_credit_last == RX_INIT_CREDITS);
        static uint8_t d[40];
        memset(d, 0x5a, sizeof d);
        unsigned before = g_rx_pkts;
        uint8_t parms[RFP_SIZE];
        memset(parms, 0, sizeof parms);
        parms[RFP_EVENT] = RFE_DATA_IND;
        *(uint16_t *)(parms + RFP_LEN) = sizeof d;
        void *dp = d; memcpy(parms + RFP_UNION, &dp, sizeof dp);
        iap_rf_event(g_chan, parms);
        CHECK(g_rx_pkts == before + 1 && mock_credit_calls == 2 && mock_credit_last == 1);
        rx_tail = rx_head;
    }

    /* 21. trial-11 log lines: "[+s.mmm] [btiap] ..." on every [btiap] line, fragments untouched */
    {
        char path[] = "/tmp/btiap_lgXXXXXX";
        int fd = mkstemp(path);
        CHECK(fd >= 0);
        int saved = g_log_fd; g_log_fd = fd;
        lg("[btiap] hello\n"); lg_u32("[btiap] n=", 42); lg("tail\n");
        g_log_fd = saved;
        char buf[256]; memset(buf, 0, sizeof buf);
        lseek(fd, 0, SEEK_SET);
        long n = read(fd, buf, sizeof buf - 1);
        close(fd); unlink(path);
        CHECK(n > 0);
        CHECK(buf[0] == '[' && buf[1] == '+' && strstr(buf, "] [btiap] hello\n") != 0);
        CHECK(strstr(buf, ".") != 0 && strstr(buf, "[btiap] n=42\n") != 0);
        CHECK(strstr(buf, "\ntail\n") != 0);                  /* no timestamp on a fragment */
    }

    /* 22. D-078 close request: our iAP2 DLC is closed while /dev/shmem/wcar_btclose.req exists (host path here),
     *     once per open DLC, never while a DISC is pending, at most BTIAP_CLOSE_MAX per request; cleared = normal */
    {
        uint8_t ev[64];
        unlink(BTIAP_CLOSE_REQ);
        g_connected = 1; g_close_seen = 0; g_close_calls = 0; g_close_pending = 0; mock_close_calls = 0;
        btiap_close_tick();
        CHECK(mock_close_calls == 0 && g_close_seen == 0);              /* no request: nothing */
        int rf = open(BTIAP_CLOSE_REQ, O_CREAT | O_WRONLY, 0600); CHECK(rf >= 0); close(rf);
        g_connected = 0; btiap_close_tick();
        CHECK(mock_close_calls == 0 && g_close_seen == 1);              /* request, but no open DLC */
        g_connected = 1; btiap_close_tick();
        CHECK(mock_close_calls == 1 && mock_close_chan == (void *)g_chan && g_close_pending == 1);
        btiap_close_tick();
        CHECK(mock_close_calls == 1);                                   /* DISC pending: no second call */
        memset(ev, 0, sizeof ev); ev[RFP_EVENT] = RFE_CLOSED; iap_rf_event(g_chan, ev);
        CHECK(g_connected == 0 && g_close_pending == 0);
        for (int i = 0; i < 4; i++) {                                   /* the phone reopens 4 times */
            g_connected = 1; btiap_close_tick();
            memset(ev, 0, sizeof ev); ev[RFP_EVENT] = RFE_CLOSED; iap_rf_event(g_chan, ev);
        }
        CHECK(mock_close_calls == BTIAP_CLOSE_MAX);                     /* capped per request */
        unlink(BTIAP_CLOSE_REQ); g_connected = 1; btiap_close_tick();
        CHECK(g_close_seen == 0 && g_close_calls == 0 && mock_close_calls == BTIAP_CLOSE_MAX);
        mock_close_ret = 1; rf = open(BTIAP_CLOSE_REQ, O_CREAT | O_WRONLY, 0600); close(rf);
        btiap_close_tick();
        CHECK(mock_close_calls == BTIAP_CLOSE_MAX + 1 && g_close_pending == 0);   /* st 1: not pending */
        unlink(BTIAP_CLOSE_REQ); btiap_close_tick(); mock_close_ret = 2; g_connected = 0;
    }

    /* ---- 23: OI-1 connect_out = CMGR -> SDP -> RFCOMM client open (2026-10-27) ---------
     * Every step mirrors the pinned stock HFP/SIM chain; the mocks record the exact
     * arguments so a contract drift fails here, not on the car. */
    {
        uint8_t ev8[16];
        const uint8_t want_hci[6] = { 0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA };  /* "AABBCCDDEEFF" reversed */
        unlink(BTIAP_CONNECT_REQ);
        g_registered = 0; g_cmgr_registered = 1; g_connect_env = 1; g_connected = 0; g_co_state = CO_IDLE;
        mock_create_calls = 0; mock_sdpq_calls = 0; mock_parse_calls = 0; mock_open_calls = 0;
        mock_getrm_ret = (void *)0x1234; mock_create_ret = 2; mock_parse_ret = 0; mock_open_ret = 2;

        co_write_req("AABBCCDDEEFF");
        btiap_connect_tick();
        CHECK(mock_create_calls == 0);                                  /* module not registered: inert */

        g_registered = 1; g_connect_env = 0;
        co_write_req("AABBCCDDEEFF");
        btiap_connect_tick();
        CHECK(mock_create_calls == 0 && g_co_state == CO_IDLE);         /* BTIAP_CONNECT gate */

        g_connect_env = 1; g_connected = 1;
        co_write_req("AABBCCDDEEFF");
        btiap_connect_tick();
        CHECK(mock_create_calls == 0);                                  /* a live link wins */
        {
            int probe = open(BTIAP_CONNECT_REQ, O_RDONLY);
            CHECK(probe < 0);                                           /* and the request is dropped: */
            if (probe >= 0) close(probe);                               /* kept, it would fire after   */
        }                                                               /* the D-078 close             */
        g_connected = 0;
        g_close_seen = 1;                                               /* D-078 close request present */
        co_write_req("AABBCCDDEEFF");
        btiap_connect_tick();
        CHECK(mock_create_calls == 0 && g_co_state == CO_IDLE);
        {
            int probe = open(BTIAP_CONNECT_REQ, O_RDONLY);
            CHECK(probe < 0);
            if (probe >= 0) close(probe);
        }
        g_close_seen = 0;

        co_write_req("ZZBBCCDDEEFF");                                   /* non-hex */
        btiap_connect_tick();
        CHECK(mock_create_calls == 0 && g_co_state == CO_IDLE);
        co_write_req("AABBCC");                                         /* too short */
        btiap_connect_tick();
        CHECK(mock_create_calls == 0 && g_co_state == CO_IDLE);

        co_write_req("AABBCCDDEEFF");                                   /* the real request */
        btiap_connect_tick();
        CHECK(mock_create_calls == 1);
        CHECK(memcmp(mock_create_addr, want_hci, 6) == 0);              /* display -> HCI order */
        CHECK(g_co_state == CO_ACL_WAIT && mock_sdpq_calls == 0);       /* paging: wait for event 1 */

        cmgr_event_cb(0, CMGR_EVENT_DATA_LINK_CON, 5);                  /* link-up with an error aborts */
        btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE && mock_sdpq_calls == 0);

        co_write_req("AABBCCDDEEFF");                                   /* event 1 + status 0 -> query */
        btiap_connect_tick();
        CHECK(g_co_state == CO_ACL_WAIT);
        cmgr_event_cb(0, CMGR_EVENT_DATA_LINK_CON, 0);
        btiap_connect_tick();
        CHECK(mock_sdpq_calls == 1 && mock_sdpq_cont == 0 && mock_sdpq_tok == (void *)g_sdp_token);
        CHECK(g_co_state == CO_QUERY_WAIT);
        CHECK(*(uint8_t *)(g_sdp_token + SDPT_TYPE) == 6);              /* service+attribute search */
        /* the stock client sends exactly +0x14 pattern bytes and appends its own continuation
         * state (0x1cfab4..0x1cfb28): the count ends at the attr sequence, the trailing 00 is
         * not counted (HF 27 of 28, SIM 18) */
        CHECK(*(uint16_t *)(g_sdp_token + SDPT_PATLEN) == 29);
        CHECK(g_cafe_pattern[0] == 0x35 && g_cafe_pattern[1] == 0x11 && g_cafe_pattern[2] == 0x1c);
        CHECK(g_cafe_pattern[18] == 0xfe && g_cafe_pattern[19] == 0x00 && g_cafe_pattern[20] == 0x64);
        CHECK(g_cafe_pattern[21] == 0x35 && g_cafe_pattern[22] == 0x06 && g_cafe_pattern[28] == 0x09);
        CHECK(2 + g_cafe_pattern[1] + 2 + 2 + g_cafe_pattern[22] == 29);  /* seq + maxcount + seq */
        CHECK(sdpt_get_ptr(SDPT_PATTERN) == (const void *)g_cafe_pattern);
        CHECK(g_sdp_busy == 1);                                         /* queued until the callback */

        memset(ev8, 0, sizeof ev8); ev8[0] = SDE_QUERY_RSP;             /* 0x46 -> parse -> open */
        mock_parse_value = 5;
        sdp_query_cb(ev8);
        btiap_connect_tick();
        CHECK(mock_parse_calls == 1 && mock_parse_attrib == 4 && mock_parse_index == 3);
        CHECK(mock_open_calls == 1 && mock_open_ch == 5);
        CHECK(mock_open_chan == (void *)g_chan && mock_open_credit == 7 && mock_open_rm == (void *)0x1234);
        CHECK(g_co_state == CO_OPEN_WAIT);
        CHECK(g_sdp_busy == 0);
        g_connected = 1;                                                /* RFE_OPENED equivalent */
        btiap_connect_tick();
        CHECK(g_co_state == CO_DONE);
        btiap_connect_tick();
        CHECK(g_co_state == CO_DONE);                                   /* stays while the link is up */
        g_connected = 0;                                                /* the link closes ...         */
        btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE);                                   /* ... ready for the next one */

        mock_create_calls = 0; mock_sdpq_calls = 0;
        mock_create_ret = 0;                                            /* ACL already up (trial-37 case) */
        co_write_req("AABBCCDDEEFF");
        btiap_connect_tick();
        CHECK(mock_create_calls == 1 && mock_sdpq_calls == 1);          /* query in the SAME tick */

        ev8[0] = SDE_QUERY_ERR; sdp_query_cb(ev8); btiap_connect_tick(); /* end that query */
        CHECK(g_co_state == CO_IDLE && g_sdp_busy == 0);
        ev8[0] = SDE_QUERY_RSP;
        mock_create_ret = 2; mock_sdpq_calls = 0;                       /* continuation: 0x18 re-query */
        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();
        cmgr_event_cb(0, CMGR_EVENT_DATA_LINK_CON, 0); btiap_connect_tick();
        mock_parse_ret = 0x18;
        sdp_query_cb(ev8); btiap_connect_tick();
        CHECK(mock_sdpq_calls == 2 && mock_sdpq_cont == 1 && g_co_state == CO_QUERY_WAIT);
        for (int i = 0; i < 4; i++) { sdp_query_cb(ev8); btiap_connect_tick(); }
        CHECK(g_co_state == CO_IDLE);                                   /* 5 continuations max, then abort */

        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();             /* SDP error event aborts */
        cmgr_event_cb(0, CMGR_EVENT_DATA_LINK_CON, 0); btiap_connect_tick();
        ev8[0] = SDE_QUERY_ERR; sdp_query_cb(ev8); btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE);
        ev8[0] = SDE_QUERY_TIMEOUT;                                     /* timeout event aborts too */
        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();
        cmgr_event_cb(0, CMGR_EVENT_DATA_LINK_CON, 0); btiap_connect_tick();
        sdp_query_cb(ev8); btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE);

        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();             /* page wait times out */
        CHECK(g_co_state == CO_ACL_WAIT);
        for (unsigned i = 0; i <= CO_TIMEOUT_TICKS; i++) btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE);

        mock_parse_ret = 0; mock_parse_len = 3;                         /* PDL shape guard */
        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();
        cmgr_event_cb(0, CMGR_EVENT_DATA_LINK_CON, 0); btiap_connect_tick();
        ev8[0] = SDE_QUERY_RSP; sdp_query_cb(ev8); btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE && mock_open_calls == 1);           /* no second open */
        mock_parse_len = 1;

        mock_open_ret = 1;                                              /* open refused -> idle */
        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();
        cmgr_event_cb(0, CMGR_EVENT_DATA_LINK_CON, 0); btiap_connect_tick();
        ev8[0] = SDE_QUERY_RSP; sdp_query_cb(ev8); btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE);
        mock_open_ret = 2;

        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();             /* open wait times out */
        cmgr_event_cb(0, CMGR_EVENT_DATA_LINK_CON, 0); btiap_connect_tick();
        ev8[0] = SDE_QUERY_RSP; sdp_query_cb(ev8); btiap_connect_tick();
        CHECK(g_co_state == CO_OPEN_WAIT);
        for (unsigned i = 0; i <= CO_TIMEOUT_TICKS; i++) btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE);

        /* the phone refuses the client open: ev CLOSED ends the wait at once */
        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();
        cmgr_event_cb(0, CMGR_EVENT_DATA_LINK_CON, 0); btiap_connect_tick();
        ev8[0] = SDE_QUERY_RSP; sdp_query_cb(ev8); btiap_connect_tick();
        CHECK(g_co_state == CO_OPEN_WAIT);
        {
            uint8_t cp[RFP_SIZE]; memset(cp, 0, sizeof cp); cp[RFP_EVENT] = RFE_CLOSED;
            iap_rf_event(g_chan, cp);
        }
        btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE);

        /* a stale CMGR event (e.g. the link-down after an earlier DONE) must not end the next
         * request's page wait */
        cmgr_event_cb(0, 3, 0);
        mock_create_ret = 2;
        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();
        CHECK(g_co_state == CO_ACL_WAIT);
        btiap_connect_tick();
        CHECK(g_co_state == CO_ACL_WAIT);
        for (unsigned i = 0; i <= CO_TIMEOUT_TICKS; i++) btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE);

        /* our SDP wait times out while the token is still queued in the SDP client: the next
         * request must not rebuild it; the late callback frees it again */
        mock_create_ret = 0; mock_sdpq_calls = 0;
        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();
        CHECK(mock_sdpq_calls == 1 && g_co_state == CO_QUERY_WAIT && g_sdp_busy == 1);
        for (unsigned i = 0; i <= CO_TIMEOUT_TICKS; i++) btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE && g_sdp_busy == 1);
        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();
        CHECK(mock_sdpq_calls == 1 && g_co_state == CO_IDLE);           /* refused, no second query */
        ev8[0] = SDE_QUERY_TIMEOUT; sdp_query_cb(ev8);                  /* the late stock timeout   */
        CHECK(g_sdp_busy == 0);
        btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE);                                   /* idle ignores the event   */
        mock_sdpq_ret = 7;                                              /* a refused query frees it */
        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();
        CHECK(mock_sdpq_calls == 2 && g_co_state == CO_IDLE && g_sdp_busy == 0);
        mock_sdpq_ret = 2;
        co_write_req("AABBCCDDEEFF"); btiap_connect_tick();             /* and the next one runs    */
        CHECK(mock_sdpq_calls == 3 && g_co_state == CO_QUERY_WAIT);
        ev8[0] = SDE_QUERY_ERR; sdp_query_cb(ev8); btiap_connect_tick();
        CHECK(g_co_state == CO_IDLE);

        /* D-089 (trial 39): the answer lives in the received packet (token+0x30/+0x34) only while
         * the callback runs. The parse and the raw copy must happen there: reusing the buffer
         * after the callback must change nothing (trial 39 parsed on the tick: "not found" x3). */
        {
            static uint8_t pkt[40];
            for (unsigned i = 0; i < sizeof pkt; i++) pkt[i] = (uint8_t)(0xa0 + i);
            pkt[sizeof pkt - 1] = 9;                                    /* "channel 9" */
            mock_parse_from_rsp = 1; mock_parse_ret = 0; mock_parse_count = 1; mock_parse_len = 1;
            mock_open_calls = 0; mock_parse_calls = 0;
            co_write_req("AABBCCDDEEFF"); btiap_connect_tick();          /* ACL up -> query */
            CHECK(g_co_state == CO_QUERY_WAIT);
            sdpt_set_ptr(SDPT_RSP, pkt);                                 /* what the SDP client does */
            *(uint16_t *)(g_sdp_token + SDPT_RSPLEN) = sizeof pkt;
            ev8[0] = SDE_QUERY_RSP; sdp_query_cb(ev8);
            CHECK(mock_parse_calls == 1 && mock_parse_attrib == 4 && mock_parse_index == 3);   /* in the callback */
            CHECK(g_sdp_rsplen == sizeof pkt && g_sdp_rawlen == sizeof pkt && memcmp(g_sdp_raw, pkt, sizeof pkt) == 0);
            memset(pkt, 0xee, sizeof pkt);                              /* the stack reuses the buffer */
            btiap_connect_tick();
            CHECK(mock_parse_calls == 1);                               /* never parsed again on the tick */
            CHECK(mock_open_calls == 1 && mock_open_ch == 9 && g_co_state == CO_OPEN_WAIT);
            for (unsigned i = 0; i <= CO_TIMEOUT_TICKS; i++) btiap_connect_tick();
            CHECK(g_co_state == CO_IDLE);

            /* a continuation: parse mode 2 for the resumed parse, back to 0 after it (SIM) */
            mock_parse_from_rsp = 0; mock_parse_value = 4; mock_open_calls = 0;
            co_write_req("AABBCCDDEEFF"); btiap_connect_tick();
            mock_parse_ret = 0x18; sdp_query_cb(ev8);
            CHECK(*(uint8_t *)(g_sdp_token + SDPT_PMODE) == 2);
            btiap_connect_tick();                                       /* re-query, cont = 1 */
            CHECK(mock_sdpq_cont == 1 && g_co_state == CO_QUERY_WAIT);
            mock_parse_ret = 0; sdp_query_cb(ev8);
            CHECK(mock_parse_pmode_seen == 2 && *(uint8_t *)(g_sdp_token + SDPT_PMODE) == 0);
            btiap_connect_tick();
            CHECK(mock_open_calls == 1 && mock_open_ch == 4);
            for (unsigned i = 0; i <= CO_TIMEOUT_TICKS; i++) btiap_connect_tick();

            /* a long answer: only the first CO_RAW_MAX bytes are kept, the length is the real one */
            static uint8_t big[300];
            co_write_req("AABBCCDDEEFF"); btiap_connect_tick();
            sdpt_set_ptr(SDPT_RSP, big);
            *(uint16_t *)(g_sdp_token + SDPT_RSPLEN) = sizeof big;
            mock_parse_ret = 1; sdp_query_cb(ev8); btiap_connect_tick();
            CHECK(g_sdp_rsplen == sizeof big && g_sdp_rawlen == CO_RAW_MAX && g_co_state == CO_IDLE);
            mock_parse_ret = 0;
        }
        unlink(BTIAP_CONNECT_REQ);
    }

    printf(fails ? "STAGING TEST: %d FAILURE(S)\n" : "STAGING TEST PASS (%d checks ok)\n",
           fails ? fails : 43);
    return fails ? 1 : 0;
}
