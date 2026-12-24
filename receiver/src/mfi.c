/* mfi.c - POST /auth-setup through the unit's OWN MFi authentication, by
 * calling the stock receiver's exported MFi-SAP functions in libairplay.so.
 * The accessory authenticates itself with the head unit's genuine Apple
 * authentication coprocessor, exactly as the stock wired CarPlay path does;
 * nothing is emulated or bypassed.
 *
 * ABI (FACT-ARTIFACT, K4525 /eso/lib/libairplay.so 193a4fd9...):
 *   APSMFiSAP_Create(ref *out, u8 version)          @0x392fc: version must be 1
 *       (else -6715), calloc(1, 324)
 *   APSMFiSAP_Exchange(ref, in, inlen, u8 **out, size_t *outlen, u8 *done)  @0x38edc
 *       first input byte must be 1 (version); output is heap memory (free())
 *       - argument order of the two stack arguments is INFERENCE from Apple's
 *         public AirPlay SDK shape; logged results will confirm on the car.
 *   APSMFiSAP_Delete(ref)                            @0x392b8
 */
#include "plat.h"
#include "mfi.h"

#ifdef WCAR_HOST
int mfi_init(void (*log)(const char *, ...)) { if (log) log("mfi: not available in the host build\n"); return -1; }
int mfi_exchange(const u8 *in, u32 inlen, u8 *out, u32 cap, u32 *outlen) { (void)in; (void)inlen; (void)out; (void)cap; (void)outlen; return -1; }
#else
typedef int (*create_fn)(void **, u8);
typedef int (*exch_fn)(void *, const u8 *, size_t, u8 **, size_t *, u8 *);
typedef void (*del_fn)(void *);
static create_fn f_create; static exch_fn f_exch; static del_fn f_del;
static void (*g_log)(const char *, ...);
static void *g_ref;

int mfi_init(void (*log)(const char *, ...))
{
    g_log = log;
    void *h = dlopen("libairplay.so", RTLD_LAZY | RTLD_GLOBAL);
    if (!h) { if (log) log("mfi: dlopen libairplay.so failed: %s\n", dlerror()); return -1; }
    f_create = (create_fn)dlsym(h, "APSMFiSAP_Create");
    f_exch = (exch_fn)dlsym(h, "APSMFiSAP_Exchange");
    f_del = (del_fn)dlsym(h, "APSMFiSAP_Delete");
    if (log) log("mfi: APSMFiSAP_Create=%p Exchange=%p Delete=%p\n", (void *)f_create, (void *)f_exch, (void *)f_del);
    return (f_create && f_exch && f_del) ? 0 : -1;
}

int mfi_exchange(const u8 *in, u32 inlen, u8 *out, u32 cap, u32 *outlen)
{
    if (!f_create) return -1;
    if (g_ref) { f_del(g_ref); g_ref = 0; }            /* every /auth-setup starts a fresh SAP */
    int r = f_create(&g_ref, 1);
    if (g_log) g_log("mfi: APSMFiSAP_Create -> %d\n", r);
    if (r || !g_ref) { g_ref = 0; return -1; }
    u8 *o = 0; size_t ol = 0; u8 done = 0;
    long t0 = now_ms();
    r = f_exch(g_ref, in, inlen, &o, &ol, &done);
    if (g_log) g_log("mfi: APSMFiSAP_Exchange(%u bytes) -> %d, %u bytes out, done=%u, %ld ms\n", inlen, r, (u32)ol, done, now_ms() - t0);
    if (r || !o || ol > cap) { if (o) free(o); return -1; }
    memcpy(out, o, ol);
    *outlen = (u32)ol;
    free(o);
    return 0;
}
#endif
