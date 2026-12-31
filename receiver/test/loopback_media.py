#!/usr/bin/env python3
"""loopback_media.py - media-mode loopback (Track B): a second wcard_v2 started with -X.

Checks (host build: the stock library is absent, so the OUTPUT plumbing is inert by
design; everything protocol-side must still work):
  1. GET /info advertises audioFormats per audioType (D-067) with only the stock PCM masks (mic 0x10, main out 0x8010)
     and nothing else (media note 9.5: no AAC/Opus decoder is then needed);
  2. the NTP timing responder answers on the SETUP timing port (80 d2 -> 80 d3 00 07 with
     the send-time echo at bytes 8..15 - the format pinned from the stock libairplay);
  3. the daemon's own timing client asks our fake phone timingPort and accepts our answer
     (the daemon log then shows a measured offset - checked by run_loopback.sh);
  4. after pair-verify, a screen stream in the CarPlay format (D-068: 128-byte headers, avcC config, sealed AVCC
     frames) and a sealed S16BE audio stream open with the DataStream keys and the content seam emits Annex-B AUs
     and PCM (host: the outputs refuse, the seam itself is exercised end to end).

The Conn/pairing helpers mirror test/loopback_client.py (kept separate: that
file executes its scenario at import time).
usage: loopback_media.py PORT PIN [PHONE_TIMING_PORT]"""
import hashlib, os, plistlib, socket, struct, sys, time
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives import serialization
RAW = serialization.Encoding.Raw; PUBF = serialization.PublicFormat.Raw
from cryptography.hazmat.primitives.kdf.hkdf import HKDF
from cryptography.hazmat.primitives import hashes

port = int(sys.argv[1]); pin = sys.argv[2].encode() if len(sys.argv) > 2 else b'3939'
timing_port = int(sys.argv[3]) if len(sys.argv) > 3 else 50123

def arctan_inv(x, p):
    one = 1 << p; term = one // x; s = term; x2 = x * x; n = 1; sign = -1
    while term:
        term //= x2; n += 2; s += sign * (term // n); sign = -sign
    return s
N = 2**3072 - 2**3008 - 1 + 2**64 * (((4 * (4 * arctan_inv(5, 3006) - arctan_inv(239, 3006))) >> 64) + 1690314)
g = 5
H = lambda *a: hashlib.sha512(b''.join(a)).digest()
pad = lambda x: x.to_bytes(384, 'big')
minb = lambda x: x.to_bytes(max(1, (x.bit_length() + 7) // 8), 'big')
hk = lambda ikm, s, i: HKDF(algorithm=hashes.SHA512(), length=32, salt=s, info=i).derive(ikm)

def tlv(*items):
    o = b''
    for t, v in items:
        while len(v) > 255:
            o += bytes([t, 255]) + v[:255]; v = v[255:]
        o += bytes([t, len(v)]) + v
    return o

def untlv(b):
    o = {}
    while b:
        t, l, b = b[0], b[1], b[2:]
        o.setdefault(t, b'')
        o[t] += b[:l]; b = b[l:]
    return o

class Conn:
    def __init__(self):
        self.s = socket.create_connection(('127.0.0.1', port), timeout=30); self.buf = b''
        self.enc = False; self.wr = self.rd = None; self.wc = self.rc = 0; self.cseq = 0
    def _read(self):
        d = self.s.recv(4096)
        if not d: raise EOFError('server closed the connection')
        return d
    def post(self, path, body):
        self.cseq += 1
        req = ('POST %s RTSP/1.0\r\nCSeq: %d\r\nContent-Length: %d\r\nContent-Type: application/octet-stream\r\n\r\n'
               % (path, self.cseq, len(body))).encode() + body
        if self.enc: self._send_enc(req)
        else: self.s.sendall(req)
        return self._recv_enc() if self.enc else self._recv_plain_response()
    def get(self, path):
        self.cseq += 1
        req = ('GET %s RTSP/1.0\r\nCSeq: %d\r\n\r\n' % (path, self.cseq)).encode()
        self._send_enc(req); return self._recv_enc()
    def rtsp(self, method, uri, body=b'', ctype='application/x-apple-binary-plist'):
        self.cseq += 1
        hdr = '%s %s RTSP/1.0\r\nCSeq: %d\r\n' % (method, uri, self.cseq)
        if body: hdr += 'Content-Type: %s\r\n' % ctype
        req = (hdr + 'Content-Length: %d\r\n\r\n' % len(body)).encode() + body
        self._send_enc(req); return self._recv_enc()
    def _send_enc(self, data):
        for i in range(0, len(data), 1024):
            c = data[i:i+1024]; al = struct.pack('<H', len(c))
            self.s.sendall(al + ChaCha20Poly1305(self.wr).encrypt(b'\0\0\0\0' + struct.pack('<Q', self.wc), c, al)); self.wc += 1
    def _recv_plain_response(self):
        while b'\r\n\r\n' not in self.buf: self.buf += self._read()
        head, _, rest = self.buf.partition(b'\r\n\r\n')
        cl = int([l.split(b':')[1] for l in head.split(b'\r\n') if l.lower().startswith(b'content-length')][0])
        while len(rest) < cl: rest += self._read()
        self.buf = rest[cl:]
        return head, rest[:cl]
    def _recv_enc(self):
        plain = b''
        while True:
            while len(self.buf) < 2: self.buf += self._read()
            n = struct.unpack('<H', self.buf[:2])[0]
            while len(self.buf) < n + 18: self.buf += self._read()
            fr, self.buf = self.buf[:n + 18], self.buf[n + 18:]
            plain += ChaCha20Poly1305(self.rd).decrypt(b'\0\0\0\0' + struct.pack('<Q', self.rc), fr[2:], fr[:2]); self.rc += 1
            if b'\r\n\r\n' in plain: break
        head, _, rest = plain.partition(b'\r\n\r\n')
        cl = [int(l.split(b':')[1]) for l in head.split(b'\r\n') if l.lower().startswith(b'content-length')]
        while cl and len(rest) < cl[0]:
            while len(self.buf) < 2: self.buf += self._read()
            n = struct.unpack('<H', self.buf[:2])[0]
            while len(self.buf) < n + 18: self.buf += self._read()
            fr, self.buf = self.buf[:n + 18], self.buf[n + 18:]
            rest += ChaCha20Poly1305(self.rd).decrypt(b'\0\0\0\0' + struct.pack('<Q', self.rc), fr[2:], fr[:2]); self.rc += 1
        return head, rest
    def start_encryption(self, shared):
        self.wr = hk(shared, b'Control-Salt', b'Control-Write-Encryption-Key')
        self.rd = hk(shared, b'Control-Salt', b'Control-Read-Encryption-Key')
        self.enc = True

# D-068: the stream keys come from the pair-verify secret, so this phone pairs and verifies like a real one
ctl_seed = os.urandom(32); ctl_sk = Ed25519PrivateKey.from_private_bytes(ctl_seed)
ctl_pk = ctl_sk.public_key().public_bytes(RAW, PUBF); ctl_id = b'LOOPBACK-' + os.urandom(8).hex().encode()

def pair_setup(c):
    t = time.time()
    _, b2 = c.post('/pair-setup', tlv((6, b'\x01'), (0, b'\x00')))
    m2 = untlv(b2); assert m2[6] == b'\x02', m2
    B = int.from_bytes(m2[3], 'big'); salt = m2[2]
    assert len(m2[3]) == 384 and len(salt) == 16
    I = b'Pair-Setup'; x = int.from_bytes(H(salt, H(I + b':' + pin)), 'big')
    k = int.from_bytes(H(pad(N), pad(g)), 'big') if False else int.from_bytes(H(N.to_bytes(384, 'big'), pad(g)), 'big')
    a = int.from_bytes(os.urandom(32), 'big'); A = pow(g, a, N)
    u = int.from_bytes(H(pad(A), pad(B)), 'big')
    S = pow((B - k * pow(g, x, N)) % N, a + u * x, N); K = H(minb(S))
    M1 = H(bytes(p ^ q for p, q in zip(H(N.to_bytes(384, 'big')), H(bytes([g])))), H(I), salt, pad(A), pad(B), K)
    _, b4 = c.post('/pair-setup', tlv((6, b'\x03'), (3, pad(A)), (4, M1)))
    m4 = untlv(b4); assert m4[6] == b'\x04' and 7 not in m4, ('M4', m4)
    assert m4[4] == H(pad(A), M1, K), 'server proof M2 mismatch'
    ek = hk(K, b'Pair-Setup-Encrypt-Salt', b'Pair-Setup-Encrypt-Info')
    cx = hk(K, b'Pair-Setup-Controller-Sign-Salt', b'Pair-Setup-Controller-Sign-Info')
    sub = tlv((1, ctl_id), (3, ctl_pk), (10, ctl_sk.sign(cx + ctl_id + ctl_pk)))
    _, b6 = c.post('/pair-setup', tlv((6, b'\x05'), (5, ChaCha20Poly1305(ek).encrypt(b'\0\0\0\0PS-Msg05', sub, None))))
    m6 = untlv(b6); assert m6[6] == b'\x06' and 7 not in m6, ('M6', m6)
    inner = untlv(ChaCha20Poly1305(ek).decrypt(b'\0\0\0\0PS-Msg06', m6[5], None))
    ax = hk(K, b'Pair-Setup-Accessory-Sign-Salt', b'Pair-Setup-Accessory-Sign-Info')
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
    Ed25519PublicKey.from_public_bytes(inner[3]).verify(inner[10], ax + inner[1] + inner[3])
    print('pair-setup OK in %.2fs, accessory id %s' % (time.time() - t, inner[1].decode()))
    return inner[1], inner[3]

def pair_verify(c, acc_id, acc_pk):
    t = time.time()
    e = X25519PrivateKey.generate(); epk = e.public_key().public_bytes(RAW, PUBF)
    _, b2 = c.post('/pair-verify', tlv((6, b'\x01'), (3, epk)))
    m2 = untlv(b2); assert m2[6] == b'\x02', m2
    shared = e.exchange(X25519PublicKey.from_public_bytes(m2[3]))
    vk = hk(shared, b'Pair-Verify-Encrypt-Salt', b'Pair-Verify-Encrypt-Info')
    inner = untlv(ChaCha20Poly1305(vk).decrypt(b'\0\0\0\0PV-Msg02', m2[5], None))
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
    assert inner[1] == acc_id
    Ed25519PublicKey.from_public_bytes(acc_pk).verify(inner[10], m2[3] + acc_id + epk)
    sub = tlv((1, ctl_id), (10, ctl_sk.sign(epk + ctl_id + m2[3])))
    _, b4 = c.post('/pair-verify', tlv((6, b'\x03'), (5, ChaCha20Poly1305(vk).encrypt(b'\0\0\0\0PV-Msg03', sub, None))))
    m4 = untlv(b4); assert m4[6] == b'\x04' and 7 not in m4, ('verify M4', m4)
    c.start_encryption(shared)
    c.shared = shared                              # D-068: the Events-* and DataStream-* keys hang off it
    print('pair-verify OK in %.2fs' % (time.time() - t))

c = Conn()
acc_id, acc_pk = pair_setup(c)
pair_verify(c, acc_id, acc_pk)

# 1. /info audioFormats: PCM-only
head, body = c.get('/info')
assert head.startswith(b'RTSP/1.0 200'), head
info = plistlib.loads(body)
af = info.get('audioFormats')
# D-067: one entry per stream type + audioType (LIVI shape), only the stock PCM masks (0x8010 out, 0x10 mic)
# D-080: LIVI's PCM masks without Opus/AAC (8/16/24/32/48 kHz; mono input)
# D-084: + Opus on the default/telephony/speechRecognition microphone inputs (compatibility stays PCM)
assert len(af) == 9 and all(f['audioOutputFormats'] in (0x4154, 0x8000, 0xC3FC, 0x800000, 0x7000C3FC, 0x70004154) and f.get('audioInputFormats', 0x4154) in (0x4154, 0x70004154) for f in af), af
afm = {(f['type'], f['audioType']): (f['audioOutputFormats'], f.get('audioInputFormats')) for f in af}
assert afm[(100, 'default')] == (0x7000C3FC, 0x70004154) and afm[(101, 'default')] == (0x7000C3FC, None) and afm[(100, 'media')] == (0x8000, None), afm
assert afm[(100, 'compatibility')] == (0xC3FC, 0x4154) and afm[(100, 'telephony')][1] == afm[(100, 'speechRecognition')][1] == 0x70004154, afm
assert len(info.get('audioLatencies')) == 9, info.get('audioLatencies')
assert afm[(102, 'media')] == (0x800000, None), afm   # D-081
print('/info audioFormats = 9 entries per audioType, LIVI masks (out 0xC3FC + Opus, mic 0x4154 + Opus, media 0x8000) + 102 AAC-LC 0x800000, 9 latencies OK')
exp = os.environ.get('WCAR_EXPECT_DISPLAY')
if exp:
    ew, eh, emw, emh = [int(v) for v in exp.split('x')]
    d0 = info['displays'][0]
    assert (d0['widthPixels'], d0['heightPixels']) == (ew, eh), d0
    assert (d0.get('widthPhysical'), d0.get('heightPhysical')) == (emw, emh), d0
    print('/info displays[0] = %dx%d px, %dx%d mm (stage-H2 geometry) OK' % (ew, eh, emw, emh))

# SETUP: event + timing ports; the phone's fake timing port is ours
setup1 = {'deviceID': 'AA:BB:CC:DD:EE:FF', 'name': 'Media Loopback', 'timingPort': timing_port}
head, body = c.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(setup1, fmt=plistlib.FMT_BINARY))
assert head.startswith(b'RTSP/1.0 200'), head
r1 = plistlib.loads(body)
assert r1['eventPort'] and r1['timingPort'], r1

# our fake phone timing socket: answer the daemon's client requests (offset +1.5 s)
phone_t = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
phone_t.bind(('127.0.0.1', timing_port))
phone_t.setblocking(False)

# 2. the responder: send a request, expect the 80 d3 answer with our send time echoed
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
u.settimeout(3)
t1_send = (int(time.time() + 2208988800) << 32) | 0x01234567
req = b'\x80\xd2\x00\x07' + b'\x00' * 20 + t1_send.to_bytes(8, 'big')
u.sendto(req, ('127.0.0.1', r1['timingPort']))
resp, _ = u.recvfrom(64)
assert len(resp) == 32 and resp[0:4] == b'\x80\xd3\x00\x07', resp.hex()
assert resp[8:16] == t1_send.to_bytes(8, 'big'), resp.hex()
print('timing responder answered 80 d3 00 07 with the send-time echo OK')

# 3. answer the daemon's client requests: +1.5 s offset, symmetric timestamps
deadline = time.time() + 8
answered = 0
while time.time() < deadline and answered < 2:
    time.sleep(0.2)
    try:
        pkt, addr = phone_t.recvfrom(64)
    except BlockingIOError:
        continue
    if len(pkt) == 32 and pkt[1] == 0xd2:
        dae_t1 = int.from_bytes(pkt[24:32], 'big')
        off = int(1.5 * 2**32)
        r = b'\x80\xd3\x00\x07' + b'\x00' * 4
        r += dae_t1.to_bytes(8, 'big') + (dae_t1 + off).to_bytes(8, 'big') * 2
        phone_t.sendto(r, addr)
        answered += 1
assert answered >= 1, 'the daemon never sent a timing request'
print('daemon timing client asked our fake phone port and got answers OK (%d)' % answered)

# 4. screen + audio in the CarPlay formats (D-068, cpstream.h): DataStream keys per streamConnectionID; screen
# messages with 128-byte headers (config avcC in the clear, AVCC frames sealed, counter 0..), audio RTP sealed with
# a trailing nonce and S16BE PCM. The seam must emit Annex-B AUs and PCM.
def ds_key(scid): return hk(c.shared, b'DataStream-Salt%d' % scid, b'DataStream-Output-Encryption-Key')
def nonce64(n): return b'\0\0\0\0' + struct.pack('<Q', n)
def scr_header(body_len, op, w=0.0, h=0.0):
    hd = bytearray(128); struct.pack_into('<I', hd, 0, body_len); hd[4] = op; struct.pack_into('<ff', hd, 16, w, h)
    return bytes(hd)
setup2 = {'streams': [{'type': 110, 'streamConnectionID': 77}, {'type': 100, 'audioType': 'media', 'audioFormat': 0x8000,
                       'streamConnectionID': 78}, {'type': 101, 'audioType': 'default', 'audioFormat': 0x10, 'streamConnectionID': 79}]}
head, body = c.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(setup2, fmt=plistlib.FMT_BINARY))
assert head.startswith(b'RTSP/1.0 200'), head
r2 = plistlib.loads(body); st = {d['type']: d for d in r2['streams']}
assert 110 in st and st[110]['dataPort'] and st[100]['dataPort'] and st[101]['dataPort'], r2
head, _ = c.rtsp('RECORD', 'rtsp://127.0.0.1/1'); assert head.startswith(b'RTSP/1.0 200'), head

scr = socket.create_connection(('127.0.0.1', st[110]['dataPort']))
sps, pps = bytes([0x67, 0x64, 0, 0x1f]) + b'\xa5' * 8, bytes([0x68, 0xeb, 0xe3])
avcc = bytes([1, 0x64, 0, 0x1f, 0xff, 0xe1]) + struct.pack('>H', len(sps)) + sps + bytes([1]) + struct.pack('>H', len(pps)) + pps
cfg = scr_header(len(avcc), 1, 1264.0, 640.0) + avcc
scr.sendall(cfg[:60]); time.sleep(0.05); scr.sendall(cfg[60:])
skey = ds_key(77)
for i, n in enumerate([b'\x65' + b'\xa5' * 60, b'\x41' + b'\xa5' * 27, b'\x41' + b'\xa5' * 27]):
    pt = struct.pack('>I', len(n)) + n
    hd = scr_header(len(pt) + 16, 0)
    scr.sendall(hd + ChaCha20Poly1305(skey).encrypt(nonce64(i), pt, hd))
    time.sleep(0.1)
akey = ds_key(78)
au = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
for seq in range(4):
    rtp = bytes([0x80, 0x60]) + struct.pack('>HII', 500 + seq, 480 * seq, 0x55667788)
    au.sendto(rtp + ChaCha20Poly1305(akey).encrypt(nonce64(seq), struct.pack('>4h', 1, -1, 2, -2) * 30, rtp[4:]) + struct.pack('<Q', seq),
              ('127.0.0.1', st[100]['dataPort']))
alt = ds_key(79)                                   # alt audio (101, 16 kHz mono): the second stock output
for seq in range(3):
    rtp = bytes([0x80, 0x60]) + struct.pack('>HII', 900 + seq, 320 * seq, 0x99aabbcc)
    au.sendto(rtp + ChaCha20Poly1305(alt).encrypt(nonce64(seq), struct.pack('>4h', 5, -5, 6, -6) * 20, rtp[4:]) + struct.pack('<Q', seq),
              ('127.0.0.1', st[101]['dataPort']))
time.sleep(0.3)
# 5. a call: the phone re-SETUPs main audio as telephony (16 kHz mono) and names its own dataPort for our microphone
#    (LIVI mic_plan); the daemon restarts that output with capture and sends sealed S16BE RTP to it (Input key)
mic_rx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); mic_rx.bind(('127.0.0.1', 0)); mic_rx.settimeout(4)
setup3 = {'streams': [{'type': 100, 'audioType': 'telephony', 'audioFormat': 0x10, 'streamConnectionID': 80,
                       'dataPort': mic_rx.getsockname()[1], 'framesPerPacket': 320}]}
head, body = c.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(setup3, fmt=plistlib.FMT_BINARY))
assert head.startswith(b'RTSP/1.0 200'), head
st3 = {d['type']: d for d in plistlib.loads(body)['streams']}
tel = ds_key(80)
for seq in range(3):
    rtp = bytes([0x80, 0x64]) + struct.pack('>HII', 2000 + seq, 320 * seq, 0x0badf00d)
    au2 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    au2.sendto(rtp + ChaCha20Poly1305(tel).encrypt(nonce64(seq), b'\x00\x01' * 320, rtp[4:]) + struct.pack('<Q', seq),
               ('127.0.0.1', st3[100]['dataPort']))
    au2.close()
    time.sleep(0.03)
mic_key = hk(c.shared, b'DataStream-Salt80', b'DataStream-Input-Encryption-Key')
pkts = []
try:
    while len(pkts) < 2:
        d, _ = mic_rx.recvfrom(4096)
        nonce = b'\0\0\0\0' + d[-8:]
        pt = ChaCha20Poly1305(mic_key).decrypt(nonce, d[12:-8], d[4:12])
        pkts.append((d[:12], pt, d[-8:]))
except socket.timeout:
    pass
mic_rx.close()
if os.environ.get('WCAR_HOST_FAKE_AUDIO') == '1':
    assert len(pkts) >= 2, 'no microphone uplink packets'
    h0, p0, n0 = pkts[0]; h1, p1, n1 = pkts[1]
    assert h0[0] == 0x80 and h0[1] == 100 and len(p0) == 640 and p0[0:2] == b'\x10\x00' and p0[2:4] == b'\x10\x01', (h0.hex(), p0[:8].hex())
    assert struct.unpack('>H', h1[2:4])[0] == struct.unpack('>H', h0[2:4])[0] + 1 and \
           struct.unpack('>I', h1[4:8])[0] == struct.unpack('>I', h0[4:8])[0] + 320 and n1 == struct.pack('<Q', struct.unpack('<Q', n0)[0] + 1)
    print('microphone uplink: %d sealed S16BE packets (320 samples, Input key) reached the phone dataPort' % len(pkts))
# 6. D-081: music as wireless CarPlay sends it - stream 102, AAC-LC 48 kHz stereo, one raw access unit per sealed RTP
#    packet (LIVI reframe_aac). The daemon decodes it (Helix) into the main output; /feedback then reports the stream.
import re
vec = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'aac_vectors.h')).read()
lens = [int(x) for x in re.search(r'AAC_VEC_LEN\[\] = \{([^}]*)\}', vec).group(1).split(',')]
blob = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', vec.split('AAC_VEC_DATA[] = {', 1)[1]))
assert sum(lens) == len(blob), (sum(lens), len(blob))
setup4 = {'streams': [{'type': 102, 'audioType': 'media', 'audioFormat': 0x800000, 'streamConnectionID': 81, 'audioLatencyMs': 300}]}
head, body = c.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(setup4, fmt=plistlib.FMT_BINARY))
assert head.startswith(b'RTSP/1.0 200'), head
st4 = {d['type']: d for d in plistlib.loads(body)['streams']}
assert st4[102]['dataPort'] and st4[102]['controlPort'] and st4[102]['streamConnectionID'] == 81, st4
mkey = ds_key(81)
au3 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
off = 0
for seq, ln in enumerate(lens[:12]):
    rtp = bytes([0x80, 0x66]) + struct.pack('>HII', 3000 + seq, 1024 * seq, 0x12345678)
    au3.sendto(rtp + ChaCha20Poly1305(mkey).encrypt(nonce64(seq), blob[off:off + ln], rtp[4:]) + struct.pack('<Q', seq),
               ('127.0.0.1', st4[102]['dataPort']))
    off += ln
    time.sleep(0.01)
au3.close()
time.sleep(0.4)
head, body = c.rtsp('POST', '/feedback', b'')
assert head.startswith(b'RTSP/1.0 200'), head
fb = plistlib.loads(body)
f102 = [s for s in fb['streams'] if s['type'] == 102]
assert f102 and f102[0]['sampleRate'] == 48000 and f102[0]['streamConnectionID'] == 81 and 'sampleTime' in f102[0], fb
print('stream 102: 12 sealed AAC-LC access units sent; /feedback reports type 102 at 48000 Hz, sampleTime %d' % f102[0]['sampleTime'])
# 7. D-082: a nav prompt as Opus 24 kHz on stream 101 (Apple-encoded packets from opus_vectors.h): libopus decodes it
#    into the alt output
ovec = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'opus_vectors.h')).read()
olens = [int(x) for x in re.search(r'OPUS_VEC_LEN\[\] = \{([^}]*)\}', ovec).group(1).split(',')]
oblob = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', ovec.split('OPUS_VEC_DATA[] = {', 1)[1]))
assert sum(olens) == len(oblob), (sum(olens), len(oblob))
setup5 = {'streams': [{'type': 101, 'audioType': 'default', 'audioFormat': 0x20000000, 'streamConnectionID': 82}]}
head, body = c.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(setup5, fmt=plistlib.FMT_BINARY))
assert head.startswith(b'RTSP/1.0 200'), head
st5 = {d['type']: d for d in plistlib.loads(body)['streams']}
okey = ds_key(82)
au4 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
off = 0
for seq, ln in enumerate(olens[:10]):
    rtp = bytes([0x80, 0x65]) + struct.pack('>HII', 4000 + seq, 480 * seq, 0x0a0b0c0d)
    au4.sendto(rtp + ChaCha20Poly1305(okey).encrypt(nonce64(seq), oblob[off:off + ln], rtp[4:]) + struct.pack('<Q', seq),
               ('127.0.0.1', st5[101]['dataPort']))
    off += ln
    time.sleep(0.01)
au4.close()
time.sleep(0.3)
print('stream 101: 10 sealed Opus packets sent (24 kHz)')
# 7b. D-133: an alert waits for the car's channel (the HMI's wcar_altopen.txt) and plays to its end
alt_dir = os.environ.get('WCAR_ALERT_DIR')
if alt_dir:
    def alt_status(): return re.search(r'^alt=(\d)$', open(alt_dir + '/status.txt').read(), re.M).group(1)
    def alt_say(v): open(alt_dir + '/wcar_altopen.txt', 'w').write(v)
    def alert(cid, answer, close):
        alt_say('0')
        s7 = {'streams': [{'type': 101, 'audioType': 'default', 'audioFormat': 0x20000000, 'streamConnectionID': cid}]}
        h, b = c.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(s7, fmt=plistlib.FMT_BINARY))
        assert h.startswith(b'RTSP/1.0 200'), h
        port7 = {d['type']: d for d in plistlib.loads(b)['streams']}[101]['dataPort']
        time.sleep(0.1); assert alt_status() == '1', 'alt=1 must be there before the first sound'
        k7 = ds_key(cid); u7 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); off7 = 0
        for q, ln7 in enumerate(olens[:10]):
            rtp7 = bytes([0x80, 0x65]) + struct.pack('>HII', 100 + q, 480 * q, 0x0a0b0c0d)
            u7.sendto(rtp7 + ChaCha20Poly1305(k7).encrypt(nonce64(q), oblob[off7:off7 + ln7], rtp7[4:]) + struct.pack('<Q', q), ('127.0.0.1', port7))
            off7 += ln7; time.sleep(0.02)
            if q == 6 and answer: alt_say('1')
        if close:
            h, b = c.rtsp('TEARDOWN', 'rtsp://127.0.0.1/1', plistlib.dumps({'streams': [{'type': 101}]}, fmt=plistlib.FMT_BINARY))
            assert h.startswith(b'RTSP/1.0 200'), h
        u7.close()
    time.sleep(1.2)
    alert(90, True, True); assert alt_status() == '1', 'the rest is still playing'
    time.sleep(0.6); assert alt_status() == '0', 'played: the channel may close'
    alert(91, False, True); time.sleep(2.2); assert alt_status() == '0'
    os.remove(alt_dir + '/wcar_altopen.txt')
    print('alerts: announced before the first sound, held for the channel, played to the end; without an answer after 1.5 s')
# 8. D-084: Siri as wireless CarPlay negotiates it with an Opus microphone offer - stream 100 speechRecognition, Opus
#    24 kHz (0x20000000) both ways, the phone's own dataPort for our microphone. The daemon must answer with CELT-only
#    Opus packets (TOC 0xD8 = config 27, SWB 20 ms, mono), 120 bytes each (48 kb/s CBR), RTP timestamp +480 per packet
mic2 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); mic2.bind(('127.0.0.1', 0)); mic2.settimeout(4)
setup6 = {'streams': [{'type': 100, 'audioType': 'speechRecognition', 'audioFormat': 0x20000000, 'streamConnectionID': 83,
                       'dataPort': mic2.getsockname()[1], 'framesPerPacket': 480}]}
head, body = c.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(setup6, fmt=plistlib.FMT_BINARY))
assert head.startswith(b'RTSP/1.0 200'), head
st6 = {d['type']: d for d in plistlib.loads(body)['streams']}
skey = ds_key(83)
au5 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
off = 0
for seq, ln in enumerate(olens[:6]):
    rtp = bytes([0x80, 0x64]) + struct.pack('>HII', 5000 + seq, 480 * seq, 0x05050505)
    au5.sendto(rtp + ChaCha20Poly1305(skey).encrypt(nonce64(seq), oblob[off:off + ln], rtp[4:]) + struct.pack('<Q', seq),
               ('127.0.0.1', st6[100]['dataPort']))
    off += ln
    time.sleep(0.03)
au5.close()
smic = hk(c.shared, b'DataStream-Salt83', b'DataStream-Input-Encryption-Key')
opk = []
try:
    while len(opk) < 3:
        d, _ = mic2.recvfrom(4096)
        pt = ChaCha20Poly1305(smic).decrypt(b'\0\0\0\0' + d[-8:], d[12:-8], d[4:12])
        opk.append((d[:12], pt))
    # D-130: the car's microphone delivers 16 kHz; as 24 kHz that must still be 50 packets a second, also while the phone sends nothing
    t0 = time.time()
    while time.time() - t0 < 0.5: mic2.recvfrom(4096)      # what queued up while the packets above were sent
    t0 = time.time(); more = 0; gap = 0; tl = t0
    while time.time() - t0 < 1.5:
        mic2.recvfrom(4096); more += 1; gap = max(gap, time.time() - tl); tl = time.time()
except socket.timeout:
    pass
mic2.close()
if os.environ.get('WCAR_HOST_FAKE_AUDIO') == '1':
    assert len(opk) >= 3, 'no Opus microphone uplink packets'
    for (h, p) in opk:
        assert h[0] == 0x80 and h[1] == 100 and p[0] == 0xD8 and len(p) == 120, (h.hex(), p[:4].hex(), len(p))
    assert 70 <= more <= 80 and gap < 0.2, ('microphone packets in 1.5 s', more, 'largest gap', gap)
    ts = [struct.unpack('>I', h[4:8])[0] for h, _ in opk]
    sq = [struct.unpack('>H', h[2:4])[0] for h, _ in opk]
    assert ts[1] - ts[0] == 480 and ts[2] - ts[1] == 480 and sq[1] == sq[0] + 1 and sq[2] == sq[1] + 1, (ts, sq)
    print('microphone uplink as Opus: %d sealed CELT-only packets (TOC 0xD8, 120 bytes, +480 per packet, Input key)' % len(opk))
c.rtsp('TEARDOWN', 'rtsp://127.0.0.1/1')
scr.close(); au.close(); u.close(); phone_t.close(); c.s.close()
print('media loopback PASS (screen AUs + audio PCM + timing offset: verified via the daemon log)')
