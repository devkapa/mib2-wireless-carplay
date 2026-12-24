/* Route-B input seam, daemon side (2026-10-14).
 *
 * The HMI capture half (stage-H jar: KeyCapture / the touch observer) publishes one normalized input
 * event at a time to /dev/shmem/wcar_input.txt. This module reads that file and hands each event to the
 * forward hook. The hook - turning an event into a CarPlay control/HID/Siri message on the wire to the
 * phone - is the proprietary, owner-side piece (the twin of the media decode seam in content.h); it is a
 * registered function pointer, stubbed by default. This file only parses + dispatches (plumbing).
 *
 * Line grammar (matches InputSeam.java):
 *   K <keyId> <edge>     kind 'K'  a=keyId b=edge(0 rel,1 press,2 longpress,3 longrel) c=0
 *   T <x> <y> <phase>    kind 'T'  a=x b=y c=phase(0 down,1 move,2 up)   (canvas-local px)
 *   R <dir>              kind 'R'  a=dir(-1 left,+1 right,0 select) b=0 c=0
 *
 * D-073 event stream: the D-068 file seam (one overwritten line, polled every 50 ms, identical lines dropped) gave
 * iOS ~10-16 sampled points per drag with the timing lost (trial 27: taps had to be exact, swipes did nothing).
 * Stage H now sends every line as a localhost UDP datagram, optionally followed by "<seq> <hmi-ms>" (T lines:
 * "T x y phase seq ms"); each line is forwarded the moment it arrives - no pacing, no change-only filter. The file
 * seam stays as the fallback for an older jar and goes quiet once the first datagram arrived.
 */
#ifndef WCAR_CARPLAY_INPUT_H
#define WCAR_CARPLAY_INPUT_H

/* parse one seam line into (kind,a,b,c); returns 1 on a recognized line, 0 otherwise */
int cpin_parse(const char *line, int *kind, int *a, int *b, int *c);

/* the owner-side forward: send one input event to the phone over the CarPlay control plane.
 * Return 0 on success. Registered by the owner's forward implementation; default = log-once stub. */
typedef int (*cpin_forward_fn)(int kind, int a, int b, int c);
void cpin_set_forward(cpin_forward_fn fn);

/* wire-up: logger + the seam path (default /dev/shmem/wcar_input.txt; override for host tests) */
void cpin_init(void (*log)(const char *, ...), const char *path);

/* called from the daemon main loop; rate-limited internally; reads new events and dispatches them */
void cpin_poll(long now_ms);

/* D-073: the UDP event stream (127.0.0.1 only). open returns the socket or -1; readable drains every pending
 * datagram and dispatches each line in order. */
#define CPIN_UDP_PORT 47090
int cpin_udp_open(int port);
void cpin_udp_readable(int fd, long now_ms);
/* parse with the optional trailing "<seq> <ms>" (both -1 when absent) */
int cpin_parse_ext(const char *line, int *kind, int *a, int *b, int *c, long *seq, long *ms);

#endif
