/* iAP2 accessory-side protocol engine: link layer + control session messages + CarPlay bring-up.
 *
 * Transport agnostic: bytes in via iap2_link_feed(), bytes out via the tx callback, time via the
 * `now` (ms) argument. No heap, no stdio, no float; libc use is limited to memcpy/memset/memcmp so
 * it can be built with the project's freestanding ARM route (clang --target=armv7-unknown-none-eabi).
 *
 * Re-entrancy: do not call iap2_*_feed() from inside a tx callback (queue the bytes and feed later).
 *
 * Wire formats are taken from (evidence labels per AGENTS.md):
 *   FACT-ARTIFACT  stock driver log work/captures/2026-10-08_w2-trial3/wcar/w2/iap2_01_3453051.log
 *                  (probe, SYN / SYN+ACK, ACK, CSM, identification, authentication, 5702/5703)
 *   FACT-UPSTREAM  LIVI f-io/LIVI native/livi-helperd/crates/{iap2-link,iap2-csm,livi-runtime}
 *                  (detect/negotiate timers, session ids, BT identification, 4300/4301 layouts)
 */
#ifndef IAP2_H
#define IAP2_H

#include <stddef.h>
#include <stdint.h>
#ifdef IAP2_FREESTANDING          /* project route C: no sysroot, libc symbols come from the unit's libc.so.3 */
void  *memcpy(void *, const void *, size_t);
void  *memmove(void *, const void *, size_t);
void  *memset(void *, int, size_t);
int    memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int    strcmp(const char *, const char *);
#else
#include <string.h>
#endif

/* ---------- limits ---------- */
#define IAP2_RX_MAX    2048   /* largest link packet we accept on Bluetooth (advertised as max_len); out-of-order slot size */
#define IAP2_RX_BIG    65535  /* tunnel profile: largest link packet we accept (advertised max_len, as LIVI's 65535) */
#define IAP2_TX_MAX    1000   /* largest link packet we send (spec MTU guidance for BT) */
#define IAP2_WIN       5      /* our max outstanding packets (advertised and enforced) */
#define IAP2_PEND      8      /* messages queued while the TX window is full */
#define IAP2_HDR       9

/* ---------- link constants ---------- */
#define IAP2_SYN 0x80
#define IAP2_ACK 0x40
#define IAP2_EAK 0x20
#define IAP2_RST 0x10

#define IAP2_DETECT_RESEND_MS    1000   /* LIVI DETECT_RESEND_MS */
#define IAP2_NEGOTIATE_RESEND_MS  500   /* LIVI NEGOTIATE_RESEND_MS */

#define IAP2_SESS_CONTROL 10            /* LIVI CONTROL_SESSION_ID (stock car driver used 1/2/3) */
#define IAP2_SESS_FILE    12
#define IAP2_SESS_EA      11

typedef struct {
    uint8_t  max_out;      /* max outstanding packets the sender of this SYN can receive */
    uint16_t max_len;      /* max packet length it can receive */
    uint16_t retx_ms;      /* retransmission timeout */
    uint16_t ack_ms;       /* cumulative-ack timeout */
    uint8_t  max_retx;
    uint8_t  max_ack;
    uint8_t  nsess;
    struct { uint8_t id, kind, ver; } sess[4];   /* kind: 0 control, 1 file transfer, 2 EA */
} iap2_params;

enum { IAP2_ST_DETECT = 0, IAP2_ST_NEGOTIATE, IAP2_ST_UP };
enum { IAP2_DOWN_RST = 1, IAP2_DOWN_RETX = 2, IAP2_DOWN_RESYNC = 3, IAP2_DOWN_USER = 4 };

typedef struct iap2_link iap2_link;

typedef struct {
    int      initiator;     /* 1: send detect bytes + SYN (accessory role); 0: answer only */
    /* tunnel: the CarPlay iAP DataStream (a reliable byte stream; LIVI livi_sock.rs run_tunnel). Changes only:
     *  - initiator sends detect + SYN at once and never waits for a detect echo (LIVI initiate_negotiate=true);
     *  - a negotiated zero-ack link (max_retx 0 / max_ack 0 in the SYN+ACK we got, or in the one we sent as
     *    responder) means no retransmission window / no cumulative ACKs (LIVI LinkConfig zero_ack);
     *  - packets up to IAP2_RX_BIG are accepted. 0 = the Bluetooth behaviour, unchanged. */
    int      tunnel;
    uint8_t  init_seq;      /* initial sequence number for our SYN */
    iap2_params params;     /* what we can receive */
    void    *user;
    void   (*tx)(void *user, const uint8_t *data, size_t len);
    void   (*on_up)(void *user);
    void   (*on_down)(void *user, int reason);
    void   (*on_msg)(void *user, uint8_t sess, const uint8_t *payload, size_t len);
    void   (*log)(void *user, const char *line);
} iap2_link_cfg;

typedef struct { uint8_t seq; uint32_t sent_ms; uint8_t retx; uint16_t len; uint8_t sess; uint8_t data[IAP2_TX_MAX]; } iap2_txslot;
typedef struct { uint8_t used, seq; uint8_t sess; uint16_t len; uint8_t data[IAP2_RX_MAX]; } iap2_rxslot;
typedef struct { uint8_t sess; uint16_t len; uint8_t data[IAP2_TX_MAX]; } iap2_pend;

struct iap2_link {
    iap2_link_cfg cfg;
    int      state;
    iap2_params peer;
    uint8_t  ctrl_sess;     /* session id used for the control session (from the SYN+ACK) */
    int      no_retx, no_ack;   /* tunnel only: negotiated zero-ack link (see iap2_link_cfg.tunnel) */
    uint8_t  tx_seq;        /* last sequence number used */
    uint8_t  rx_seq;        /* last in-order sequence number received */
    uint8_t  syn_seq, peer_syn_seq;
    unsigned resets;
    uint32_t t_up;
    uint32_t t_detect, t_syn, t_ack;
    int      ack_pending, unacked_rx, detect_seen;
    int      win_n;         /* in flight */
    iap2_txslot win[IAP2_WIN];
    iap2_rxslot ooo[IAP2_WIN];
    iap2_pend pend[IAP2_PEND];
    int      pend_n;
    /* parser */
    uint8_t  rx[IAP2_RX_BIG + 16];
    size_t   rx_len;
    /* counters (tests / diagnostics) */
    uint32_t n_tx_pkts, n_rx_pkts, n_retx, n_bad_hdr, n_bad_payload, n_dup, n_ooo, n_eak_tx, n_eak_rx;
};

void iap2_link_init(iap2_link *l, const iap2_link_cfg *cfg, uint32_t now);
void iap2_link_feed(iap2_link *l, const uint8_t *data, size_t len, uint32_t now);
void iap2_link_tick(iap2_link *l, uint32_t now);
/* Queue/transmit one control-session payload (a CSM). 0 ok, -1 not up, -2 too big, -3 queue full. */
int  iap2_link_send(iap2_link *l, uint8_t sess, const uint8_t *payload, size_t len, uint32_t now);
/* ms until the next timer fires (0 = now); large value when idle. */
uint32_t iap2_link_next_deadline(const iap2_link *l, uint32_t now);
void iap2_link_reset(iap2_link *l, uint32_t now);

/* Packet helpers, exposed for the vector tests. Return total length. */
size_t iap2_pkt_build(uint8_t *out, uint8_t ctrl, uint8_t seq, uint8_t ack, uint8_t sess,
                      const uint8_t *payload, size_t plen);
uint8_t iap2_cksum(const uint8_t *d, size_t n);   /* two's complement of the byte sum */
size_t iap2_syn_payload(uint8_t *out, const iap2_params *p);
int    iap2_syn_parse(const uint8_t *d, size_t n, iap2_params *p);

/* ---------- control session messages (CSM): 40 40 | len | msgid | params ---------- */
typedef struct { uint8_t *buf; size_t cap, len; int err; } csm_w;
typedef struct { uint16_t id; const uint8_t *val; size_t len; } csm_param;
typedef struct { uint16_t msgid; const uint8_t *params; size_t plen; size_t total; } csm_msg;

void   csm_begin(csm_w *w, uint8_t *buf, size_t cap, uint16_t msgid);
void   csm_flag(csm_w *w, uint16_t id);
void   csm_u8(csm_w *w, uint16_t id, uint8_t v);
void   csm_u16(csm_w *w, uint16_t id, uint16_t v);
void   csm_u32(csm_w *w, uint16_t id, uint32_t v);
void   csm_bytes(csm_w *w, uint16_t id, const uint8_t *v, size_t n);
void   csm_str(csm_w *w, uint16_t id, const char *s);          /* NUL-terminated on the wire */
size_t csm_group_begin(csm_w *w, uint16_t id);
void   csm_group_end(csm_w *w, size_t off);
int    csm_end(csm_w *w);                                       /* patches length; <0 on overflow */

int    csm_parse(const uint8_t *d, size_t n, csm_msg *m);       /* 0 ok, <0 malformed */
/* Iterate params: returns next position or NULL at end/malformed. */
const uint8_t *csm_next(const uint8_t *p, const uint8_t *end, csm_param *out);
int    csm_find(const uint8_t *params, size_t plen, uint16_t id, csm_param *out);   /* first match */

/* ---------- accessory state machine ---------- */
typedef struct {
    char ssid[33];
    char passphrase[65];   /* NEVER logged */
    uint8_t security;      /* 0 none, 1 WEP, 2 WPA/WPA2, 3 WPA3 transition, 4 WPA3 */
    uint8_t channel;
} iap2_wifi;

typedef struct {
    char    ip[48];        /* IPv6 link-local of the AP interface, e.g. "fe80::1" */
    uint32_t port;
    char    device_id[32]; /* LIVI: AP MAC; format UNKNOWN for iOS acceptance */
    char    public_key[96];/* opaque string, LIVI passes config through. Encoding UNKNOWN */
    char    source_version[16];
} iap2_start;

typedef struct {
    char     name[40];            /* must equal the Bluetooth EIR local name */
    char     model[40], manufacturer[40], serial[40], fw[16], hw[16];
    uint8_t  bt_mac[6];           /* car Bluetooth address (BluetoothTransportComponent sub-id 3) */
    char     bt_comp_name[16];    /* LIVI "blue" */
    uint16_t bt_comp_id, wcp_comp_id;
    char     wcp_comp_name[40];   /* LIVI uses the SSID */
    int      with_location;       /* LocationInformationComponent (as the stock wired ident) */
    int      simplified_flow;     /* declare/handle 4300/4301 (iOS 14+ "no Bonjour" flow) */
    int      send_power_updates;  /* StartPowerUpdates after authentication (stock + LIVI do) */
    int      tunnel;              /* link over the CarPlay iAP DataStream: iap2_tunnel_params + link cfg tunnel=1.
                                   * Identification and messages are unchanged: LIVI runs the very same
                                   * run_accessory/build_identification over the tunnel as over Bluetooth. */
    int      now_playing;         /* D-073: declare 5000/5002 + 5001 and subscribe after AA05 (LIVI ident.rs/bringup.rs) */
    int      route_guidance;      /* D-079: RouteGuidanceDisplayComponent (30), 5200/5203 sent, 5201/5202 received */
    int      communications;      /* D-090: 4157/4159 sent, 4158 received: the carrier name + signal for the cluster */
    int      telephony;           /* D-097: call state + recents for the cluster, dial/accept/end from the wheel */
    int      rg_extra;            /* D-100: lanes (0x5204, component 30 sub-ids 7/8) + exit numbers; needs route_guidance */
} iap2_acc_cfg;

/* D-073 NowPlayingUpdate (0x5001) state, merged across partial updates (LIVI iap2-csm now_playing.rs):
 * group 0 MediaItemAttributes {1 title, 4 duration ms, 6 album, 12 artist}, group 1 PlaybackAttributes
 * {0 status 0 stop/1 play/2 pause/3 ff/4 rew, 1 elapsed ms, 7 app name}. Strings: UTF-8, control chars -> ' '. */
typedef struct {
    char     title[128], artist[128], album[128], app[64];
    int      status;              /* -1 unknown */
    uint32_t duration_ms, elapsed_ms;
    uint32_t updates;             /* 0x5001 messages merged since the session started */
} iap2_np;

/* D-079 route guidance (0x5201 RouteGuidanceUpdate + 0x5202 RouteGuidanceManeuverUpdate), merged across partial
 * updates (FACT-UPSTREAM LIVI iap2-csm route_guidance.rs / livi-core events.rs; mib2q-carplay-rgi rgd_tlv.h). Nothing
 * names Apple Maps: whichever CarPlay navigation app iOS forwards appears here, its SourceName in app. -1 = not sent. */
#define IAP2_RG_MAN 256           /* D-125: iOS sends every turn of the route at once and names the current one by index */
#define IAP2_RG_NOANGLE (-32768)
typedef struct {
    int      idx;                 /* maneuver index, -1 = free slot */
    int      type, side, junction, exit_angle;   /* 0x5202 3 / 8 / 9 / 11 (IAP2_RG_NOANGLE = none) */
    int64_t  dist_m;              /* 0x5202 5 distance between maneuvers, -1 */
    int      dist_unit;
    char     desc[96], after[96]; /* 0x5202 2 description, 4 road after the maneuver */
    char     exit[24];            /* D-100: 0x5202 13 exit number/name as signed */
} iap2_rg_man;
/* D-100 LaneGuidanceInfo (0x5204): sets of lanes sent ahead, each under an index; 0x5201 16 names the current one and
 * 18 says whether to show it (FACT-UPSTREAM elibosley/mib2-carplay-cluster docs, an Apple Maps capture) */
#define IAP2_LANE_SETS 64         /* D-125: kept here (iOS sends the lanes of the whole route too) */
#define IAP2_LANE_CAP  8          /* told to the phone, as before (lanes were right in the car) */
#define IAP2_LANES     12
#define IAP2_LANE_ANG  6
typedef struct { int pos, status, hl, nang, ang[IAP2_LANE_ANG]; } iap2_lane;   /* status 0 no, 1 usable, 2 best */
typedef struct { int idx, n; uint32_t age; iap2_lane lane[IAP2_LANES]; } iap2_lane_set;   /* idx -1 = free */
typedef struct {
    char     app[48];             /* 0x5201 19 SourceName */
    int      app_supp;            /* 0x5201 20 SourceSupportsRouteGuidance */
    int      state, mstate, visible;   /* 0x5201 1 (0 none 1 route 2 arrived 3 loading 4 locating 5 rerouting 6 proceed) / 2 / 15 */
    int64_t  dist_m, man_dist_m, tleft_s, eta;   /* 0x5201 7 / 10 / 6 / 5 */
    int      dist_unit, man_dist_unit;           /* 0x5201 9 / 12 (0 km 1 mi 2 m 3 yd 4 ft) */
    int      cur;                 /* 0x5201 13 first entry = the current maneuver index */
    int      count;               /* 0x5201 14 */
    char     road[96], dest[96];  /* 0x5201 3 current road, 4 destination */
    iap2_rg_man man[IAP2_RG_MAN];
    int      lane_sel, lane_show; /* 0x5201 16 / 18 */
    iap2_lane_set lanes[IAP2_LANE_SETS];
    uint32_t lane_age;
    uint32_t updates;             /* 5201/5202 messages merged since the session started */
} iap2_rg;

/* D-090 CommunicationsUpdate (0x4158), merged across partial updates. iAP2 parameter ids 0 SignalStrength (0-5),
 * 1 RegistrationStatus (0 unknown, 1 not registered, 2 searching, 3 denied, 4 home, 5 roaming, 6 emergency only),
 * 2 AirplaneModeStatus, 4 CarrierName (UTF-8; control chars -> ' '); 3 is the TTY status (D-097: D-090 asked for 3 and
 * would never have received the name - FACT-UPSTREAM mib2q-carplay-rgi capture, usenocturne iap2). -1 = not sent. The stock wired chain shows the
 * carrier on the cluster's phone screen from this message (dio_manager -> DSICarplay TelephonyState.mobileOperator). */
typedef struct {
    char     carrier[64];
    int      signal, reg, airplane;
    uint32_t updates;             /* 0x4158 messages merged since the session started */
} iap2_comm;

/* D-097 telephony (FACT-UPSTREAM mib2q-carplay-rgi IAP2_COMMUNICATIONS, usenocturne iap2):
 * 0x4155 CallStateUpdate {0 number, 1 name, 2 status, 3 direction, 4 call UUID}, one call per message;
 * 0x4171 ListUpdate {1 recents entry (repeated group) {0 index, 1 number, 2 name, 6 type, 7 unix time}, 2 count}.
 * Numbers and names go only to the RAM snapshot for the cluster, never to a log. */
#define IAP2_TEL_CALLS   4
#define IAP2_TEL_RECENTS 12        /* the most a CarPlay accessory may ask for */
#define IAP2_TEL_FAVS    8         /* D-100 */
typedef struct {
    int      used;
    int      status;               /* 0 disconnected 1 sending 2 ringing 3 connecting 4 active 5 held 6 disconnecting */
    int      dir;                  /* 0 unknown 1 incoming 2 outgoing */
    char     uuid[48], num[48], name[72];
} iap2_call;
typedef struct {
    int      used;
    int      type;                 /* 1 incoming 2 outgoing 3 missed; 0 unknown */
    int64_t  when;                 /* seconds since 1970 */
    char     num[48], name[72];
} iap2_recent;
typedef struct {
    iap2_call   call[IAP2_TEL_CALLS];
    iap2_recent rec[IAP2_TEL_RECENTS];
    int         nrec;              /* the phone's RecentsListCount, clipped; -1 = no list yet */
    iap2_recent fav[IAP2_TEL_FAVS]; /* D-100: 0x4171 6 {0 index, 1 number, 2 name}, 7 count */
    int         battery, charging; /* D-100: 0xAE01 6 percent, 5 (0 no, 1 charging, 2 charged); -1 = not sent */
    uint32_t    updates;
} iap2_tel;
enum { IAP2_TEL_NONE = 0, IAP2_TEL_DIAL, IAP2_TEL_REDIAL, IAP2_TEL_ACCEPT, IAP2_TEL_END };

enum {
    IAP2_EV_LINK_UP = 1, IAP2_EV_LINK_DOWN, IAP2_EV_IDENT_SENT, IAP2_EV_IDENT_ACCEPTED,
    IAP2_EV_IDENT_REJECTED, IAP2_EV_AUTH_OK, IAP2_EV_AUTH_FAIL, IAP2_EV_WIFI_REQUESTED,
    IAP2_EV_WIFI_SENT, IAP2_EV_WCP_UPDATE, IAP2_EV_PHONE_TRANSPORT_ID, IAP2_EV_CARPLAY_OFFER,
    IAP2_EV_START_SENT, IAP2_EV_ERROR, IAP2_EV_UNKNOWN_MSG
};

typedef struct {
    void *user;
    void (*tx)(void *user, const uint8_t *data, size_t len);
    /* IAP2_MFI_HELD = not now, the chip was not touched (the stock driver may still own it): the engine asks again from
     * its tick until it answers (D-110). Any other value <= 0 is final. */
#define IAP2_MFI_HELD (-2)
    /* MFi coprocessor: return length or <0. On the unit this is the ACP register protocol on /dev/i2cmfi. */
    int  (*mfi_cert)(void *user, uint8_t *out, size_t cap);
    int  (*mfi_sign)(void *user, const uint8_t *challenge, size_t n, uint8_t *out, size_t cap);
    int  (*wifi_get)(void *user, iap2_wifi *out);                 /* 0 ok */
    int  (*start_get)(void *user, iap2_start *out);               /* simplified flow only, 0 ok */
    void (*event)(void *user, int ev, const char *text);
    void (*log)(void *user, const char *line);                   /* optional; never receives secrets */
    void (*now_playing)(void *user, const iap2_np *np);          /* D-073: after each 0x5001 / on link down */
    void (*route_guidance)(void *user, const iap2_rg *rg);       /* D-079: after each 0x5201/0x5202 / on link down */
    void (*communications)(void *user, const iap2_comm *c);     /* D-090: after each 0x4158 / on link down */
    void (*telephony)(void *user, const iap2_tel *t);           /* D-097: after each 0x4155/0x4171 / on link down */
    /* D-097: takes the one pending request (IAP2_TEL_*) out of its mailbox; num filled for DIAL. IAP2_TEL_NONE = none */
    int  (*tel_get)(void *user, char *num, size_t cap);
    /* D-079 location: the car's current NMEA sentences ("$...*hh" lines) and their snapshot seq; length or <0 */
    int  (*loc_get)(void *user, char *out, size_t cap, uint32_t *seq);
} iap2_acc_ops;

typedef struct {
    iap2_link link;
    iap2_acc_cfg cfg;
    iap2_acc_ops ops;
    int ident_excluded;            /* bitmask of dropped optional components after a 1D03 */
    int ident_tries;
    int ident_sent, ident_accepted, authed, wifi_sent_n, offered, start_sent;
    int wcp_status;                /* last 4E0D status byte, -1 none */
    char phone_transport[64];      /* phone BT transport id from 4300 / 4E0E, hex text */
    uint8_t phone_mac[6];
    int have_phone_mac;
    uint32_t now;                  /* time of the call currently being processed */
    int mfi_wait;                  /* D-110: the phone's request still to be answered: 1 certificate, 2 challenge, 0 none */
    uint32_t t_mfi, t_mfi0;        /* last try, first refusal */
    uint8_t mfi_chal[128];
    size_t mfi_chal_n;
    int start_pending;             /* simplified flow: 4301 waiting for the AP to be ready */
    uint32_t t_start, t_start0;
    iap2_np np;                    /* D-073 */
    iap2_rg rg;                    /* D-079 */
    iap2_comm comm;                /* D-090 */
    iap2_tel tel;                  /* D-097 */
    uint32_t tel_last_ms;
    uint32_t rg_logged;            /* D-133: 5201 field lists written to the log so far */
    uint32_t comm_logged;          /* D-090: 4158 parameter dumps written to the log so far */
    int loc_mask;                  /* D-079: phone's FFFA subscription, bit 0 GGA, bit 1 RMC (0 = none) */
    uint32_t loc_min_ms, loc_last_ms, loc_last_seq, loc_last_log;
    uint32_t rg_last_ms;               /* D-103: when the guiding app last reported */
    int loc_have_seq;
    uint32_t loc_sent, loc_stale, loc_bad;
    /* D-079: the phone's UTC from 0x4E0B DeviceTimeUpdate (param 0, seconds since 1970 - LIVI steps its clock with it):
     * this car's own clock starts at 1970 on every boot, so NMEA times come from here */
    int64_t dev_utc_s;
    uint32_t dev_utc_at;
    int have_dev_utc;
} iap2_acc;

void iap2_acc_init(iap2_acc *a, const iap2_acc_cfg *cfg, const iap2_acc_ops *ops, int initiator, uint32_t now);
void iap2_acc_feed(iap2_acc *a, const uint8_t *d, size_t n, uint32_t now);
void iap2_acc_tick(iap2_acc *a, uint32_t now);
/* default parameters for the Bluetooth link (MH2p BT profile adapted; see notes) */
void iap2_default_params(iap2_params *p);
/* tunnel link profile = LIVI run_tunnel: LinkConfig{max_outgoing 4, control_version 2, zero_ack} ->
 * 01 04 FFFF 0000 0000 00 00 | 0A 00 02 | 0B 02 01 | 0C 01 02 */
void iap2_tunnel_params(iap2_params *p);
/* identification only (exposed so tests can inspect it); returns CSM length or <0 */
int  iap2_build_ident(const iap2_acc *a, uint8_t *out, size_t cap);
/* D-079: one NMEA 0183 sentence "$...*hh" (no CRLF) is printable, <= 82 chars and its checksum matches */
int  iap2_nmea_ok(const char *line, size_t n);
/* D-097: digits, * and #, one leading +, 1..40 characters - the only thing ever sent as a dial string */
int  iap2_dial_ok(const char *num);

#endif
