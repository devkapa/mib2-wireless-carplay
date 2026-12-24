/* btiap_syms.h -- symbol/address map for injecting into stock K4525 btstack.
 *
 * Target binary: /eso/bin/apps/btstack
 * SHA-256:       dd80ce8f6d95589cc4db6674150a595b8412d132e2d9e689fbfe9f72e5789251
 * Load base:     0x00100000 (ELF EXEC, not PIE; addresses below are absolute, stable for this hash).
 *
 * All addresses in group B were pinned 2026-10-08 by capstone disassembly with GOT-relative
 * constant reconstruction (GOT base 0x2c1268; pool words are signed offsets from it), function
 * recovery from dynsym + BL targets + push-prologue heuristics, and cross-checked against two
 * independent stock consumers (HfRfCallback and SimClientRfCallback). Evidence per entry in
 * research/notes/2026-10-08_K4525_BTSTACK_IAP2_INJECTION_DESIGN.md (Q5 results table).
 */
#ifndef BTIAP_SYMS_H
#define BTIAP_SYMS_H

#include <stdint.h>

#define BTSTACK_PATH          "/eso/bin/apps/btstack"
#define BTSTACK_EXPECT_SHA256 "dd80ce8f6d95589cc4db6674150a595b8412d132e2d9e689fbfe9f72e5789251"

/* ---- Group A: exported in btstack's .dynsym -> bound BY NAME by the loader ---- */
/* The master Blue SDK context object (0x1bf26c bytes, BSS). Readiness gate reads bt[0x271]. */
extern uint8_t bt[];                                    /* 0x002d5914                          */

/* ---- Group B: private, bound BY ABSOLUTE ADDRESS (hash-gated) ---- */
typedef uint32_t BtStatus;                               /* 0 = BT_STATUS_SUCCESS               */

/* osapi.cxx (evidence: "stackMutex"/"osapi.hxx"/"lockStack"/"unlockStack" strings at the
 * function's log xrefs; 268/384 call sites = the whole API surface; every public wrapper
 * below is exactly: lockStack(); internal(); unlockStack();). NOT needed by this module
 * (we only call the public wrappers, which take the lock themselves) but pinned for the
 * record and for any future direct-internal call. */
typedef void (*fn_OSAPI_lockStack)(void);                /* 0x0027a144 */
typedef void (*fn_OSAPI_unlockStack)(void);              /* 0x0027a0b8 */

/* rfcomm.c public wrappers (each validates, locks, calls the internal, unlocks):
 *   RF_RegisterServerChannel(RfChannel *chan, U8 *scn [0 = auto-allocate], U8 priority 1..30)
 *     internal 0x2035c0 logs "Registered channel on service %d"; stores chan into the
 *     service table at bt+0x1bf1d0+scn*16; auto-alloc scans the 6 service slots.
 *   RF_DeregisterServerChannel(RfChannel *chan, U8 *scn)
 *   RF_AcceptChannel(RfChannel *chan, BOOL accept)  -> UA (0x73) / DM_F (0x1f); state must be 3
 *     (2026-10-09 O6 re-verification: the UA accept path 0x2773a0 sends the frame with no
 *     explicit credit value; initial peer credits come from the PN machinery inside the
 *     stack, identical to stock HF because our channel construction is byte-identical.)
 *   RF_AdvanceCredit(RfChannel *chan, U16 credits)  -> chan->txCredit += n (cap 0xff), send credits
 *   RF_SendData(RfChannel *chan, BtPacket *pkt)
 *     (2026-10-15 CORRECTION -- trial-13 "TX refused st=17" root cause. Full evidence:
 *     research/notes/2026-10-15_WCAR_TX_SEND_PIN_CORRECTION.md)
 *     0x2774dc is NOT RF_SendData. It is the client-side channel open,
 *     RF_OpenChannel(BtRemoteDevice *remDev, U8 priority, RfChannel *chan, U8 initialCredit):
 *     mux lookup by remDev (0x2026cc), L2CAP connect PSM 3 when absent (0x201c1c), DLCI-table
 *     register, PN negotiation (logs "Negotiation sent successfully to DLCI %d on mux %d",
 *     rfcomm.c), DLC state 6 pending. The 2026-10-09 O6 "instruction-by-instruction" decode
 *     read its arg2 checks -- chan callback@+8 nonzero, maxFrame@+0xc in [0x17,0x13ab],
 *     dlci@+0xe <= 0x3f -- as BtPacket fData/fDataLen/pri (the offsets coincide), invented a
 *     "23-byte floor" from the maxFrame >= 0x17 term, and inverted return 2 (PENDING =
 *     connect started; the stock sites 0x247388/0x24e468/0x24e95c/0x24e9d8 are CONNECT sites
 *     special-casing r0==2 as the normal case). Calling it as send with (chan, prio, pkt,
 *     credits) made it look up a mux by remDev=chan, miss, and L2CAP_Connect(..., remDev=chan)
 *     returned 0x11 at 0x201c70 because chan[0x26]==0: the constant st=17 of trial 13, with
 *     nothing ever queued (tx=0, txdone=0 for the whole session).
 *     The REAL RF_SendData is 0x277210(chan, pkt), pinned 2026-10-15 from the stock
 *     data-send sites (OBEX server 0x24df1c: sets pkt->fData(+8)/fDataLen(+0xc) right
 *     before the call, then tests r0==2 as accepted; OBEX client 0x24e... family, SIM
 *     0x24cecc). Decoded instruction by instruction:
 *       validate chan (0x202628: chan!=0, chan[0x5e]<=0x10, chan[0x5d]<=3) else 0x12;
 *       pkt!=0; fDataLen <= chan maxFrame(+0xc), or fDataLen < maxFrame when the mux runs
 *       credit-based flow control (mux flag bt+mux*0xaf8+0x1bc702 bit 0x80, set by the PN
 *       handler 0x20abf4; 0x2772e4) else 0x12; fData(+8)!=0 only checked when len != 0.
 *       There is NO minimum length. RF_FrameSize(chan) at 0x27708c returns exactly this cap
 *       (maxFrame - 1 under credit flow, maxFrame otherwise; 0 if not open) and every stock
 *       sender clamps with it; btiap uses maxFrame - 1 (valid in both modes; review
 *       2026-10-15);
 *       lockStack; 0x202658 must confirm this chan is the registered DLC AND chan[0x5c]==1
 *       (open) else return 1 (note: 1, not AdvanceCredit's 0x11);
 *       pkt[0x14]=chan owner back-ref; InsertTailList(chan+0x64, pkt) -- the packet node
 *       links (+0/+4) and +0x14 must stay untouched until RFE_TX_DONE; TX kick 0x202b1c
 *       unless the mux is flow-stalled; return 2.
 *     Returns: 2 (BT_STATUS_PENDING) = ACCEPTED and queued, the ONLY accepted value (stock
 *     sites test exactly r0==2); 1 = refused (DLC not established / not open);
 *     0x12 = refused (invalid parms, incl. len over the cap above). Caller keeps the packet
 *     on != 2. pkt+0xe is the U16 packet FLAGS word (not a priority): the UIH builder
 *     0x20b3ec rewrites it to (flags & 1) | 4 (owner INUSE bit kept, TAIL for the FCS), so
 *     btiap's value 7 reaches L2CAP as 5, the same as stock SIM's 1 -> 5.
 */
typedef BtStatus (*fn_RF_RegisterServerChannel)(void *chan, uint8_t *scn, uint8_t priority);
typedef BtStatus (*fn_RF_DeregisterServerChannel)(void *chan, uint8_t *scn);
typedef BtStatus (*fn_RF_AcceptChannel)(void *chan, int accept);
typedef BtStatus (*fn_RF_AdvanceCredit)(void *chan, uint16_t credits);
typedef BtStatus (*fn_RF_SendData)(void *chan, void *pkt);
/* RF_CloseChannel(RfChannel *chan) @0x277410 -- D-078 (2026-10-21 RE, three evidences, FACT-ARTIFACT):
 *   (1) structural: the one unknown wrapper inside the public RF_* cluster, between RF_AcceptChannel 0x277354 and
 *       the client open 0x2774dc; same prologue, same channel validator bl 0x202628 (as RF_SendData /
 *       RF_AdvanceCredit -> 0x12 on a bad channel), same lockStack 0x27a144 ... unlockStack 0x27a0b8 bracket;
 *   (2) behaviour: under the lock it finds the DLC's session entry and, via 0x2032d0, sends control octet 0x53
 *       (RFCOMM DISC with P/F; cf. RF_AcceptChannel's 0x73 UA / 0x1f DM) through 0x20b8ac, state byte -> 4;
 *   (3) 17 stock call sites, e.g. HfRfCallback 0x248540 / HfServiceConnectionCallback 0x245054
 *       `add r0, <ctx>, #0xc; bl 0x277410` with the same embedded RfChannel they pass to RF_AcceptChannel;
 *       OBEX close helper 0x24df3c `bl 0x277410; mov r0,#2`.
 *   Returns 2 = PENDING (DISC queued: success), 1 = DLC not open, 0x12 = bad channel, 0x13 = already closing;
 *   self-locking like RF_SendData (call it bare); the DLC teardown 0x20391c then reports RFE_CLOSED (4) to our
 *   callback (0x203988 `mov r2, #4`). */
typedef BtStatus (*fn_RF_CloseChannel)(void *chan);

/* ---- OI-1 connect-out (2026-10-27 RE): the stock HFP/SIM connect-out chain, so the car can
 * page the phone's iAP2 client service (…cafe) itself. Full evidence:
 * research/notes/2026-10-27_WCAR_OI1_CONNECT_OUT_RE.md. Every entry below is proven by TWO OR
 * THREE independent stock consumers (HF 0x247230/0x2472b4/0x244ee8/0x2461c8, SIM
 * 0x24b6a0/0x24b6c8/0x24b578) and each takes OSAPI::lockStack itself (verified brackets), so
 * all are called bare from the module's worker thread like the pins above. ---- */

/* profiles/common/conmgr.c: the ACL. CmgrHandler is EXACTLY 0x7c bytes owned by the caller;
 * Register memsets it, stores the callback at +0x08 and enlists it (list *(GOT+0xe94)+0x10).
 * SIM embeds handler+token adjacently (ctx+0xbc / ctx+0x138), proving the size. */
#define CMGR_HANDLER_SIZE  0x7c
/* CMGR callback: cb(handler, event, status); event 1 = data link connected (HF proceeds only
 * on status 0 at 0x244f78); 3 = down/error; 4/5/6 = audio-link family. */
#define CMGR_EVENT_DATA_LINK_CON 1
typedef BtStatus (*fn_CMGR_RegisterHandler)(void *handler, void *callback);   /* 0x24358c: 0 ok, 5 already, 0x12 null */
typedef BtStatus (*fn_CMGR_CreateDataLink)(void *handler, const uint8_t *bdaddr); /* 0x243544: 0 = ACL already up (proceed now), 2 = PENDING (page started, event 1 delivers), else error. 6 raw BD_ADDR bytes (it memcpy's them itself) */
typedef void    *(*fn_CMGR_GetRemoteDevice)(void *handler);                   /* 0x242688: [[h+0xc]+0x2c]; 0 without a link */

/* sdp/sdpclient.c: the …cafe query. SdpQueryToken layout (HF builder 0x247230, SIM 0x24b6a0,
 * internals of 0x1d0c20/0x1d0228 -- three independent confirmations of +0x08/+0x10/+0x14/+0x18).
 * Fields beyond +0x18 belong to the SDP client; we only READ +0x3c/+0x40/+0x44 after a
 * callback, exactly where HF (0x2470f4) and SIM (0x24b5f8) read them. */
#define SDPT_RMDEV     0x08   /* BtRemoteDevice* (from CMGR_GetRemoteDevice)          */
#define SDPT_TYPE      0x0c   /* U8 query type: 6 = service+attribute search (HF)      */
#define SDPT_PATTERN   0x10   /* const U8* pattern blob (see below)                    */
#define SDPT_PATLEN    0x14   /* U16 blob length through the attr-sequence end         */
#define SDPT_CB        0x18   /* SdpQueryCallback: cb(BtEvent*), eType@+0, token@+8    */
/* D-089 (trial 39): on a response PDU the client sets +0x30 = pdu + 5 (the parameters INSIDE the
 * received L2CAP packet) and +0x34 = their length (0x1cff04..0x1cff0c), then raises 0x46; the
 * parser reads exactly these two (0x1d0248 / 0x1d0254). The packet is only valid during the
 * callback, so the parse (and any copy) must happen there, as HF (0x2472b4) and SIM (0x24b6c8) do. */
#define SDPT_RSP       0x30   /* U8*  the answer's parameters (callback-time only)      */
#define SDPT_RSPLEN    0x34   /* U16  their length                                      */
#define SDPT_ATTRIB    0x36   /* U16 IN  parse selector: 4 = ProtocolDescriptorList    */
#define SDPT_INDEX     0x38   /* U16 IN  parse selector: 3 = the RFCOMM channel byte    */
#define SDPT_PMODE     0x3a   /* U8  parse mode: 2 after a 0x18 (resume), else 0 (SIM 0x24b5ac/0x24b674) */
#define SDPT_COUNT     0x3c   /* U16 OUT element count                                 */
#define SDPT_LEN       0x40   /* U16 OUT value length (1 for the channel byte)         */
#define SDPT_VALUE     0x44   /* U8*  OUT value                                        */
#define SDP_TOKEN_SIZE 0xa0   /* fields proven to +0x93; zeroed by us before each query */
/* SDP callback events (BtEvent eType): 0x46 = query response ready (parse now), 0x47 = query
 * error, 0x48 = query timeout (SdpQueryTimerFire 0x1cf7a0). */
#define SDE_QUERY_RSP     0x46
#define SDE_QUERY_ERR     0x47
#define SDE_QUERY_TIMEOUT 0x48
typedef BtStatus (*fn_SDP_Query)(void *token, uint8_t cont);        /* 0x1d0c20: cont 0 = fresh, 1 = continuation re-query (HF retries 0x18 exactly this way); ret 2 = PENDING */
typedef BtStatus (*fn_SDP_ParseAttributes)(void *token);            /* 0x1d0228: ret 0 = found (read COUNT/LEN/VALUE), 0x18 = continuation, 1 = not found */

/* Pattern blob for queryType 6 (HF instance at 0x2b2f98): seq{service UUIDs} 00 64
 * seq{attrIds} 00 -- maxByteCount 100 between the sequences, token+0x14 = bytes through the
 * attr-sequence end (HF: 11+1+1+14 = 27). The search-pattern validator 0x1d13b0 accepts
 * uuid128 elements (type 0x1c, size index 4 -> +17) -- stock only uses uuid16, but the
 * 128-bit walk exists, which is what makes the …cafe query possible at all. */
typedef BtStatus (*fn_RF_OpenChannel)(void *remDev, uint8_t serverChannel, void *chan, uint8_t initialCredit);
/* 0x2774dc -- pinned by D-053, arg2 CORRECTED 2026-10-27: HF passes ctx[0x1b1] and SIM
 * ctx[0xb8], both filled by the attr-4 parse from the phone's ProtocolDescriptorList
 * (0x247128..0x24712c / 0x24b5f8..0x24b63c): arg2 is the REMOTE SERVER CHANNEL, not a local
 * priority. Stock passes initialCredit 7 (both consumers). Requires the RfChannel to have
 * callback@+8, maxFrame@+0xc in [0x17,0x13ab], dlci@+0xe <= 0x3f -- g_chan qualifies, and
 * stock HF uses the SAME channel object for its server registration and client opens, so
 * reusing g_chan keeps iap_rf_event/bridge/credits/close unchanged on a client DLC. */

/* MeSendHciCommand(U16 opcode, U8 nparams) @0x1d22c8 -- sends one HCI command whose parameter
 * bytes the caller has already staged at bt+0x153 (BT_HCI_PARAM_OFF). FACT-ARTIFACT (2026-10-14
 * F2 RE): verified identical to the stock MeHandleAccessModeOp Write_Scan_Enable site (0x2083b8:
 * `and r6,#3; strb r6,[bt,#0x153]; movw r0,#0xc1a; mov r1,#1; bl 0x1d22c8`) and the ME EIR-send
 * site (0x1d5b00: FEC at bt+0x153, 240 EIR bytes memcpy'd to bt+0x154, `movw r0,#0xc52; mov
 * r1,#0xf1; bl 0x1d22c8`). The short entry stores the opcode at bt+0x1b44, sets the pending flag
 * bt+0x1ba0, and tail-calls the synchronous command pump. We call it ONLY under OSAPI::lockStack,
 * replicating the stock sends exactly (scan enable, and our own EIR). */
typedef BtStatus (*fn_MeSendHciCommand)(uint16_t opcode, uint8_t nparams);

/* sdpserv.c: SDP_AddRecord(SdpRecord *rec) — inserts into the server list, assigns the
 * record handle, bumps ServiceDatabaseState, notifies ME (EIR/COD regeneration, 0x1db4e0).
 * 9 stock callers (profile registration). Record layout (from the search handlers):
 *   node(8B list entry)@0, num(U8)@+8, SdpAttribute *attribs@+0xc, class masks@+0x1c/+0x1e/+0x20.
 * SdpAttribute (12 bytes): U16 id, U16 len, const U8 *value, U16 flags (+2 pad).  */
typedef BtStatus (*fn_SDP_AddRecord)(void *record);
typedef BtStatus (*fn_SDP_RemoveRecord)(void *record);
/* 2026-10-13 CORRECTION (BT chain review B1): the two addresses were swapped. FACT-ARTIFACT:
 *   0x0020725c = SDP_AddRecord: validator 0x204ad0 (0x12 on a bad record) -> lockStack ->
 *     already-listed check 0x1cc95c (returns 1 if present) -> InsertTailList 0x1cc8e8 on the
 *     list at bt+0x1bb184 -> handle from the counter at bt+0x1bb18c -> masks +0x1c/1e/20 = 0
 *     -> attrib[i].flags = 0 -> DB-state bump 0x204b60/0x204a58 -> EIR update 0x1db4e0.
 *   0x002071dc = SDP_RemoveRecord: lockStack -> returns 1 when the record is NOT listed,
 *     else RemoveEntryList 0x1cc938 + 0x204d0c ("Removed record is marked ...").
 * With the swap the module called RemoveRecord on a fresh record: 24 x "failed st=1", no
 * record, no bridge socket. */

/* ---- structure offsets (all FACT-ARTIFACT from the disassembly; see design note) ---- */
#define RFC_CALLBACK   0x08   /* RfChannel: RfCallback (void (*)(RfChannel*, RfCallbackParms*)) */
#define RFC_MAXFRAME   0x0c   /* U16; stock ESO sets 0x13ab (5035)                              */
#define RFC_DLCI       0x0e   /* U8                                                            */
#define RFC_STATE      0x5c   /* U8 (3 = conn-incoming when RF_AcceptChannel applies)          */
#define RFC_DLCI2      0x5d   /* U8 (frame-address dlci)                                       */
#define RFC_MUX        0x5f   /* U8                                                            */
#define RFC_TXCRED     0x86   /* U16 credit counter (RF_AdvanceCredit)                         */
#define RFC_PRIORITY   0x8b   /* U8                                                            */
#define RFC_TXSENT     0xa8   /* U16 TxSentCount: the stack RMWs it on every frame the DLC sends  */
                              /* (0x202a64 "Increment TxSentCount"; 2026-10-14 RX-path RE)      */
#define RFC_SIZE       0xc0   /* 2026-10-14 trial-10 FIX: was 0xa0, but the real RfChannel is     */
                              /* >=0xaa..<=0xb0 (HF embedding bound); the TxSentCount write at    */
                              /* +0xa8 landed past g_chan -> btstack died ~3 s after OPENED.      */
                              /* 0xc0 = 0xb0 rounded up, 8-aligned. FACT-ARTIFACT, see            */
                              /* research/notes/2026-10-14_WCAR_RFCOMM_RX_PATH_RE.md              */

#define BTP_NODE       0x00   /* BtPacket: ListEntry (8 B) -- rewritten by InsertTailList         */
#define BTP_DATA       0x08   /* U8* fData (validated by RF_SendData 0x277210)                 */
#define BTP_LEN        0x0c   /* U16 fDataLen (validated; must be <= chan maxFrame, no floor)  */
#define BTP_PRI        0x0e   /* really the U16 flags word; RFCOMM rewrites it to (f&1)|4      */
#define BTP_OWNER      0x14   /* RfChannel* back-ref written by RF_SendData when queueing      */
#define BTP_SIZE       0x98   /* covers all fields the stack touches incl. +0x14 owner         */

#define RFP_EVENT      0x00   /* RfCallbackParms: U8 event                                     */
#define RFP_U16_A      0x02   /* U16: TX_DONE status (0 = ok), CLOSED error                     */
#define RFP_U16_B      0x04
#define RFP_U8_C       0x06
#define RFP_LEN        0x08   /* U16 data length (DATA_IND)                                     */
#define RFP_UNION      0x0c   /* union { BtRemoteDevice *remDev; U8 *data; BtPacket *pkt }      */
#define RFP_SIZE       0x14

/* RFCOMM events, from the switch tables of HfRfCallback and SimClientRfCallback
 * (both decoded from the raw jump-table words; the two agree). Events 1..6 were
 * re-verified 2026-10-09 against the OBEX server callback (0x24df4c) and OBEX client
 * callback (0x24e2d8), whose per-event log strings name each one:
 *   1 OPEN_IND ("incoming"), 2 OPENED, 4 CLOSED ("Closed"), 5 DATA_IND ("Received %d bytes"),
 *   6 TX_DONE ("Transmit Complete") -- parms+0xc = the completed BtPacket*,
 *   parms+0x02 = status U16. Event 3 is a no-op in both OBEX handlers (unused). */
#define RFE_OPEN_IND   1      /* incoming server connection: call RF_AcceptChannel             */
#define RFE_OPENED     2
#define RFE_CLOSED     4
#define RFE_DATA_IND   5      /* parms+0x8 len, parms+0xc data                                 */
#define RFE_TX_DONE    6      /* parms+0xc = BtPacket*, parms+0x2 = status: the ONLY safe
                               * point to reuse that BtPacket again                            */

/* Readiness gate: bt[0x271] == 1. 2026-10-09 O6 re-verification: the field is a radio/
 * ME state, not "inquiry mode" as first believed -- ==1 is written at 0x1d37d8 exactly
 * when the controller init completes and the BD_ADDR at bt+0x1b4c becomes valid; the
 * stock EIR-update path (0x1db6e0) gates copying that BD_ADDR on the identical ==1
 * check and rejects <1/>1. Other writers: 0 (0x1d4260), 2 (0x1d4248 radio init,
 * 0x1d58c4 HCI init complete), 3 (0x1d5f74). Polling for ==1 is correct. */
#define BT_READY_OFF   0x271

/* The controller's own BD_ADDR, 6 bytes in HCI order (LSB first; display order = reversed).
 * 2026-10-13 (trial-4 finding: /var/bdaddr does not exist on the unit, so the file btstack
 * would send with Marvell 0xFC22 is absent and the chip keeps its own address):
 *   - HandleCompleteTaskRadioParms (0x1d3ad8), radio-init step 4, copies the Read_BD_ADDR
 *     command-complete parameters (params+4, after the status byte at params+3 is checked
 *     == 0) to bt+0x1b4c with memcpy(.., 6) at 0x1d3e60..0x1d3e74;
 *   - the radio-init completion (0x1d37c8..0x1d37dc) writes bt[0x271] = 1 and immediately
 *     passes bt+0x1b4c to DDB_Open (0x13236c) as the local address.
 * So the field is valid whenever the BT_READY_OFF gate above reads 1. State 3 (0x1d5f74)
 * is the de-init path (it calls the HCI teardown functions next). Read-only use. */
#define BT_BDADDR_OFF  0x1b4c

/* The local device name (what the phone lists and what the EIR carries). FACT-ARTIFACT:
 * ME_SetLocalDeviceName(const U8 *name, U8 len) at 0x1dd630 validates len <= 0xf9 and
 * (name[len-1] == 0 || len == 0xf8), then under OSAPI lockStack stores len at bt+0x1b58
 * and the caller's pointer (NOT a copy) at bt+0x1b54, and triggers the HCI
 * Write_Local_Name op (0x1d2f6c) + an EIR update (0x1db4e0). The Write_Local_Name builder
 * (0x1d34e4..0x1d3580) memcpy's from that pointer, so the buffer stays valid while set;
 * 0x1d49cc (de-init) clears both. Read under the stack lock, copy, unlock. */
#define BT_NAME_PTR_OFF 0x1b54
#define BT_NAME_LEN_OFF 0x1b58

/* HCI command parameter staging buffer inside the ME context: the caller writes the command's
 * parameter bytes here, then MeSendHciCommand(opcode, nparams) sends them (FACT-ARTIFACT 2026-10-14:
 * Write_Scan_Enable stages 1 byte at bt+0x153; Write_Extended_Inquiry_Response stages FEC at bt+0x153
 * and 240 EIR bytes at bt+0x154, nparams 0xf1). */
#define BT_HCI_PARAM_OFF 0x153
/* The live assembled EIR: *(bt+0x144) is the EIR source object; +0xc = FEC octet, +0xd = 240 EIR
 * bytes. Read-only capture reads from here; the stock regen (SDP add/remove 0x20725c/0x2071dc,
 * ME_SetLocalDeviceName 0x1dd630) rebuilds it and overwrites a custom EIR -> re-assert. */
#define BT_EIR_SRC_PTR_OFF 0x144
#define HCI_WRITE_SCAN_ENABLE 0x0c1a
#define HCI_WRITE_EIR         0x0c52
#define BT_SCAN_DISC_CONN     0x03   /* inquiry-scan(0x01) | page-scan(0x02) = discoverable+connectable */

/* The one place the pinned addresses live (binary dd80ce8f…, load base 0x00100000).
 * A host test can define BTIAP_TEST_ADDRS before including btiap.c to substitute
 * mock entry points and exercise the TX/RX logic on the host. */
struct btiap_private_addrs {
    fn_OSAPI_lockStack            OSAPI_lockStack;             /* 0x0027a144 */
    fn_OSAPI_unlockStack          OSAPI_unlockStack;           /* 0x0027a0b8 */
    fn_RF_RegisterServerChannel   RF_RegisterServerChannel;    /* 0x00277a30 */
    fn_RF_DeregisterServerChannel RF_DeregisterServerChannel;  /* 0x002779cc */
    fn_RF_AcceptChannel           RF_AcceptChannel;            /* 0x00277354 */
    fn_RF_AdvanceCredit           RF_AdvanceCredit;            /* 0x00277174 */
    fn_RF_SendData                RF_SendData;                 /* 0x00277210 (2026-10-15
                                                                  correction: was 0x2774dc,
                                                                  the client-side open --
                                                                  see note above) */
    fn_SDP_AddRecord              SDP_AddRecord;               /* 0x0020725c */
    fn_SDP_RemoveRecord           SDP_RemoveRecord;            /* 0x002071dc */
    fn_MeSendHciCommand           MeSendHciCommand;            /* 0x001d22c8 */
    fn_RF_CloseChannel            RF_CloseChannel;             /* 0x00277410 (D-078, see above) */
    /* OI-1 connect-out (2026-10-27 RE, note above; appended so earlier entries keep
     * their initializer positions and the committed artifacts stay diff-able) */
    fn_CMGR_RegisterHandler       CMGR_RegisterHandler;        /* 0x0024358c */
    fn_CMGR_CreateDataLink        CMGR_CreateDataLink;         /* 0x00243544 */
    fn_CMGR_GetRemoteDevice       CMGR_GetRemoteDevice;        /* 0x00242688 */
    fn_SDP_Query                  SDP_Query;                   /* 0x001d0c20 */
    fn_SDP_ParseAttributes        SDP_ParseAttributes;         /* 0x001d0228 */
    fn_RF_OpenChannel             RF_OpenChannel;              /* 0x002774dc */
};

#ifdef BTIAP_TEST_ADDRS
#define BTIAP_PRIVATE_ADDRS_INIT BTIAP_TEST_ADDRS
#else
#define BTIAP_PRIVATE_ADDRS_INIT {                       \
    (fn_OSAPI_lockStack)            0x0027a144,          \
    (fn_OSAPI_unlockStack)          0x0027a0b8,          \
    (fn_RF_RegisterServerChannel)   0x00277a30,          \
    (fn_RF_DeregisterServerChannel) 0x002779cc,          \
    (fn_RF_AcceptChannel)           0x00277354,          \
    (fn_RF_AdvanceCredit)           0x00277174,          \
    (fn_RF_SendData)                0x00277210,          \
    (fn_SDP_AddRecord)              0x0020725c,          \
    (fn_SDP_RemoveRecord)           0x002071dc,          \
    (fn_MeSendHciCommand)           0x001d22c8,          \
    (fn_RF_CloseChannel)            0x00277410,          \
    (fn_CMGR_RegisterHandler)       0x0024358c,          \
    (fn_CMGR_CreateDataLink)        0x00243544,          \
    (fn_CMGR_GetRemoteDevice)       0x00242688,          \
    (fn_SDP_Query)                  0x001d0c20,          \
    (fn_SDP_ParseAttributes)        0x001d0228,          \
    (fn_RF_OpenChannel)             0x002774dc,          \
}
#endif

/* Local socket the module serves and iap2btd connects to (raw RFCOMM payload bytes).
 * /dev/shmem is proven writable on this unit (stock iap2.log lives there). */
#define BTIAP_BRIDGE_SOCKET "/dev/shmem/wcar_iap2_bt"
#define BTIAP_LOG_PATH      "/dev/shmem/btiap.log"

#endif /* BTIAP_SYMS_H */
