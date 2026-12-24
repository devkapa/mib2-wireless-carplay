#!/usr/bin/env python3
"""D-084: decode our CELT-only Opus microphone packets with Apple's own Opus decoder (macOS afconvert).

The phone decodes our uplink with Apple's decoder, not libopus, so this is the independent check (run on macOS):
  WCAR_OPUSENC_DUMP=<dir> out-host/test_opusenc   # writes <dir>/opusenc_<rate>.bin
  python3 -I test/check_opusenc_apple.py <dir>
For each rate the packets go into a CAF (desc / kuki / pakt / data). The magic cookie comes from an afconvert-encoded
reference CAF of the same rate made here. afconvert decodes the CAF to 16-bit WAV, and a single-tone fit must explain
the middle 0.5 s to > 20 dB SNR at the test's tone (440 Hz at 16/24 kHz, 1 kHz at 48 kHz), -6 dBFS +- 2 dB.
"""
import math, os, struct, subprocess, sys, tempfile, wave

TONE = {16000: 440.0, 24000: 440.0, 48000: 1000.0}


def chunks(b):
    i, out = 8, {}
    while i + 12 <= len(b):
        t, sz = b[i:i + 4], struct.unpack(">q", b[i + 4:i + 12])[0]
        if sz < 0:
            sz = len(b) - i - 12
        out[t] = b[i + 12:i + 12 + sz]
        i += 12 + sz
    return out


def chunk(t, body):
    return t + struct.pack(">q", len(body)) + body


def vlq(n):
    out = [n & 0x7F]
    n >>= 7
    while n:
        out.append(0x80 | (n & 0x7F))
        n >>= 7
    return bytes(reversed(out))


def tone_fit(x, f, rate):
    ss = cc = sc = xs = xc = xx = 0.0
    for i, v in enumerate(x):
        t = 2 * math.pi * f * i / rate
        s, c = math.sin(t), math.cos(t)
        ss += s * s; cc += c * c; sc += s * c; xs += v * s; xc += v * c; xx += v * v
    det = ss * cc - sc * sc
    a, b = (xs * cc - xc * sc) / det, (xc * ss - xs * sc) / det
    fit = a * xs + b * xc
    return math.hypot(a, b), 10 * math.log10(fit / max(xx - fit, 1e-9))


def main(dumpdir):
    tmp = tempfile.mkdtemp()
    ok = True
    for rate, f in TONE.items():
        pk, raw = [], open(os.path.join(dumpdir, "opusenc_%d.bin" % rate), "rb").read()
        j = 0
        while j + 2 <= len(raw):
            n = (raw[j] << 8) | raw[j + 1]
            pk.append(raw[j + 2:j + 2 + n])
            j += 2 + n
        ref_wav, ref_caf = os.path.join(tmp, "ref%d.wav" % rate), os.path.join(tmp, "ref%d.caf" % rate)
        with wave.open(ref_wav, "wb") as w:
            w.setnchannels(1); w.setsampwidth(2); w.setframerate(rate)
            w.writeframes(b"\0\0" * (rate // 10))
        subprocess.run(["afconvert", "-f", "caff", "-d", "opus", "-b", "32000", ref_wav, ref_caf], check=True)
        kuki = chunks(open(ref_caf, "rb").read())[b"kuki"]
        fpp = rate // 50
        desc = struct.pack(">d4sIIIII", float(rate), b"opus", 0, 0, fpp, 1, 0)
        pakt = struct.pack(">qqii", len(pk), len(pk) * fpp, 0, 0) + b"".join(vlq(len(p)) for p in pk)
        data = b"\0\0\0\0" + b"".join(pk)
        caf = os.path.join(tmp, "ours%d.caf" % rate)
        open(caf, "wb").write(b"caff\x00\x01\x00\x00" + chunk(b"desc", desc) + chunk(b"kuki", kuki) +
                              chunk(b"pakt", pakt) + chunk(b"data", data))
        out_wav = os.path.join(tmp, "ours%d.wav" % rate)
        subprocess.run(["afconvert", "-f", "WAVE", "-d", "LEI16", caf, out_wav], check=True)
        with wave.open(out_wav, "rb") as w:
            sr, frames = w.getframerate(), w.readframes(w.getnframes())
        x = struct.unpack("<%dh" % (len(frames) // 2), frames)
        mid = x[rate // 5:rate // 5 + rate // 2]
        amp, snr = tone_fit(mid, f, sr)
        db = 20 * math.log10(max(amp, 1e-9) / (32767 * 0.5))
        good = sr == rate and len(x) >= rate * 9 // 10 and snr > 20 and abs(db) < 2
        ok &= good
        print("%s Apple decoder, %d Hz: %d packets of %d bytes (TOC 0x%02x) -> %d samples at %d Hz, %.0f Hz tone %.1f dB SNR, %+.1f dB"
              % ("PASS" if good else "FAIL", rate, len(pk), len(pk[0]), pk[0][0], len(x), sr, f, snr, db))
    print("ALL PASS" if ok else "FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
