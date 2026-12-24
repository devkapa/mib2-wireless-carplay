/* iap2btd.c -- on-car daemon for iAP2 over Bluetooth (PIECE 2 of the WCAR handoff).
 *
 * Wraps the transport-agnostic iAP2 engine (src/iap2_*.c, host-verified: 498 unit checks
 * + 5/5 scenarios vs an independent Python iPhone) with:
 *   - the transport: AF_LOCAL client of libbtiap.so's bridge (/dev/shmem/wcar_iap2_bt,
 *     raw RFCOMM payload bytes; the btstack preload owns all BT plumbing);
 *   - MFi authentication through the head unit's GENUINE Apple auth coprocessor over
 *     I2C (/dev/i2c8, addr 0x11, 50 kHz), mirroring stock ipod-acp-i2c.so exactly
 *     (FACT-ARTIFACT: disassembly of ipod-acp-i2c.so 551f974e… + the working ACP
 *     exchange in the trial-3 capture);
 *   - a mm-ipod guard: while the stock wired driver runs we do not touch the chip. FAIL-CLOSED:
 *     install.sh's monitor writes /dev/shmem/wcar_mmipod ("1" running, "0" absent) and pre-seeds
 *     "1" before starting us; only an explicit "0" unblocks MFi (absent/unreadable = assume busy).
 *
 * Config = the same RAM-overlay file the v2.2 package serves the stock driver
 * ([WiFi] credentials, [bluetooth] mac, optional [iap2btd]/[start]/[guard] sections).
 * The passphrase is never logged (engine contract; this file's logger never prints values).
 *
 * Builds: host (-DWCAR_HOST, tests, ASan/UBSan) and route-C ARM (unit's libc/libsocket).
 *
 * --tunnel (D-071): a second instance runs a FRESH iAP2 session over the CarPlay iAP DataStream once the
 * phone has moved iAP2 off Bluetooth (disableBluetooth). wcard_v2 serves the tunnel's raw iAP2 link bytes on
 * an AF_LOCAL socket (/dev/shmem/wcar_iap2_air); each accepted connection is one session. LIVI-equivalent
 * (f-io/LIVI 3fb5210f livi_sock.rs run_tunnel): link profile max_out 4 / control v2 / zero-ack, detect + SYN
 * at once; identification, MFi auth and the reactive answers are the Bluetooth ones (LIVI runs the same
 * run_accessory). Log lines carry "[tun] ", the status file says src=tun (src=air is the receiver). --mfi-lock serialises the chip
 * between the two instances.
 */
#include "plat.h"
#undef NULL            /* plat.h (QNX branch) and stddef disagree on the spelling */
#include "iap2.h"
#include "iap2btd.h"

#ifdef WCAR_HOST
#include <stdlib.h>
#else
/* ---------------- real I2C ACP backend (unit only) ---------------- */
typedef struct { void *iov_base; size_t iov_len; } btd_iov_t;
extern int devctlv(int fd, int dcmd, int sparts, int rparts,
                   const btd_iov_t *sv, const btd_iov_t *rv, int *nbytes);
extern int devctl(int fd, int dcmd, void *data, size_t nbytes, int *ret);

/* dcmd values + 16/20-byte transfer headers + retry discipline: FACT-ARTIFACT from the
 * ipod-acp-i2c.so disassembly (write retries x100 with 5 ms sleeps; identical forms). */
#define ACP_DCMD_SPEED    0x80040502u
#define ACP_DCMD_SEND     0x80100505u
#define ACP_DCMD_SENDRECV 0xC0140507u
#define ACP_DCMD_LOCK     0x80100508u
#define ACP_DCMD_UNLOCK   0x80100509u
#endif

#ifndef AF_UNIX
#define AF_UNIX 1
#endif
#ifdef WCAR_HOST
#include <sys/un.h>
#define BTD_SUN struct sockaddr_un
#else
/* QNX 6.5 sockaddr_un: BSD layout (len byte, 1-byte family, path), as in plat.h's sockaddr */
struct btd_sockaddr_un { u8 len; u8 family; char path[104]; };
#define BTD_SUN struct btd_sockaddr_un
#endif

/* ---- MFi register protocol (observed byte-for-byte in the trial-3 capture) ---- */
#define ACP_REG_STATUS   0x00  /* 4 B: 03 01 02 00 observed */
#define ACP_REG_CAPS     0x04  /* 4 B: 00 00 02 00 observed */
#define ACP_REG_CONTROL  0x10  /* write 01 = start signature; read 10 = ready */
#define ACP_REG_SIGLEN   0x11  /* 2 B BE */
#define ACP_REG_SIGDATA  0x12  /* signature chunks */
#define ACP_REG_CHAL     0x20  /* write: 2 B BE length + challenge */
#define ACP_REG_CERTLEN  0x30  /* 2 B BE */
#define ACP_REG_CERTDATA 0x31  /* certificate chunks (chunk i at reg 0x31+i, 128 B each) */
#define ACP_CHUNK        128

static u16 be16(const u8 *p) { return (u16)((p[0] << 8) | p[1]); }

/* every daemon log line starts with g_tag: "" for Bluetooth (unchanged output), "[tun] " for --tunnel */
static const char *g_tag = "";
#define BLOG(fmt, ...) LOG("%s" fmt, g_tag, __VA_ARGS__)
#ifdef WCAR_HOST
#define BTD_O_EXCL O_EXCL
#else
#define BTD_O_EXCL 0x0400   /* QNX 6.5 O_EXCL (octal 02000; same table as plat.h's O_CREAT 0x100 / O_TRUNC 0x200) */
#endif
__attribute__((unused)) static void scopy(char *d, unsigned cap, const char *s)
{
    unsigned i = 0;
    for (; s[i] && i + 1 < cap; i++) d[i] = s[i];
    d[i] = 0;
}

#ifdef WCAR_HOST
/* ---- host: mock seams provided by the test ---- */
extern int iap2btd_mock_write(unsigned reg, const u8 *d, unsigned n);
extern int iap2btd_mock_read(unsigned reg, u8 *buf, unsigned n);
struct acp_s { int fd; unsigned slave, speed; int use_lock; int last_rc; };
typedef struct acp_s acp_t;
/* the mock hands out a fixed fd and refuses any op on another one, so a handle that was never
 * opened (trial 15: fd left at 0 by the memset init) fails here exactly as it did on the car */
#define ACP_MOCK_FD 77
static int acp_open(acp_t *a, const char *path, unsigned slave, unsigned speed, int use_lock)
{ (void)path; a->fd = ACP_MOCK_FD; a->slave = slave; a->speed = speed; a->use_lock = use_lock; return 0; }
#ifndef IAP2BTD_NO_MAIN
static void acp_close(acp_t *a) { a->fd = -1; }
#endif
static int acp_bus(acp_t *a, int lock) { (void)a; (void)lock; return 0; }
static int acp_write_reg(acp_t *a, unsigned reg, const u8 *d, unsigned n)
{ a->last_rc = a->fd == ACP_MOCK_FD ? iap2btd_mock_write(reg, d, n) : -1; return a->last_rc ? -1 : 0; }
static int acp_read_reg(acp_t *a, unsigned reg, u8 *buf, unsigned n)
{ a->last_rc = a->fd == ACP_MOCK_FD ? iap2btd_mock_read(reg, buf, n) : -1; return a->last_rc ? -1 : 0; }
#else
struct acp_s { int fd; unsigned slave, speed; int use_lock; int last_rc; };
typedef struct acp_s acp_t;
static int acp_open(acp_t *a, const char *path, unsigned slave, unsigned speed, int use_lock)
{
    a->last_rc = -1;                                   /* -1 = open() itself failed */
    a->fd = open(path, O_RDWR);
    if (a->fd < 0) return -1;
    a->slave = slave; a->speed = speed; a->use_lock = use_lock;
    if (speed) {
        u32 s = speed;
        a->last_rc = devctl(a->fd, ACP_DCMD_SPEED, &s, 4, 0);
        if (a->last_rc != 0) { close(a->fd); a->fd = -1; return -1; }
    }
    a->last_rc = 0;
    return 0;
}
#ifndef IAP2BTD_NO_MAIN
static void acp_close(acp_t *a) { if (a->fd >= 0) close(a->fd); a->fd = -1; }
#endif
static int acp_bus(acp_t *a, int lock)
{
    return devctl(a->fd, lock ? ACP_DCMD_LOCK : ACP_DCMD_UNLOCK, 0, 0, 0);
}
/* write reg+data: sv=[hdr16,{reg},{data}], rv=[hdr16]; hdr={slave,2,len+1,1} */
static int acp_write_reg(acp_t *a, unsigned reg, const u8 *d, unsigned n)
{
    u32 hdr[4] = { a->slave, 2, n + 1, 1 };
    u8 rb = (u8)reg;
    btd_iov_t sv[3], rv[1];
    int nb = 0;
    sv[0].iov_base = hdr; sv[0].iov_len = 16;
    sv[1].iov_base = &rb; sv[1].iov_len = 1;
    sv[2].iov_base = (void *)d; sv[2].iov_len = n;
    rv[0].iov_base = hdr; rv[0].iov_len = 16;
    for (int tries = 0; tries < 100; tries++) {
        if ((a->last_rc = devctlv(a->fd, ACP_DCMD_SEND, 3, 1, sv, rv, &nb)) == 0) return 0;
        usleep(5000);
    }
    return -1;
}
/* combined read (write reg, repeated-start, read n): hdr20={slave,2,1,n,1} */
static int acp_read_reg(acp_t *a, unsigned reg, u8 *buf, unsigned n)
{
    u32 hdr[5] = { a->slave, 2, 1, n, 1 };
    u8 rb = (u8)reg;
    btd_iov_t sv[2], rv[2];
    int nb = 0;
    sv[0].iov_base = hdr; sv[0].iov_len = 20;
    sv[1].iov_base = &rb; sv[1].iov_len = 1;
    rv[0].iov_base = hdr; rv[0].iov_len = 20;
    rv[1].iov_base = buf; rv[1].iov_len = n;
    for (int tries = 0; tries < 100; tries++) {
        if ((a->last_rc = devctlv(a->fd, ACP_DCMD_SENDRECV, 2, 2, sv, rv, &nb)) == 0) return 0;
        usleep(5000);
    }
    return -1;
}
#endif

/* ---- daemon context: struct btd lives in iap2btd.h ---- */

static void lg(struct btd *b, const char *line)
{
    (void)b;
    BLOG("%s\n", line);
}

static const char *evname(int ev)
{
    switch (ev) {
    case IAP2_EV_LINK_UP: return "LINK_UP";
    case IAP2_EV_LINK_DOWN: return "LINK_DOWN";
    case IAP2_EV_IDENT_SENT: return "IDENT_SENT";
    case IAP2_EV_IDENT_ACCEPTED: return "IDENT_ACCEPTED";
    case IAP2_EV_IDENT_REJECTED: return "IDENT_REJECTED";
    case IAP2_EV_AUTH_OK: return "AUTH_OK";
    case IAP2_EV_AUTH_FAIL: return "AUTH_FAIL";
    case IAP2_EV_WIFI_REQUESTED: return "WIFI_REQUESTED";
    case IAP2_EV_WIFI_SENT: return "WIFI_SENT";
    case IAP2_EV_WCP_UPDATE: return "WCP_UPDATE";
    case IAP2_EV_PHONE_TRANSPORT_ID: return "PHONE_TRANSPORT_ID";
    case IAP2_EV_CARPLAY_OFFER: return "CARPLAY_OFFER";
    case IAP2_EV_START_SENT: return "START_SENT";
    case IAP2_EV_ERROR: return "ERROR";
    case IAP2_EV_UNKNOWN_MSG: return "UNKNOWN_MSG";
    default: return "?";
    }
}

/* ---- mm-ipod guard ---- */
/* FAIL-CLOSED: the Apple auth chip belongs to stock mm-ipod whenever we cannot prove otherwise.
 * Only an explicit "0" (written by install.sh's monitor after it has SEEN mm-ipod absent) lets us
 * touch /dev/i2c8. No guard channel, an absent/unreadable file, or any non-"0" content => block.
 * install.sh pre-seeds the file with "1" before starting us, so MFi stays blocked until the
 * monitor affirmatively clears it; this closes the old startup window where an absent file meant
 * "proceed" and we could have driven the chip while the stock driver held it. */
static int mmipod_running(struct btd *b)
{
    if (!b->cfg.guard_path[0]) return 1;               /* no guard channel -> cannot prove free */
    u8 buf[8];
    int n = read_file(b->cfg.guard_path, buf, sizeof buf - 1);
    if (n <= 0) return 1;                              /* absent/unreadable -> assume running */
    buf[n] = 0;
    return buf[0] != '0';                              /* ONLY an explicit '0' means free to proceed */
}

/* ---- cross-instance chip lock (--mfi-lock) ----
 * The Bluetooth and the tunnel instance are separate processes with their own /dev/i2c8 handle. The bus lock
 * devctl each op already takes (0x80100508/09) is the QNX i2c-master client lock, but its blocking semantics
 * on this unit are UNKNOWN, and a signature is a multi-transaction sequence (REG20 challenge, REG10 go, poll,
 * REG11/12) that another instance's REG20 write would corrupt. So each MFi op also holds an O_EXCL lock file
 * containing time(0); a lock older than 5 s is stale (a killed holder) and is broken; after ~6 s of waiting we
 * proceed without it rather than fail the phone's auth. */
static void mfi_lock_take(struct btd *b)
{
    if (!b->cfg.mfi_lock[0]) return;
    int waited = 0;
    for (int i = 0; ; i++) {
        int fd = open(b->cfg.mfi_lock, O_WRONLY | O_CREAT | BTD_O_EXCL, 0644);
        if (fd >= 0) {
            char t[24];
            int n = snprintf(t, sizeof t, "%ld\n", (long)time(0));
            if (n > 0) write(fd, t, (size_t)n);
            close(fd);
            b->mfi_locked = 1;
            if (waited) BLOG("mfi: chip lock taken after ~%d ms\n", i * 20);
            return;
        }
        if (i >= 300) { lg(b, "mfi: chip lock unobtainable for ~6 s, proceeding without it"); return; }
        u8 buf[24];
        int n = read_file(b->cfg.mfi_lock, buf, sizeof buf - 1);
        long age = 0;
        if (n > 0) { buf[n] = 0; age = (long)time(0) - (long)strtoul((const char *)buf, 0, 10); }
        if (age > 5 || age < -5 || i == 250) {
            BLOG("mfi: breaking a stale chip lock (age %ld s, waited ~%d ms)\n", age, i * 20);
            unlink(b->cfg.mfi_lock);
            continue;
        }
        if (!waited) { lg(b, "mfi: chip busy (the other iap2btd instance holds the lock), waiting"); waited = 1; }
        usleep(20000);
    }
}
static void mfi_lock_give(struct btd *b)
{
    if (!b->mfi_locked) return;
    unlink(b->cfg.mfi_lock);
    b->mfi_locked = 0;
}

/* ---- MFi ops for the engine ---- */
static int mfi_op_begin(struct btd *b)
{
    if (b->acp->fd < 0) {
        if (acp_open(b->acp, "/dev/i2c8", 0x11, 50000, 1) != 0) {
            if (!b->acp_open_failed) {
                b->acp_open_failed = 1;
                BLOG("mfi: cannot open /dev/i2c8 addr 0x11 (once; rc=%d, -1 = open failed, else speed devctl)\n", b->acp->last_rc);
            }
            return -1;
        }
        lg(b, "mfi: /dev/i2c8 opened (addr 0x11, 50 kHz)");
        u8 st[4];
        if (acp_read_reg(b->acp, ACP_REG_STATUS, st, 4) == 0)
            lg(b, "mfi: chip status read ok (values in scope of the stock driver only)");
        else
            BLOG("mfi: chip status read failed (REG00, devctl rc=%d)\n", b->acp->last_rc);
    }
    if (b->acp->use_lock) (void)acp_bus(b->acp, 1);
    return 0;
}
static void mfi_op_end(struct btd *b)
{
    if (b->acp->fd >= 0 && b->acp->use_lock) (void)acp_bus(b->acp, 0);
}

static int op_mfi_cert(void *user, u8 *out, size_t cap)
{
    struct btd *b = (struct btd *)user;
    if (mmipod_running(b)) { lg(b, "mfi: blocked, stock mm-ipod running (guard)"); return -1; }
    mfi_lock_take(b);
    if (mfi_op_begin(b) != 0) { mfi_lock_give(b); return -1; }
    if (mmipod_running(b)) { mfi_op_end(b); mfi_lock_give(b); lg(b, "mfi: blocked (stock mm-ipod appeared after bus lock), backing off"); return -1; }
    int rc = -1;
    u8 len2[2];
    if (acp_read_reg(b->acp, ACP_REG_CERTLEN, len2, 2) != 0) { BLOG("mfi: REG30 read failed (devctl rc=%d)\n", b->acp->last_rc); goto out; }
    {
        unsigned total = be16(len2);
        if (total == 0 || total > cap) { lg(b, "mfi: cert length out of range"); goto out; }
        unsigned off = 0;
        while (off < total) {
            unsigned take = total - off; if (take > ACP_CHUNK) take = ACP_CHUNK;
            if (acp_read_reg(b->acp, ACP_REG_CERTDATA + off / ACP_CHUNK, out + off, take) != 0) {
                BLOG("mfi: cert chunk read failed (devctl rc=%d)\n", b->acp->last_rc); goto out;
            }
            off += take;
        }
        u8 caps[4];
        if (acp_read_reg(b->acp, ACP_REG_CAPS, caps, 4) == 0)
            lg(b, "mfi: cert read complete");
        else
            lg(b, "mfi: cert read complete (caps read failed, continuing)");
        rc = (int)total;
    }
out:
    mfi_op_end(b);
    mfi_lock_give(b);
    return rc;
}

static int op_mfi_sign(void *user, const u8 *chal, size_t n, u8 *out, size_t cap)
{
    struct btd *b = (struct btd *)user;
    if (mmipod_running(b)) { lg(b, "mfi: blocked, stock mm-ipod running (guard)"); return -1; }
    mfi_lock_take(b);
    if (mfi_op_begin(b) != 0) { mfi_lock_give(b); return -1; }
    if (mmipod_running(b)) { mfi_op_end(b); mfi_lock_give(b); lg(b, "mfi: blocked (stock mm-ipod appeared after bus lock), backing off"); return -1; }
    int rc = -1;
    if (n > ACP_CHUNK) { lg(b, "mfi: challenge too long"); goto out; }
    {
        u8 buf[ACP_CHUNK + 2];
        buf[0] = (u8)(n >> 8); buf[1] = (u8)n;
        memcpy(buf + 2, chal, n);
        if (acp_write_reg(b->acp, ACP_REG_CHAL, buf, (unsigned)n + 2) != 0) {
            BLOG("mfi: REG20 write failed (devctl rc=%d)\n", b->acp->last_rc); goto out;
        }
        u8 go = 0x01, st;
        if (acp_write_reg(b->acp, ACP_REG_CONTROL, &go, 1) != 0) { BLOG("mfi: REG10 go failed (devctl rc=%d)\n", b->acp->last_rc); goto out; }
        int ready = 0;
        for (int i = 0; i < 100 && !ready; i++) {          /* stock succeeded on first poll */
            if (acp_read_reg(b->acp, ACP_REG_CONTROL, &st, 1) != 0) { BLOG("mfi: REG10 poll failed (devctl rc=%d)\n", b->acp->last_rc); goto out; }
            if (st == 0x10) ready = 1; else usleep(5000);
        }
        if (!ready) { lg(b, "mfi: signature never became ready"); goto out; }
        u8 len2[2];
        if (acp_read_reg(b->acp, ACP_REG_SIGLEN, len2, 2) != 0) { BLOG("mfi: REG11 read failed (devctl rc=%d)\n", b->acp->last_rc); goto out; }
        unsigned total = be16(len2);
        if (total == 0 || total > cap) { lg(b, "mfi: signature length out of range"); goto out; }
        unsigned off = 0;
        while (off < total) {
            unsigned take = total - off; if (take > ACP_CHUNK) take = ACP_CHUNK;
            if (acp_read_reg(b->acp, ACP_REG_SIGDATA + off / ACP_CHUNK, out + off, take) != 0) {
                BLOG("mfi: signature chunk read failed (devctl rc=%d)\n", b->acp->last_rc); goto out;
            }
            off += take;
        }
        lg(b, "mfi: signature read complete");
        rc = (int)total;
    }
out:
    mfi_op_end(b);
    mfi_lock_give(b);
    return rc;
}

/* ---- engine callbacks ---- */
static void op_tx(void *user, const u8 *d, size_t n)
{
    struct btd *b = (struct btd *)user;
    if (b->bridge_fd < 0) return;
    size_t off = 0;
    while (off < n) {
        ssize_t w = write(b->bridge_fd, d + off, n - off);
        if (w <= 0) { lg(b, "bridge: write failed (link will retransmit)"); return; }
        off += (size_t)w;
    }
}
/* D-092: install.sh's 5 GHz lab moves the AP after the engine has loaded its config; --apch holds the channel
 * the AP runs on right now, so a CarPlay retry is told the real one (the config's is only the start value) */
unsigned btd_wifi_channel(struct btd *b)
{
    unsigned ch = b->cfg.channel ? b->cfg.channel : 11;
    if (b->cfg.apch_file[0]) {
        char buf[8];
        int n = read_file(b->cfg.apch_file, (u8 *)buf, sizeof buf - 1);
        unsigned v = 0;
        int i = 0, digits = 0;
        if (n > 0) {
            buf[n] = 0;
            for (; i < n && buf[i] >= '0' && buf[i] <= '9'; i++, digits++) v = v * 10 + (unsigned)(buf[i] - '0');
            if (digits && (i == n || buf[i] == '\n') && v >= 1 && v <= 196) ch = v;
        }
    }
    return ch;
}
static int op_wifi_get(void *user, iap2_wifi *w)
{
    struct btd *b = (struct btd *)user;
    if (!b->cfg.ssid[0] || !b->cfg.passphrase[0]) return -1;
    memcpy(w->ssid, b->cfg.ssid, sizeof w->ssid);
    memcpy(w->passphrase, b->cfg.passphrase, sizeof w->passphrase);
    w->security = b->cfg.security ? b->cfg.security : 2;   /* WPA2 default */
    w->channel = (u8)btd_wifi_channel(b);
    if (b->cfg.apch_file[0]) BLOG("iap2btd: 5703 channel %u (config %u, --apch)\n", (unsigned)w->channel, (unsigned)b->cfg.channel);
    return 0;
}
/* --start file: "key=value" lines (ip, port, deviceid, publickey, srcvers) that install.sh writes once
 * the AirPlay receiver is up. Re-read on every attempt: until it is complete the engine retries 4301
 * (start_pending), so the receiver may come up after the phone's 4300. */
static void start_file_load(struct btd *b, iap2_start *s)
{
    char buf[512];
    int n = read_file(b->cfg.start_file, (u8 *)buf, sizeof buf - 1);
    if (n <= 0) return;
    buf[n] = 0;
    for (char *line = buf; line && *line; ) {
        char *nl = line, *eq = 0;                    /* no strchr import: plain scans */
        while (*nl && *nl != '\n') { if (*nl == '=' && !eq) eq = nl; nl++; }
        if (*nl) *nl = 0; else nl = 0;
        if (eq) {
            *eq = 0;
            const char *v = eq + 1;
            if (!strcmp(line, "ip")) scopy(s->ip, sizeof s->ip, v);
            else if (!strcmp(line, "port")) s->port = (u32)strtoul(v, 0, 0);
            else if (!strcmp(line, "deviceid")) scopy(s->device_id, sizeof s->device_id, v);
            else if (!strcmp(line, "publickey")) scopy(s->public_key, sizeof s->public_key, v);
            else if (!strcmp(line, "srcvers")) scopy(s->source_version, sizeof s->source_version, v);
        }
        line = nl ? nl + 1 : 0;
    }
}
static int op_start_get(void *user, iap2_start *s)
{
    struct btd *b = (struct btd *)user;
    if (!b->cfg.have_start) return -1;
    memcpy(s->ip, b->cfg.start_ip, sizeof s->ip);
    s->port = b->cfg.start_port;
    memcpy(s->device_id, b->cfg.start_devid, sizeof s->device_id);
    memcpy(s->public_key, b->cfg.start_pubkey, sizeof s->public_key);
    memcpy(s->source_version, "320.17.3", 9);  /* = wcard_v2's _airplay srcvers (was "320.17") */
    if (b->cfg.start_file[0]) start_file_load(b, s);
    if (!s->ip[0] || !s->port || !s->device_id[0] || !s->public_key[0]) {
        if (!b->start_incomplete_logged) { b->start_incomplete_logged = 1; lg(b, "4301: start data incomplete (receiver not up yet?) - retrying"); }
        return -1;
    }
    BLOG("4301: start data ip=%s port=%u deviceid=%s publickey=%u hex chars srcvers=%s\n",
        s->ip, (unsigned)s->port, s->device_id, (unsigned)strlen(s->public_key), s->source_version);
    return 0;
}
static void op_event(void *user, int ev, const char *text)
{
    struct btd *b = (struct btd *)user;
    if (ev > 0 && ev < 32) b->ev_mask |= 1u << ev;
    BLOG("ev %s %s\n", evname(ev), text ? text : "");
    btd_status_event(b, ev, text);
}

/* ---- "wcar-status/2" producer (stage-H design 3.2/3.3) ----
 * One complete snapshot per transition plus a heartbeat (atomic tmp+rename, version= last).
 * Stage mapping: LINK_UP/IDENT_* -> 2; AUTH_OK/WIFI_REQUESTED -> 3; WIFI_SENT/START_SENT -> 4;
 * errors: auth_failed / ident_rejected / ap_not_ready / bt_link_lost (LINK_DOWN before
 * stage 4 - after it the BT link may drop once the phone moves to Wi-Fi, so the stage
 * stays and only ev= records it). The passphrase is never written here. */
void btd_status_write(struct btd *b, int bump)
{
    if (!b->status_path[0]) return;
    if (bump) b->seq++;
    char out[320], tmp[130];
    int n = snprintf(out, sizeof out,
        "proto=2\nsrc=%s\nrun=%s\nseq=%u\nhb=%u\nstage=%d\nerr=%s\nev=%s\nversion=iap2btd-1.4\n",
        b->tunnel ? "tun" : "bt", b->run_id, b->seq, b->hb, b->stage, b->err, b->ev_name);
    snprintf(tmp, sizeof tmp, "%s.tmp", b->status_path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        int ok = write(fd, out, (size_t)n) == (ssize_t)n;
        close(fd);
        if (ok && rename(tmp, b->status_path) == 0) return;
        unlink(tmp);
    }
    fd = open(b->status_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { write(fd, out, (size_t)n); close(fd); }
}

void btd_status_event(struct btd *b, int ev, const char *text)
{
    int old_stage = b->stage;
    const char *err = 0;
    switch (ev) {
    case IAP2_EV_LINK_UP: case IAP2_EV_IDENT_SENT: case IAP2_EV_IDENT_ACCEPTED:
        b->stage = 2;
        b->err[0] = 0;   /* a fresh link is a new attempt: clears a stale error */
        break;
    case IAP2_EV_AUTH_OK: case IAP2_EV_WIFI_REQUESTED:
        b->stage = 3; break;
    case IAP2_EV_WIFI_SENT: case IAP2_EV_START_SENT:
        b->stage = 4; break;
    case IAP2_EV_AUTH_FAIL:
        err = "auth_failed"; break;
    case IAP2_EV_IDENT_REJECTED:
        err = "ident_rejected"; break;
    case IAP2_EV_ERROR:
        if (text && (strstr(text, "access point") || strstr(text, "wifi configuration")))
            err = "ap_not_ready";
        break;
    case IAP2_EV_LINK_DOWN:
        if (b->stage < 4) { b->stage = 1; err = b->tunnel ? "tun_link_lost" : "bt_link_lost"; }
        break;
    default: break;
    }
    u32 i = 0;
    const char *en = evname(ev);
    for (; en[i] && i + 1 < sizeof(b->ev_name); i++) b->ev_name[i] = en[i];
    b->ev_name[i] = 0;
    if (err) {
        for (i = 0; err[i] && i + 1 < sizeof(b->err); i++) b->err[i] = err[i];
        b->err[i] = 0;
    } else if (b->stage > old_stage) {
        b->err[0] = 0;   /* a stage advance clears a stale error */
    }
    btd_status_write(b, b->stage != old_stage || err != 0);
}
/* D-073: key=value lines, title/artist/album last-but-one so a reader can stop at version=. Song data stays out of
 * the log (lengths only). */
void btd_np_write(struct btd *b, const iap2_np *np)
{
    if (!b->np_path[0]) return;
    static const char *st[] = { "stop", "play", "pause", "ff", "rew" };
    int live = np && np->updates;
    const char *s = !live || np->status < 0 || np->status > 4 ? "-" : st[np->status];
    char out[700], tmp[110];
    b->np_seq++;
    int n = snprintf(out, sizeof out,
        "proto=1\nseq=%u\nlive=%d\nstatus=%s\nduration=%u\nelapsed=%u\napp=%s\ntitle=%s\nartist=%s\nalbum=%s\nversion=iap2btd-np-1\n",
        b->np_seq, live, s, live ? np->duration_ms : 0, live ? np->elapsed_ms : 0,
        live ? np->app : "", live ? np->title : "", live ? np->artist : "", live ? np->album : "");
    if (n < 0) return;
    if (n >= (int)sizeof out) n = (int)sizeof out - 1;
    if (b->np_seq <= 20 || b->np_seq % 50 == 0)
        BLOG("np: #%u %s status=%s title %u B, artist %u B, album %u B, app %u B\n", b->np_seq, live ? "update" : "cleared", s,
             live ? (unsigned)strlen(np->title) : 0u, live ? (unsigned)strlen(np->artist) : 0u,
             live ? (unsigned)strlen(np->album) : 0u, live ? (unsigned)strlen(np->app) : 0u);
    snprintf(tmp, sizeof tmp, "%s.tmp", b->np_path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        int ok = write(fd, out, (size_t)n) == (ssize_t)n;
        close(fd);
        if (ok && rename(tmp, b->np_path) == 0) return;
        unlink(tmp);
    }
    fd = open(b->np_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { write(fd, out, (size_t)n); close(fd); }
}

static void op_now_playing(void *user, const iap2_np *np)
{
    btd_np_write((struct btd *)user, np);
}

static void btd_write_atomic(const char *path, const char *out, int n)
{
    char tmp[110];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        int ok = write(fd, out, (size_t)n) == (ssize_t)n;
        close(fd);
        if (ok && rename(tmp, path) == 0) return;
        unlink(tmp);
    }
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { write(fd, out, (size_t)n); close(fd); }
}

/* D-079: the phone's route guidance for stage H. Numbers first, the road/destination/maneuver texts last, version= at
 * the end (a reader accepts only complete snapshots). Road names reveal where the car is: the log gets lengths only. */
void btd_rg_write(struct btd *b, const iap2_rg *rg)
{
    if (!b->rg_path[0]) return;
    static char out[3400];
    int live = rg && rg->updates;
    const iap2_rg_man *m[3] = {0, 0, 0};
    if (live) {   /* the current maneuver and the next two by index */
        int want = rg->cur, k, i;
        for (k = 0; k < 3; k++) {
            const iap2_rg_man *best = 0;
            for (i = 0; i < IAP2_RG_MAN; i++) {
                const iap2_rg_man *x = &rg->man[i];
                if (x->idx < 0 || (want >= 0 && x->idx < want)) continue;
                if (k && m[k - 1] && x->idx <= m[k - 1]->idx) continue;
                if (!best || x->idx < best->idx) best = x;
            }
            m[k] = best;
        }
    }
    b->rg_seq++;
    int n = snprintf(out, sizeof out,
        "proto=1\nseq=%u\nlive=%d\napp=%s\nappsupp=%d\nstate=%d\nmstate=%d\nvisible=%d\ndist_m=%lld\ndist_unit=%d\n"
        "man_dist_m=%lld\nman_dist_unit=%d\ntleft_s=%lld\neta=%lld\ncur=%d\ncount=%d\n",
        b->rg_seq, live, live ? rg->app : "", live ? rg->app_supp : -1, live ? rg->state : -1, live ? rg->mstate : -1,
        live ? rg->visible : -1, live ? (long long)rg->dist_m : -1LL, live ? rg->dist_unit : -1,
        live ? (long long)rg->man_dist_m : -1LL, live ? rg->man_dist_unit : -1, live ? (long long)rg->tleft_s : -1LL,
        live ? (long long)rg->eta : -1LL, live ? rg->cur : -1, live ? rg->count : -1);
    for (int k = 0; k < 3 && n > 0 && n < (int)sizeof out; k++) {
        const iap2_rg_man *x = m[k];
        n += snprintf(out + n, sizeof out - (size_t)n, "m%d_idx=%d\nm%d_type=%d\nm%d_side=%d\nm%d_junction=%d\nm%d_angle=%d\nm%d_dist_m=%lld\n",
                      k + 1, x ? x->idx : -1, k + 1, x ? x->type : -1, k + 1, x ? x->side : -1, k + 1, x ? x->junction : -1,
                      k + 1, x ? x->exit_angle : IAP2_RG_NOANGLE, k + 1, x ? (long long)x->dist_m : -1LL);
    }
    if (n > 0 && n < (int)sizeof out) {
        /* D-100: the lanes to show now, "position,status,highlight,angle/angle;..." */
        n += snprintf(out + n, sizeof out - (size_t)n, "lanes=");
        for (int i = 0; live && rg->lane_show == 1 && rg->lane_sel >= 0 && i < IAP2_LANE_SETS; i++) {
            const iap2_lane_set *s = &rg->lanes[i];
            if (s->idx != rg->lane_sel) continue;
            for (int k = 0; k < s->n && n < (int)sizeof out; k++) {
                const iap2_lane *l = &s->lane[k];
                n += snprintf(out + n, sizeof out - (size_t)n, "%s%d,%d,%d,", k ? ";" : "", l->pos, l->status, l->hl);
                for (int j = 0; j < l->nang && n < (int)sizeof out; j++)
                    n += snprintf(out + n, sizeof out - (size_t)n, "%s%d", j ? "/" : "", l->ang[j]);
            }
        }
        if (n < (int)sizeof out)
            n += snprintf(out + n, sizeof out - (size_t)n, "\nm1_exit=%s\n", m[0] ? m[0]->exit : "");
    }
    if (n > 0 && n < (int)sizeof out)
        n += snprintf(out + n, sizeof out - (size_t)n, "road=%s\ndest=%s\nm1_desc=%s\nm1_after=%s\nm2_after=%s\nversion=iap2btd-rg-1\n",
                      live ? rg->road : "", live ? rg->dest : "", m[0] ? m[0]->desc : "", m[0] ? m[0]->after : "",
                      m[1] ? m[1]->after : "");
    if (n <= 0) return;
    if (n >= (int)sizeof out) n = (int)sizeof out - 1;
    if (b->rg_seq <= 20 || b->rg_seq % 50 == 0) {
        char app[17];
        size_t al = live ? strlen(rg->app) : 0;
        snprintf(app, sizeof app, "%s", live ? rg->app : "");
        BLOG("rg: #%u %s app '%s'%s state=%d cur=%d m1 type=%d dist_m=%lld road %u B dest %u B\n", b->rg_seq,
             live ? "update" : "cleared", app, al > 16 ? "~" : "", live ? rg->state : -1, live ? rg->cur : -1,
             m[0] ? m[0]->type : -1, live ? (long long)rg->man_dist_m : -1LL,
             live ? (unsigned)strlen(rg->road) : 0u, live ? (unsigned)strlen(rg->dest) : 0u);
    }
    btd_write_atomic(b->rg_path, out, n);
}

static void op_route_guidance(void *user, const iap2_rg *rg)
{
    btd_rg_write((struct btd *)user, rg);
}

/* D-090: the phone's carrier name + signal (0x4158) for stage H, which hands them to the stock CarPlay telephony
 * state the cluster's phone screen reads (stock: dio_manager -> DSICarplay TelephonyState). The name is logged only
 * as its length and first 3 characters. */
void btd_comm_write(struct btd *b, const iap2_comm *c)
{
    char out[256];
    if (!b->comm_path[0]) return;
    int live = c && c->updates;
    b->comm_seq++;
    int n = snprintf(out, sizeof out, "proto=1\nseq=%u\nlive=%d\ncarrier=%s\nsignal=%d\nreg=%d\nairplane=%d\nversion=iap2btd-comm-1\n",
                     b->comm_seq, live, live ? c->carrier : "", live ? c->signal : -1, live ? c->reg : -1, live ? c->airplane : -1);
    if (n <= 0) return;
    if (n >= (int)sizeof out) n = (int)sizeof out - 1;
    if (b->comm_seq <= 10 || b->comm_seq % 50 == 0) {
        size_t cl = live ? strlen(c->carrier) : 0;
        BLOG("comm: #%u %s carrier len=%u '%.3s%s' signal=%d reg=%d airplane=%d\n", b->comm_seq, live ? "update" : "cleared",
             (unsigned)cl, live ? c->carrier : "", cl > 3 ? "~" : "", live ? c->signal : -1, live ? c->reg : -1,
             live ? c->airplane : -1);
    }
    btd_write_atomic(b->comm_path, out, n);
}

static void op_communications(void *user, const iap2_comm *c)
{
    btd_comm_write((struct btd *)user, c);
}

/* D-097: one line per call and per recent call, fields separated by TAB (np_str made every control character a space,
 * so no field can hold one). Phone numbers and names: this RAM file only, the log gets counts. */
void btd_tel_write(struct btd *b, const iap2_tel *t)
{
    static char out[6144];
    int live = t && t->updates, i, calls = 0, recs = 0, favs = 0;
    if (!b->tel_path[0]) return;
    b->tel_seq++;
    int n = snprintf(out, sizeof out, "proto=1\nseq=%u\nlive=%d\nrecents=%d\n", b->tel_seq, live, live ? t->nrec : -1);
    for (i = 0; live && i < IAP2_TEL_CALLS && n > 0 && n < (int)sizeof out; i++) {
        const iap2_call *c = &t->call[i];
        if (!c->used) continue;
        calls++;
        n += snprintf(out + n, sizeof out - (size_t)n, "call=%d\t%d\t%s\t%s\t%s\n", c->status, c->dir, c->uuid, c->num, c->name);
    }
    for (i = 0; live && i < IAP2_TEL_RECENTS && n > 0 && n < (int)sizeof out; i++) {
        const iap2_recent *r = &t->rec[i];
        if (!r->used || !r->num[0]) continue;          /* a withheld number cannot be called back */
        recs++;
        n += snprintf(out + n, sizeof out - (size_t)n, "rec=%d\t%lld\t%s\t%s\n", r->type, (long long)r->when, r->num, r->name);
    }
    for (i = 0; live && i < IAP2_TEL_FAVS && n > 0 && n < (int)sizeof out; i++) {
        const iap2_recent *r = &t->fav[i];
        if (!r->used || !r->num[0]) continue;          /* D-100: some favourites carry no number to dial */
        favs++;
        n += snprintf(out + n, sizeof out - (size_t)n, "fav=%s\t%s\n", r->num, r->name);
    }
    if (live && n > 0 && n < (int)sizeof out)
        n += snprintf(out + n, sizeof out - (size_t)n, "battery=%d\ncharging=%d\n", t->battery, t->charging);
    if (n > 0 && n < (int)sizeof out) n += snprintf(out + n, sizeof out - (size_t)n, "version=iap2btd-tel-1\n");
    if (n <= 0 || n >= (int)sizeof out) return;        /* never a truncated snapshot */
    if (b->tel_seq <= 20 || b->tel_seq % 50 == 0)
        BLOG("tel: #%u %s calls=%d recents=%d favourites=%d battery=%d\n", b->tel_seq, live ? "update" : "cleared", calls, recs, favs, live ? t->battery : -1);
    btd_write_atomic(b->tel_path, out, n);
}

static void op_telephony(void *user, const iap2_tel *t)
{
    btd_tel_write((struct btd *)user, t);
}

int btd_tel_take(struct btd *b, char *num, size_t cap)
{
    char buf[160];
    if (!b->tel_req[0]) return IAP2_TEL_NONE;
    int fd = open(b->tel_req, O_RDONLY);
    if (fd < 0) return IAP2_TEL_NONE;
    ssize_t n = read(fd, buf + 1, sizeof buf - 2);
    close(fd);
    if (n <= 0) return IAP2_TEL_NONE;                  /* being written: look again at the next poll */
    buf[0] = '\n';
    buf[n + 1] = 0;
    if (!strstr(buf, "\nversion=")) return IAP2_TEL_NONE;
    if (unlink(b->tel_req) != 0) return IAP2_TEL_NONE; /* cannot take it away: acting on it would repeat the call */
    if (strstr(buf, "\nop=accept\n")) return IAP2_TEL_ACCEPT;
    if (strstr(buf, "\nop=end\n")) return IAP2_TEL_END;
    if (strstr(buf, "\nop=redial\n")) return IAP2_TEL_REDIAL;
    const char *q = strstr(buf, "\nnum=");
    if (strstr(buf, "\nop=dial\n") && q) {
        size_t k = 0;
        for (q += 5; *q && *q != '\n' && k + 1 < cap; q++) num[k++] = *q;
        num[k] = 0;
        return *q == '\n' ? IAP2_TEL_DIAL : IAP2_TEL_NONE;
    }
    return IAP2_TEL_NONE;
}

static int op_tel_get(void *user, char *num, size_t cap)
{
    return btd_tel_take((struct btd *)user, num, cap);
}

/* one key=value integer of a stage-H snapshot ("\nkey=" ... ); 0 = found */
static int kv_ll(const char *buf, const char *key, long long *v)
{
    char pat[24];
    snprintf(pat, sizeof pat, "\n%s=", key);
    const char *q = strstr(buf, pat);
    if (!q) return -1;
    q += strlen(pat);
    int neg = *q == '-';
    if (neg) q++;
    if (*q < '0' || *q > '9') return -1;
    long long r = 0;
    while (*q >= '0' && *q <= '9') r = r * 10 + (*q++ - '0');
    *v = neg ? -r : r;
    return 0;
}

static unsigned nmea_cksum(const char *s)
{
    unsigned x = 0;
    for (s++; *s && *s != '*'; s++) x ^= (unsigned char)*s;
    return x & 0xff;
}

/* D-079: stage H writes the raw fix (proto=1, seq, fix 1 GPS / 6 dead reckoning, lat_e7, lon_e7, sats, hdop_x10,
 * version); here it becomes $GPGGA + $GPRMC (stock wired field shapes, iap2.log FFFB) with the phone's UTC from its
 * DeviceTimeUpdate - this car's clock starts at 1970. No time yet, no fix, or an incomplete snapshot: nothing. Never
 * logs a position.
 * D-082 (trial 34: Waze showed no speed while the phone used this position): optional speed_cms (cm/s, from successive
 * fixes) and course_cdeg (0.01 degree, the car's heading) fill the RMC speed-over-ground (knots) and course fields;
 * absent = empty fields as before. Altitude stays empty. */
int btd_loc_read(struct btd *b, char *out, size_t cap, uint32_t *seq)
{
    static char buf[512];
    static int warned;
    if (!b->gps_path[0] || cap < 200) return -1;
    int fd = open(b->gps_path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf + 1, sizeof buf - 2);
    close(fd);
    if (n <= 0) return -1;
    buf[0] = '\n';
    buf[n + 1] = 0;
    long long sq, fix, lat, lon, sats = 0, hd = 0;
    if (strncmp(buf + 1, "proto=1\n", 8) != 0 || !strstr(buf, "\nversion=") || kv_ll(buf, "seq", &sq) ||
        kv_ll(buf, "fix", &fix) || kv_ll(buf, "lat_e7", &lat) || kv_ll(buf, "lon_e7", &lon)) return -1;
    (void)kv_ll(buf, "sats", &sats);
    (void)kv_ll(buf, "hdop_x10", &hd);
    long long spd = -1, crs = -1;
    if (kv_ll(buf, "speed_cms", &spd) || spd < 0 || spd > 10000) spd = -1;          /* 0..100 m/s */
    if (kv_ll(buf, "course_cdeg", &crs) || crs < 0 || crs >= 36000) crs = -1;
    if ((fix != 1 && fix != 6) || lat < -900000000LL || lat > 900000000LL || lon < -1800000000LL || lon > 1800000000LL) return -1;
    if (!b->acc.have_dev_utc) {
        if (!warned) { warned = 1; lg(b, "location: waiting for the phone's DeviceTimeUpdate (4E0B) - no NMEA time yet"); }
        return -1;
    }
    long long t = (long long)b->acc.dev_utc_s + (long long)((u32)now_ms() - b->acc.dev_utc_at) / 1000;
    if (t < 0) return -1;
    long long days = t / 86400, sod = t % 86400;
    /* civil date from days since 1970-01-01 (H. Hinnant, days_from_civil inverse) */
    long long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    long long doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int dd = (int)(doy - (153 * mp + 2) / 5 + 1), mm = (int)(mp < 10 ? mp + 3 : mp - 9);
    int yy = (int)((yoe + era * 400 + (mm <= 2)) % 100);
    int hh = (int)(sod / 3600), mi = (int)(sod / 60 % 60), ss = (int)(sod % 60);
    long long al = lat < 0 ? -lat : lat, ao = lon < 0 ? -lon : lon;
    long long latmu = (al % 10000000LL) * 6, lonmu = (ao % 10000000LL) * 6;   /* micro-minutes */
    char la[24], lo[24], hdop[8];
    snprintf(la, sizeof la, "%02d%02d.%06d,%c", (int)(al / 10000000LL), (int)(latmu / 1000000LL), (int)(latmu % 1000000LL), lat < 0 ? 'S' : 'N');
    snprintf(lo, sizeof lo, "%03d%02d.%06d,%c", (int)(ao / 10000000LL), (int)(lonmu / 1000000LL), (int)(lonmu % 1000000LL), lon < 0 ? 'W' : 'E');
    if (hd > 0 && hd < 1000) snprintf(hdop, sizeof hdop, "%d.%d", (int)(hd / 10), (int)(hd % 10));
    else hdop[0] = 0;
    char gga[100], rmc[120], sog[16], cog[16];
    if (spd >= 0) {                                   /* knots, 0.1 resolution: cm/s / 51.4444 */
        long long kt10 = (spd * 1000LL + 2572LL) / 5144LL;
        snprintf(sog, sizeof sog, "%d.%d", (int)(kt10 / 10), (int)(kt10 % 10));
    } else sog[0] = 0;
    if (crs >= 0) snprintf(cog, sizeof cog, "%d.%d", (int)(crs / 100), (int)(crs % 100 / 10));
    else cog[0] = 0;
    snprintf(gga, sizeof gga, "$GPGGA,%02d%02d%02d.00,%s,%s,%d,%02d,%s,,M,,M,,", hh, mi, ss, la, lo, (int)fix,
             (int)(sats >= 0 && sats < 100 ? sats : 0), hdop);
    snprintf(rmc, sizeof rmc, "$GPRMC,%02d%02d%02d.00,A,%s,%s,%s,%s,%02d%02d%02d,,,%c", hh, mi, ss, la, lo, sog, cog, dd, mm, yy,
             fix == 1 ? 'A' : 'E');
    int k = snprintf(out, cap, "%s*%02X\n%s*%02X\n", gga, nmea_cksum(gga), rmc, nmea_cksum(rmc));
    if (k <= 0 || (size_t)k >= cap) return -1;
    *seq = (uint32_t)sq;
    return k;
}

static int op_loc_get(void *user, char *out, size_t cap, uint32_t *seq)
{
    return btd_loc_read((struct btd *)user, out, cap, seq);
}

static void op_log(void *user, const char *line)
{
    struct btd *b = (struct btd *)user;
    lg(b, line);   /* the engine never passes the passphrase */
}

/* ---- config (INI subset, parsed in-memory: works on host and route-C ARM) ---- */
static char *find_char(char *s, char c) { while (*s && *s != c) s++; return s; }
static void copy_val(char *dst, size_t cap, const char *v)
{
    size_t i = 0;
    while (v[i] && v[i] != '\n' && v[i] != '\r' && i < cap - 1) { dst[i] = v[i]; i++; }
    dst[i] = 0;
}
static void lc(char *s) { for (; *s; s++) *s = (char)((*s >= 'A' && *s <= 'Z') ? *s + 32 : *s); }
static int parse_mac(const char *v, u8 out[6])
{
    u32 m[6]; int used = 0; const char *p = v;
    for (int i = 0; i < 6; i++) {
        m[i] = 0; used = 0;
        while (*p == ':' || *p == ' ') p++;
        if (!*p) return -1;
        while ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F')) {
            int c = *p >= '0' && *p <= '9' ? *p - '0' : (*p | 32) - 'a' + 10;
            if (used >= 2) return -1;
            m[i] = m[i] * 16 + (u32)c;
            p++; used++;
        }
        if (!used) return -1;
        out[i] = (u8)m[i];
    }
    return 0;
}
void btd_load_config(struct btd *b, const char *path)
{
    static char buf[8192];
    int n = read_file(path, (u8 *)buf, sizeof buf - 1);
    if (n <= 0) return;
    buf[n] = 0;
    char sec[32] = "";
    char *line = buf;
    while (line && *line) {
        char *nl = find_char(line, '\n');
        int had = 0;
        if (nl) { *nl = 0; had = 1; }
        while (*line == ' ' || *line == '\t' || *line == '\r') line++;
        char *e = line + strlen(line);
        while (e > line && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
        if (*line && *line != '#' && *line != ';') {
            if (*line == '[') {
                copy_val(sec, sizeof sec, line + 1);
                char *cl = find_char(sec, ']'); if (cl) *cl = 0;
                lc(sec);
            } else {
                char *eq = find_char(line, '=');
                if (eq) {
                    *eq = 0;
                    char key[48];
                    copy_val(key, sizeof key, line); lc(key);
                    char *v = eq + 1;
                    while (*v == ' ' || *v == '\t') v++;
                    if (!strcmp(sec, "wifi")) {
                        if (!strcmp(key, "ssid")) copy_val(b->cfg.ssid, sizeof b->cfg.ssid, v);
                        else if (!strcmp(key, "passphrase") || !strcmp(key, "password"))
                            copy_val(b->cfg.passphrase, sizeof b->cfg.passphrase, v);
                        else if (!strcmp(key, "securitytype")) b->cfg.security = (u8)strtoul(v, 0, 0);
                        else if (!strcmp(key, "channel")) b->cfg.channel = (u8)strtoul(v, 0, 0);
                    } else if (!strcmp(sec, "bluetooth")) {
                        if (!strcmp(key, "mac") && parse_mac(v, b->cfg.bt_mac) == 0) b->cfg.have_bt_mac = 1;
                    } else if (!strcmp(sec, "iap2btd")) {
                        if (!strcmp(key, "name")) copy_val(b->cfg.name, sizeof b->cfg.name, v);
                        else if (!strcmp(key, "model")) copy_val(b->cfg.model, sizeof b->cfg.model, v);
                        else if (!strcmp(key, "manufacturer")) copy_val(b->cfg.manufacturer, sizeof b->cfg.manufacturer, v);
                        else if (!strcmp(key, "serial")) copy_val(b->cfg.serial, sizeof b->cfg.serial, v);
                        else if (!strcmp(key, "firmware")) copy_val(b->cfg.fw, sizeof b->cfg.fw, v);
                        else if (!strcmp(key, "hardware")) copy_val(b->cfg.hw, sizeof b->cfg.hw, v);
                    } else if (!strcmp(sec, "start")) {
                        b->cfg.have_start = 1;
                        if (!strcmp(key, "ip")) copy_val(b->cfg.start_ip, sizeof b->cfg.start_ip, v);
                        else if (!strcmp(key, "port")) b->cfg.start_port = (u32)strtoul(v, 0, 0);
                        else if (!strcmp(key, "deviceid")) copy_val(b->cfg.start_devid, sizeof b->cfg.start_devid, v);
                        else if (!strcmp(key, "publickey")) copy_val(b->cfg.start_pubkey, sizeof b->cfg.start_pubkey, v);
                    } else if (!strcmp(sec, "guard")) {
                        if (!strcmp(key, "file")) copy_val(b->cfg.guard_path, sizeof b->cfg.guard_path, v);
                    }
                }
            }
        }
        line = had ? nl + 1 : 0;
    }
}

/* ident defaults: the same values the stock driver sends (the Apple IE TLVs of trial 4) */
void btd_defaults(struct btd *b)
{
    if (!b->cfg.name[0]) memcpy(b->cfg.name, "Volkswagen", 11);
    if (!b->cfg.model[0]) memcpy(b->cfg.model, "CLU8_MMX2_VW_ER_G13_129PROD", 28);
    if (!b->cfg.manufacturer[0]) memcpy(b->cfg.manufacturer, "HARMAN", 7);
    if (!b->cfg.serial[0]) memcpy(b->cfg.serial, "1", 2);
    if (!b->cfg.fw[0]) memcpy(b->cfg.fw, "1.0.0", 6);
    if (!b->cfg.hw[0]) memcpy(b->cfg.hw, "1.0.0", 6);
}

/* ---- bridge socket (client of libbtiap's AF_LOCAL server) ---- */
static int bridge_connect(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    BTD_SUN sa;
    memset(&sa, 0, sizeof sa);
#ifdef WCAR_HOST
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
#else
    sa.family = AF_UNIX;
    for (int i = 0; i < 104 && path[i]; i++) sa.path[i] = path[i];
    sa.len = (u8)(2 + strlen(path));
#endif
    if (connect(fd, (const void *)&sa, sizeof sa) != 0) { close(fd); return -1; }
    return fd;
}

/* ---- the run loop (host-testable: returns after run_ms if non-zero) ---- */
int iap2btd_run(struct btd *b, const char *bridge_path, int run_ms)
{
    static u8 rbuf[2048];
    iap2_acc_cfg cfg;
    iap2_acc_ops ops;
    g_tag = b->tunnel ? "[tun] " : "";
    memset(&cfg, 0, sizeof cfg);
    memcpy(cfg.name, b->cfg.name, sizeof cfg.name);
    memcpy(cfg.model, b->cfg.model, sizeof cfg.model);
    memcpy(cfg.manufacturer, b->cfg.manufacturer, sizeof cfg.manufacturer);
    memcpy(cfg.serial, b->cfg.serial, sizeof cfg.serial);
    memcpy(cfg.fw, b->cfg.fw, sizeof cfg.fw);
    memcpy(cfg.hw, b->cfg.hw, sizeof cfg.hw);
    if (!b->cfg.have_bt_mac) {
        /* without the car's BT address component 17 would carry 00:00:00:00:00:00, which iOS
         * cannot match to the pairing; install.sh writes [bluetooth] mac= only when it found one */
        lg(b, "iap2btd: no [bluetooth] mac= in the config (car BT address unknown); refusing to run");
        return 3;
    }
    memcpy(cfg.bt_mac, b->cfg.bt_mac, 6);
    cfg.bt_comp_id = 2;                       /* matches the stock [bluetooth] id=2 */
    memcpy(cfg.bt_comp_name, "Bluetooth", 10);
    memcpy(cfg.wcp_comp_name, b->cfg.ssid, sizeof cfg.wcp_comp_name);  /* LIVI: the SSID */
    cfg.wcp_comp_id = 1;
    cfg.with_location = 0;
    cfg.simplified_flow = b->cfg.have_start;  /* declare 4300/4301 only when a [start] section lets us answer 4300 */
    cfg.send_power_updates = 1;
    cfg.tunnel = b->tunnel;                   /* link profile only; identification as over Bluetooth (LIVI) */
    cfg.now_playing = b->np_path[0] != 0;     /* D-073: only the instance given --nowplaying declares/subscribes */
    cfg.with_location = b->tunnel && b->gps_path[0];       /* D-079: the car's GPS for the phone, tunnel instance only */
    cfg.route_guidance = b->tunnel && b->rg_path[0];       /* D-079: any CarPlay navigation app's guidance, tunnel only */
    cfg.communications = b->tunnel && b->comm_path[0];     /* D-090: carrier name + signal for the cluster, tunnel only */

    cfg.rg_extra = cfg.route_guidance;                     /* D-100: lanes + exit numbers, shed before anything else */
    cfg.telephony = b->tunnel && b->tel_path[0];           /* D-097: calls, recents and dialling for the cluster, tunnel only */

    memset(&ops, 0, sizeof ops);
    ops.user = b;
    ops.tx = op_tx;
    ops.mfi_cert = op_mfi_cert;
    ops.mfi_sign = op_mfi_sign;
    ops.wifi_get = op_wifi_get;
    ops.start_get = op_start_get;
    ops.event = op_event;
    ops.log = op_log;
    ops.now_playing = op_now_playing;
    ops.route_guidance = op_route_guidance;
    ops.communications = op_communications;
    ops.telephony = op_telephony;
    ops.tel_get = op_tel_get;
    ops.loc_get = op_loc_get;

    static acp_t acp_storage;
    if (!b->acp) {
        memset(&acp_storage, 0, sizeof acp_storage);
        acp_storage.fd = -1;                 /* trial 15: memset left fd 0, so mfi_op_begin never
                                              * opened /dev/i2c8 and every MFi read went to stdin */
        b->acp = &acp_storage;
    }
    b->bridge_fd = -1;                       /* never inherit a stale (recycled) fd */
    if (b->tunnel) lg(b, "iap2btd: init TUNNEL (iAP2 over the CarPlay iAP DataStream; per relay connection a fresh session: detect + SYN at once, max_out 4, max_len 65535, zero-ack proposal, control v2)");
    else lg(b, "iap2btd: init (link initiator: the phone connects to our SDP record, we send detect + SYN)");
    /* initiator even though the phone opens the RFCOMM channel: in iAP2 the accessory always sends the
     * link SYN and the device only answers SYN+ACK (FACT-ARTIFACT trial-3 iap2_01 log lines 28-29; the
     * engine also answers a phone that sends detect first) */
    iap2_acc_init(&b->acc, &cfg, &ops, 1 /* initiator */, (u32)now_ms());

    b->last_hb_ms = now_ms();
    b->stage = 1;
    btd_status_write(b, 1);   /* armed baseline */
    long t0 = now_ms();
    for (;;) {
        if (b->bridge_fd < 0) {
            b->bridge_fd = bridge_connect(bridge_path);
            if (b->bridge_fd >= 0 && b->tunnel) {
                /* one relay connection = one tunnel = one fresh iAP2 session (LIVI run_tunnel per relay) */
                lg(b, "tunnel: connected to the receiver's iAP relay - fresh iAP2 session");
                iap2_acc_init(&b->acc, &cfg, &ops, 1 /* initiator */, (u32)now_ms());
            } else if (b->bridge_fd >= 0) lg(b, "bridge: connected to libbtiap");
        }
        u32 now = (u32)now_ms();
        u32 dl = iap2_link_next_deadline(&b->acc.link, now);
        if (dl > 200) dl = 200;
        if (b->tunnel && b->bridge_fd < 0) dl = 100;   /* no session: just poll for the relay */
        if (b->bridge_fd >= 0) {
            fd_set rd;
            FD_ZERO(&rd);
            FD_SET(b->bridge_fd, &rd);
            wtimeval tv;
            tv.tv_sec = dl / 1000;
            tv.tv_usec = (dl % 1000) * 1000;
            int r = select(b->bridge_fd + 1, &rd, 0, 0, &tv);
            if (r > 0 && FD_ISSET(b->bridge_fd, &rd)) {
                ssize_t n = read(b->bridge_fd, rbuf, sizeof rbuf);
                if (n <= 0 && b->tunnel) {
                    lg(b, "tunnel: relay closed (session over), waiting for the next one");
                    close(b->bridge_fd); b->bridge_fd = -1;
                    if (b->acc.link.state == IAP2_ST_UP) op_event(b, IAP2_EV_LINK_DOWN, "link down: tunnel relay closed");
                    if (b->acc.np.updates) btd_np_write(b, 0);     /* the session is over: no stale title */
                    iap2_link_reset(&b->acc.link, (u32)now_ms());
                } else if (n <= 0) {
                    lg(b, "bridge: lost connection (retrying)");
                    close(b->bridge_fd); b->bridge_fd = -1;
                    iap2_link_reset(&b->acc.link, (u32)now_ms());
                } else {
                    iap2_acc_feed(&b->acc, rbuf, (size_t)n, (u32)now_ms());
                }
            } else if (r < 0) {
                close(b->bridge_fd); b->bridge_fd = -1;
            }
        } else {
            usleep(dl * 1000);
        }
        if (!b->tunnel || b->bridge_fd >= 0) iap2_acc_tick(&b->acc, (u32)now_ms());
        if (b->status_path[0] && now_ms() - b->last_hb_ms >= 5000) {
            b->last_hb_ms = now_ms();
            b->hb++;
            btd_status_write(b, 0);
        }
        if (run_ms && now_ms() - t0 > run_ms) break;
    }
    if (b->bridge_fd >= 0) { close(b->bridge_fd); b->bridge_fd = -1; }
    return 0;
}

/* ---- main ---- */
#ifndef IAP2BTD_NO_MAIN
static void usage(void)
{
    static const char u[] = "usage: iap2btd [--config f] [--bridge p] [--log f] [--btmac AA:BB:CC:DD:EE:FF] [--name s]\n               [--status wcar_bt.txt] [--run id] [--run-ms n] [--start wcar_start.txt]\n               [--tunnel] [--mfi-lock /dev/shmem/wcar_mfi.lock] [--nowplaying /dev/shmem/wcar_np.txt]\n               [--gps f] [--routeguidance f] [--comms /dev/shmem/wcar_comm.txt] [--apch /dev/shmem/wcar_apch.txt]\n               [--phone /dev/shmem/wcar_tel.txt] [--phonereq /dev/shmem/wcar_tel.req]\n";
    write(2, u, sizeof u - 1);
}
int main(int argc, char **argv)
{
    static struct btd b;                        /* large: keep it off the stack */
    memset(&b, 0, sizeof b);
    b.bridge_fd = -1;
    const char *cfg_path = 0, *bridge = "/dev/shmem/wcar_iap2_bt", *log_path = 0;
    const char *btmac = 0, *name = 0, *start_path = 0;
    int bridge_given = 0;
    int run_ms = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--config") && i + 1 < argc) cfg_path = argv[++i];
        else if (!strcmp(argv[i], "--btmac") && i + 1 < argc) btmac = argv[++i];
        else if (!strcmp(argv[i], "--name") && i + 1 < argc) name = argv[++i];
        else if (!strcmp(argv[i], "--bridge") && i + 1 < argc) { bridge = argv[++i]; bridge_given = 1; }
        else if (!strcmp(argv[i], "--tunnel")) b.tunnel = 1;
        else if (!strcmp(argv[i], "--mfi-lock") && i + 1 < argc) scopy(b.cfg.mfi_lock, sizeof b.cfg.mfi_lock, argv[++i]);
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) log_path = argv[++i];
        else if (!strcmp(argv[i], "--run-ms") && i + 1 < argc) run_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--status") && i + 1 < argc) scopy(b.status_path, sizeof b.status_path, argv[++i]);
        else if (!strcmp(argv[i], "--run") && i + 1 < argc) scopy(b.run_id, sizeof b.run_id, argv[++i]);
        else if (!strcmp(argv[i], "--start") && i + 1 < argc) start_path = argv[++i];
        else if (!strcmp(argv[i], "--nowplaying") && i + 1 < argc) scopy(b.np_path, sizeof b.np_path, argv[++i]);
        else if (!strcmp(argv[i], "--gps") && i + 1 < argc) scopy(b.gps_path, sizeof b.gps_path, argv[++i]);
        else if (!strcmp(argv[i], "--routeguidance") && i + 1 < argc) scopy(b.rg_path, sizeof b.rg_path, argv[++i]);
        else if (!strcmp(argv[i], "--comms") && i + 1 < argc) scopy(b.comm_path, sizeof b.comm_path, argv[++i]);
        else if (!strcmp(argv[i], "--phone") && i + 1 < argc) scopy(b.tel_path, sizeof b.tel_path, argv[++i]);
        else if (!strcmp(argv[i], "--phonereq") && i + 1 < argc) scopy(b.tel_req, sizeof b.tel_req, argv[++i]);
        else if (!strcmp(argv[i], "--apch") && i + 1 < argc) scopy(b.cfg.apch_file, sizeof b.cfg.apch_file, argv[++i]);
        else { usage(); return 2; }
    }
    if (b.tunnel) {
        g_tag = "[tun] ";
        if (!bridge_given) bridge = "/dev/shmem/wcar_iap2_air";
    }
    if (log_path) {
        int fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd >= 0) g_log_fd = fd;
    }
    if (cfg_path) btd_load_config(&b, cfg_path);
    /* command-line values win over the shared iap2.cfg: install.sh passes the car BT address even when
     * W2_BTCFG=0 keeps [bluetooth] out of the stock driver's config, and the car's BT name (W2_BTNAME) */
    if (btmac && parse_mac(btmac, b.cfg.bt_mac) == 0) b.cfg.have_bt_mac = 1;
    if (name && name[0]) copy_val(b.cfg.name, sizeof b.cfg.name, name);
    btd_defaults(&b);
    if (!b.cfg.guard_path[0]) memcpy(b.cfg.guard_path, "/dev/shmem/wcar_mmipod", 24);
    if (start_path && start_path[0]) {
        /* simplified flow (D-058): declare 4300/4301 and answer the phone's CarPlayAvailability with
         * CarPlayStartSession built from this file (LIVI always does; trial 17 showed the classic flow
         * alone never makes the phone join) */
        scopy(b.cfg.start_file, sizeof b.cfg.start_file, start_path);
        b.cfg.have_start = 1;
    }
    lg(&b, "iap2btd: starting (config loaded; credentials never logged)");
    if (b.cfg.have_start) lg(&b, "iap2btd: simplified flow ON (4300 -> 4301 CarPlayStartSession)");
    if (b.tunnel) BLOG("iap2btd: TUNNEL mode, relay socket %s\n", bridge);
    if (b.cfg.mfi_lock[0]) BLOG("iap2btd: MFi chip lock file %s\n", b.cfg.mfi_lock);
    if (b.np_path[0]) { BLOG("iap2btd: Now Playing ON (5000/5001 declared, subscribed after AA05) -> %s\n", b.np_path); btd_np_write(&b, 0); }
    if (b.gps_path[0]) BLOG("iap2btd: location %s (component 22, FFFA/FFFB/FFFC; positions from %s, never logged)\n",
                            b.tunnel ? "ON" : "ignored (tunnel instance only)", b.gps_path);
    if (b.rg_path[0]) {
        BLOG("iap2btd: route guidance %s (component 30, 5200 -> 5201/5202, any CarPlay navigation app) -> %s\n",
             b.tunnel ? "ON" : "ignored (tunnel instance only)", b.rg_path);
        if (b.tunnel) btd_rg_write(&b, 0);
    }
    if (b.cfg.apch_file[0]) BLOG("iap2btd: 5703 channel follows %s (D-092)\n", b.cfg.apch_file);
    if (b.comm_path[0]) {
        BLOG("iap2btd: communications %s (4157 -> 4158: carrier name + signal for the cluster) -> %s\n",
             b.tunnel ? "ON" : "ignored (tunnel instance only)", b.comm_path);
        if (b.tunnel) btd_comm_write(&b, 0);
    }
    if (b.tel_path[0]) {
        BLOG("iap2btd: telephony %s (4154/4170 -> 4155/4171, 415A/415B/415C) -> %s, requests %s\n",
             b.tunnel ? "ON" : "ignored (tunnel instance only)", b.tel_path, b.tel_req[0] ? b.tel_req : "off");
        if (b.tunnel) btd_tel_write(&b, 0);
    }
    int rc = iap2btd_run(&b, bridge, run_ms);
    acp_close((acp_t *)b.acp);
    return rc;
}
#endif
