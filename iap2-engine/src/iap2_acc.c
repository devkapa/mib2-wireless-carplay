/* Accessory-side iAP2 bring-up over Bluetooth, modelled on LIVI bringup.rs / ident.rs:
 *   phone 1D00 StartIdentification  -> 1D01 IdentificationInformation (BT + WirelessCarPlay components)
 *   phone 1D02 accepted | 1D03 rejected (drop optional components, resend)
 *   phone AA00 -> AA01 certificate; AA02 challenge -> AA03 signature; AA05 success
 *   car   AE00 StartPowerUpdates (as the stock driver and LIVI do)
 *   phone 5702 -> car 5703 {ssid, passphrase, security, channel}
 *   phone 4E0D WirelessCarPlayUpdate, 4E0E DeviceTransportIdentifierNotification (recorded)
 *   phone 4300 CarPlayAvailability -> car 4301 CarPlayStartSession (only when cfg.simplified_flow)
 *   car   5000 StartNowPlayingUpdates right after AA05; phone 5001 NowPlayingUpdate (only when cfg.now_playing, D-073)
 * cfg.tunnel (iAP2 over the CarPlay iAP DataStream) changes only the link profile: LIVI runs the same
 * run_accessory (identification, auth, then reactive 5702/4300 answers) over the tunnel as over Bluetooth.
 * The passphrase is only ever written into 5703 / 4301 payloads, never into logs or events. */
#include "iap2.h"
extern int snprintf(char *, size_t, const char *, ...);   /* no <stdio.h> in the car build */

enum {
    M_START_IDENT = 0x1D00, M_IDENT = 0x1D01, M_IDENT_OK = 0x1D02, M_IDENT_REJ = 0x1D03,
    M_AUTH_REQ_CERT = 0xAA00, M_AUTH_CERT = 0xAA01, M_AUTH_REQ_CHAL = 0xAA02, M_AUTH_RESP = 0xAA03,
    M_AUTH_FAIL = 0xAA04, M_AUTH_OK = 0xAA05, M_START_POWER = 0xAE00, M_POWER_UPDATE = 0xAE01,
    M_WIFI_REQ = 0x5702, M_WIFI_INFO = 0x5703,
    M_LANG = 0x4E0A, M_TIME = 0x4E0B, M_WCP_UPDATE = 0x4E0D, M_DEV_TRANSPORT = 0x4E0E,
    M_CP_AVAIL = 0x4300, M_CP_START = 0x4301,
    M_NP_START = 0x5000, M_NP_UPDATE = 0x5001, M_NP_STOP = 0x5002,
    M_RG_START = 0x5200, M_RG_UPDATE = 0x5201, M_RG_MAN = 0x5202, M_RG_STOP = 0x5203, M_RG_LANES = 0x5204,
    M_LOC_START = 0xFFFA, M_LOC_INFO = 0xFFFB, M_LOC_STOP = 0xFFFC,
    M_COMM_START = 0x4157, M_COMM_UPDATE = 0x4158, M_COMM_STOP = 0x4159,  /* D-090 (stock dio_manager.json ids) */
    M_CALL_START = 0x4154, M_CALL_UPDATE = 0x4155, M_CALL_STOP = 0x4156,  /* D-097 */
    M_CALL_INIT = 0x415A, M_CALL_ACCEPT = 0x415B, M_CALL_END = 0x415C,
    M_LIST_START = 0x4170, M_LIST_UPDATE = 0x4171, M_LIST_STOP = 0x4172
};
#define RG_COMP_ID 3              /* D-079: component ids 0..2 are taken (location 0, wireless CarPlay 1, Bluetooth 2) */

#define EXCL_LOCATION 1
/* Message-list fallback (trial 14, 2026-10-15: the phone answered 1D03 naming params 6 and 7 and
 * nothing else). 1D03 names only the list, never the offending message, so each retry sheds one
 * optional feature and keeps the wireless CarPlay core (5702/5703, 4E0D/4E0E). */
#define EXCL_LANG     2   /* 4E0A DeviceLanguageUpdate: the one id we declared that LIVI does not */
#define EXCL_POWER    4   /* AE00/AE02 sent + AE01 received, and the post-auth power subscription */
#define EXCL_TIME     8   /* 4E0B DeviceTimeUpdate */
#define EXCL_NP      16   /* D-073 5000/5002 + 5001 Now Playing */
#define EXCL_RG      32   /* D-079 RouteGuidanceDisplayComponent (30) + 5200/5201/5202/5203: shed before NP */
#define EXCL_COMM    64   /* D-090 4157/4159 + 4158 communications */
#define EXCL_TEL    128   /* D-097 call state, call control, recents: shed before everything older on the tunnel */
#define EXCL_RGX    256   /* D-100 lanes + exit numbers: the newest, shed first; plain route guidance stays */

static void ev(iap2_acc *a, int e, const char *t) { if (a->ops.event) a->ops.event(a->ops.user, e, t); }
static void lg(iap2_acc *a, const char *t) { if (a->ops.log) a->ops.log(a->ops.user, t); }

static size_t hexs(char *o, size_t cap, const uint8_t *d, size_t n)
{
    static const char H[] = "0123456789ABCDEF";
    size_t i, k = 0;
    for (i = 0; i < n && k + 3 < cap; i++) { o[k++] = H[d[i] >> 4]; o[k++] = H[d[i] & 15]; }
    o[k] = 0;
    return k;
}

static int send_csm(iap2_acc *a, csm_w *w)
{
    int n = csm_end(w);
    if (n < 0) { ev(a, IAP2_EV_ERROR, "message too large for buffer"); return -1; }
    return iap2_link_send(&a->link, a->link.ctrl_sess, w->buf, (size_t)n, a->now);
}

static void put_ids(uint8_t *o, size_t *n, const uint16_t *ids, size_t cnt)
{
    size_t i;
    for (i = 0; i < cnt; i++) { o[(*n)++] = (uint8_t)(ids[i] >> 8); o[(*n)++] = (uint8_t)ids[i]; }
}

int iap2_build_ident(const iap2_acc *a, uint8_t *out, size_t cap)
{
    csm_w w;
    uint8_t sent[64], recv[64];
    size_t ns = 0, nr = 0, g;
    const iap2_acc_cfg *c = &a->cfg;
    int loc = c->with_location && !(a->ident_excluded & EXCL_LOCATION);
    int power = c->send_power_updates && !(a->ident_excluded & EXCL_POWER);
    int np = c->now_playing && !(a->ident_excluded & EXCL_NP);
    int rg = c->route_guidance && !(a->ident_excluded & EXCL_RG);
    int comm = c->communications && !(a->ident_excluded & EXCL_COMM);
    int tel = c->telephony && !(a->ident_excluded & EXCL_TEL);
    int rgx = rg && c->rg_extra && !(a->ident_excluded & EXCL_RGX);

    {   /* messages the accessory sends (it may only send what it declares) */
        uint16_t s[24];
        size_t k = 0;
        if (power) { s[k++] = M_START_POWER; s[k++] = 0xAE02; }
        s[k++] = M_WIFI_INFO;
        if (np) { s[k++] = M_NP_START; s[k++] = M_NP_STOP; }
        if (rg) { s[k++] = M_RG_START; s[k++] = M_RG_STOP; }
        if (comm) { s[k++] = M_COMM_START; s[k++] = M_COMM_STOP; }
        if (tel) {          /* call control is only accepted together with 4154 + 4155, the lists with 4170 + 4171 */
            s[k++] = M_CALL_START; s[k++] = M_CALL_STOP;
            s[k++] = M_CALL_INIT; s[k++] = M_CALL_ACCEPT; s[k++] = M_CALL_END;
            s[k++] = M_LIST_START; s[k++] = M_LIST_STOP;
        }
        if (c->simplified_flow) s[k++] = M_CP_START;
        put_ids(sent, &ns, s, k);
    }
    {   /* messages the accessory accepts from the phone */
        uint16_t r[24];
        size_t k = 0;
        /* no EA00/EA01 (Start/StopExternalAccessoryProtocolSession): we declare no
         * SupportedExternalAccessoryProtocol (param 10) and never answer an EA session; LIVI only
         * declares them alongside its own EA protocol. One of the trial-14 1D03 suspects. */
        if (power) r[k++] = 0xAE01;
        if (!(a->ident_excluded & EXCL_LANG)) r[k++] = M_LANG;
        if (!(a->ident_excluded & EXCL_TIME)) r[k++] = M_TIME;
        r[k++] = M_WCP_UPDATE; r[k++] = M_DEV_TRANSPORT; r[k++] = M_WIFI_REQ;
        if (np) r[k++] = M_NP_UPDATE;
        if (rg) { r[k++] = M_RG_UPDATE; r[k++] = M_RG_MAN; }
        if (rgx) r[k++] = M_RG_LANES;
        if (comm) r[k++] = M_COMM_UPDATE;
        if (tel) { r[k++] = M_CALL_UPDATE; r[k++] = M_LIST_UPDATE; }
        if (loc) { r[k++] = 0xFFFA; r[k++] = 0xFFFC; }
        if (c->simplified_flow) r[k++] = M_CP_AVAIL;
        put_ids(recv, &nr, r, k);
    }
    if (loc) { /* FFFB LocationInformation is declared as sent only with the component */
        sent[ns++] = 0xFF; sent[ns++] = 0xFB;
    }

    csm_begin(&w, out, cap, M_IDENT);
    csm_str(&w, 0, c->name);
    csm_str(&w, 1, c->model);
    csm_str(&w, 2, c->manufacturer);
    csm_str(&w, 3, c->serial);
    csm_str(&w, 4, c->fw);
    csm_str(&w, 5, c->hw);
    csm_bytes(&w, 6, sent, ns);
    csm_bytes(&w, 7, recv, nr);
    csm_u8(&w, 8, 0);                    /* PowerSourceType / providing capability: none */
    csm_u16(&w, 9, 20);                  /* MaximumCurrentDrawnFromDevice (LIVI value) */
    csm_str(&w, 12, "en");
    csm_str(&w, 13, "en");
    csm_str(&w, 13, "de");
    g = csm_group_begin(&w, 17);         /* BluetoothTransportComponent */
    csm_u16(&w, 0, c->bt_comp_id);
    csm_str(&w, 1, c->bt_comp_name);
    csm_flag(&w, 2);                     /* TransportSupportsiAP2Connection */
    csm_bytes(&w, 3, c->bt_mac, 6);      /* BluetoothTransportMediaAccessControlAddress */
    csm_group_end(&w, g);
    if (loc) {
        g = csm_group_begin(&w, 22);     /* LocationInformationComponent, as in the stock wired ident */
        csm_u16(&w, 0, 0);
        csm_str(&w, 1, "Location");
        csm_flag(&w, 17);                /* GlobalPositioningSystemFixData */
        csm_flag(&w, 18);                /* RecommendedMinimumSpecificGPSTransitData */
        csm_group_end(&w, g);
    }
    if (rg) {   /* D-079 RouteGuidanceDisplayComponent, LIVI ident.rs values (2..5 max lengths 128, 6 storage 0) */
        g = csm_group_begin(&w, 30);
        csm_u16(&w, 0, RG_COMP_ID);
        csm_str(&w, 1, c->name);
        csm_u16(&w, 2, 128);             /* MaxCurrentRoadNameLength */
        csm_u16(&w, 3, 128);             /* MaxDestinationNameLength */
        csm_u16(&w, 4, 128);             /* MaxAfterManeuverRoadNameLength */
        csm_u16(&w, 5, 128);             /* MaxManeuverDescriptionLength */
        csm_u16(&w, 6, 0);               /* MaxGuidanceManeuverStorageCapacity */
        if (rgx) {
            csm_u16(&w, 7, 64);          /* MaxLaneGuidanceDescriptionLength */
            csm_u16(&w, 8, IAP2_LANE_CAP);   /* MaxLaneGuidanceStorageCapacity */
        }
        csm_group_end(&w, g);
    }
    g = csm_group_begin(&w, 24);         /* WirelessCarPlayTransportComponent */
    csm_u16(&w, 0, c->wcp_comp_id);
    csm_str(&w, 1, c->wcp_comp_name);
    csm_flag(&w, 2);                     /* TransportSupportsiAP2Connection */
    csm_flag(&w, 4);                     /* TransportSupportsCarPlay */
    csm_group_end(&w, g);
    return csm_end(&w);
}

/* ---------- senders ---------- */

static void send_ident(iap2_acc *a)
{
    uint8_t buf[IAP2_TX_MAX];
    csm_w w;
    int n = iap2_build_ident(a, buf, sizeof(buf));
    (void)w;
    if (n < 0) { ev(a, IAP2_EV_ERROR, "identification does not fit"); return; }
    if (iap2_link_send(&a->link, a->link.ctrl_sess, buf, (size_t)n, a->now) == 0) {
        /* name the declared message lists in the event: 1D03 only says WHICH list was refused */
        char t[320] = "1D01 sent sent=";
        size_t k = strlen(t);
        csm_msg m;
        csm_param p6, p7;
        if (csm_parse(buf, (size_t)n, &m) == 0 && csm_find(m.params, m.plen, 6, &p6) == 0 &&
            csm_find(m.params, m.plen, 7, &p7) == 0) {
            k += hexs(t + k, sizeof(t) - k, p6.val, p6.len);
            if (k + 6 < sizeof(t)) { memcpy(t + k, " recv=", 7); k += 6; }
            hexs(t + k, sizeof(t) - k, p7.val, p7.len);
        }
        a->ident_sent = 1;
        ev(a, IAP2_EV_IDENT_SENT, t);
    }
}

/* D-110: at the unit's start the chip is off limits until the monitor has seen that the stock driver is absent. A phone that
 * asks in that time was left without an answer for good. Its request is kept and tried again from the tick. */
enum { MFI_NONE = 0, MFI_CERT, MFI_CHAL };
static void mfi_hold(iap2_acc *a, int what)
{
    if (a->mfi_wait != what) {
        a->mfi_wait = what;
        a->t_mfi0 = a->now;
        lg(a, "mfi: chip not free yet, the phone's request is kept");
    }
    a->t_mfi = a->now;
}

static void send_cert(iap2_acc *a)
{
    uint8_t buf[IAP2_TX_MAX], cert[IAP2_TX_MAX];
    csm_w w;
    int n = a->ops.mfi_cert ? a->ops.mfi_cert(a->ops.user, cert, sizeof(cert) - 12) : -1;
    if (n == IAP2_MFI_HELD) { mfi_hold(a, MFI_CERT); return; }
    a->mfi_wait = MFI_NONE;
    if (n <= 0) { ev(a, IAP2_EV_ERROR, "mfi certificate unavailable"); return; }
    csm_begin(&w, buf, sizeof(buf), M_AUTH_CERT);
    csm_bytes(&w, 0, cert, (size_t)n);
    send_csm(a, &w);
}

static void send_signature(iap2_acc *a, const uint8_t *chal, size_t cn)
{
    uint8_t buf[IAP2_TX_MAX], sig[256];
    csm_w w;
    int n = a->ops.mfi_sign ? a->ops.mfi_sign(a->ops.user, chal, cn, sig, sizeof(sig)) : -1;
    if (n == IAP2_MFI_HELD && cn <= sizeof(a->mfi_chal)) {
        if (chal != a->mfi_chal) { memcpy(a->mfi_chal, chal, cn); a->mfi_chal_n = cn; }
        mfi_hold(a, MFI_CHAL);
        return;
    }
    a->mfi_wait = MFI_NONE;
    if (n <= 0) { ev(a, IAP2_EV_ERROR, "mfi signature failed"); return; }
    csm_begin(&w, buf, sizeof(buf), M_AUTH_RESP);
    csm_bytes(&w, 0, sig, (size_t)n);
    send_csm(a, &w);
}

static void mfi_tick(iap2_acc *a)
{
    if (!a->mfi_wait || (int32_t)(a->now - a->t_mfi) < 500) return;
    if ((int32_t)(a->now - a->t_mfi0) >= 120000) {
        a->mfi_wait = MFI_NONE;
        ev(a, IAP2_EV_ERROR, "mfi chip not free after 120 s; authentication abandoned");
    } else if (a->mfi_wait == MFI_CERT) send_cert(a);
    else send_signature(a, a->mfi_chal, a->mfi_chal_n);
}

static void send_power_subscription(iap2_acc *a)
{
    uint8_t buf[64];
    csm_w w;
    csm_begin(&w, buf, sizeof(buf), M_START_POWER);
    csm_flag(&w, 0);    /* MaximumCurrentDrawnFromAccessory */
    csm_flag(&w, 1);    /* DeviceBatteryWillChargeIfPowerIsPresent */
    csm_flag(&w, 5);    /* BatteryChargingState */
    csm_flag(&w, 6);    /* BatteryChargeLevel */
    send_csm(a, &w);
}

/* D-073: LIVI bringup.rs subscriptions() - title, duration, album, artist; status, elapsed, app name. Artwork
 * (MediaItem 26) is left out: it arrives on a file-transfer session, which on_msg does not serve. */
static void send_now_playing_subscription(iap2_acc *a)
{
    uint8_t buf[96];
    csm_w w;
    size_t g;
    csm_begin(&w, buf, sizeof(buf), M_NP_START);
    g = csm_group_begin(&w, 0);          /* MediaItemAttributes */
    csm_flag(&w, 1);                     /* title */
    csm_flag(&w, 4);                     /* duration ms */
    csm_flag(&w, 6);                     /* album */
    csm_flag(&w, 12);                    /* artist */
    csm_group_end(&w, g);
    g = csm_group_begin(&w, 1);          /* PlaybackAttributes */
    csm_flag(&w, 0);                     /* status */
    csm_flag(&w, 1);                     /* elapsed ms */
    csm_flag(&w, 7);                     /* app name */
    csm_group_end(&w, g);
    if (send_csm(a, &w) == 0) lg(a, "5000 StartNowPlayingUpdates sent (title, duration, album, artist; status, elapsed, app)");
}

static void np_str(char *dst, size_t cap, const csm_param *p)
{
    size_t n = p->len, i;
    while (n && p->val[n - 1] == 0) n--;             /* the wire string carries its NUL */
    if (n > cap - 1) n = cap - 1;
    for (i = 0; i < n; i++) dst[i] = (p->val[i] < 0x20 || p->val[i] == 0x7f) ? ' ' : (char)p->val[i];
    dst[n] = 0;
}

static uint32_t np_u32(const csm_param *p)
{
    uint32_t v = 0;
    size_t i;
    for (i = 0; i < p->len && i < 4; i++) v = (v << 8) | p->val[i];
    return v;
}

static void on_now_playing(iap2_acc *a, const csm_msg *m)
{
    csm_param g, c;
    if (csm_find(m->params, m->plen, 0, &g) == 0) {
        if (csm_find(g.val, g.len, 1, &c) == 0) np_str(a->np.title, sizeof a->np.title, &c);
        if (csm_find(g.val, g.len, 4, &c) == 0) a->np.duration_ms = np_u32(&c);
        if (csm_find(g.val, g.len, 6, &c) == 0) np_str(a->np.album, sizeof a->np.album, &c);
        if (csm_find(g.val, g.len, 12, &c) == 0) np_str(a->np.artist, sizeof a->np.artist, &c);
    }
    if (csm_find(m->params, m->plen, 1, &g) == 0) {
        if (csm_find(g.val, g.len, 0, &c) == 0 && c.len) a->np.status = c.val[0];
        if (csm_find(g.val, g.len, 1, &c) == 0) a->np.elapsed_ms = np_u32(&c);
        if (csm_find(g.val, g.len, 7, &c) == 0) np_str(a->np.app, sizeof a->np.app, &c);
    }
    a->np.updates++;
    if (a->ops.now_playing) a->ops.now_playing(a->ops.user, &a->np);
}

static void np_clear(iap2_acc *a)
{
    int had = a->np.updates != 0;
    memset(&a->np, 0, sizeof a->np);
    a->np.status = -1;
    if (had && a->ops.now_playing) a->ops.now_playing(a->ops.user, &a->np);
}

/* ---------- D-090 communications (the carrier name for the cluster) ---------- */

/* presence flags for the four values the stock cluster shows: signal, registration, airplane mode, carrier */
static void send_comm_subscription(iap2_acc *a)
{
    uint8_t buf[48];
    csm_w w;
    csm_begin(&w, buf, sizeof(buf), M_COMM_START);
    csm_flag(&w, 0);                     /* SignalStrength */
    csm_flag(&w, 1);                     /* RegistrationStatus */
    csm_flag(&w, 2);                     /* AirplaneModeStatus */
    csm_flag(&w, 4);                     /* CarrierName (3 = TTY status) */
    if (send_csm(a, &w) == 0) lg(a, "4157 StartCommunicationsUpdates sent (signal, registration, airplane mode, carrier name)");
}

static int comm_declared(const iap2_acc *a) { return a->cfg.communications && !(a->ident_excluded & EXCL_COMM); }

static void on_comm_update(iap2_acc *a, const csm_msg *m)
{
    const uint8_t *p = m->params, *end = m->params + m->plen;
    csm_param c;
    char t[96] = "4158 params (id/len):";
    size_t n = strlen(t);
    while ((p = csm_next(p, end, &c)) != 0) {
        if (n < sizeof(t) - 12) {
            unsigned v[2] = {c.id, (unsigned)c.len}, k;
            t[n++] = ' ';
            for (k = 0; k < 2; k++) {
                char d[6]; int dn = 0; unsigned x = v[k] > 65535 ? 65535 : v[k];
                if (!x) d[dn++] = '0';
                while (x) { d[dn++] = (char)('0' + x % 10); x /= 10; }
                while (dn) t[n++] = d[--dn];
                if (!k) t[n++] = '/';
            }
            t[n] = 0;
        }
        if (c.id == 0 && c.len) a->comm.signal = c.val[0];
        else if (c.id == 1 && c.len) a->comm.reg = c.val[0];
        else if (c.id == 2 && c.len) a->comm.airplane = c.val[0] != 0;
        else if (c.id == 4) np_str(a->comm.carrier, sizeof a->comm.carrier, &c);
    }
    if (a->comm_logged < 3) { a->comm_logged++; lg(a, t); }   /* the real layout, for the trial ingest */
    a->comm.updates++;
    if (a->ops.communications) a->ops.communications(a->ops.user, &a->comm);
}

static void comm_clear(iap2_acc *a)
{
    int had = a->comm.updates != 0;
    memset(&a->comm, 0, sizeof a->comm);
    a->comm.signal = a->comm.reg = a->comm.airplane = -1;
    a->comm_logged = 0;
    if (had && a->ops.communications) a->ops.communications(a->ops.user, &a->comm);
}

/* ---------- D-097 telephony: calls + recents for the cluster, dial/accept/end from the steering wheel ---------- */

static int64_t rg_int(const csm_param *p);
static int tel_declared(const iap2_acc *a) { return a->cfg.telephony && !(a->ident_excluded & EXCL_TEL); }

int iap2_dial_ok(const char *s)
{
    size_t i, digits = 0;
    for (i = 0; s[i]; i++) {
        if (i >= 40) return 0;
        if (s[i] >= '0' && s[i] <= '9') digits++;
        else if (s[i] == '*' || s[i] == '#') continue;
        else if (s[i] == '+' && i == 0) continue;
        else return 0;
    }
    return digits > 0;
}

static void send_tel_subscription(iap2_acc *a)
{
    uint8_t buf[128];
    csm_w w;
    size_t g;
    uint16_t i;
    csm_begin(&w, buf, sizeof buf, M_CALL_START);
    for (i = 0; i <= 4; i++) csm_flag(&w, i);         /* number, name, status, direction, UUID */
    if (send_csm(a, &w) != 0) return;
    csm_begin(&w, buf, sizeof buf, M_LIST_START);
    g = csm_group_begin(&w, 1);                        /* RecentsListProperties */
    csm_flag(&w, 0); csm_flag(&w, 1); csm_flag(&w, 2); csm_flag(&w, 6); csm_flag(&w, 7);
    csm_group_end(&w, g);
    csm_u16(&w, 3, IAP2_TEL_RECENTS);
    csm_u8(&w, 4, 0);                                  /* do not combine repeated calls */
    g = csm_group_begin(&w, 6);                        /* D-100 FavoritesListProperties: index, number, name */
    csm_flag(&w, 0); csm_flag(&w, 1); csm_flag(&w, 2);
    csm_group_end(&w, g);
    csm_u16(&w, 8, IAP2_TEL_FAVS);
    if (send_csm(a, &w) == 0) lg(a, "4154 + 4170 sent (call state, 12 recents, 8 favourites)");
}

static void tel_publish(iap2_acc *a)
{
    a->tel.updates++;
    if (a->ops.telephony) a->ops.telephony(a->ops.user, &a->tel);
}

static void on_call_update(iap2_acc *a, const csm_msg *m)
{
    iap2_call n, *slot = 0;
    csm_param c;
    int i, st;
    memset(&n, 0, sizeof n);
    if (csm_find(m->params, m->plen, 4, &c) == 0) np_str(n.uuid, sizeof n.uuid, &c);
    if (!n.uuid[0]) return;                            /* nothing to match the call by */
    for (i = 0; i < IAP2_TEL_CALLS; i++)
        if (a->tel.call[i].used && strcmp(a->tel.call[i].uuid, n.uuid) == 0) slot = &a->tel.call[i];
    st = csm_find(m->params, m->plen, 2, &c) == 0 && c.len ? c.val[0] : (slot ? slot->status : 0);
    if (st == 0) {                                     /* ended */
        if (!slot) return;
        memset(slot, 0, sizeof *slot);
        tel_publish(a);
        return;
    }
    for (i = 0; !slot && i < IAP2_TEL_CALLS; i++)
        if (!a->tel.call[i].used) { slot = &a->tel.call[i]; *slot = n; slot->used = 1; }
    if (!slot) return;
    slot->status = st;
    if (csm_find(m->params, m->plen, 3, &c) == 0 && c.len) slot->dir = c.val[0];
    if (csm_find(m->params, m->plen, 0, &c) == 0) np_str(slot->num, sizeof slot->num, &c);
    if (csm_find(m->params, m->plen, 1, &c) == 0) np_str(slot->name, sizeof slot->name, &c);
    tel_publish(a);
}

/* the phone resends the whole list on a change and may split it over several messages: entries merge by index */
static void on_list_update(iap2_acc *a, const csm_msg *m)
{
    const uint8_t *p = m->params, *end = m->params + m->plen;
    csm_param e, c;
    int i, touched = 0;
    if (csm_find(m->params, m->plen, 2, &c) == 0) {
        int64_t v = rg_int(&c);
        a->tel.nrec = v < 0 ? 0 : v > IAP2_TEL_RECENTS ? IAP2_TEL_RECENTS : (int)v;
        for (i = a->tel.nrec; i < IAP2_TEL_RECENTS; i++) memset(&a->tel.rec[i], 0, sizeof a->tel.rec[i]);
        touched = 1;
    }
    if (csm_find(m->params, m->plen, 7, &c) == 0) {    /* D-100 FavoritesListCount */
        int64_t v = rg_int(&c);
        for (i = v < 0 ? 0 : v > IAP2_TEL_FAVS ? IAP2_TEL_FAVS : (int)v; i < IAP2_TEL_FAVS; i++)
            memset(&a->tel.fav[i], 0, sizeof a->tel.fav[i]);
        touched = 1;
    }
    while ((p = csm_next(p, end, &e)) != 0) {
        iap2_recent r;
        int64_t idx;
        if (e.id != 1 && e.id != 6) continue;
        if (csm_find(e.val, e.len, 0, &c) != 0) continue;
        idx = rg_int(&c);
        if (idx < 0 || idx >= (e.id == 1 ? IAP2_TEL_RECENTS : IAP2_TEL_FAVS)) continue;
        memset(&r, 0, sizeof r);
        r.used = 1;
        if (csm_find(e.val, e.len, 1, &c) == 0) np_str(r.num, sizeof r.num, &c);
        if (csm_find(e.val, e.len, 2, &c) == 0) np_str(r.name, sizeof r.name, &c);
        if (e.id == 6) {
            a->tel.fav[idx] = r;
            touched = 1;
            continue;
        }
        if (csm_find(e.val, e.len, 6, &c) == 0 && c.len) r.type = c.val[0];
        if (csm_find(e.val, e.len, 7, &c) == 0) r.when = rg_int(&c);
        a->tel.rec[idx] = r;
        touched = 1;
    }
    if (touched) tel_publish(a);
}

/* D-100: the phone's battery (asked for with AE00 since the first trials). Kept until the phone's first call/list answer:
 * a battery level alone must not make the cluster think the phone takes calls. */
static void on_power_update(iap2_acc *a, const csm_msg *m)
{
    csm_param c;
    int lvl = a->tel.battery, st = a->tel.charging;
    if (csm_find(m->params, m->plen, 6, &c) == 0) { int64_t v = rg_int(&c); if (v >= 0 && v <= 100) lvl = (int)v; }
    if (csm_find(m->params, m->plen, 5, &c) == 0 && c.len) st = c.val[0];
    if (lvl == a->tel.battery && st == a->tel.charging) return;
    if (a->tel.battery < 0 && lvl >= 0) lg(a, "AE01 the phone's battery level received");
    a->tel.battery = lvl;
    a->tel.charging = st;
    if (a->tel.updates && a->ops.telephony) a->ops.telephony(a->ops.user, &a->tel);
}

static void tel_clear(iap2_acc *a)
{
    int had = a->tel.updates != 0;
    memset(&a->tel, 0, sizeof a->tel);
    a->tel.nrec = a->tel.battery = a->tel.charging = -1;
    if (had && a->ops.telephony) a->ops.telephony(a->ops.user, &a->tel);
}

/* the mailbox is emptied on every poll, so a request made while no phone was there is dropped, never dialled later */
static void tel_tick(iap2_acc *a)
{
    char num[48];
    uint8_t buf[96];
    csm_w w;
    int op;
    if (!a->cfg.telephony || !a->ops.tel_get || a->now - a->tel_last_ms < 100) return;
    a->tel_last_ms = a->now;
    num[0] = 0;
    op = a->ops.tel_get(a->ops.user, num, sizeof num);
    if (op == IAP2_TEL_NONE) return;
    if (!a->authed || !tel_declared(a)) { lg(a, "tel: request dropped (no phone session)"); return; }
    if (op == IAP2_TEL_DIAL && !iap2_dial_ok(num)) { lg(a, "tel: dial request refused (not a phone number)"); return; }
    if (op == IAP2_TEL_DIAL || op == IAP2_TEL_REDIAL) {
        csm_begin(&w, buf, sizeof buf, M_CALL_INIT);
        csm_u8(&w, 0, op == IAP2_TEL_DIAL ? 0 : 2);    /* destination / redial */
        if (op == IAP2_TEL_DIAL) { csm_str(&w, 1, num); csm_u8(&w, 2, 1); }   /* service: telephony */
        if (send_csm(a, &w) == 0) lg(a, op == IAP2_TEL_DIAL ? "415A InitiateCall sent (number)" : "415A InitiateCall sent (redial)");
    } else if (op == IAP2_TEL_ACCEPT) {
        csm_begin(&w, buf, sizeof buf, M_CALL_ACCEPT);
        csm_u8(&w, 0, 0);                              /* accept, or hold the active call and accept */
        if (send_csm(a, &w) == 0) lg(a, "415B AcceptCall sent");
    } else if (op == IAP2_TEL_END) {
        csm_begin(&w, buf, sizeof buf, M_CALL_END);
        csm_u8(&w, 0, 0);                              /* end or decline */
        if (send_csm(a, &w) == 0) lg(a, "415C EndCall sent");
    }
}

/* ---------- D-079 route guidance ---------- */

/* stock MHI3 form (mib2q-carplay-rgi rgd_hook.c 1226-1257): our component id + presence flags asking for SourceName (1)
 * and SourceSupportsRouteGuidance (2), so the log/cluster can tell which navigation app is guiding (Maps, Waze, ...) */
static void send_rg_subscription(iap2_acc *a)
{
    uint8_t buf[32];
    csm_w w;
    csm_begin(&w, buf, sizeof(buf), M_RG_START);
    csm_u16(&w, 0, RG_COMP_ID);
    csm_flag(&w, 1);
    csm_flag(&w, 2);
    if (a->cfg.rg_extra && !(a->ident_excluded & EXCL_RGX)) csm_flag(&w, 3);   /* D-100 exit numbers */
    if (send_csm(a, &w) == 0) lg(a, "5200 StartRouteGuidanceUpdate sent (any CarPlay navigation app; source name + support asked for)");
}

static int64_t rg_int(const csm_param *p)
{
    uint64_t v = 0;
    size_t i;
    if (!p->len || p->len > 8) return -1;
    for (i = 0; i < p->len; i++) v = (v << 8) | p->val[i];
    return (int64_t)v;
}

static void rg_forget_lanes(iap2_rg *r)
{
    int i;
    memset(r->lanes, 0, sizeof r->lanes);
    for (i = 0; i < IAP2_LANE_SETS; i++) r->lanes[i].idx = -1;
    r->lane_sel = r->lane_show = -1;
}

static void rg_clear(iap2_acc *a)
{
    int had = a->rg.updates != 0, i;
    memset(&a->rg, 0, sizeof a->rg);
    a->rg.app_supp = a->rg.state = a->rg.mstate = a->rg.visible = a->rg.cur = a->rg.count = -1;
    a->rg.dist_m = a->rg.man_dist_m = a->rg.tleft_s = a->rg.eta = -1;
    a->rg.dist_unit = a->rg.man_dist_unit = -1;
    for (i = 0; i < IAP2_RG_MAN; i++) a->rg.man[i].idx = -1;
    rg_forget_lanes(&a->rg);
    if (had && a->ops.route_guidance) a->ops.route_guidance(a->ops.user, &a->rg);
}

static int rg_guiding(int state) { return state == 1 || (state >= 3 && state <= 6); }

static void on_rg_update(iap2_acc *a, const csm_msg *m)
{
    csm_param c;
    iap2_rg *r = &a->rg;
    /* D-103: with two map apps open, the idle one reports "no route" while the other one guides. That report is not about
     * the route on the screen. An app that has said nothing for a minute no longer counts as guiding. */
    if (r->app[0] && rg_guiding(r->state) && (uint32_t)(a->now - a->rg_last_ms) < 60000 && csm_find(m->params, m->plen, 19, &c) == 0) {
        char other[sizeof r->app];
        np_str(other, sizeof other, &c);
        if (other[0] && strcmp(other, r->app) != 0 && !(csm_find(m->params, m->plen, 1, &c) == 0 && c.len && rg_guiding(c.val[0]))) return;
    }
    a->rg_last_ms = a->now;
    if (a->rg_logged < 12) {   /* D-133: which fields an app sends (Waze: only its name?); numbers of the small state fields, no texts */
        const uint8_t *p = m->params, *end = m->params + m->plen;
        char t[200];
        int k = snprintf(t, sizeof t, "rg: 5201 fields");
        a->rg_logged++;
        while (k < (int)sizeof t - 24 && (p = csm_next(p, end, &c)) != 0) {
            k += snprintf(t + k, sizeof t - (size_t)k, " %u", (unsigned)c.id);
            if ((c.id == 1 || c.id == 2 || c.id == 15 || c.id == 18 || c.id == 20) && c.len == 1) k += snprintf(t + k, sizeof t - (size_t)k, "=%u", c.val[0]);
        }
        lg(a, t);
    }
    if (csm_find(m->params, m->plen, 19, &c) == 0) {
        char app[sizeof r->app];
        np_str(app, sizeof app, &c);
        if (r->app[0] && (strlen(app) != strlen(r->app) || memcmp(app, r->app, strlen(app)) != 0)) {   /* another app: indices start over */
            int i;
            for (i = 0; i < IAP2_RG_MAN; i++) r->man[i].idx = -1;
            rg_forget_lanes(r);
        }
        memcpy(r->app, app, sizeof r->app);
    }
    if (csm_find(m->params, m->plen, 20, &c) == 0) r->app_supp = c.len ? c.val[0] : 1;
    if (csm_find(m->params, m->plen, 1, &c) == 0 && c.len) {
        int was = r->state;
        r->state = c.val[0];
        if ((r->state == 0 || r->state == 2) && was != r->state && was != 0 && was != 2) {
            int i;                       /* D-100: the route is over; the next one may use the same indices again */
            for (i = 0; i < IAP2_RG_MAN; i++) r->man[i].idx = -1;
            rg_forget_lanes(r);
            r->cur = -1;
            r->man_dist_m = -1;
        }
    }
    if (csm_find(m->params, m->plen, 2, &c) == 0 && c.len) r->mstate = c.val[0];
    if (csm_find(m->params, m->plen, 3, &c) == 0) np_str(r->road, sizeof r->road, &c);
    if (csm_find(m->params, m->plen, 4, &c) == 0) np_str(r->dest, sizeof r->dest, &c);
    if (csm_find(m->params, m->plen, 5, &c) == 0) r->eta = rg_int(&c);
    if (csm_find(m->params, m->plen, 6, &c) == 0) r->tleft_s = rg_int(&c);
    if (csm_find(m->params, m->plen, 7, &c) == 0) r->dist_m = rg_int(&c);
    if (csm_find(m->params, m->plen, 9, &c) == 0 && c.len) r->dist_unit = c.val[0];
    if (csm_find(m->params, m->plen, 10, &c) == 0) r->man_dist_m = rg_int(&c);
    if (csm_find(m->params, m->plen, 12, &c) == 0 && c.len) r->man_dist_unit = c.val[0];
    if (csm_find(m->params, m->plen, 13, &c) == 0) r->cur = c.len >= 2 ? (c.val[0] << 8) | c.val[1] : -1;
    if (csm_find(m->params, m->plen, 14, &c) == 0) r->count = (int)rg_int(&c);
    if (csm_find(m->params, m->plen, 15, &c) == 0 && c.len) r->visible = c.val[0];
    if (csm_find(m->params, m->plen, 16, &c) == 0) r->lane_sel = c.len == 2 ? (c.val[0] << 8) | c.val[1] : -1;
    if (csm_find(m->params, m->plen, 18, &c) == 0 && c.len) r->lane_show = c.val[0] != 0;
    r->updates++;
    if (a->ops.route_guidance) a->ops.route_guidance(a->ops.user, r);
}

static void on_rg_maneuver(iap2_acc *a, const csm_msg *m)
{
    csm_param c;
    iap2_rg *r = &a->rg;
    int idx, i, slot = -1, isnew;
    if (csm_find(m->params, m->plen, 1, &c) != 0 || c.len < 2) return;
    idx = (c.val[0] << 8) | c.val[1];
    for (i = 0; i < IAP2_RG_MAN && slot < 0; i++) if (r->man[i].idx == idx) slot = i;
    isnew = slot < 0;
    for (i = 0; i < IAP2_RG_MAN && slot < 0; i++) if (r->man[i].idx < 0) slot = i;
    if (slot < 0) {   /* D-125: full: a turn already passed goes first, else the farthest one ahead; never one that comes sooner */
        int far = 0;
        for (i = 0; i < IAP2_RG_MAN; i++) {
            if (r->man[i].idx < r->cur && (slot < 0 || r->man[i].idx < r->man[slot].idx)) slot = i;
            if (r->man[i].idx > r->man[far].idx) far = i;
        }
        if (slot < 0) { if (idx > r->man[far].idx) return; slot = far; }
    }
    /* D-125: a message that names the turn's type describes the whole turn: nothing of an earlier route may stay under its index */
    if (isnew || (csm_find(m->params, m->plen, 3, &c) == 0 && c.len)) {
        memset(&r->man[slot], 0, sizeof r->man[slot]);
        r->man[slot].idx = idx;
        r->man[slot].type = r->man[slot].side = r->man[slot].junction = r->man[slot].dist_unit = -1;
        r->man[slot].exit_angle = IAP2_RG_NOANGLE;
        r->man[slot].dist_m = -1;
    }
    iap2_rg_man *x = &r->man[slot];
    if (csm_find(m->params, m->plen, 2, &c) == 0) np_str(x->desc, sizeof x->desc, &c);
    if (csm_find(m->params, m->plen, 3, &c) == 0 && c.len) x->type = c.val[0];
    if (csm_find(m->params, m->plen, 4, &c) == 0) np_str(x->after, sizeof x->after, &c);
    if (csm_find(m->params, m->plen, 5, &c) == 0) x->dist_m = rg_int(&c);
    if (csm_find(m->params, m->plen, 7, &c) == 0 && c.len) x->dist_unit = c.val[0];
    if (csm_find(m->params, m->plen, 8, &c) == 0 && c.len) x->side = c.val[0];
    if (csm_find(m->params, m->plen, 9, &c) == 0 && c.len) x->junction = c.val[0];
    if (csm_find(m->params, m->plen, 11, &c) == 0 && c.len >= 2) x->exit_angle = (int16_t)((c.val[0] << 8) | c.val[1]);
    if (csm_find(m->params, m->plen, 13, &c) == 0) np_str(x->exit, sizeof x->exit, &c);
    r->updates++;
    if (a->ops.route_guidance) a->ops.route_guidance(a->ops.user, r);
}

/* D-100: one set of lanes under its index; an empty message clears them all. A set we cannot read whole is not kept. */
static void on_rg_lanes(iap2_acc *a, const csm_msg *m)
{
    const uint8_t *p = m->params, *end = m->params + m->plen;
    iap2_rg *r = &a->rg;
    iap2_lane_set s, *slot = 0;
    csm_param e, c;
    int i, ok = 1;
    memset(&s, 0, sizeof s);
    if (csm_find(m->params, m->plen, 1, &c) != 0 || c.len != 2) {
        if (m->plen) return;
        for (i = 0; i < IAP2_LANE_SETS; i++) r->lanes[i].idx = -1;
        goto out;
    }
    s.idx = (c.val[0] << 8) | c.val[1];
    while ((p = csm_next(p, end, &e)) != 0) {
        const uint8_t *q = e.val, *qe = e.val + e.len;
        iap2_lane *l;
        if (e.id != 2) continue;
        if (s.n == IAP2_LANES) { ok = 0; break; }
        l = &s.lane[s.n++];
        l->pos = -1;
        l->hl = IAP2_RG_NOANGLE;
        while ((q = csm_next(q, qe, &c)) != 0) {
            int v = c.len >= 2 ? (int16_t)((c.val[0] << 8) | c.val[1]) : 0;
            if (c.id == 0 && c.len == 2) l->pos = v & 0xffff;
            else if (c.id == 1 && c.len) l->status = c.val[0];
            else if (c.id == 2 && c.len == 2 && l->nang < IAP2_LANE_ANG) l->ang[l->nang++] = v;
            else if (c.id == 3 && c.len == 2) l->hl = v;
        }
        if (l->pos < 0) { ok = 0; break; }
    }
    for (i = 0; i < IAP2_LANE_SETS; i++) if (r->lanes[i].idx == s.idx) slot = &r->lanes[i];
    for (i = 0; !slot && i < IAP2_LANE_SETS; i++) if (r->lanes[i].idx < 0) slot = &r->lanes[i];
    if (!slot)                                          /* full: the oldest set that is not on the screen */
        for (i = 0; i < IAP2_LANE_SETS; i++)
            if (r->lanes[i].idx != r->lane_sel && (!slot || r->lanes[i].age < slot->age)) slot = &r->lanes[i];
    s.age = ++r->lane_age;
    if (!ok) s.n = 0;
    *slot = s;
out:
    r->updates++;
    if (a->ops.route_guidance) a->ops.route_guidance(a->ops.user, r);
}

/* ---------- D-079 location (the car's GPS for the phone) ---------- */

static int hexv(char ch) { return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1; }

/* "$<talker><type>,...*hh": printable, at most 82 chars (NMEA 0183), XOR checksum of the bytes between $ and * */
int iap2_nmea_ok(const char *l, size_t n)
{
    size_t i, star = 0;
    unsigned x = 0;
    if (n < 10 || n > 82 || l[0] != '$') return 0;
    for (i = 1; i < n; i++) {
        unsigned char ch = (unsigned char)l[i];
        if (ch < 0x20 || ch > 0x7e) return 0;
        if (ch == '*') { star = i; break; }
        x ^= ch;
    }
    if (!star || star + 3 != n) return 0;
    int h1 = hexv(l[star + 1]), h2 = hexv(l[star + 2]);
    return h1 >= 0 && h2 >= 0 && (unsigned)(h1 * 16 + h2) == (x & 0xff);
}

static void on_loc_start(iap2_acc *a, const csm_msg *m)
{
    csm_param c;
    uint32_t min = 1000;
    int mask = 0;
    if (csm_find(m->params, m->plen, 0, &c) == 0) { int64_t v = rg_int(&c); if (v > 1000) min = (uint32_t)v; }
    if (csm_find(m->params, m->plen, 1, &c) == 0) mask |= 1;
    if (csm_find(m->params, m->plen, 2, &c) == 0) mask |= 2;
    if (!mask) mask = 3;                                    /* no type flags: the two we declared */
    a->loc_mask = mask;
    a->loc_min_ms = min;
    a->loc_last_ms = a->now - min;                          /* first fix at the next tick */
    a->loc_have_seq = 0;
    lg(a, mask == 3 ? "FFFA location subscribed: GGA RMC" : mask == 1 ? "FFFA location subscribed: GGA" : "FFFA location subscribed: RMC");
}

static void loc_tick(iap2_acc *a)
{
    static char txt[600];
    uint32_t seq = 0;
    if (!a->loc_mask || !a->authed || !a->ops.loc_get) return;
    if ((int32_t)(a->now - a->loc_last_ms) < (int32_t)a->loc_min_ms) return;
    a->loc_last_ms = a->now;
    int n = a->ops.loc_get(a->ops.user, txt, sizeof txt - 1, &seq);
    if (n <= 0 || (a->loc_have_seq && seq == a->loc_last_seq)) {
        a->loc_stale++;                                     /* no new fix: never repeat an old position */
    } else {
        char *p = txt, *end = txt + n;
        a->loc_have_seq = 1;
        a->loc_last_seq = seq;
        *end = 0;
        while (p < end) {
            char *e = p;
            while (e < end && *e != '\n' && *e != '\r') e++;
            size_t len = (size_t)(e - p);
            if (len >= 6 && p[0] == '$') {
                int bit = !memcmp(p + 3, "GGA", 3) ? 1 : !memcmp(p + 3, "RMC", 3) ? 2 : 0;
                if (bit && (a->loc_mask & bit)) {
                    char save = *e;
                    *e = 0;
                    if (iap2_nmea_ok(p, len)) {
                        uint8_t buf[120];
                        csm_w w;
                        csm_begin(&w, buf, sizeof(buf), M_LOC_INFO);
                        csm_str(&w, 0, p);                  /* NMEASentence, NUL-terminated, no CRLF (stock) */
                        if (send_csm(a, &w) == 0) a->loc_sent++;
                    } else {
                        a->loc_bad++;
                    }
                    *e = save;
                }
            }
            p = e + 1;
        }
    }
    if ((int32_t)(a->now - a->loc_last_log) >= 60000) {     /* counts only: a position is never logged */
        char t[96] = "location: sent ";
        size_t k = strlen(t);
        uint32_t v[3] = {a->loc_sent, a->loc_stale, a->loc_bad};
        static const char *lbl[3] = {"", " stale ", " bad "};
        int i;
        a->loc_last_log = a->now;
        for (i = 0; i < 3; i++) {
            char d[12]; int dn = 0; uint32_t x = v[i];
            const char *q = lbl[i];
            while (*q && k < sizeof(t) - 14) t[k++] = *q++;
            if (!x) d[dn++] = '0';
            while (x) { d[dn++] = (char)('0' + x % 10); x /= 10; }
            while (dn && k < sizeof(t) - 2) t[k++] = d[--dn];
        }
        t[k] = 0;
        lg(a, t);
    }
}

static void send_wifi(iap2_acc *a)
{
    uint8_t buf[256];
    iap2_wifi wf;
    csm_w w;
    memset(&wf, 0, sizeof(wf));
    if (!a->ops.wifi_get || a->ops.wifi_get(a->ops.user, &wf) != 0) {
        ev(a, IAP2_EV_ERROR, "wifi configuration unavailable; 5703 not sent");
        return;
    }
    csm_begin(&w, buf, sizeof(buf), M_WIFI_INFO);
    csm_str(&w, 1, wf.ssid);
    csm_str(&w, 2, wf.passphrase);
    csm_u8(&w, 3, wf.security);
    csm_u8(&w, 4, wf.channel);
    if (send_csm(a, &w) == 0) {
        char t[80] = "5703 sent ssid=";
        size_t n = strlen(t), k = 0;
        while (wf.ssid[k] && n < sizeof(t) - 24) t[n++] = wf.ssid[k++];
        t[n] = 0;
        a->wifi_sent_n++;
        ev(a, IAP2_EV_WIFI_SENT, t);
    }
    memset(&wf, 0, sizeof(wf));
}

static int try_send_start(iap2_acc *a)
{
    uint8_t buf[512];
    iap2_start st;
    iap2_wifi wf;
    csm_w w;
    size_t g;
    memset(&st, 0, sizeof(st));
    memset(&wf, 0, sizeof(wf));
    if (!a->ops.start_get || a->ops.start_get(a->ops.user, &st) != 0) return -1;      /* AP not ready yet */
    if (!a->ops.wifi_get || a->ops.wifi_get(a->ops.user, &wf) != 0) return -1;
    csm_begin(&w, buf, sizeof(buf), M_CP_START);
    g = csm_group_begin(&w, 1);                 /* wireless_attributes */
    csm_str(&w, 0, wf.ssid);
    csm_str(&w, 1, wf.passphrase);
    csm_u8(&w, 2, wf.channel);
    csm_str(&w, 3, st.ip);
    /* param 4 (security) is a DIFFERENT enum from 5703's: CarPlayWiFiSecurityType has only 3 = WPA3
     * transition and 4 = WPA3 only. LIVI (f-io/LIVI bringup.rs start_session_security) omits it for
     * WPA2, which is what this AP runs; the old code sent 5703's value 2 here. */
    csm_group_end(&w, g);
    csm_u32(&w, 2, st.port);
    csm_str(&w, 3, st.device_id);
    csm_str(&w, 4, st.public_key);
    csm_str(&w, 5, st.source_version);
    if (send_csm(a, &w) != 0) return -1;
    memset(&wf, 0, sizeof(wf));
    a->start_sent = 1;
    ev(a, IAP2_EV_START_SENT, "4301 sent");
    return 0;
}

/* ---------- inbound ---------- */

static void on_ident_rejected(iap2_acc *a, const csm_msg *m)
{
    const uint8_t *p = m->params, *end = m->params + m->plen;
    csm_param c;
    int fatal = 0, lists = 0, shed = 0;
    char t[64] = "1D03 rejected ids:";
    size_t n = strlen(t);
    while ((p = csm_next(p, end, &c)) != 0) {
        if (n < sizeof(t) - 5) { t[n++] = ' '; t[n++] = (char)('0' + c.id / 10 % 10); t[n++] = (char)('0' + c.id % 10); t[n] = 0; }
        if (c.id == 22) a->ident_excluded |= EXCL_LOCATION;     /* optional component: drop it */
        else if (c.id == 30) {           /* D-079 optional component: D-100 first without the lanes, then drop it */
            if (a->cfg.rg_extra && !(a->ident_excluded & EXCL_RGX)) a->ident_excluded |= EXCL_RGX;
            else a->ident_excluded |= EXCL_RG;
            shed = 1;                    /* its messages leave the lists too: nothing else needs to go with it */
        }
        else if (c.id == 6 || c.id == 7) lists = 1;            /* MessagesSent / MessagesReceived */
        else fatal = 1;
    }
    ev(a, IAP2_EV_IDENT_REJECTED, t);
    if (lists && !fatal && !shed) {
        /* D-079: on the tunnel identification location and route guidance are the newest additions - shed them
         * first; the Bluetooth ladder (trial 14: 4E0A, then power + 4E0B) is unchanged. D-090: communications is newer
         * still - shed it before everything else */
        if (a->cfg.route_guidance && a->cfg.rg_extra && !(a->ident_excluded & (EXCL_RG | EXCL_RGX))) a->ident_excluded |= EXCL_RGX;   /* D-100 newest */
        else if (a->cfg.telephony && !(a->ident_excluded & EXCL_TEL)) a->ident_excluded |= EXCL_TEL;   /* D-097 */
        else if (a->cfg.tunnel && a->cfg.communications && !(a->ident_excluded & EXCL_COMM)) a->ident_excluded |= EXCL_COMM;
        else if (a->cfg.tunnel && a->cfg.with_location && !(a->ident_excluded & EXCL_LOCATION)) a->ident_excluded |= EXCL_LOCATION;
        else if (a->cfg.tunnel && a->cfg.route_guidance && !(a->ident_excluded & EXCL_RG)) a->ident_excluded |= EXCL_RG;
        else if (a->cfg.now_playing && !(a->ident_excluded & EXCL_NP)) a->ident_excluded |= EXCL_NP;
        else if (!(a->ident_excluded & EXCL_LANG)) a->ident_excluded |= EXCL_LANG;
        else if (!(a->ident_excluded & EXCL_POWER)) a->ident_excluded |= EXCL_POWER | EXCL_TIME;
        else { ev(a, IAP2_EV_ERROR, "identification rejected: message lists refused even at the core 5702/5703/4E0D/4E0E"); return; }
    }
    if (fatal || ++a->ident_tries > (a->cfg.telephony ? 4 : 3) + (a->cfg.rg_extra ? 1 : 0)) { ev(a, IAP2_EV_ERROR, "identification rejected for a required field"); return; }
    send_ident(a);
}

static void on_cp_avail(iap2_acc *a, const csm_msg *m)
{
    csm_param wl, av, id;
    int avail = 0;
    char t[96] = "4300 wireless available=";
    size_t n = strlen(t);
    if (csm_find(m->params, m->plen, 1, &wl) == 0) {
        if (csm_find(wl.val, wl.len, 0, &av) == 0) avail = av.len ? av.val[0] != 0 : 1;
        if (csm_find(wl.val, wl.len, 1, &id) == 0 && id.len) {
            size_t k = id.len < sizeof(a->phone_transport) - 1 ? id.len : sizeof(a->phone_transport) - 1;
            memcpy(a->phone_transport, id.val, k);
            a->phone_transport[k] = 0;
            if (k && a->phone_transport[k - 1] == 0) k--;
        }
    }
    t[n++] = (char)('0' + avail); t[n] = 0;
    a->offered = avail;
    ev(a, IAP2_EV_CARPLAY_OFFER, t);
    if (avail && a->cfg.simplified_flow && !a->start_sent) {
        if (try_send_start(a) != 0) {                /* AP not ready: retry from tick (LIVI AP_WAIT 30 s) */
            a->start_pending = 1;
            a->t_start0 = a->t_start = a->now;
            lg(a, "4300: access point not ready, will retry 4301");
        }
    }
}

static void on_dev_transport(iap2_acc *a, const csm_msg *m)
{
    char t[120] = "4E0E params:";
    size_t n = strlen(t);
    const uint8_t *p = m->params, *end = m->params + m->plen;
    csm_param c;
    int sixes = 0;
    while ((p = csm_next(p, end, &c)) != 0) {
        if (n < sizeof(t) - 40) {
            t[n++] = ' '; t[n++] = (char)('0' + c.id % 10); t[n++] = '=';
            n += hexs(t + n, 30, c.val, c.len > 12 ? 12 : c.len);
        }
        if (c.len == 6) { memcpy(a->phone_mac, c.val, 6); sixes++; }
    }
    a->have_phone_mac = (sixes == 1);   /* INFERENCE: exact layout of 4E0E not public */
    ev(a, IAP2_EV_PHONE_TRANSPORT_ID, t);
}

static int loc_declared(const iap2_acc *a) { return a->cfg.with_location && !(a->ident_excluded & EXCL_LOCATION); }
static int rgx_declared(const iap2_acc *a) { return a->cfg.route_guidance && a->cfg.rg_extra && !(a->ident_excluded & (EXCL_RG | EXCL_RGX)); }
static int rg_declared(const iap2_acc *a) { return a->cfg.route_guidance && !(a->ident_excluded & EXCL_RG); }

static void on_msg(void *user, uint8_t sess, const uint8_t *pl, size_t n)
{
    iap2_acc *a = (iap2_acc *)user;
    size_t off = 0;
    if (sess != a->link.ctrl_sess) return;     /* EA / file-transfer sessions are not used */
    while (off < n) {
        csm_msg m;
        csm_param c;
        char t[40] = "unhandled msg 0x";
        if (csm_parse(pl + off, n - off, &m) < 0) { ev(a, IAP2_EV_ERROR, "malformed CSM dropped"); return; }
        switch (m.msgid) {
        case M_START_IDENT: lg(a, "1D00 StartIdentification"); a->ident_tries = 0; send_ident(a); break;
        case M_IDENT_OK: a->ident_accepted = 1; ev(a, IAP2_EV_IDENT_ACCEPTED, "1D02 accepted"); break;
        case M_IDENT_REJ: on_ident_rejected(a, &m); break;
        case M_AUTH_REQ_CERT: lg(a, "AA00 certificate requested"); a->mfi_wait = MFI_NONE; send_cert(a); break;
        case M_AUTH_REQ_CHAL:
            a->mfi_wait = MFI_NONE;
            if (csm_find(m.params, m.plen, 0, &c) == 0) send_signature(a, c.val, c.len);
            else ev(a, IAP2_EV_ERROR, "AA02 without challenge");
            break;
        case M_AUTH_OK:
            a->authed = 1;
            ev(a, IAP2_EV_AUTH_OK, "AA05 authentication succeeded");
            /* only what identification declared: a power-shed list must not send AE00 */
            if (a->cfg.send_power_updates && !(a->ident_excluded & EXCL_POWER)) send_power_subscription(a);
            if (a->cfg.now_playing && !(a->ident_excluded & EXCL_NP)) send_now_playing_subscription(a);
            if (a->cfg.route_guidance && !(a->ident_excluded & EXCL_RG)) send_rg_subscription(a);
            if (comm_declared(a)) send_comm_subscription(a);
            if (tel_declared(a)) send_tel_subscription(a);
            break;
        case M_AUTH_FAIL: a->mfi_wait = MFI_NONE; ev(a, IAP2_EV_AUTH_FAIL, "AA04 authentication failed"); break;
        case M_WIFI_REQ: ev(a, IAP2_EV_WIFI_REQUESTED, "5702 wifi configuration requested"); send_wifi(a); break;
        case M_WCP_UPDATE: {
            char s[40] = "4E0D status=";
            size_t k = strlen(s);
            a->wcp_status = -1;
            if (csm_find(m.params, m.plen, 0, &c) == 0 && c.len) {
                a->wcp_status = c.val[0];
                s[k++] = (char)('0' + (c.val[0] / 10) % 10); s[k++] = (char)('0' + c.val[0] % 10); s[k] = 0;
            } else { s[k++] = '?'; s[k] = 0; }
            ev(a, IAP2_EV_WCP_UPDATE, s);
            break;
        }
        case M_DEV_TRANSPORT: on_dev_transport(a, &m); break;
        case M_CP_AVAIL: on_cp_avail(a, &m); break;
        case M_NP_UPDATE: on_now_playing(a, &m); break;
        case M_RG_UPDATE: if (rg_declared(a)) on_rg_update(a, &m); break;
        case M_RG_MAN: if (rg_declared(a)) on_rg_maneuver(a, &m); break;
        case M_RG_LANES: if (rgx_declared(a)) on_rg_lanes(a, &m); break;
        case M_POWER_UPDATE: on_power_update(a, &m); break;
        case M_COMM_UPDATE: if (comm_declared(a)) on_comm_update(a, &m); break;
        case M_CALL_UPDATE: if (tel_declared(a)) on_call_update(a, &m); break;
        case M_LIST_UPDATE: if (tel_declared(a)) on_list_update(a, &m); break;
        case M_LOC_START: if (loc_declared(a)) on_loc_start(a, &m); break;   /* only what identification declared */
        case M_LOC_STOP: {
            char t[48] = "FFFC location stopped, sent ";
            size_t k = strlen(t);
            char d[12]; int dn = 0; uint32_t x = a->loc_sent;
            if (!x) d[dn++] = '0';
            while (x) { d[dn++] = (char)('0' + x % 10); x /= 10; }
            while (dn && k < sizeof(t) - 1) t[k++] = d[--dn];
            t[k] = 0;
            a->loc_mask = 0;
            lg(a, t);
            break;
        }
        case M_LANG: break;
        case M_TIME:
            if (csm_find(m.params, m.plen, 0, &c) == 0 && c.len == 8) {
                int first = !a->have_dev_utc;
                a->dev_utc_s = rg_int(&c);
                a->dev_utc_at = a->now;
                a->have_dev_utc = 1;
                if (first) lg(a, "4E0B DeviceTimeUpdate: the phone's UTC recorded (NMEA time base)");
            }
            break;
        default: {
            static const char H[] = "0123456789ABCDEF";
            size_t k = strlen(t);
            t[k++] = H[m.msgid >> 12]; t[k++] = H[(m.msgid >> 8) & 15];
            t[k++] = H[(m.msgid >> 4) & 15]; t[k++] = H[m.msgid & 15]; t[k] = 0;
            ev(a, IAP2_EV_UNKNOWN_MSG, t);
        }
        }
        off += m.total;
    }
}

static void on_up(void *user)
{
    iap2_acc *a = (iap2_acc *)user;
    a->ident_sent = a->ident_accepted = a->authed = a->offered = a->start_sent = a->start_pending = a->mfi_wait = 0;
    a->ident_excluded = 0;
    a->ident_tries = 0;
    a->wcp_status = -1;
    np_clear(a);
    rg_clear(a);
    comm_clear(a);
    tel_clear(a);
    a->loc_mask = 0; a->loc_have_seq = 0;
    ev(a, IAP2_EV_LINK_UP, "link up");
}

static void on_down(void *user, int reason)
{
    iap2_acc *a = (iap2_acc *)user;
    np_clear(a);                         /* no stale title on the cluster once the phone is gone */
    rg_clear(a);                         /* D-079: no stale maneuver either */
    comm_clear(a);                       /* D-090: nor a stale carrier name */
    tel_clear(a);
    a->loc_mask = 0;
    a->mfi_wait = 0;
    ev(a, IAP2_EV_LINK_DOWN, reason == IAP2_DOWN_RETX ? "link down: retransmissions exhausted"
                             : reason == IAP2_DOWN_RST ? "link down: RST" : "link down");
}

static void link_tx(void *user, const uint8_t *d, size_t n)
{
    iap2_acc *a = (iap2_acc *)user;
    a->ops.tx(a->ops.user, d, n);
}

static void link_log(void *user, const char *s) { lg((iap2_acc *)user, s); }

void iap2_acc_init(iap2_acc *a, const iap2_acc_cfg *cfg, const iap2_acc_ops *ops, int initiator, uint32_t now)
{
    iap2_link_cfg lc;
    memset(a, 0, sizeof(*a));
    a->cfg = *cfg;
    a->ops = *ops;
    a->wcp_status = -1;
    a->np.status = -1;
    a->comm.signal = a->comm.reg = a->comm.airplane = -1;   /* D-090 */
    a->tel.nrec = a->tel.battery = a->tel.charging = -1;
    {
        int i;
        a->rg.app_supp = a->rg.state = a->rg.mstate = a->rg.visible = a->rg.cur = a->rg.count = -1;
        a->rg.dist_m = a->rg.man_dist_m = a->rg.tleft_s = a->rg.eta = -1;
        a->rg.dist_unit = a->rg.man_dist_unit = -1;
        for (i = 0; i < IAP2_RG_MAN; i++) a->rg.man[i].idx = -1;
        rg_forget_lanes(&a->rg);
    }
    a->now = now;
    memset(&lc, 0, sizeof(lc));
    lc.initiator = initiator;
    lc.init_seq = 0x41;
    if (cfg->tunnel) {              /* CarPlay iAP DataStream: LIVI run_tunnel link profile */
        lc.tunnel = 1;
        iap2_tunnel_params(&lc.params);
    } else {
        iap2_default_params(&lc.params);
    }
    lc.user = a;
    lc.tx = link_tx;
    lc.on_up = on_up;
    lc.on_down = on_down;
    lc.on_msg = on_msg;
    lc.log = link_log;
    iap2_link_init(&a->link, &lc, now);
}

void iap2_acc_feed(iap2_acc *a, const uint8_t *d, size_t n, uint32_t now)
{
    a->now = now;
    iap2_link_feed(&a->link, d, n, now);
}

void iap2_acc_tick(iap2_acc *a, uint32_t now)
{
    a->now = now;
    iap2_link_tick(&a->link, now);
    mfi_tick(a);
    loc_tick(a);
    tel_tick(a);
    if (a->start_pending && (int32_t)(now - a->t_start) >= 500) {
        a->t_start = now;
        if (try_send_start(a) == 0) a->start_pending = 0;
        else if ((int32_t)(now - a->t_start0) >= 30000) {
            a->start_pending = 0;
            ev(a, IAP2_EV_ERROR, "access point not ready after 30 s; 4301 abandoned");
        }
    }
}
