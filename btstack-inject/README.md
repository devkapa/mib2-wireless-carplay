# btstack iAP2 injection — host skeleton (NOT run on car)

Status: **design + host skeleton only.** Nothing here has been built against the QNX SDK, nothing deployed.
Companion design: `research/notes/2026-10-08_K4525_BTSTACK_IAP2_INJECTION_DESIGN.md`.

## What this is

An in-process module (`libbtiap.so`) to be `LD_PRELOAD`ed into the **stock** K4525 `btstack`
(SHA-256 `dd80ce8f6d95589cc4db6674150a595b8412d132e2d9e689fbfe9f72e5789251`). It adds an iAP2 accessory SDP
record + an RFCOMM server channel using the stock Blue SDK 4.3.1 that is already inside btstack, then bridges
the RFCOMM payload over an `AF_LOCAL` socket to the existing `wcard_v2` daemon
(`receiver/`), which already implements the iAP2 link + session.

btstack is a fixed-load ELF `EXEC` (not PIE); exported symbols bind by name, private Blue SDK registration
functions bind by hardcoded absolute address. The module **hash-gates**: it refuses to install its hooks unless
the running btstack matches the expected hash, so a firmware change cannot make it jump to a wrong address.

## Files

- `src/btiap_syms.h`  — symbol table: exported symbols (bind by name) + private addresses (TBD by disasm).
- `src/btiap.c`       — module skeleton: ctor, hash gate, stack-lock helpers, SDP record bytes, RFCOMM callback,
                        AF_LOCAL bridge. Compiles only against the QNX MMX2 SDK (not present on host).
- `src/sdp_record.h`  — the iAP2 accessory SDP record and EIR UUID bytes (from the reference design).
- `btstack_wrapper.sh`— the `customer` exec override that sets LD_PRELOAD and execs the stock binary.
- `build.sh`          — QNX-SDK build invocation (documented; not runnable on this host).

## Blockers before any build/deploy (see design Q5/Q6)

1. Pin the private Blue SDK addresses (`SDP_AddRecord`, `RF_*`, EIR-add) for this exact hash by disassembly.
2. Confirm `OSAPI::s_singleton_mutex` is the lock stock RF_/SDP_ callers hold.
3. Add the "iap2 over AF_LOCAL" transport to `wcard_v2`.
4. Donor/bench unit + rehearsed rollback per `risks/MHI2_BRICK_RISK_MITIGATION.md`. Rollback = this
   project's `uninstall.sh` (pmlink-del of the PhoneCustomer overlays + marker removal + `slay -f
   btstack`, so the launcher respawns the stock binary) and, as the unit's own safety net, the STOCK
   `/eso/bin/reset_bt.sh` that the connectivity_launcher runs from its `onFailure` hook (FACT-ARTIFACT,
   see the RE note) — plus an ignition cycle, which clears every RAM overlay unconditionally. There is
   no project-supplied `reset_bt.sh`; do not create one at that path (it would shadow the stock hook).
   Never the daily-driver head unit until proven on the bench.
