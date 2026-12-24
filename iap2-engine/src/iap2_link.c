/* iAP2 link layer (packets, SYN negotiation, sequencing, ACK/EAK, retransmit).
 * Wire format: FF 5A | len(2 BE, header+payload+payload checksum) | ctrl | seq | ack | session | hdr cksum
 *              [payload | payload cksum]. Checksums are the two's complement of the byte sum.
 * Verified byte-for-byte against the stock driver log (see test/test_link.c). */
#include "iap2.h"

static const uint8_t DETECT[6] = {0xFF, 0x55, 0x02, 0x00, 0xEE, 0x10};

static int32_t dtm(uint32_t now, uint32_t t) { return (int32_t)(now - t); }
static int dt8(uint8_t a, uint8_t b) { return (int8_t)(uint8_t)(a - b); }

static void lg(iap2_link *l, const char *s)
{
    if (l->cfg.log) l->cfg.log(l->cfg.user, s);
}

static void lgn(iap2_link *l, const char *s, uint32_t v)
{
    char b[96];
    size_t n = 0, i;
    char d[12];
    int k = 0;
    while (s[n] && n < 70) { b[n] = s[n]; n++; }
    b[n++] = ' ';
    if (!v) d[k++] = '0';
    while (v) { d[k++] = (char)('0' + v % 10); v /= 10; }
    while (k) b[n++] = d[--k];
    b[n] = 0;
    (void)i;
    lg(l, b);
}

uint8_t iap2_cksum(const uint8_t *d, size_t n)
{
    uint8_t s = 0;
    while (n--) s = (uint8_t)(s + *d++);
    return (uint8_t)(0 - s);
}

size_t iap2_pkt_build(uint8_t *out, uint8_t ctrl, uint8_t seq, uint8_t ack, uint8_t sess,
                      const uint8_t *payload, size_t plen)
{
    size_t total = IAP2_HDR + (plen ? plen + 1 : 0);
    out[0] = 0xFF; out[1] = 0x5A;
    out[2] = (uint8_t)(total >> 8); out[3] = (uint8_t)total;
    out[4] = ctrl; out[5] = seq; out[6] = ack; out[7] = sess;
    out[8] = iap2_cksum(out, 8);
    if (plen) {
        memcpy(out + IAP2_HDR, payload, plen);
        out[IAP2_HDR + plen] = iap2_cksum(payload, plen);
    }
    return total;
}

size_t iap2_syn_payload(uint8_t *o, const iap2_params *p)
{
    size_t n = 0;
    unsigned i;
    o[n++] = 0x01;
    o[n++] = p->max_out;
    o[n++] = (uint8_t)(p->max_len >> 8); o[n++] = (uint8_t)p->max_len;
    o[n++] = (uint8_t)(p->retx_ms >> 8); o[n++] = (uint8_t)p->retx_ms;
    o[n++] = (uint8_t)(p->ack_ms >> 8);  o[n++] = (uint8_t)p->ack_ms;
    o[n++] = p->max_retx;
    o[n++] = p->max_ack;
    for (i = 0; i < p->nsess && i < 4; i++) {
        o[n++] = p->sess[i].id; o[n++] = p->sess[i].kind; o[n++] = p->sess[i].ver;
    }
    return n;
}

int iap2_syn_parse(const uint8_t *d, size_t n, iap2_params *p)
{
    size_t i, k = 0;
    if (n < 10 || d[0] != 0x01) return -1;
    memset(p, 0, sizeof(*p));
    p->max_out = d[1];
    p->max_len = (uint16_t)((d[2] << 8) | d[3]);
    p->retx_ms = (uint16_t)((d[4] << 8) | d[5]);
    p->ack_ms  = (uint16_t)((d[6] << 8) | d[7]);
    p->max_retx = d[8];
    p->max_ack = d[9];
    for (i = 10; i + 3 <= n && k < 4; i += 3, k++) {
        p->sess[k].id = d[i]; p->sess[k].kind = d[i + 1]; p->sess[k].ver = d[i + 2];
    }
    p->nsess = (uint8_t)k;
    return 0;
}

void iap2_default_params(iap2_params *p)
{
    /* Bluetooth link profile: MH2p factory values adapted to our buffers (research note Q2, FACT-UPSTREAM mh2p P-308)
     * with the stock-driver cumulative-ack timeout. Sessions as LIVI. */
    memset(p, 0, sizeof(*p));
    p->max_out = IAP2_WIN;
    p->max_len = IAP2_RX_MAX;
    p->retx_ms = 3000;
    p->ack_ms = 700;
    p->max_retx = 30;
    p->max_ack = 3;
    p->nsess = 3;
    p->sess[0].id = IAP2_SESS_CONTROL; p->sess[0].kind = 0; p->sess[0].ver = 2;
    p->sess[1].id = IAP2_SESS_FILE;    p->sess[1].kind = 1; p->sess[1].ver = 1;
    p->sess[2].id = IAP2_SESS_EA;      p->sess[2].kind = 2; p->sess[2].ver = 1;
}

void iap2_tunnel_params(iap2_params *p)
{
    /* FACT-UPSTREAM f-io/LIVI 3fb5210f: livi_sock.rs run_tunnel LinkConfig{max_outgoing: 4, control_version: 2,
     * zero_ack: true} -> iap2-link LinkEngine::new: max_len 65535, retransmission/ack timeouts 0, max
     * retransmissions 0, max cumulative acks 0; sessions control 10 (v2), EA 11 (v1), file transfer 12 (v2). */
    memset(p, 0, sizeof(*p));
    p->max_out = 4;
    p->max_len = IAP2_RX_BIG;
    p->nsess = 3;
    p->sess[0].id = IAP2_SESS_CONTROL; p->sess[0].kind = 0; p->sess[0].ver = 2;
    p->sess[1].id = IAP2_SESS_EA;      p->sess[1].kind = 2; p->sess[1].ver = 1;
    p->sess[2].id = IAP2_SESS_FILE;    p->sess[2].kind = 1; p->sess[2].ver = 2;
}

/* ---------- raw transmit helpers ---------- */

static void raw_send(iap2_link *l, uint8_t ctrl, uint8_t seq, uint8_t sess, const uint8_t *pl, size_t plen)
{
    static uint8_t pkt[IAP2_TX_MAX + 16];   /* single-threaded engine */
    size_t n = iap2_pkt_build(pkt, ctrl, seq, l->rx_seq, sess, pl, plen);
    l->cfg.tx(l->cfg.user, pkt, n);
    l->n_tx_pkts++;
}

static void send_ack(iap2_link *l)
{
    raw_send(l, IAP2_ACK, l->tx_seq, 0, 0, 0);
    l->ack_pending = 0;
    l->unacked_rx = 0;
}

static void send_syn(iap2_link *l, uint8_t ctrl, uint8_t ack, uint32_t now)
{
    uint8_t pl[40], pkt[64];
    size_t pn = iap2_syn_payload(pl, &l->cfg.params);
    size_t n = iap2_pkt_build(pkt, ctrl, l->syn_seq, ack, 0, pl, pn);
    l->cfg.tx(l->cfg.user, pkt, n);
    l->n_tx_pkts++;
    l->t_syn = now;
}

static void tx_slot_send(iap2_link *l, iap2_txslot *s, uint32_t now)
{
    raw_send(l, IAP2_ACK, s->seq, s->sess, s->data, s->len);
    l->ack_pending = 0;
    l->unacked_rx = 0;
    s->sent_ms = now;
}

static int window_size(const iap2_link *l)
{
    int w = l->peer.max_out ? l->peer.max_out : 1;
    return w > IAP2_WIN ? IAP2_WIN : w;
}

static size_t tx_cap(const iap2_link *l)
{
    size_t c = IAP2_TX_MAX;
    if (l->peer.max_len > 10 && (size_t)l->peer.max_len - 10 < c) c = (size_t)l->peer.max_len - 10;
    return c;
}

static void commit_tx(iap2_link *l, uint8_t sess, const uint8_t *pl, size_t len, uint32_t now)
{
    iap2_txslot *s;
    if (l->no_retx) {                   /* zero-ack tunnel: nothing to retransmit, nothing occupies the window */
        raw_send(l, IAP2_ACK, (uint8_t)(++l->tx_seq), sess, pl, len);
        l->ack_pending = 0;
        l->unacked_rx = 0;
        return;
    }
    s = &l->win[l->win_n++];
    s->seq = (uint8_t)(++l->tx_seq);
    s->sess = sess;
    s->len = (uint16_t)len;
    s->retx = 0;
    memcpy(s->data, pl, len);
    tx_slot_send(l, s, now);
}

static void drain_pending(iap2_link *l, uint32_t now)
{
    while (l->pend_n > 0 && l->win_n < window_size(l)) {
        iap2_pend *p = &l->pend[0];
        commit_tx(l, p->sess, p->data, p->len, now);
        memmove(&l->pend[0], &l->pend[1], sizeof(iap2_pend) * (size_t)(l->pend_n - 1));
        l->pend_n--;
    }
}

int iap2_link_send(iap2_link *l, uint8_t sess, const uint8_t *payload, size_t len, uint32_t now)
{
    if (l->state != IAP2_ST_UP) return -1;
    if (!len || len > tx_cap(l)) return -2;
    if (l->win_n < window_size(l) && l->pend_n == 0) {
        commit_tx(l, sess, payload, len, now);
        return 0;
    }
    if (l->pend_n >= IAP2_PEND) return -3;
    l->pend[l->pend_n].sess = sess;
    l->pend[l->pend_n].len = (uint16_t)len;
    memcpy(l->pend[l->pend_n].data, payload, len);
    l->pend_n++;
    return 0;
}

/* ---------- state ---------- */

void iap2_link_reset(iap2_link *l, uint32_t now)
{
    l->state = IAP2_ST_DETECT;
    l->win_n = 0;
    l->pend_n = 0;
    memset(l->ooo, 0, sizeof(l->ooo));
    l->ack_pending = 0;
    l->unacked_rx = 0;
    l->detect_seen = 0;
    l->syn_seq = (uint8_t)(l->cfg.init_seq + 0x25 * l->resets++);   /* a restart never reuses the previous SYN seq */
    l->tx_seq = l->syn_seq;
    l->t_detect = now - IAP2_DETECT_RESEND_MS;
}

void iap2_link_init(iap2_link *l, const iap2_link_cfg *cfg, uint32_t now)
{
    memset(l, 0, sizeof(*l));
    l->cfg = *cfg;
    iap2_link_reset(l, now);
}

static void go_down(iap2_link *l, int reason, uint32_t now)
{
    int was_up = (l->state == IAP2_ST_UP);
    iap2_link_reset(l, now);
    if (was_up && l->cfg.on_down) l->cfg.on_down(l->cfg.user, reason);
}

/* neg = the parameters the link runs with: the SYN+ACK we received (initiator) or sent (responder) */
static void go_up(iap2_link *l, const iap2_params *peer, const iap2_params *neg, uint32_t now)
{
    unsigned i;
    l->peer = *peer;
    l->no_retx = l->cfg.tunnel && neg->max_retx == 0;
    l->no_ack = l->cfg.tunnel && neg->max_ack == 0;
    l->ctrl_sess = peer->nsess ? peer->sess[0].id : IAP2_SESS_CONTROL;
    for (i = 0; i < peer->nsess; i++)
        if (peer->sess[i].kind == 0) { l->ctrl_sess = peer->sess[i].id; break; }
    l->state = IAP2_ST_UP;
    l->win_n = 0;
    l->t_up = now;
    if (l->cfg.on_up) l->cfg.on_up(l->cfg.user);
}

static void process_ack(iap2_link *l, uint8_t ack, uint32_t now)
{
    if (dt8(ack, l->tx_seq) > 0) return;               /* acks something we never sent */
    while (l->win_n > 0 && dt8(ack, l->win[0].seq) >= 0) {
        memmove(&l->win[0], &l->win[1], sizeof(iap2_txslot) * (size_t)(l->win_n - 1));
        l->win_n--;
    }
    drain_pending(l, now);
}

static void process_eak(iap2_link *l, const uint8_t *pl, size_t n, uint32_t now)
{
    int i, j, last = -1;
    l->n_eak_rx++;
    for (j = 0; j < (int)n; j++) {
        for (i = 0; i < l->win_n; i++) if (l->win[i].seq == pl[j]) { if (i > last) last = i; }
    }
    for (i = 0; i < l->win_n && i < last; i++) {
        int got = 0;
        for (j = 0; j < (int)n; j++) if (pl[j] == l->win[i].seq) got = 1;
        if (!got) { l->win[i].retx++; l->n_retx++; tx_slot_send(l, &l->win[i], now); }
    }
}

static void deliver(iap2_link *l, uint8_t sess, const uint8_t *pl, size_t n)
{
    if (l->cfg.on_msg) l->cfg.on_msg(l->cfg.user, sess, pl, n);
}

static void note_rx_data(iap2_link *l, uint32_t now)
{
    if (l->no_ack) return;              /* zero-ack tunnel: no cumulative ACKs (LIVI handle_data, max_ack 0) */
    if (!l->ack_pending) {
        uint32_t t = l->cfg.params.ack_ms;
        (void)t;
        l->t_ack = now;
    }
    l->ack_pending = 1;
    l->unacked_rx++;
}

static void handle_data(iap2_link *l, uint8_t seq, uint8_t sess, const uint8_t *pl, size_t n, uint32_t now)
{
    int d = dt8(seq, l->rx_seq);
    int i;
    if (d <= 0) {                       /* duplicate: peer missed our ACK */
        l->n_dup++;
        send_ack(l);
        return;
    }
    if (d == 1) {
        l->rx_seq = seq;
        note_rx_data(l, now);
        deliver(l, sess, pl, n);
        for (;;) {                      /* drain contiguous out-of-order packets */
            int found = -1;
            for (i = 0; i < IAP2_WIN; i++)
                if (l->ooo[i].used && l->ooo[i].seq == (uint8_t)(l->rx_seq + 1)) { found = i; break; }
            if (found < 0) break;
            l->rx_seq = l->ooo[found].seq;
            l->ooo[found].used = 0;
            note_rx_data(l, now);
            deliver(l, l->ooo[found].sess, l->ooo[found].data, l->ooo[found].len);
        }
        return;
    }
    if (d > IAP2_WIN) return;           /* beyond what we advertised */
    if (n > IAP2_RX_MAX) return;        /* tunnel only (BT packets are <= IAP2_RX_MAX): too big to park */
    for (i = 0; i < IAP2_WIN; i++) if (l->ooo[i].used && l->ooo[i].seq == seq) return;
    for (i = 0; i < IAP2_WIN; i++) {
        if (!l->ooo[i].used) {
            uint8_t eak[IAP2_WIN];
            int ne = 0, k;
            l->ooo[i].used = 1; l->ooo[i].seq = seq; l->ooo[i].sess = sess; l->ooo[i].len = (uint16_t)n;
            memcpy(l->ooo[i].data, pl, n);
            l->n_ooo++;
            for (k = 0; k < IAP2_WIN; k++) if (l->ooo[k].used) eak[ne++] = l->ooo[k].seq;
            /* sort ascending relative to rx_seq */
            for (k = 0; k < ne; k++) {
                int m;
                for (m = k + 1; m < ne; m++)
                    if (dt8(eak[m], eak[k]) < 0) { uint8_t t = eak[k]; eak[k] = eak[m]; eak[m] = t; }
            }
            raw_send(l, IAP2_EAK | IAP2_ACK, l->tx_seq, 0, eak, (size_t)ne);
            l->n_eak_tx++;
            l->ack_pending = 0;
            return;
        }
    }
}

static void handle_packet(iap2_link *l, uint8_t ctrl, uint8_t seq, uint8_t ack, uint8_t sess,
                          const uint8_t *pl, size_t plen, uint32_t now)
{
    l->n_rx_pkts++;
    if (ctrl & IAP2_RST) {
        lg(l, "link: RST received");
        go_down(l, IAP2_DOWN_RST, now);
        return;
    }
    if (ctrl & IAP2_SYN) {
        iap2_params p;
        if (iap2_syn_parse(pl, plen, &p) < 0) { lg(l, "link: bad SYN payload"); return; }
        if (ctrl & IAP2_ACK) {                                  /* SYN+ACK */
            if (ack != l->syn_seq) { lg(l, "link: SYN+ACK with wrong ack ignored"); return; }
            if (l->state == IAP2_ST_UP) { send_ack(l); return; }   /* duplicate */
            l->rx_seq = seq;
            l->peer_syn_seq = seq;
            l->tx_seq = l->syn_seq;
            go_up(l, &p, &p, now);
            send_ack(l);
            return;
        }
        if (l->state == IAP2_ST_UP) {
            if (seq == l->peer_syn_seq) {                       /* retransmitted SYN: our SYN+ACK was lost */
                send_syn(l, IAP2_SYN | IAP2_ACK, seq, now);
                return;
            }
            lg(l, "link: peer SYN while up, resynchronising");  /* peer restarted */
            go_down(l, IAP2_DOWN_RESYNC, now);
        }
        l->rx_seq = seq;
        l->peer_syn_seq = seq;
        l->tx_seq = l->syn_seq;
        send_syn(l, IAP2_SYN | IAP2_ACK, seq, now);
        go_up(l, &p, &l->cfg.params, now);
        return;
    }
    if (l->state != IAP2_ST_UP) return;
    if (ctrl & IAP2_ACK) process_ack(l, ack, now);
    if (l->state != IAP2_ST_UP) return;
    if (ctrl & IAP2_EAK) { process_eak(l, pl, plen, now); return; }
    if (plen) handle_data(l, seq, sess, pl, plen, now);
}

/* ---------- byte-stream parser ---------- */

static void consume(iap2_link *l, size_t n)
{
    memmove(l->rx, l->rx + n, l->rx_len - n);
    l->rx_len -= n;
}

static void parse(iap2_link *l, uint32_t now)
{
    for (;;) {
        size_t len, pl;
        uint8_t ctrl, seq, ack, sess;
        if (l->rx_len == 0) return;
        if (l->rx[0] != 0xFF) { consume(l, 1); continue; }
        if (l->rx_len < 2) return;
        if (l->rx[1] == 0x55) {
            if (l->rx_len < 6) return;
            if (memcmp(l->rx, DETECT, 6) == 0) {
                consume(l, 6);
                l->detect_seen = 1;
                if (l->state == IAP2_ST_UP && dtm(now, l->t_up) > 3000) {
                    lg(l, "link: detect bytes while up, peer restarted");
                    go_down(l, IAP2_DOWN_RESYNC, now);
                }
                if (l->state == IAP2_ST_DETECT) {
                    if (!l->cfg.initiator) {
                        l->cfg.tx(l->cfg.user, DETECT, 6);      /* echo, as the stock phone does */
                    } else {
                        l->state = IAP2_ST_NEGOTIATE;
                        send_syn(l, IAP2_SYN, 0, now);
                    }
                }
                continue;
            }
            consume(l, 1);
            continue;
        }
        if (l->rx[1] != 0x5A) { consume(l, 1); continue; }
        if (l->rx_len < IAP2_HDR) return;
        if (iap2_cksum(l->rx, 8) != l->rx[8]) { l->n_bad_hdr++; consume(l, 1); continue; }
        len = (size_t)((l->rx[2] << 8) | l->rx[3]);
        if (len < IAP2_HDR || len == IAP2_HDR + 1 || len > (l->cfg.tunnel ? (size_t)IAP2_RX_BIG : (size_t)IAP2_RX_MAX)) {
            l->n_bad_hdr++; consume(l, 1); continue;
        }
        if (l->rx_len < len) return;
        ctrl = l->rx[4]; seq = l->rx[5]; ack = l->rx[6]; sess = l->rx[7];
        pl = len > IAP2_HDR ? len - IAP2_HDR - 1 : 0;
        if (pl && iap2_cksum(l->rx + IAP2_HDR, pl) != l->rx[len - 1]) {
            l->n_bad_payload++;
            lg(l, "link: payload checksum error, packet dropped");
            consume(l, len);
            continue;
        }
        {
            static uint8_t tmp[IAP2_RX_BIG];            /* handlers may re-enter feed via tx loops */
            memcpy(tmp, l->rx + IAP2_HDR, pl);
            consume(l, len);
            handle_packet(l, ctrl, seq, ack, sess, tmp, pl, now);
        }
    }
}

void iap2_link_feed(iap2_link *l, const uint8_t *data, size_t len, uint32_t now)
{
    while (len) {
        size_t room = sizeof(l->rx) - l->rx_len;
        size_t n = len < room ? len : room;
        memcpy(l->rx + l->rx_len, data, n);
        l->rx_len += n; data += n; len -= n;
        parse(l, now);
        if (n == 0) { l->rx_len = 0; }          /* cannot happen: parse always frees space */
    }
    if (l->state == IAP2_ST_UP && l->ack_pending) {
        int need = l->peer.max_ack ? l->peer.max_ack : 1;
        if (l->unacked_rx >= need) send_ack(l);
    }
}

void iap2_link_tick(iap2_link *l, uint32_t now)
{
    int i;
    if (l->state == IAP2_ST_DETECT && l->cfg.initiator) {
        if (dtm(now, l->t_detect) >= IAP2_DETECT_RESEND_MS) {
            l->cfg.tx(l->cfg.user, DETECT, 6);
            l->t_detect = now;
            if (l->cfg.tunnel) {        /* LIVI LinkEngine::start(initiate_negotiate=true): marker, then SYN at once */
                l->state = IAP2_ST_NEGOTIATE;
                send_syn(l, IAP2_SYN, 0, now);
            }
        }
    } else if (l->state == IAP2_ST_NEGOTIATE) {
        if (dtm(now, l->t_syn) >= IAP2_NEGOTIATE_RESEND_MS) send_syn(l, IAP2_SYN, 0, now);
    } else if (l->state == IAP2_ST_UP) {
        if (l->ack_pending) {
            int32_t lim = l->cfg.params.ack_ms;
            if (l->peer.retx_ms && (int32_t)(l->peer.retx_ms / 2) < lim) lim = l->peer.retx_ms / 2;
            if (dtm(now, l->t_ack) >= lim) send_ack(l);
        }
        for (i = 0; i < l->win_n; i++) {
            iap2_txslot *s = &l->win[i];
            int32_t to = l->peer.retx_ms ? l->peer.retx_ms : 1000;
            if (dtm(now, s->sent_ms) >= to) {
                if (s->retx >= l->peer.max_retx) {
                    lgn(l, "link: max retransmissions reached for seq", s->seq);
                    l->rx_len = 0;
                    go_down(l, IAP2_DOWN_RETX, now);
                    return;
                }
                s->retx++;
                l->n_retx++;
                tx_slot_send(l, s, now);
            }
        }
    }
}

uint32_t iap2_link_next_deadline(const iap2_link *l, uint32_t now)
{
    int32_t best = 100000;
    int32_t d;
    int i;
    if (l->state == IAP2_ST_DETECT && l->cfg.initiator) {
        d = IAP2_DETECT_RESEND_MS - dtm(now, l->t_detect); if (d < best) best = d;
    } else if (l->state == IAP2_ST_NEGOTIATE) {
        d = IAP2_NEGOTIATE_RESEND_MS - dtm(now, l->t_syn); if (d < best) best = d;
    } else if (l->state == IAP2_ST_UP) {
        if (l->ack_pending) {
            int32_t lim = l->cfg.params.ack_ms;
            if (l->peer.retx_ms && (int32_t)(l->peer.retx_ms / 2) < lim) lim = l->peer.retx_ms / 2;
            d = lim - dtm(now, l->t_ack); if (d < best) best = d;
        }
        for (i = 0; i < l->win_n; i++) {
            d = (int32_t)(l->peer.retx_ms ? l->peer.retx_ms : 1000) - dtm(now, l->win[i].sent_ms);
            if (d < best) best = d;
        }
    }
    return best < 0 ? 0 : (uint32_t)best;
}
