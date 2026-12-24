/* carplay_hid.c - see carplay_hid.h. Report layouts + command construction are implemented here;
 * delivery is the registered sender. Pure parts are host-tested (test/test_carplay_hid.c). */
#include "plat.h"
#include "carplay_hid.h"
#include "carplay_input.h"
#include "bplist.h"

/* Command wire format PINNED from the RE (research/notes/2026-10-14_WCAR_CARPLAY_CMD_WIREFORMAT_RE.md,
 * FACT-ARTIFACT CFStrings in libairplay 193a4fd9): POST /command RTSP/1.0, body = binary plist. */
#define CPHID_KEY_TYPE   "type"          /* 0x92114 / 0x934C8 */
#define CPHID_KEY_DEVICE "uuid"          /* 0x92028 - the device id key is literally "uuid" */
#define CPHID_KEY_REPORT "hidReport"     /* 0x9213C */
#define CPHID_VERB_HID   "hidSendReport" /* 0x92124 - verb for a HID report command */
#define CPHID_VERB_SIRI  "requestSiri"   /* 0x93680 */
#define CPHID_KEY_PARAMS "params"        /* 0x93624 */
#define CPHID_KEY_SIRI_ACTION "siriAction" /* 0x93694 */

static void (*hlog)(const char *, ...);
static const char *g_devid = "00000000-0000-0000-0000-000000000000";
static cphid_sender_fn sender;
static int sender_warned;

/* ---- virtual HID devices: descriptors + report layouts exactly as the working LIVI receiver announces and sends
 * them (D-068, FACT-UPSTREAM f-io/LIVI 3fb5210f livi-cp/src/hid.rs + stack.rs). The earlier hand-rolled media
 * descriptor was an Array with logical minimum 0, so its "released" value 0 meant Play and the pressed usage byte
 * (0xB5..) was out of range. ---- */
/* media: Array index 0..6 -> none, Play, Pause, Play/Pause, Next, Previous, Nav guidance (AC 0x29e) */
static const u8 DESC_MEDIA[] = {
    0x05,0x0c,0x09,0x01,0xa1,0x01,0x15,0x00,0x25,0x06,0x05,0x0c,0x0a,0x00,0x00,0x0a,
    0xb0,0x00,0x0a,0xb1,0x00,0x0a,0xcd,0x00,0x0a,0xb5,0x00,0x0a,0xb6,0x00,0x0a,0x9e,
    0x02,0x75,0x08,0x95,0x01,0x81,0x00,0xc0 };
/* knob: select/home/back buttons, X/Y, wheel - 4-byte report [buttons, x, y, wheel] */
static const u8 DESC_KNOB[] = {
    0x05,0x01,0x09,0x08,0xa1,0x01,0x05,0x09,0x09,0x01,0x15,0x00,0x25,0x01,0x75,0x01,
    0x95,0x01,0x81,0x02,0x05,0x0c,0x0a,0x23,0x02,0x0a,0x24,0x02,0x95,0x02,0x81,0x02,
    0x95,0x05,0x81,0x01,0x05,0x01,0x09,0x01,0xa1,0x00,0x09,0x30,0x09,0x31,0x15,0x81,
    0x25,0x7f,0x75,0x08,0x95,0x02,0x81,0x02,0xc0,0x09,0x38,0x15,0x81,0x25,0x7f,0x75,
    0x08,0x95,0x01,0x81,0x06,0xc0 };
/* telephony: Array index 0..17 -> none, hook, flash, drop, mute, 0-9, *, #, delete */
static const u8 DESC_TEL[] = {
    0x05,0x0b,0x09,0x07,0xa1,0x01,0x15,0x00,0x25,0x11,0x05,0x0b,0x09,0x00,0x09,0x20,
    0x09,0x21,0x09,0x26,0x09,0x2f,0x09,0xb0,0x09,0xb1,0x09,0xb2,0x09,0xb3,0x09,0xb4,
    0x09,0xb5,0x09,0xb6,0x09,0xb7,0x09,0xb8,0x09,0xb9,0x09,0xba,0x09,0xbb,0x05,0x07,
    0x09,0x2a,0x75,0x08,0x95,0x01,0x81,0x00,0xc0 };
/* touch: 2-contact digitizer, per finger [contact id][tip][X16 LE][Y16 LE], logical max = display pixels
 * (patched at register/geometry change: X max at finger offset 33/34, Y max at 44/45) */
#define TOUCH_FINGERS 2
#define TOUCH_FINGER_DESC 51
static u8 DESC_TOUCH[6 + TOUCH_FINGERS * TOUCH_FINGER_DESC + 1];
static const u8 FINGER[TOUCH_FINGER_DESC] = {
    0x05,0x0d,0x09,0x22,0xa1,0x02,0x09,0x38,0x75,0x08,0x95,0x01,0x81,0x02,0x15,
    0x00,0x25,0x01,0x09,0x33,0x75,0x01,0x95,0x01,0x81,0x02,0x95,0x07,0x81,0x03,
    0x05,0x01,0x26,0x00,0x00,0x09,0x30,0x75,0x10,0x95,0x01,0x81,0x02,0x26,0x00,
    0x00,0x09,0x31,0x81,0x02,0xc0 };

/* device indices into g_dev[] */
#define CPDEV_TOUCH 0
#define CPDEV_MEDIA 1
#define CPDEV_KNOB  2
#define CPDEV_TEL   3
#define CPDEV_N     4
static cphid_dev g_dev[CPDEV_N];
static char g_uuid[CPDEV_N][37];
static int g_dev_ready;
static int g_disp_w = 1264, g_disp_h = 640;

static void fmt_uuid(char out[37], const u8 seed[16]) {
    static const char hx[] = "0123456789abcdef";
    int o = 0;
    for (int i = 0; i < 16; i++) {
        out[o++] = hx[seed[i] >> 4];
        out[o++] = hx[seed[i] & 15];
        if (i == 3 || i == 5 || i == 7 || i == 9) out[o++] = '-';
    }
    out[o] = 0;
}

int cphid_hid_provider(cphid_dev *out, int max) {
    if (!g_dev_ready) return 0;
    int n = CPDEV_N < max ? CPDEV_N : max;
    for (int i = 0; i < n; i++) out[i] = g_dev[i];
    return n;
}


/* ---- report formatters (exact layouts, RE Q2) ---- */

/* one touching finger (contact 0) + an idle second contact (LIVI touch_report): 12 bytes */
int cphid_touch(u8 *buf, int down, int x, int y) {
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > 0xffff) x = 0xffff;
    if (y > 0xffff) y = 0xffff;
    for (int i = 0; i < TOUCH_FINGERS * 6; i++) buf[i] = 0;
    buf[0] = 0; buf[1] = (u8) (down ? 1 : 0);
    buf[2] = (u8) (x & 0xff); buf[3] = (u8) (x >> 8);
    buf[4] = (u8) (y & 0xff); buf[5] = (u8) (y >> 8);
    buf[6] = 1;
    return TOUCH_FINGERS * 6;
}
int cphid_knob(u8 *buf, int buttons, int x, int y, int wheel) {
    buf[0] = (u8) buttons;
    buf[1] = (u8) (signed char) x;
    buf[2] = (u8) (signed char) y;
    buf[3] = (u8) (signed char) wheel;
    return 4;
}
int cphid_index(u8 *buf, int index) {
    buf[0] = (u8) index;
    return 1;
}

/* ---- command construction ---- */

int cphid_build_command(u8 *out, u32 cap, const char *verb, const char *devid, const u8 *report, u32 rlen) {
    bpw w;
    bpw_init(&w);
    int root = bpw_dict(&w);
    bpw_kstr(&w, root, CPHID_KEY_TYPE, verb);
    bpw_kstr(&w, root, CPHID_KEY_DEVICE, devid);
    bpw_kdata(&w, root, CPHID_KEY_REPORT, report, rlen);
    return bpw_write(&w, root, out, cap);
}

int cphid_build_siri(u8 *out, u32 cap, long long action) {
    bpw w;
    bpw_init(&w);
    int root = bpw_dict(&w);
    bpw_kstr(&w, root, CPHID_KEY_TYPE, CPHID_VERB_SIRI);
    int params = bpw_dict(&w);
    bpw_kint(&w, params, CPHID_KEY_SIRI_ACTION, (u64) action);
    bpw_add(&w, root, CPHID_KEY_PARAMS, params);
    return bpw_write(&w, root, out, cap);
}

/* ---- seam event -> command -> sender ---- */

static unsigned g_sent;
static int send_cmd(const u8 *cmd, int len) {
    if (len <= 0) return -1;
    if (!sender) {
        if (!sender_warned && hlog) {
            sender_warned = 1;
            hlog("carplay-hid: no sender registered - command built (%d B) but not delivered "
                 "(control-channel framing + device announce are on-car items; see carplay_hid.h)\n", len);
        }
        return -1;
    }
    int r = sender((const u8 *) cmd, (u32) len);
    if (hlog && g_sent < 12) { g_sent++; hlog("carplay-hid: command #%u sent (%d B) -> %s\n", g_sent, len, r == 0 ? "ok" : "no connection yet"); }
    return r;
}

static int forward_report(const char *dev_uuid, const u8 *report, u32 rlen) {
    static u8 cmd[256];
    int n = cphid_build_command(cmd, sizeof(cmd), CPHID_VERB_HID, dev_uuid, report, rlen);
    return send_cmd(cmd, n);
}
/* a momentary button on an index device: the index, then 0 (LIVI StackCmd::Media/Telephony) */
static int click_index(int dev, int index) {
    u8 rep[1];
    cphid_index(rep, index);
    int r = forward_report(g_uuid[dev], rep, 1);
    cphid_index(rep, 0);
    forward_report(g_uuid[dev], rep, 1);
    return r;
}
static int knob_momentary(int buttons, int wheel) {
    u8 rep[4];
    cphid_knob(rep, buttons, 0, 0, wheel);
    int r = forward_report(g_uuid[CPDEV_KNOB], rep, 4);
    cphid_knob(rep, 0, 0, 0, 0);
    forward_report(g_uuid[CPDEV_KNOB], rep, 4);
    return r;
}
/* the input-seam forward (registered with cpin_set_forward). kind/a/b/c per carplay_input.h:
 *   'K' keyId edge   -> media transport / PTT -> Siri / steering arrows -> knob
 *   'T' x y phase    -> touch report (canvas pixels = the display pixels announced in /info)
 *   'R' dir          -> knob rotation */
static int cphid_forward(int kind, int a, int b, int c) {
    u8 rep[TOUCH_FINGERS * 6];
    if (kind == 'T') {
        /* phase 2 (up) = finger lifted; down/move = touching */
        int n = cphid_touch(rep, c == 2 ? 0 : 1, a, b);
        return forward_report(g_uuid[CPDEV_TOUCH], rep, (u32) n);
    }
    if (kind == 'R') {
        int r = a ? knob_momentary(0, a > 0 ? 1 : -1) : 0;
        if (hlog) hlog("keys: rotary %+d -> knob (%d)\n", a, r);
        return r;
    }
    if (kind == 'K') {
        int keyId = a, edge = b;
        /* D-087: the voice key comes from stage H's speech applicant as explicit Siri edges - 2 = the speech lock was
         * granted on a long press (button down), 3 = released (button up), as stock CarPlay's KeyHandler/SpeechApplicant
         * (requestSIRIAction 1 / 2); LIVI/DiPlay siriAction 2 = button down, 3 = button up */
        if (keyId == 15) {
            if (edge != 2 && edge != 3) return 0;
            static u8 cmd[128];
            int m = cphid_build_siri(cmd, sizeof(cmd), edge == 2 ? CPHID_SIRI_DOWN : CPHID_SIRI_UP);
            int r = send_cmd(cmd, m);
            if (hlog) hlog("keys: voice key -> requestSiri %s (%d)\n", edge == 2 ? "button down" : "button up", r);
            return r;
        }
        if (edge != 1) return 0;                 /* act on the press edge; each action is a full click */
        /* KeyListener ids (base.jar, exact): 7 PREVIOUS, 10 NEXT (head-unit keys), 8 MFW_ARROW_A_DOWN, 9 MFW_ARROW_A_UP.
         * D-087 (trial 38): the steering wheel's previous/next arrive as 8/9 - mapped to the knob they scrolled the CarPlay
         * screen (previous = left, next = right) instead of skipping, so they are track keys now, as on stock CarPlay */
        int r = 0;
        const char *what = "not forwarded";
        if (keyId == 10 || keyId == 9) { r = click_index(CPDEV_MEDIA, CPHID_MEDIA_NEXT); what = "next track"; }
        else if (keyId == 7 || keyId == 8) { r = click_index(CPDEV_MEDIA, CPHID_MEDIA_PREV); what = "previous track"; }
        if (hlog) hlog("keys: key %d -> %s (%d)\n", keyId, what, r);
        return r;
    }
    return 0;
}

/* the touch range follows the display announced in /info (the HMI geometry can arrive after startup) */
void cphid_set_display(int disp_w, int disp_h) {
    if (disp_w > 0 && disp_w <= 0x7fff) g_disp_w = disp_w;
    if (disp_h > 0 && disp_h <= 0x7fff) g_disp_h = disp_h;
    u32 o = 0;
    DESC_TOUCH[o++] = 0x05; DESC_TOUCH[o++] = 0x0d; DESC_TOUCH[o++] = 0x09; DESC_TOUCH[o++] = 0x04;
    DESC_TOUCH[o++] = 0xa1; DESC_TOUCH[o++] = 0x01;
    for (int f = 0; f < TOUCH_FINGERS; f++) {
        for (int i = 0; i < TOUCH_FINGER_DESC; i++) DESC_TOUCH[o + i] = FINGER[i];
        DESC_TOUCH[o + 33] = (u8) (g_disp_w & 0xff); DESC_TOUCH[o + 34] = (u8) (g_disp_w >> 8);
        DESC_TOUCH[o + 44] = (u8) (g_disp_h & 0xff); DESC_TOUCH[o + 45] = (u8) (g_disp_h >> 8);
        o += TOUCH_FINGER_DESC;
    }
    DESC_TOUCH[o++] = 0xc0;
}

void cphid_set_sender(cphid_sender_fn fn) {
    sender = fn;
}

static void build_devices(void) {
    cphid_set_display(g_disp_w, g_disp_h);
    u8 seed[16];
    for (int d = 0; d < CPDEV_N; d++) {
        for (int i = 0; i < 16; i++) seed[i] = (u8)(0x40 + d * 0x11 + i);   /* stable, distinct per device */
        seed[15] = (u8) d;
        fmt_uuid(g_uuid[d], seed);
        g_dev[d].uuid = g_uuid[d];
        g_dev[d].link_display = 1;                 /* LIVI links every device to the main display */
    }
    g_dev[CPDEV_TOUCH].desc = DESC_TOUCH; g_dev[CPDEV_TOUCH].desclen = sizeof(DESC_TOUCH);
    g_dev[CPDEV_TOUCH].name = "wcar touchscreen";
    g_dev[CPDEV_MEDIA].desc = DESC_MEDIA; g_dev[CPDEV_MEDIA].desclen = sizeof(DESC_MEDIA);
    g_dev[CPDEV_MEDIA].name = "wcar media keys";
    g_dev[CPDEV_KNOB].desc = DESC_KNOB; g_dev[CPDEV_KNOB].desclen = sizeof(DESC_KNOB);
    g_dev[CPDEV_KNOB].name = "wcar knob";
    g_dev[CPDEV_TEL].desc = DESC_TEL; g_dev[CPDEV_TEL].desclen = sizeof(DESC_TEL);
    g_dev[CPDEV_TEL].name = "wcar telephony";
    g_dev_ready = 1;
}

void cphid_register(void (*log)(const char *, ...), const char *device_uuid, int disp_w, int disp_h) {
    hlog = log;
    if (device_uuid && device_uuid[0]) g_devid = device_uuid;
    if (disp_w > 0) g_disp_w = disp_w;
    if (disp_h > 0) g_disp_h = disp_h;
    build_devices();
    cpin_set_forward(cphid_forward);
    if (hlog) hlog("carplay-hid: %d virtual HID devices built (touch %dx%d, media, knob, telephony) + forward registered; "
                   "announce via /info hidDevices\n", CPDEV_N, g_disp_w, g_disp_h);
}

/* Frame a built command as the pinned POST request (RE: `POST /command RTSP/1.0`, binary-plist body).
 * Pure + host-tested; the daemon writes the result over the accepted command/event connection. */
int cphid_http_frame(u8 *out, u32 cap, const u8 *body, u32 blen, int cseq) {
    /* header is small ASCII; build it, then append the body */
    char h[160];
    int hn = 0;
    const char *pfx = "POST /command RTSP/1.0\r\nContent-Type: application/x-apple-binary-plist\r\nContent-Length: ";
    for (const char *p = pfx; *p; p++) h[hn++] = *p;
    /* decimal Content-Length */
    char num[12]; int ni = 0; u32 v = blen;
    if (!v) num[ni++] = '0';
    while (v) { num[ni++] = (char)('0' + v % 10); v /= 10; }
    while (ni) h[hn++] = num[--ni];
    const char *cs = "\r\nCSeq: ";
    for (const char *p = cs; *p; p++) h[hn++] = *p;
    int c = cseq < 0 ? 0 : cseq; ni = 0;
    if (!c) num[ni++] = '0';
    while (c) { num[ni++] = (char)('0' + c % 10); c /= 10; }
    while (ni) h[hn++] = num[--ni];
    h[hn++] = '\r'; h[hn++] = '\n'; h[hn++] = '\r'; h[hn++] = '\n';
    if ((u32)hn + blen > cap) return -1;
    for (int i = 0; i < hn; i++) out[i] = (u8)h[i];
    for (u32 i = 0; i < blen; i++) out[hn + i] = body[i];
    return hn + (int)blen;
}
