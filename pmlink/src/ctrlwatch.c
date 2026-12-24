/* ctrlwatch - observe CarPlay controllers (_carplay-ctrl._tcp) on the hotspot.
 *
 * Replaces the GLM ctrlint step, which called the blocking
 * DNSServiceProcessResult() 300 times and therefore hung forever whenever no
 * phone was advertising. Here every dns_sd ref is serviced from one select()
 * loop with a 1 s tick, so the tool always finishes on time.
 *
 * Also supervises mdnsd: /etc/scripts/carplay_cleanup.sh slays every mdnsd
 * when a wired session ends, so a responder started earlier disappears exactly
 * when the cable is unplugged. On kDNSServiceErr_ServiceNotRunning the factory
 * recipe (mdnsd.sh + dio_manager.json "mdnsd" block) is re-run.
 *
 * Optional (-c DEVICEID): send the documented session trigger
 *   GET /ctrl-int/1/connect + AirPlay-Receiver-Device-ID
 * to each resolved controller and log the phone's reply.
 *
 * usage: ctrlwatch [-t seconds] [-i ifname] [-c deviceid]
 */
#include "plat.h"

typedef void *DNSServiceRef;
typedef void (*browse_cb)(DNSServiceRef, u32, u32, int, const char *, const char *, const char *, void *);
typedef void (*resolve_cb)(DNSServiceRef, u32, u32, int, const char *, const char *, u16, u16, const u8 *, void *);
typedef void (*addr_cb)(DNSServiceRef, u32, u32, int, const char *, const struct sock