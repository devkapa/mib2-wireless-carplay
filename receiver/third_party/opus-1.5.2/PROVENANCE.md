# Xiph libopus 1.5.2 (vendored for D-082, receiver 2.23)

- **What:** the reference Opus codec library, fixed-point build, used only to DECODE Opus streams from the phone
  (Siri, alerts, navigation prompts, telephony). The CELT and SILK sources (common to encoder and decoder, as upstream
  lists them) and the decoder API (`src/opus.c`, `src/opus_decoder.c`, `src/extensions.c`) are copied; the encoder API,
  multistream, projection, repacketizer and the float-only analysis are not.
- **Why:** every working wireless receiver offers Opus on the voice/alert outputs (MIB3 P33000P tsd.sal.app, LIVI
  3fb5210f info.rs, DiPlay AirPlayInfoPlist.kt); we never did, and no audio stream ever arrived. See
  `src/opusdec_wcar.h` and `research/notes/2026-10-22_WCAR_TRIAL34_INGEST.md`.
- **Source:** https://github.com/xiph/opus tag `v1.5.2` (commit `ddbe48383984d56acd9e1ab6a090c54ca6b735a6`,
  2024-04-10), fetched 2026-10-22 with a shallow sparse clone of `celt silk src include` (owner approved the download).
  File lists from upstream `celt_sources.mk` (CELT_SOURCES), `silk_sources.mk` (SILK_SOURCES, SILK_SOURCES_FIXED) and
  `opus_sources.mk`. Per-file SHA-256: `UPSTREAM_SHA256.txt` (unchanged copies; no source patches).
- **Licence:** BSD-3-Clause style (`COPYING`), plus the royalty-free patent licences named there. Private research use.
- **Reviewed (2026-10-22):** codec code only; `silk/debug.c` has file output behind SILK_TIC_TOC / SILK_DEBUG, which
  this build leaves off. No network, no environment, no system calls.

## Build

- Defines: `OPUS_BUILD FIXED_POINT DISABLE_FLOAT_API VAR_ARRAYS` (no config.h, no CPU-specific code, no NEON).
- ARM (`build.sh`): the receiver's target flags (armv7-a, ARM mode, soft-float, `-fno-builtin`, `-mno-unaligned-access`),
  `-w`, freestanding shims in `compat/` (string.h, stdlib.h, stdio.h, math.h - declarations only; the fixed-point
  decoder uses no libm). Objects go into `out/libopus_dec.a`, so the link takes only what `opus_decoder_*` needs
  (~124 KB). 0 ldrd/strd; new imports `abs`, `__aeabi_idivmod` (unit libc).
- Host (`build_host.sh`): AddressSanitizer, `-w`.

## Tests

- `test/test_opus.c` (host): Apple's own Opus encoder (afconvert, `test/gen_opus_vectors.py` -> `test/opus_vectors.h`)
  of a 24 kHz 440 Hz tone decodes at 44 dB SNR, correct level; 480 samples per 20 ms packet; 960 at 48 kHz output;
  garbage fails cleanly under ASan.
- `test/arm_selftest.c` `m_opus` (on the unit, install gate): same vectors, integer checks.
- `test/loopback_media.py` step 7: sealed Opus packets on stream 101 through the real daemon.
