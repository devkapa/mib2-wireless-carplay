/* mdns.h - Bonjour side of the wireless session, through the unit's own
 * libdns_sd.so.1 talking to the factory mdnsd (recipe in install.sh).
 *
 * Roles (FACT-UPSTREAM MH2p P-404..P-407, FACT-ARTIFACT MIB3 320.17.3 strings):
 *  - the HEAD UNIT registers _airplay._tcp (TXT deviceid, features, [flags], model,
 *    pi, srcvers) on the hotspot interface, port = this daemon's control port;
 *  - the PHONE advertises _carplay-ctrl._tcp once it has joined the car's Wi-Fi;
 *  - the head unit browses _carplay-ctrl._tcp, resolves it and sends
 *    "GET /ctrl-int/1/connect" with AirPlay-Receiver-Device-ID = deviceID as %llu;
 *    the phone then connects to the _airplay._tcp service whose deviceid matches.
 * The car never advertises _carplay-ctrl._tcp; doing so would only add a second
 * "controller" record that neither side looks for.
 *
 * The host build resolves the same dns_sd API from macOS libSystem, so the
 * advertisement can be checked with `dns-sd -B _airplay._tcp` on the Mac. */
#ifndef MDNS_H
#define MDNS_H
#include "plat.h"
#include "wcar_cfg.h"

typedef struct {
    const wcar_cfg *cfg;
    const char *regtype;           /* default "_airplay._tcp" */
    int ctrlint;                   /* browse _carplay-ctrl._tcp and send /ctrl-int/1/connect */
    void (*log)(const char *fmt, ...);
    void (*event)(const char *state, const char *detail);
} mdns_opts;

/* build the TXT record (length-prefixed strings) in Apple's key order; returns length */
u32  mdns_build_txt(const wcar_cfg *cfg, u8 *out, u32 cap);
/* load dns_sd, register, start browsing; 0 if the API was found (registration may complete later) */
int  mdns_start(const mdns_opts *o);
/* sockets to watch in select(); returns count */
int  mdns_fds(int *fds, int max);
/* one of those sockets is readable */
void mdns_process(int fd);
/* call about once a second: retries registration, paces connect attempts */
void mdns_tick(long now_ms, int session_active);
/* D-062 tap on the App-Connect row: connect now / re-browse; returns a log phrase */
const char *mdns_kick(long now_ms);
/* the TXT record that was registered (for /info txtAirPlay) */
const u8 *mdns_txt(u32 *len);

#endif
