/* carplay_hid.h - Route-B forward: turn captured HMI input (the seam events read by carplay_input.c)
 * into CarPlay control messages for the phone. Built from the libairplay 210.81 RE
 * (research/notes/2026-10-14_WCAR_CARPLAY_HID_SURFACE_RE.md): the stock library's HID transport is
 * session-bound, so instead of calling it we reproduce the exact report byte-layouts (pinned there) and
 * the control command the stock sink POSTs - `{type, deviceID, hidReport}` - then hand the built command
 * to a sender that puts it on the wire over our daemon's own control/event channel.
 *
 * What is pinned (FACT-ARTIFACT): the single-touch (5B) and knob (4B) report layouts; the command is a
 * binary-plist dict carrying the report as data. What still needs an on-car capture to confirm (flagged
 * at each use): the exact dict key spellings + verb, the 1-byte remote-playback/telephony report values
 * (coupled to the announced HID descriptor), the wire framing of the send, and whether the virtual HID
 * device must be announced to the phone first. This module builds the message; delivery is the sender.
 */
#ifndef WCAR_CARPLAY_HID_H
#define WCAR_CARPLAY_HID_H
#include "plat.h"

/* ---- pure report formatters (caller buffer; return the byte length), LIVI hid.rs layouts (D-068) ---- */
int cphid_touch(u8 *buf, int down, int x, int y);                /* 12B: 2 contacts x [id][tip][X16 LE][Y16 LE] */
int cphid_knob(u8 *buf, int buttons, int x, int y, int wheel);   /* 4B: buttons (select 1|home 2|back 4), x, y, wheel */
int cphid_index(u8 *buf, int index);                             /* 1B: media / telephony Array index, 0 = none */

/* ---- build the CarPlay control command (binary plist) the phone expects ---- */
int cphid_build_command(u8 *out, u32 cap, const char *verb, const char *devid, const u8 *report, u32 rlen);
int cphid_build_siri(u8 *out, u32 cap, long long action);

/* ---- delivery: put a built command on the wire to the phone (daemon registers this) ---- */

/* a virtual HID device we announce in /info (hidDevices array) and target reports at by uuid */
typedef struct { const char *uuid; const u8 *desc; u32 desclen; const char *name; int link_display; } cphid_dev;
/* fill up to max announce entries; returns the count (0 until cphid_register). */
int cphid_hid_provider(cphid_dev *out, int max);

int cphid_http_frame(u8 *out, u32 cap, const u8 *body, u32 blen, int cseq);
typedef int (*cphid_sender_fn)(const u8 *cmd, u32 len);
void cphid_set_sender(cphid_sender_fn fn);

/* ---- wire-up: register as the input-seam forward (cpin_set_forward) ---- */
void cphid_register(void (*log)(const char *, ...), const char *device_uuid, int disp_w, int disp_h);
/* the display size changed (HMI geometry): re-patch the touch logical range announced in the next /info */
void cphid_set_display(int disp_w, int disp_h);

/* media device indices (descriptor order) */
#define CPHID_MEDIA_PLAY       1
#define CPHID_MEDIA_PAUSE      2
#define CPHID_MEDIA_PLAYPAUSE  3
#define CPHID_MEDIA_NEXT       4
#define CPHID_MEDIA_PREV       5
#define CPHID_MEDIA_NAV        6
/* telephony device indices */
#define CPHID_TEL_HOOK         1
#define CPHID_TEL_FLASH        2
#define CPHID_TEL_DROP         3
#define CPHID_TEL_MUTE         4
/* requestSiri siriAction values (LIVI invokeSiri: button down, button up) */
#define CPHID_SIRI_DOWN        2
#define CPHID_SIRI_UP          3

#endif
