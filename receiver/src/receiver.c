#include "plat.h"
#include "receiver.h"

#ifdef WCAR_HOST
int receiver_start(const u8 mac[6], const char *ifname)
{
    (void)mac; (void)ifname;
    wlog("receiver: not available in the host build\n");
    return -1;
}
#else
typedef int (*ifn_p)(void *);
typedef void *(*cfbytes_fn)(void *, const void *, int, int, int);
typedef void *(*cfdata_fn)(void *, const void *, int);
typedef int (*setp_fn)(void *, int, void *, int, void *);
typedef int (*ctrl_fn)(void *, int, void *, int, int, int);
typedef int (*rl_fn)(void *, double, int);
int pthread_create(unsigned int *, const void *, void *(*)(void *), void *);

static rl_fn g_rl;

static void *pump(void *arg)
{
    (void)arg;
    for (;;) g_rl(0, 5.0, 0);      /* same call dio_manager's thread effectively makes */
    return 0;
}

int receiver_start(const u8 mac[6], const char *ifname)
{
    void *h = dlopen("libairplay.so", RTLD_LAZY | RTLD_GLOBAL);
    if (!h) { wlog("receiver: dlopen libairplay.so failed: %s\n", dlerror()); return -1; }
    cfbytes_fn cfb = (cfbytes_fn)dlsym(h, "CFStringCreateWithBytes");
    cfdata_fn cfd = (cfdata_fn)dlsym(h, "CFDataCreate");
    setp_fn setp = (setp_fn)dlsym(h, "AirPlayReceiverServerSetProperty");
    ctrl_fn ctrl = (ctrl_fn)dlsym(h, "AirPlayReceiverServerControl");
    ifn_p init = (ifn_p)dlsym(h, "AirPlayReceiverServerPlatformInitialize");
    ifn_p create = (ifn_p)dlsym(h, "AirPlayReceiverServerCreate");
    g_rl = (rl_fn)dlsym(h, "CFRunLoopRunInMode");
    if (!cfb || !cfd || !setp || !ctrl || !init || !create || !g_rl) {
        wlog("receiver: missing symbols (cfb=%p cfd=%p setp=%p ctrl=%p init=%p create=%p rl=%p)\n",
             (void *)cfb, (void *)cfd, (void *)setp, (void *)ctrl, (void *)init, (void *)create, (void *)g_rl);
        return -1;
    }
    static unsigned char pctx[64];
    void *server = 0;
    int r = init(pctx);
    wlog("receiver: PlatformInitialize -> %d\n", r);
    r = create(&server);
    wlog("receiver: ServerCreate -> %d server=%p\n", r, server);
    if (r || !server) return -1;
    int ifl = 0; while (ifname[ifl]) ifl++;
    void *pID = cfb(0, "deviceID", 8, 0x0600, 0), *pIf = cfb(0, "interfaceName", 13, 0x0600, 0), *pModel = cfb(0, "model", 5, 0x0600, 0);
    void *vIf = cfb(0, ifname, ifl, 0x0600, 0), *vModel = cfb(0, "AirPlayGeneric1,1", 17, 0x0600, 0), *vMac = cfd(0, mac, 6);
    r = setp(server, 0, pID, 6, vMac);          wlog("receiver: deviceID -> %d\n", r);
    r = setp(server, 0, pIf, 17, vIf);          wlog("receiver: interfaceName -> %d\n", r);
    r = setp(server, 0, pModel, 256, vModel);   wlog("receiver: model -> %d\n", r);
    r = ctrl(server, 1, cfb(0, "startServer", 11, 0x0600, 0), 0, 0, 0);
    wlog("receiver: startServer -> %d\n", r);
    if (r) return -1;
    unsigned int tid;
    r = pthread_create(&tid, 0, pump, 0);
    wlog("receiver: run-loop thread -> %d\n", r);
    return r ? -1 : 0;
}
#endif
