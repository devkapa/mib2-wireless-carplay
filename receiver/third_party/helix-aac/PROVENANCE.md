# Helix fixed-point AAC decoder (vendored for D-081, receiver 2.22)

- **What:** the RealNetworks Helix DNA fixed-point HE-AAC decoder (Jon Recker / Ken Cooke, 2005), AAC-LC subset only
  (the SBR files are not copied and SBR is compiled out).
- **Why:** CarPlay stream 102 carries music as AAC-LC (one raw access unit per RTP packet). The stock K4525
  libairplay has no AAC decoder (`AudioConverterNew_compat` 0x3ab90 returns kUnsupportedErr). See
  `src/aacdec_wcar.h` and `research/notes/2026-10-22_WCAR_TRIAL33_INGEST.md`.
- **Source:** https://github.com/earlephilhower/ESP8266Audio, directory `src/libhelix-aac`, commit
  `e1f2a1a34aa460f5cca7a60b69d9a350fd099938` (2026-10-07), fetched 2026-10-22 with a sparse clone. Per-file SHA-256
  of the upstream copies: `UPSTREAM_SHA256.txt` (taken before the patches below).
- **Licence:** RealNetworks Public Source License (RPSL) or RealNetworks Community Source License (RCSL); the licence
  block in every file is kept unchanged. The RPSL and RCSL texts are in this directory.
- **Reviewed (2026-10-22):** plain C decoder code. No I/O, no system calls, no network; libc use = malloc, free, memset
  (plus abs). `printf`/`fabs` appear only in disabled table-generator code. The Arduino/ESP8266 specifics are
  `PROGMEM`/`pgm_read_*` (ESP8266 only) and the Arduino headers.

## Local patches (all marked `wcar patch`)

1. `aaccommon.h`: no `<Arduino.h>` / `<pgmspace.h>`; `PROGMEM` defined empty; no `AAC_ENABLE_SBR`; no
   `#pragma GCC optimize`.
2. `assembly.h`: `WCAR_HELIX_PORTABLE` selects the portable C block (64-bit multiply; clang emits smull/smlal on
   ARMv7). The fork disables its ARM inline-asm block, and arm64 hosts had no block.
3. `aacdec.h`: `WCAR_HELIX_PORTABLE` accepted as a platform.
4. `buffers.c`: `<stdlib.h>` with `WCAR_HELIX_PORTABLE` (not the missing `hlxclib/stdlib.h`).

`compat/stdlib.h` and `compat/string.h` are freestanding shims used only by the ARM cross build (route C has no libc
headers); every symbol resolves against the unit's libc.so.3 (strict link).

## Build flags

- ARM (`build.sh`): the receiver's target flags (armv7-a, ARM mode, soft-float, `-fno-builtin`,
  `-mno-unaligned-access`), `-w`, `-DWCAR_HELIX_PORTABLE`. Objects: 0 ldrd/strd; new imports only `malloc`,
  `__aeabi_uidiv`.
- Host (`build_host.sh`): AddressSanitizer, `-w` (upstream fixed-point code shifts negative values, which UBSan flags
  by design).

## Tests

- `test/test_aac.c` (host): the afconvert AAC-LC vectors (`test/aac_vectors.h`, `test/gen_aac_vectors.py`) decode to
  the source tone at 35-40 dB SNR, correct level and channel order; garbage input fails cleanly under ASan.
- `test/arm_selftest.c` `m_aac` (on the unit, install gate): the same vectors, integer checks (zero crossings, peak).
- `test/loopback_media.py` step 6: sealed stream-102 packets through the real daemon.
