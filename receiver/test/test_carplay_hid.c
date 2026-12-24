/* Host test for carplay_hid.c: LIVI report layouts + descriptors (D-068), command/Siri bplist construction, and
 * the seam-event -> report mapping (includes the .c to reach the static forward). */
#include "plat.h"
#include "bplist.h"
/* stub the carplay_input dependency so we don't pull its TU; we call cphid_forward directly */
static void cpin_set_forward_stub(int (*fn)(int, int, int, int)) { (void) fn; }
#define cpin_set_forward cpin_set_forward_stub
#include "../src/carplay_hid.c"
#undef cpin_set_forward
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void silent(const char *f, ...) { (void) f; }

/* sent commands, decoded: the hidReport bytes of each call (bplist reader) */
static u8 sent_rep[32][16]; static int sent_rlen[32]; static char sent_uuid[32][40]; static long long sent_siri[32];
static int nsent;
static int capture_dec(const u8 *cmd, u32 len) {
    static bp_doc d;
    int r = bp_parse(&d, cmd, len);
    if (r >= 0 && nsent < 32) {
        const u8 *p; u32 pl;
        sent_rlen[nsent] = -1; sent_uuid[nsent][0] = 0; sent_siri[nsent] = -1;
        if (bp_get_data(&d, bp_dict_get(&d, r, "hidReport"), &p, &pl) == 0 && pl <= 16) { memcpy(sent_rep[nsent], p, pl); sent_rlen[nsent] = (int) pl; }
        bp_dict_str(&d, r, "uuid", sent_uuid[nsent], sizeof(sent_uuid[0]));
        int pa = bp_dict_get(&d, r, "params");
        if (pa >= 0) sent_siri[nsent] = (long long) bp_dict_int(&d, pa, "siriAction", 0);
        nsent++;
    }
    return 0;
}

int main(void) {
    u8 b[16];
    /* ---- report layouts (LIVI hid.rs) ---- */
    CHECK(cphid_touch(b, 1, 0x0102, 0x0304) == 12 && b[0] == 0 && b[1] == 1 && b[2] == 0x02 && b[3] == 0x01 && b[4] == 0x04 &&
          b[5] == 0x03 && b[6] == 1 && b[7] == 0 && b[8] == 0 && b[11] == 0);
    CHECK(cphid_touch(b, 0, 10, 20) == 12 && b[1] == 0 && b[2] == 10 && b[4] == 20);
    CHECK(cphid_knob(b, 1, 0, 0, -1) == 4 && b[0] == 1 && b[3] == 0xff);
    CHECK(cphid_index(b, CPHID_MEDIA_NEXT) == 1 && b[0] == 4);

    /* ---- command + Siri are well-formed binary plists carrying the right pieces ---- */
    static u8 cmd[256];
    u8 rep[1] = {4};
    int n = cphid_build_command(cmd, sizeof(cmd), "hidSendReport", "DEAD-BEEF", rep, 1);
    CHECK(n > 0 && bp_is_bplist(cmd, n));
    int m = cphid_build_siri(cmd, sizeof(cmd), CPHID_SIRI_DOWN);
    CHECK(m > 0 && bp_is_bplist(cmd, m));

    /* ---- seam event -> mapping -> sender ---- */
    cphid_register(silent, "AA:BB:CC:DD:EE:FF", 1264, 640);   /* builds the 4 virtual devices */
    cphid_set_sender(capture_dec);
    hlog = silent;
    nsent = 0;
    cphid_forward('K', 10, 1, 0);   /* NEXT: index 4, then 0 */
    CHECK(nsent == 2 && sent_rlen[0] == 1 && sent_rep[0][0] == 4 && sent_rep[1][0] == 0 && !strcmp(sent_uuid[0], g_uuid[CPDEV_MEDIA]));
    cphid_forward('K', 10, 0, 0);   /* release edge: nothing (the click was complete) */
    CHECK(nsent == 2);
    cphid_forward('K', 7, 1, 0);    /* PREV: index 5 */
    CHECK(nsent == 4 && sent_rep[2][0] == 5 && sent_rep[3][0] == 0);
    cphid_forward('T', 0x0102, 0x0304, 0);   /* touch down */
    CHECK(nsent == 5 && sent_rlen[4] == 12 && sent_rep[4][1] == 1 && sent_rep[4][2] == 0x02 && sent_rep[4][5] == 0x03 &&
          !strcmp(sent_uuid[4], g_uuid[CPDEV_TOUCH]));
    cphid_forward('T', 5, 6, 2);    /* lift */
    CHECK(nsent == 6 && sent_rep[5][1] == 0);
    cphid_forward('R', 1, 0, 0);    /* knob right: wheel +1 then rest */
    CHECK(nsent == 8 && sent_rlen[6] == 4 && sent_rep[6][3] == 1 && sent_rep[7][3] == 0 && !strcmp(sent_uuid[6], g_uuid[CPDEV_KNOB]));
    cphid_forward('R', -1, 0, 0);
    CHECK(nsent == 10 && sent_rep[8][3] == 0xff);
    /* D-087: the voice key arrives as explicit Siri edges from stage H's speech applicant */
    cphid_forward('K', 15, 1, 0);   /* a plain press: nothing (a short press is the car's voice control) */
    cphid_forward('K', 15, 0, 0);   /* a plain release: nothing */
    CHECK(nsent == 10);
    cphid_forward('K', 15, 2, 0);   /* lock granted on a long press -> requestSiri button down (2) */
    CHECK(nsent == 11 && sent_siri[10] == 2);
    cphid_forward('K', 15, 3, 0);   /* released -> button up (3) */
    CHECK(nsent == 12 && sent_siri[11] == 3);
    cphid_forward('K', 34, 1, 0);   /* App-Connect: not forwarded */
    CHECK(nsent == 12);
    /* D-087 (trial 38): the steering wheel's previous/next arrive as MFW arrow A down (8) / up (9) - track keys, not the knob */
    cphid_forward('K', 9, 1, 0);    /* wheel next: media index 4, then 0 */
    CHECK(nsent == 14 && sent_rep[12][0] == 4 && sent_rep[13][0] == 0 && !strcmp(sent_uuid[12], g_uuid[CPDEV_MEDIA]));
    cphid_forward('K', 8, 1, 0);    /* wheel previous: index 5 */
    CHECK(nsent == 16 && sent_rep[14][0] == 5 && !strcmp(sent_uuid[14], g_uuid[CPDEV_MEDIA]));
    cphid_forward('K', 8, 0, 0);    /* release: nothing */
    CHECK(nsent == 16);

    /* ---- device announce: 4 devices, distinct uuids, LIVI descriptors ---- */
    cphid_dev dv[8];
    int nd = cphid_hid_provider(dv, 8);
    CHECK(nd == 4);
    CHECK(dv[CPDEV_TOUCH].desclen == 6 + 2 * 51 + 1 && dv[CPDEV_MEDIA].desclen == 40 && dv[CPDEV_KNOB].desclen == 70 && dv[CPDEV_TEL].desclen == 57);
    CHECK(dv[CPDEV_TOUCH].link_display == 1 && dv[CPDEV_MEDIA].link_display == 1 && dv[CPDEV_TEL].link_display == 1);
    CHECK(strcmp(g_uuid[CPDEV_TOUCH], g_uuid[CPDEV_MEDIA]) != 0 && strcmp(g_uuid[CPDEV_MEDIA], g_uuid[CPDEV_KNOB]) != 0 &&
          strcmp(g_uuid[CPDEV_KNOB], g_uuid[CPDEV_TEL]) != 0);
    {   /* LIVI multitouch_descriptor(1264, 640), literally */
        static const u8 finger[51] = {
            0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02, 0x09, 0x38, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, 0x15,
            0x00, 0x25, 0x01, 0x09, 0x33, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, 0x95, 0x07, 0x81, 0x03,
            0x05, 0x01, 0x26, 0xf0, 0x04, 0x09, 0x30, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02, 0x26, 0x80,
            0x02, 0x09, 0x31, 0x81, 0x02, 0xc0 };
        u8 want[109];
        const u8 head[6] = {0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01};
        memcpy(want, head, 6); memcpy(want + 6, finger, 51); memcpy(want + 57, finger, 51); want[108] = 0xc0;
        CHECK(memcmp(dv[CPDEV_TOUCH].desc, want, sizeof(want)) == 0);
        cphid_set_display(800, 480);                      /* geometry change re-patches both fingers */
        CHECK(dv[CPDEV_TOUCH].desc[6 + 33] == (800 & 0xff) && dv[CPDEV_TOUCH].desc[6 + 51 + 45] == (480 >> 8));
    }

    /* ---- POST framing ---- */
    u8 body3[3] = {0xFF, 0x00, 0xB5};
    static u8 fr[256];
    int fn = cphid_http_frame(fr, sizeof(fr), body3, 3, 7);
    CHECK(fn > 0);
    CHECK(memcmp(fr, "POST /command RTSP/1.0\r\n", 24) == 0);
    { int ok = 0; for (int i = 0; i + 17 <= fn; i++) if (memcmp(fr + i, "Content-Length: 3", 17) == 0) ok = 1; CHECK(ok); }
    { int ok = 0; for (int i = 0; i + 30 <= fn; i++) if (memcmp(fr + i, "application/x-apple-binary-plist", 32) == 0) ok = 1; CHECK(ok); }
    { int ok = 0; for (int i = 0; i + 8 <= fn; i++) if (memcmp(fr + i, "CSeq: 7", 7) == 0) ok = 1; CHECK(ok); }
    CHECK(fr[fn-3] == 0xFF && fr[fn-2] == 0x00 && fr[fn-1] == 0xB5);  /* body appended last */

    printf(fails ? "CARPLAY-HID: %d FAIL\n" : "CARPLAY-HID TEST PASS\n", fails);
    return fails ? 1 : 0;
}
