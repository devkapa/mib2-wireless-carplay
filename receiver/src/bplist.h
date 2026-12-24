/* bplist.h - minimal Apple binary property list ("bplist00") reader/writer.
 *
 * AirPlay/CarPlay control bodies (GET /info reply, SETUP request/reply,
 * POST /command, TEARDOWN) are binary plists ("application/x-apple-binary-plist",
 * FACT-ARTIFACT: string in the MIB3 320.17.3 libext.apple.carplay.airplay.so).
 *
 * Reader: parses into a flat node table (no malloc); strings are kept as
 * ASCII (UTF-16 strings are narrowed, non-ASCII -> '?'); reals and dates are
 * kept as raw IEEE bytes (no floating point: the unit's libc has no soft-float
 * helpers) and rendered as integer.fraction text for logs only.
 * Writer: build a tree, then serialise with 1- or 2-byte object refs.
 * Both sides are checked against python plistlib in test/test_bplist.c. */
#ifndef BPLIST_H
#define BPLIST_H
#include "plat.h"

enum { BP_NONE = 0, BP_BOOL, BP_INT, BP_REAL, BP_DATE, BP_DATA, BP_STRING, BP_ARRAY, BP_DICT, BP_UID };

#define BP_MAX_NODES 512
#define BP_MAX_KIDS  1024
#define BP_STRPOOL   4096

typedef struct {
    u8  type;
    u8  rawlen;          /* real/date: 4 or 8 */
    u32 len;             /* bytes (data/string) or entries (array/dict) */
    u64 ival;            /* int (two's complement for 8-byte ints), bool, uid */
    const u8 *ptr;       /* data / string / raw real bytes */
    u32 kids;            /* index into kid table: arrays len refs, dicts len keys then len values */
} bp_node;

typedef struct {
    bp_node n[BP_MAX_NODES]; u32 nn;
    u32 kid[BP_MAX_KIDS];    u32 nk;
    u8  pool[BP_STRPOOL];    u32 np;
    /* raw parse state */
    const u8 *buf; u32 len; u32 nobj; u8 refsz, offsz; u32 offtab;
    int map[BP_MAX_NODES];   /* object index -> node index (only first BP_MAX_NODES objects) */
} bp_doc;

/* parse; returns root node index (>= 0) or -1 */
int  bp_parse(bp_doc *d, const u8 *buf, u32 len);
int  bp_is_bplist(const u8 *buf, u32 len);
/* lookups (return node index or -1) */
int  bp_dict_get(const bp_doc *d, int dict, const char *key);
int  bp_array_count(const bp_doc *d, int arr);
int  bp_array_item(const bp_doc *d, int arr, int i);
/* typed getters: 0 on success */
int  bp_get_int(const bp_doc *d, int node, u64 *out);
int  bp_get_str(const bp_doc *d, int node, char *out, u32 cap);
int  bp_get_data(const bp_doc *d, int node, const u8 **ptr, u32 *len);
/* convenience: dict[key] as int / string, default when absent or wrong type */
u64  bp_dict_int(const bp_doc *d, int dict, const char *key, u64 dflt);
int  bp_dict_str(const bp_doc *d, int dict, const char *key, char *out, u32 cap);
/* human-readable rendering for logs; returns length written (always NUL-terminated) */
u32  bp_to_text(const bp_doc *d, int node, char *out, u32 cap);

/* ---------------- writer ---------------- */
#define BPW_MAX 1024                       /* D-067: the LIVI-shaped /info needs ~400 nodes */
#define BPW_POOL 16384
typedef struct {
    u8 type; u32 len; u64 ival; u32 poff;   /* data/string bytes in pool */
    int first, last, next;                  /* children (array/dict) */
    int key;                                /* for a dict member: its key node */
    const u8 *ext;                          /* D-073: data held by the caller (bpw_data_ref), not in the pool */
} bpw_node;
typedef struct {
    bpw_node n[BPW_MAX]; int nn;
    u8 pool[BPW_POOL]; u32 np;
    int err;
} bpw;

void bpw_init(bpw *w);
int  bpw_dict(bpw *w);
int  bpw_array(bpw *w);
int  bpw_str(bpw *w, const char *s);
int  bpw_int(bpw *w, u64 v);
int  bpw_bool(bpw *w, int v);
int  bpw_data(bpw *w, const u8 *p, u32 n);
/* append value to an array (key == NULL) or dict (key != NULL); returns value */
int  bpw_add(bpw *w, int container, const char *key, int value);
/* shorthands for dict members */
int  bpw_kstr(bpw *w, int dict, const char *key, const char *s);
int  bpw_kint(bpw *w, int dict, const char *key, u64 v);
int  bpw_kbool(bpw *w, int dict, const char *key, int v);
/* D-067: a real (IEEE-754 double given as its 64 raw bits, so no floating point is needed): -1.0 = 0xBFF0000000000000 */
int  bpw_real_bits(bpw *w, u64 bits);
int  bpw_kdata(bpw *w, int dict, const char *key, const u8 *p, u32 n);
/* D-073: data by reference (e.g. the OEM icon PNG): not copied into the pool; p must stay valid until bpw_write */
int  bpw_data_ref(bpw *w, const u8 *p, u32 n);
/* serialise tree rooted at `root`; returns byte length or -1 */
int  bpw_write(bpw *w, int root, u8 *out, u32 cap);

#endif
