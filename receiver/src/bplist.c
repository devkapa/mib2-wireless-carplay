#include "bplist.h"

static u64 rd_be(const u8 *p, u32 n)
{
    u64 v = 0;
    for (u32 i = 0; i < n; i++) v = (v << 8) | p[i];
    return v;
}
static u32 cstrlen(const char *s) { u32 n = 0; while (s[n]) n++; return n; }

int bp_is_bplist(const u8 *buf, u32 len)
{
    static const char m[] = "bplist00";
    if (len < 8 + 32) return 0;
    for (int i = 0; i < 8; i++) if (buf[i] != (u8)m[i]) return 0;
    return 1;
}

/* object table entry -> byte offset */
static int obj_off(const bp_doc *d, u32 idx, u32 *off)
{
    if (idx >= d->nobj) return -1;
    u64 o = rd_be(d->buf + d->offtab + idx * d->offsz, d->offsz);
    if (o < 8 || o >= (u64)d->offtab) return -1;
    *off = (u32)o;
    return 0;
}

/* length that follows a marker with low nibble 0xF: an int object */
static int ext_len(const bp_doc *d, u32 *pos, u32 lo, u32 *out)
{
    if (lo != 0xF) { *out = lo; return 0; }
    if (*pos >= d->offtab) return -1;
    u8 m = d->buf[*pos];
    if ((m & 0xF0) != 0x10) return -1;
    u32 n = 1u << (m & 0x0F);
    if (n > 4 || *pos + 1 + n > d->offtab) return -1;
    *out = (u32)rd_be(d->buf + *pos + 1, n);
    *pos += 1 + n;
    return 0;
}

static int new_node(bp_doc *d)
{
    if (d->nn >= BP_MAX_NODES) return -1;
    bp_node *n = &d->n[d->nn];
    memset(n, 0, sizeof(*n));
    return (int)d->nn++;
}

static int parse_obj(bp_doc *d, u32 idx, int depth);

static int parse_refs(bp_doc *d, u32 pos, u32 count, u32 kidbase, int depth)
{
    for (u32 i = 0; i < count; i++) {
        u32 r = (u32)rd_be(d->buf + pos + i * d->refsz, d->refsz);
        int k = parse_obj(d, r, depth + 1);
        if (k < 0) return -1;
        d->kid[kidbase + i] = (u32)k;
    }
    return 0;
}

static int parse_obj(bp_doc *d, u32 idx, int depth)
{
    if (depth > 12) return -1;
    if (idx < BP_MAX_NODES && d->map[idx] >= 0) return d->map[idx];
    u32 pos;
    if (obj_off(d, idx, &pos) != 0) return -1;
    u8 m = d->buf[pos++];
    u32 hi = m >> 4, lo = m & 0x0F, n;
    int ni = new_node(d);
    if (ni < 0) return -1;
    bp_node *nd = &d->n[ni];
    if (idx < BP_MAX_NODES) d->map[idx] = ni;
    switch (hi) {
    case 0x0:
        if (lo == 0x8 || lo == 0x9) { nd->type = BP_BOOL; nd->ival = lo == 0x9; }
        else nd->type = BP_NONE;
        return ni;
    case 0x1:
        n = 1u << lo;
        if (n > 16 || pos + n > d->offtab) return -1;
        if (n == 16) {
            /* CF writes an unsigned value >= 2^63 as a 16-byte integer with the upper 8 bytes zero (a random 64-bit
             * streamConnectionID, D-068); anything wider is not a u64 */
            if (rd_be(d->buf + pos, 8)) return -1;
            pos += 8; n = 8;
        }
        nd->type = BP_INT; nd->ival = rd_be(d->buf + pos, n);
        return ni;
    case 0x2: case 0x3:
        n = hi == 0x3 ? 8 : 1u << lo;
        if ((n != 4 && n != 8) || pos + n > d->offtab) return -1;
        nd->type = hi == 0x3 ? BP_DATE : BP_REAL; nd->rawlen = (u8)n; nd->ptr = d->buf + pos;
        return ni;
    case 0x4: case 0x5: case 0x6: case 0x7:
        if (ext_len(d, &pos, lo, &n) != 0) return -1;
        if (hi == 0x6) {                      /* UTF-16BE -> ASCII into the pool */
            if (pos + 2 * n > d->offtab || d->np + n + 1 > BP_STRPOOL) return -1;
            u8 *o = d->pool + d->np;
            for (u32 i = 0; i < n; i++) {
                u32 c = ((u32)d->buf[pos + 2 * i] << 8) | d->buf[pos + 2 * i + 1];
                o[i] = (u8)(c < 0x80 ? c : '?');
            }
            o[n] = 0; nd->ptr = o; d->np += n + 1;
            nd->type = BP_STRING; nd->len = n;
            return ni;
        }
        if (pos + n > d->offtab) return -1;
        nd->type = hi == 0x4 ? BP_DATA : BP_STRING; nd->ptr = d->buf + pos; nd->len = n;
        return ni;
    case 0x8:
        n = lo + 1;
        if (n > 8 || pos + n > d->offtab) return -1;
        nd->type = BP_UID; nd->ival = rd_be(d->buf + pos, n);
        return ni;
    case 0xA: case 0xC: case 0xD: {
        if (ext_len(d, &pos, lo, &n) != 0) return -1;
        u32 refs = hi == 0xD ? 2 * n : n;
        if (pos + refs * d->refsz > d->offtab || d->nk + refs > BP_MAX_KIDS) return -1;
        u32 base = d->nk; d->nk += refs;
        nd->type = hi == 0xD ? BP_DICT : BP_ARRAY; nd->len = n; nd->kids = base;
        if (parse_refs(d, pos, refs, base, depth) != 0) return -1;
        return ni;
    }
    default:
        return -1;
    }
}

int bp_parse(bp_doc *d, const u8 *buf, u32 len)
{
    d->nn = d->nk = d->np = 0;
    for (int i = 0; i < BP_MAX_NODES; i++) d->map[i] = -1;
    if (!bp_is_bplist(buf, len)) return -1;
    const u8 *t = buf + len - 32;
    d->buf = buf; d->len = len;
    d->offsz = t[6]; d->refsz = t[7];
    u64 nobj = rd_be(t + 8, 8), top = rd_be(t + 16, 8), offtab = rd_be(t + 24, 8);
    if (d->offsz < 1 || d->offsz > 4 || d->refsz < 1 || d->refsz > 4) return -1;
    if (nobj == 0 || nobj > 100000 || top >= nobj) return -1;
    if (offtab < 8 || offtab + nobj * d->offsz > (u64)len - 32) return -1;
    d->nobj = (u32)nobj; d->offtab = (u32)offtab;
    return parse_obj(d, (u32)top, 0);
}

int bp_dict_get(const bp_doc *d, int dict, const char *key)
{
    if (dict < 0 || d->n[dict].type != BP_DICT) return -1;
    u32 kl = cstrlen(key), cnt = d->n[dict].len, base = d->n[dict].kids;
    for (u32 i = 0; i < cnt; i++) {
        const bp_node *k = &d->n[d->kid[base + i]];
        if (k->type != BP_STRING || k->len != kl) continue;
        u32 j = 0;
        while (j < kl && k->ptr[j] == (u8)key[j]) j++;
        if (j == kl) return (int)d->kid[base + cnt + i];
    }
    return -1;
}
int bp_array_count(const bp_doc *d, int arr)
{
    return (arr >= 0 && d->n[arr].type == BP_ARRAY) ? (int)d->n[arr].len : -1;
}
int bp_array_item(const bp_doc *d, int arr, int i)
{
    if (arr < 0 || d->n[arr].type != BP_ARRAY || i < 0 || (u32)i >= d->n[arr].len) return -1;
    return (int)d->kid[d->n[arr].kids + (u32)i];
}
int bp_get_int(const bp_doc *d, int node, u64 *out)
{
    if (node < 0) return -1;
    if (d->n[node].type == BP_INT || d->n[node].type == BP_BOOL || d->n[node].type == BP_UID) { *out = d->n[node].ival; return 0; }
    return -1;
}
int bp_get_str(const bp_doc *d, int node, char *out, u32 cap)
{
    if (node < 0 || d->n[node].type != BP_STRING || cap == 0) return -1;
    u32 n = d->n[node].len < cap - 1 ? d->n[node].len : cap - 1;
    for (u32 i = 0; i < n; i++) out[i] = (char)d->n[node].ptr[i];
    out[n] = 0;
    return 0;
}
int bp_get_data(const bp_doc *d, int node, const u8 **ptr, u32 *len)
{
    if (node < 0 || d->n[node].type != BP_DATA) return -1;
    *ptr = d->n[node].ptr; *len = d->n[node].len;
    return 0;
}
u64 bp_dict_int(const bp_doc *d, int dict, const char *key, u64 dflt)
{
    u64 v;
    return bp_get_int(d, bp_dict_get(d, dict, key), &v) == 0 ? v : dflt;
}
int bp_dict_str(const bp_doc *d, int dict, const char *key, char *out, u32 cap)
{
    if (bp_get_str(d, bp_dict_get(d, dict, key), out, cap) == 0) return 0;
    if (cap) out[0] = 0;
    return -1;
}

/* ---------------- text rendering ---------------- */
typedef struct { char *o; u32 cap, n; } tbuf;
static void tput(tbuf *t, const char *s) { while (*s && t->n + 1 < t->cap) t->o[t->n++] = *s++; }
static void tch(tbuf *t, char c) { if (t->n + 1 < t->cap) t->o[t->n++] = c; }
static void tdec(tbuf *t, u64 v)
{
    char b[24]; int k = 0;
    if (!v) b[k++] = '0';
    while (v) { b[k++] = (char)('0' + (int)(v % 10)); v /= 10; }
    while (k) tch(t, b[--k]);
}
static void thex(tbuf *t, const u8 *p, u32 n)
{
    static const char hx[] = "0123456789abcdef";
    for (u32 i = 0; i < n; i++) { tch(t, hx[p[i] >> 4]); tch(t, hx[p[i] & 15]); }
}
/* IEEE-754 to "int.mmm" using integer arithmetic only */
static void treal(tbuf *t, const u8 *p, u32 n)
{
    u64 b = rd_be(p, n);
    int neg, e; u64 m;
    if (n == 4) { neg = (int)(b >> 31); e = (int)((b >> 23) & 0xff) - 127; m = (b & 0x7fffff) | 0x800000; e -= 23; }
    else { neg = (int)(b >> 63); e = (int)((b >> 52) & 0x7ff) - 1023; m = (b & 0xfffffffffffffull) | 0x10000000000000ull; e -= 52; }
    if ((n == 8 && ((b >> 52) & 0x7ff) == 0) || (n == 4 && ((b >> 23) & 0xff) == 0)) { tput(t, "0.000"); return; }
    if (e > 8 || e < -62) { tput(t, "real:0x"); thex(t, p, n); return; }
    u64 v1000;
    if (e >= 0) v1000 = (m << e) * 1000;
    else { u64 ip = m >> (-e), fr = m & ((1ull << (-e)) - 1); v1000 = ip * 1000 + ((fr * 1000) >> (-e)); }
    if (neg) tch(t, '-');
    tdec(t, v1000 / 1000); tch(t, '.');
    u64 f = v1000 % 1000;
    tch(t, (char)('0' + (int)(f / 100))); tch(t, (char)('0' + (int)(f / 10 % 10))); tch(t, (char)('0' + (int)(f % 10)));
}
static void trender(const bp_doc *d, int ni, tbuf *t, int depth)
{
    if (ni < 0) { tput(t, "?"); return; }
    const bp_node *nd = &d->n[ni];
    switch (nd->type) {
    case BP_NONE: tput(t, "null"); break;
    case BP_BOOL: tput(t, nd->ival ? "true" : "false"); break;
    case BP_INT:
        if (nd->ival >> 63) { tch(t, '-'); tdec(t, (u64)0 - nd->ival); } else tdec(t, nd->ival);
        break;
    case BP_UID: tput(t, "uid:"); tdec(t, nd->ival); break;
    case BP_REAL: treal(t, nd->ptr, nd->rawlen); break;
    case BP_DATE: tput(t, "date:"); treal(t, nd->ptr, nd->rawlen); break;
    case BP_DATA:
        tch(t, '<'); tdec(t, nd->len); tput(t, "B");
        if (nd->len) { tch(t, ' '); thex(t, nd->ptr, nd->len < 24 ? nd->len : 24); if (nd->len > 24) tput(t, ".."); }
        tch(t, '>');
        break;
    case BP_STRING:
        tch(t, '"');
        for (u32 i = 0; i < nd->len; i++) { u8 c = nd->ptr[i]; tch(t, (c >= 0x20 && c < 0x7f) ? (char)c : '?'); }
        tch(t, '"');
        break;
    case BP_ARRAY:
        if (depth > 8) { tput(t, "[...]"); break; }
        tch(t, '[');
        for (u32 i = 0; i < nd->len; i++) { if (i) tput(t, ", "); trender(d, (int)d->kid[nd->kids + i], t, depth + 1); }
        tch(t, ']');
        break;
    case BP_DICT:
        if (depth > 8) { tput(t, "{...}"); break; }
        tch(t, '{');
        for (u32 i = 0; i < nd->len; i++) {
            if (i) tput(t, ", ");
            trender(d, (int)d->kid[nd->kids + i], t, depth + 1);
            tput(t, ": ");
            trender(d, (int)d->kid[nd->kids + nd->len + i], t, depth + 1);
        }
        tch(t, '}');
        break;
    }
}
u32 bp_to_text(const bp_doc *d, int node, char *out, u32 cap)
{
    tbuf t; t.o = out; t.cap = cap; t.n = 0;
    if (!cap) return 0;
    trender(d, node, &t, 0);
    out[t.n] = 0;
    return t.n;
}

/* ---------------- writer ---------------- */
void bpw_init(bpw *w) { w->nn = 0; w->np = 0; w->err = 0; }

static int wnode(bpw *w, u8 type)
{
    if (w->nn >= BPW_MAX) { w->err = 1; return -1; }
    bpw_node *n = &w->n[w->nn];
    n->type = type; n->len = 0; n->ival = 0; n->poff = 0;
    n->first = n->last = n->next = -1; n->key = -1; n->ext = 0;
    return w->nn++;
}
static int wbytes(bpw *w, u8 type, const u8 *p, u32 len)
{
    int i = wnode(w, type);
    if (i < 0) return -1;
    if (w->np + len > BPW_POOL) { w->err = 1; return -1; }
    for (u32 k = 0; k < len; k++) w->pool[w->np + k] = p[k];
    w->n[i].poff = w->np; w->n[i].len = len; w->np += len;
    return i;
}
int bpw_dict(bpw *w) { return wnode(w, BP_DICT); }
int bpw_array(bpw *w) { return wnode(w, BP_ARRAY); }
int bpw_str(bpw *w, const char *s) { return wbytes(w, BP_STRING, (const u8 *)s, cstrlen(s)); }
int bpw_data(bpw *w, const u8 *p, u32 n) { return wbytes(w, BP_DATA, p, n); }
int bpw_data_ref(bpw *w, const u8 *p, u32 n)
{
    int i = wnode(w, BP_DATA);
    if (i < 0) return -1;
    if (!p && n) { w->err = 1; return -1; }
    w->n[i].ext = p; w->n[i].len = n;
    return i;
}
int bpw_int(bpw *w, u64 v) { int i = wnode(w, BP_INT); if (i >= 0) w->n[i].ival = v; return i; }
int bpw_bool(bpw *w, int v) { int i = wnode(w, BP_BOOL); if (i >= 0) w->n[i].ival = v ? 1 : 0; return i; }
int bpw_real_bits(bpw *w, u64 bits) { int i = wnode(w, BP_REAL); if (i >= 0) w->n[i].ival = bits; return i; }

int bpw_add(bpw *w, int c, const char *key, int value)
{
    if (c < 0 || value < 0) { w->err = 1; return -1; }
    if (key) {
        int k = bpw_str(w, key);
        if (k < 0) return -1;
        w->n[value].key = k;
    }
    if (w->n[c].last < 0) w->n[c].first = value; else w->n[w->n[c].last].next = value;
    w->n[c].last = value;
    w->n[c].len++;
    return value;
}
int bpw_kstr(bpw *w, int d, const char *k, const char *s) { return bpw_add(w, d, k, bpw_str(w, s)); }
int bpw_kint(bpw *w, int d, const char *k, u64 v) { return bpw_add(w, d, k, bpw_int(w, v)); }
int bpw_kbool(bpw *w, int d, const char *k, int v) { return bpw_add(w, d, k, bpw_bool(w, v)); }
int bpw_kdata(bpw *w, int d, const char *k, const u8 *p, u32 n) { return bpw_add(w, d, k, bpw_data(w, p, n)); }

typedef struct { u8 *o; u32 cap, n; int err; } obuf;
static void ob(obuf *b, u8 c) { if (b->n < b->cap) b->o[b->n++] = c; else b->err = 1; }
static void ob_be(obuf *b, u64 v, u32 n) { for (u32 i = 0; i < n; i++) ob(b, (u8)(v >> (8 * (n - 1 - i)))); }
static void ob_int(obuf *b, u64 v)
{
    if (v < 0x100) { ob(b, 0x10); ob_be(b, v, 1); }
    else if (v < 0x10000) { ob(b, 0x11); ob_be(b, v, 2); }
    else if (v < 0x100000000ull) { ob(b, 0x12); ob_be(b, v, 4); }
    else if (v < 0x8000000000000000ull) { ob(b, 0x13); ob_be(b, v, 8); }
    else { ob(b, 0x14); ob_be(b, 0, 8); ob_be(b, v, 8); }   /* CF/plistlib read 8 bytes as signed */
}
static void ob_marker(obuf *b, u8 hi, u32 len)
{
    if (len < 15) ob(b, (u8)(hi | len));
    else { ob(b, (u8)(hi | 0x0F)); ob_int(b, len); }
}

int bpw_write(bpw *w, int root, u8 *out, u32 cap)
{
    static u32 offs[BPW_MAX];
    if (w->err || root < 0 || root >= w->nn) return -1;
    obuf b; b.o = out; b.cap = cap; b.n = 0; b.err = 0;
    const char *hdr = "bplist00";
    for (int i = 0; i < 8; i++) ob(&b, (u8)hdr[i]);
    u32 refsz = w->nn < 256 ? 1 : 2;
    /* object ids = node indices; the root is written as the top object */
    for (int i = 0; i < w->nn; i++) {
        const bpw_node *n = &w->n[i];
        offs[i] = b.n;
        switch (n->type) {
        case BP_BOOL: ob(&b, n->ival ? 0x09 : 0x08); break;
        case BP_INT: ob_int(&b, n->ival); break;
        case BP_REAL: ob(&b, 0x23); ob_be(&b, n->ival, 8); break;
        case BP_DATA: {
            const u8 *src = n->ext ? n->ext : w->pool + n->poff;
            ob_marker(&b, 0x40, n->len);
            for (u32 k = 0; k < n->len; k++) ob(&b, src[k]);
            break;
        }
        case BP_STRING: ob_marker(&b, 0x50, n->len); for (u32 k = 0; k < n->len; k++) ob(&b, w->pool[n->poff + k]); break;
        case BP_ARRAY:
            ob_marker(&b, 0xA0, n->len);
            for (int c = n->first; c >= 0; c = w->n[c].next) ob_be(&b, (u64)c, refsz);
            break;
        case BP_DICT:
            ob_marker(&b, 0xD0, n->len);
            for (int c = n->first; c >= 0; c = w->n[c].next) ob_be(&b, (u64)w->n[c].key, refsz);
            for (int c = n->first; c >= 0; c = w->n[c].next) ob_be(&b, (u64)c, refsz);
            break;
        default: ob(&b, 0x00); break;
        }
    }
    u32 offtab = b.n;
    u32 offsz = offtab < 0x100 ? 1 : offtab < 0x10000 ? 2 : 4;
    for (int i = 0; i < w->nn; i++) ob_be(&b, offs[i], offsz);
    for (int i = 0; i < 6; i++) ob(&b, 0);
    ob(&b, (u8)offsz); ob(&b, (u8)refsz);
    ob_be(&b, (u64)w->nn, 8); ob_be(&b, (u64)root, 8); ob_be(&b, (u64)offtab, 8);
    return b.err ? -1 : (int)b.n;
}
