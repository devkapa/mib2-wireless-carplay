/* timing.h - AirPlay/AirTunes NTP timing client for wcard_v2 (handoff Track B item 1).
 *
 * wcard_v2 opens the timing UDP socket at SETUP and records the phone's timingPort, but
 * the timing exchange itself was never implemented (ARCHITECTURE.md (6)-(7)): AirPlay
 * expects the receiver to ANSWER the phone's timing requests on that socket and to keep a
 * sender<->receiver clock offset; without it a real iPhone is liable to tear the session
 * down shortly after RECORD, so no screen or audio ever flows.
 *
 * Wire format (FACT-ARTIFACT, disassembly of the stock K4525 libairplay.so 193a4fd9...,
 * NTPClock server packet handler @0x7a738 "NTPClockProcessSocket"):
 *   request  (32 bytes): 80 d2 00 07 | 4..7 free | 8..23 free | 24..31 = sender's NTP send time
 *   response (32 bytes): 80 d3 00 07 | 4..7 zero | 8..15 = echo of the request's 24..31
 *                        | 16..23 = receiver's NTP recv time | 24..31 = receiver's NTP xmit time
 *   all timestamps big-endian 64-bit NTP (sec<<32 | frac). Only bytes 0/1 are validated by
 *   the stock receiver ((buf[0]>>6)==2, buf[1]==0xd2); a 48-byte classic-NTP variant with
 *   "XNU1" reference id is also answered by the stock code but is not used by CarPlay senders.
 *
 * Both roles run on wcard_v2's own timing socket (already inside the pf-opened aux range,
 * so no new ports): the responder answers the phone's requests, the client sends its own
 * requests to the phone's timingPort (learned from SETUP, address learned from the phone's
 * incoming requests) and keeps an EWMA offset used to map phone-domain presentation
 * timestamps to local microseconds for the render path (media note section 9.3).
 */
#ifndef TIMING_H
#define TIMING_H

#include "plat.h"

void timing_init(void (*log)(const char *, ...));
/* injectable sendto (host tests); NULL = the real one */
void timing_set_send(int (*fn)(int fd, const u8 *buf, u32 len, const struct sockaddr *to, socklen_t tlen));

/* every datagram received on a timing socket (stype 0, UDP) goes through here.
 * Returns 1 when the packet was a timing request we answered or a response we accepted. */
int  timing_input(int fd, const u8 *buf, int n, const struct sockaddr *from, socklen_t flen);

/* the phone's timing port from SETUP (0 = unknown); the address comes from its requests */
void timing_set_peer_port(u16 port);
/* D-064: seed the phone's address from the control connection (we are the NTP client) */
void timing_set_peer_addr(const struct sockaddr *sa, socklen_t len);
int  timing_request_now(int fd, long now_ms);
int  timing_peer_known(void);
/* 1 when the phone's timing requests arrived over IPv6 (its link-local address, D-060) */
int  timing_peer_is_v6(void);

/* call from the main loop every poll: sends a request every 3 s while a peer is known */
void timing_tick(int fd, long now_ms);

/* measured sender<->receiver offset: phone_ntp = local_ntp + offset (NTP fraction units). */
int  timing_have_offset(void);
s64  timing_offset_ntp(void);
u32  timing_samples(void);
/* map a phone-domain NTP timestamp to local microseconds since our start (render PTS) */
s64  timing_phone_ntp_to_local_us(u64 phone_ntp);
u64  timing_local_ntp_now(void);
/* D-081: the local wall clock in microseconds (the /feedback stream origin and elapsed time) */
s64  timing_local_us(void);
/* D-073: how far in the future (us, negative = late) a phone-domain NTP time lies on our clock; 0 + *ok = 0 when
 * no offset is measured yet. The stock receiver maps the screen frame header's NTP time the same way
 * (AirPlayReceiverSessionScreen_ProcessFrames 0x284b4..0x284dc) before ScreenStreamProcessData. */
s64  timing_phone_ntp_delay_us(u64 phone_ntp, u64 local_now_ntp, int *ok);

/* ---- pure helpers (host-testable without sockets) ---- */
/* fill the 32-byte response for a request; 0 = not a request */
int  timing_build_response(const u8 *in, int n, u8 out[32], u64 local_ntp);
/* parse a response given our send/recv timestamps; 0 = not for us / malformed */
int  timing_parse_response(const u8 *in, int n, u64 t1_sent, u64 t4_recv, s64 *offset, u64 *rtt);

#endif
