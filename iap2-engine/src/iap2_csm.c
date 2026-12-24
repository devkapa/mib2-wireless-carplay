/* iAP2 control session messages: 40 40 | total len (2) | message id (2) | params
 * param: len (2, includes this 4-byte header) | id (2) | value. Groups are params whose value is params.
 * Flags are params with an empty value (length 4). Strings are NUL terminated on the wire.
 * Format confirmed against the stock log: "(n=5)[0] ...: 02" = 4 + 1 byte, "(n=4)[4] TransportSupportsCarPlay". */
#include "iap2.h"

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

void csm_begin(csm_w *w, uint8_t *buf, size_t cap, uint16_t msgid)
{
    w->buf = buf; w->cap = cap; w->len = 0; w->err = 0;
    if (cap < 6) { w->err = 1; return; }
    buf[0] = 0x40; buf[1] = 0x40; put16(buf + 2, 0); put16(buf + 4, msgid);
    w->len = 6;
}

static uint8_t *room(csm_w *w, uint16_t id, size_t vlen)
{
    uint8_t *p;
    if (w->err || w->len + 4 + vlen > w->cap || 4 + vlen > 0xFFFF) { w->err = 1; return 0; }
    p = w->buf + w->len;
    put16(p, (unsigned)(4 + vlen)); put16(p + 2, id);
    w->len += 4 + vlen;
    return p + 4;
}

void csm_flag(csm_w *w, uint16_t id) { room(w, id, 0); }
void csm_u8(csm_w *w, uint16_t id, uint8_t v) { uint8_t *p = room(w, id, 1); if (p) p[0] = v; }
void csm_u16(csm_w *w, uint16_t id, uint16_t v) { uint8_t *p = room(w, id, 2); if (p) put16(p, v); }
void csm_u32(csm_w *w, uint16_t id, uint32_t v)
{
    uint8_t *p = room(w, id, 4);
    if (p) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
}
void csm_bytes(csm_w *w, uint16_t id, const uint8_t *v, size_t n)
{
    uint8_t *p = room(w, id, n);
    if (p && n) memcpy(p, v, n);
}
void csm_str(csm_w *w, uint16_t id, const char *s)
{
    size_t n = strlen(s);
    uint8_t *p = room(w, id, n + 1);
    if (p) { memcpy(p, s, n); p[n] = 0; }
}

size_t csm_group_begin(csm_w *w, uint16_t id)
{
    size_t off = w->len;
    room(w, id, 0);
    return off;
}

void csm_group_end(csm_w *w, size_t off)
{
    if (w->err) return;
    put16(w->buf + off, (unsigned)(w->len - off));
}

int csm_end(csm_w *w)
{
    if (w->err || w->len > 0xFFFF) return -1;
    put16(w->buf + 2, (unsigned)w->len);
    return (int)w->len;
}

int csm_parse(const uint8_t *d, size_t n, csm_msg *m)
{
    size_t total;
    if (n < 6 || d[0] != 0x40 || d[1] != 0x40) return -1;
    total = (size_t)((d[2] << 8) | d[3]);
    if (total < 6 || total > n) return -2;
    m->msgid = (uint16_t)((d[4] << 8) | d[5]);
    m->params = d + 6;
    m->plen = total - 6;
    m->total = total;
    return 0;
}

const uint8_t *csm_next(const uint8_t *p, const uint8_t *end, csm_param *out)
{
    size_t l;
    if (p >= end || end - p < 4) return 0;
    l = (size_t)((p[0] << 8) | p[1]);
    if (l < 4 || (size_t)(end - p) < l) return 0;
    out->id = (uint16_t)((p[2] << 8) | p[3]);
    out->val = p + 4;
    out->len = l - 4;
    return p + l;
}

int csm_find(const uint8_t *params, size_t plen, uint16_t id, csm_param *out)
{
    const uint8_t *p = params, *end = params + plen;
    csm_param c;
    while ((p = csm_next(p, end, &c)) != 0) {
        if (c.id == id) { *out = c; return 0; }
    }
    return -1;
}
