#!/usr/bin/env python3
"""Live loopback check: a python HAP-style controller (independent of the C code,
random keys each run) talks to the real wcard_v2 host build over a real TCP
socket. pair-setup M1-M6 and pair-verify M1-M4 all run on ONE connection, then
encrypted requests follow on that same connection; finally a second connection
re-verifies using the controller key the daemon persisted.
usage: loopback_client.py PORT PIN"""
import hashlib, os, plistlib, socket, struct, sys, time
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.kdf.hkdf import HKDF
from cryptography.hazmat.primitives import hashes, serialization
RAW = serialization.Encoding.Raw; PUBF = serialization.PublicFormat.Raw

port = int(sys.argv[1]); pin = sys.argv[2].encode()
import os as _os
HOST = _os.environ.get('LOOPBACK_HOST', '127.0.0.1')     # '::1' = the IPv6 path (D-060)

# D-064: the fake phone's NTP timing server on the timingPort it names in SETUP. Like the real iPhone in trial 20
# it never sends a request itself: the daemon must find it from the control connection and ask first.
import threading as _threading
TIMING_PORT = 50123
timing_answered = [0]
def _timing_server():
    fam = socket.AF_INET6 if ':' in HOST else socket.AF_INET
    t = socket.socket(fam, socket.SOCK_DGRAM)
    t.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    t.bind((HOST, TIMING_PORT))
    t.settimeout(0.2)
    def run():
        while True:
            try:
                pkt, addr = t.recvfrom(64)
            except socket.timeout:
                continue
            except OSError:
                return
            if len(pkt) == 32 and pkt[1] == 0xd2:
                now = ((int(time.time()) + 2208988800) << 32) | int((time.time() % 1) * 2**32)
                t.sendto(b'\x80\xd3\x00\x07' + b'\x00' * 4 + pkt[24:32] + now.to_bytes(8, 'big') * 2, addr)
                timing_answered[0] += 1
    _threading.Thread(target=run, daemon=True).start()
_timing_server()
UFAM = socket.AF_INET6 if ':' in HOST else socket.AF_INET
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
        if not v: o += bytes([t, 0]); continue
        for i in range(0, len(v), 255): c = v[i:i+255]; o += bytes([t, len(c)]) + c
    return o
def untlv(b):
    d = {}; i = 0; last = None
    while i < len(b):
        t, l = b[i], b[i+1]; v = b[i+2:i+2+l]; i += 2 + l
        if t in d and last == t: d[t] += v
        elif t not in d: d[t] = v
        last = t
    return d

class Conn:
    def __init__(self):
        self.s = socket.create_connection((HOST, port), timeout=30); self.buf = b''
        self.enc = False; self.wr = self.rd = None; self.wc = self.rc = 0; self.cseq = 0
    def _recv_plain_response(self):
        while b'\r\n\r\n' not in self.buf: self.buf += self._read()
        head, _, rest = self.buf.partition(b'\r\n\r\n')
        cl = int([l.split(b':')[1] for l in head.split(b'\r\n') if l.lower().startswith(b'content-length')][0])
        while len(rest) < cl: rest += self._read()
        self.buf = rest[cl:]
        return head, rest[:cl]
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
        """shared = X25519 secret (pair-verify) or SRP K (transient pair-setup)"""
        self.wr = hk(shared, b'Control-Salt', b'Control-Write-Encryption-Key')   # controller -> accessory
        self.rd = hk(shared, b'Control-Salt', b'Control-Read-Encryption-Key')    # accessory -> controller
        self.enc = True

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

c1 = Conn()
acc_id, acc_pk = pair_setup(c1)
pair_verify(c1, acc_id, acc_pk)                  # SAME socket as pair-setup
def check_info(head, body):
    assert head.startswith(b'RTSP/1.0 200'), head
    if os.environ.get('LOOPBACK_DUMP_INFO'):  # D-084: keep the raw /info to diff two receiver versions
        open(os.environ['LOOPBACK_DUMP_INFO'], 'wb').write(body)
    info = plistlib.loads(body)               # independent bplist parser (python) checks our writer
    assert info['deviceID'] == '02:00:5E:00:B3:01', info
    assert info['model'] == 'AirPlayGeneric1,1' and 'pk' not in info and info['displays'][0]['maxFPS'] == 30, info   # D-083: no pk (LIVI)
    # D-083: the Server header names the srcvers the session announces (was a fixed AirTunes/320.17.3)
    assert b'\r\nServer: AirTunes/' + info['sourceVersion'].encode() + b'\r\n' in head, head
    # D-065: stock-shaped /info - physical size always (0.177 mm/px default without HMI geometry), stock audio masks,
    # the unit's HID identity
    d0 = info['displays'][0]
    assert (d0['widthPhysical'], d0['heightPhysical']) == ((d0['widthPixels'] * 177 + 500) // 1000, (d0['heightPixels'] * 177 + 500) // 1000), d0
    # D-067: LIVI shape - one entry per type + audioType, stock PCM masks
    af = {(f['type'], f['audioType']): (f['audioOutputFormats'], f.get('audioInputFormats')) for f in info['audioFormats']}
    # D-080: LIVI's PCM masks (no Opus/AAC) and its full latency set
    # D-082: Opus (0x70000000) on the voice/alert outputs, media PCM only; D-084: and on the default/telephony/speech inputs
    assert af[(100, 'default')] == (0x7000C3FC, 0x70004154) and af[(101, 'default')] == (0x7000C3FC, None) and af[(100, 'telephony')] == (0x70004154, 0x70004154) and af[(100, 'speechRecognition')] == (0x70004154, 0x70004154) and af[(100, 'compatibility')] == (0xC3FC, 0x4154) and af[(100, 'media')] == (0x8000, None), af
    assert af[(102, 'media')] == (0x800000, None), af      # D-081: AAC-LC 48 kHz main audio (wireless music)
    lt = {(l['type'], l.get('audioType')) for l in info['audioLatencies']}
    assert lt == {(100, None), (100, 'default'), (100, 'media'), (100, 'telephony'), (100, 'speechRecognition'), (100, 'alert'), (101, None), (101, 'default'), (102, 'default')}, lt
    # D-083: LIVI's latency values (all 0) and key set (none of macAddress/pi/pk/firmwareRevision/hardwareRevision/nightMode/limitedUI/txtAirPlay)
    assert all(l['inputLatencyMicros'] == 0 and l['outputLatencyMicros'] == 0 for l in info['audioLatencies']), info['audioLatencies']
    assert not {'macAddress', 'pi', 'pk', 'firmwareRevision', 'hardwareRevision', 'nightMode', 'limitedUI', 'txtAirPlay'} & set(info), sorted(info)
    assert info['features'] == 0x615653AEE2 and info['statusFlags'] == 4 and info['sourceVersion'] == '950.7.1', info
    md = info['modes']
    assert [r['resourceID'] for r in md['resources']] == [1, 2] and md['appStates'][1]['speechMode'] == -1.0, md
    assert d0['type'] == 110 and len(d0['viewAreas']) == 1 and info['extendedFeatures'] == ['vocoderInfo', 'enhancedRequestCarUI'], d0
    assert all(h['hidVendorID'] == 0x1A96 and h['hidProductID'] == 0x201A and h['hidCountryCode'] == 9 for h in info.get('hidDevices', [])), info.get('hidDevices')
    # D-068: LIVI's device set (touch, media, knob, telephony), all linked to the display; touch range = the display
    hd = info['hidDevices']
    assert len(hd) == 4 and all(h['displayUUID'] == d0['uuid'] for h in hd) and len({h['uuid'] for h in hd}) == 4, hd
    t = [h for h in hd if h['name'] == 'wcar touchscreen'][0]['hidDescriptor']
    assert len(t) == 109 and t[6 + 33] | (t[6 + 34] << 8) == d0['widthPixels'] and t[6 + 44] | (t[6 + 45] << 8) == d0['heightPixels'], t.hex()
    # D-066: MIB3-shaped keys
    # D-081: LIVI's keepalive flags (false/false) by default; the SETUP still answers keepAlivePort when asked
    assert info['keepAliveLowPower'] is False and info['keepAliveSendStatsAsBody'] is False, info
    assert d0['features'] == 0xA, d0
    assert info.get('bluetoothIDs') == ['02:00:5E:00:B2:FF'], info.get('bluetoothIDs')
    # D-073: the OEM app tile (LIVI keys): label + the icon file's exact bytes and its IHDR size
    oem = os.environ.get('LOOPBACK_OEM_PNG')
    if oem:
        png = open(oem, 'rb').read()
        assert info['oemIconVisible'] is True and info['oemIconLabel'] == 'Volkswagen', info.get('oemIconLabel')
        # D-074: the stock form - the PNG itself under the legacy key, no oemIcons array
        assert info['oemIcon'] == png and 'oemIcons' not in info, sorted(info.keys())
    else:
        assert 'oemIconLabel' not in info and 'oemIcons' not in info and 'oemIcon' not in info, info
    return info
for i in range(3):
    head, body = c1.get('/info')
    check_info(head, body)
    assert ('CSeq: %d' % c1.cseq).encode() in head
print('encrypted GET /info on the original connection OK (3 round trips, plist checked by plistlib)')
big = c1.post('/pair-pin-start', b'')            # 200 with empty body, still alive
assert big[0].startswith(b'RTSP/1.0 200')
c1.s.close()

c2 = Conn()                                      # new connection, already-paired controller
pair_verify(c2, acc_id, acc_pk)
head, body = c2.get('/info'); check_info(head, body)
head, _ = c2.rtsp('FOO', '/bar'); assert head.startswith(b'RTSP/1.0 501'), head
c2.s.close()

# D-062: a pair-verified session (the paired phone coming back, as on the car in trial 19) records the phone
# name for the App-Connect list; a second verified session with the same name must not rewrite the SD record
for _ in range(2):
    cv = Conn()
    pair_verify(cv, acc_id, acc_pk)
    sv = {'deviceID': 'AA:BB:CC:DD:EE:FF', 'name': 'Loopback iPhone', 'model': 'iPhone15,2', 'timingPort': TIMING_PORT}
    head, body = cv.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(sv, fmt=plistlib.FMT_BINARY))
    assert head.startswith(b'RTSP/1.0 200'), head
    cv.s.close()
print('verified SETUP x2 OK (phone record path)')

# ---- v2.1: transient pair-setup (Flags 0x10) then a full session on the same socket
def pair_setup_transient(c):
    _, b2 = c.post('/pair-setup', tlv((6, b'\x01'), (0, b'\x00'), (0x13, b'\x10')))
    m2 = untlv(b2); assert m2[6] == b'\x02', m2
    B = int.from_bytes(m2[3], 'big'); salt = m2[2]
    I = b'Pair-Setup'; x = int.from_bytes(H(salt, H(I + b':' + pin)), 'big')
    k = int.from_bytes(H(N.to_bytes(384, 'big'), pad(g)), 'big')
    while True:                                   # also exercise the short-A path now and then
        a = int.from_bytes(os.urandom(32), 'big'); A = pow(g, a, N)
        if os.environ.get('SHORT_A') != '1' or A < 256 ** 383: break
    u = int.from_bytes(H(pad(A), pad(B)), 'big')
    S = pow((B - k * pow(g, x, N)) % N, a + u * x, N); K = H(minb(S))
    M1 = H(bytes(p ^ q for p, q in zip(H(N.to_bytes(384, 'big')), H(bytes([g])))), H(I), salt, pad(A), pad(B), K)
    _, b4 = c.post('/pair-setup', tlv((6, b'\x03'), (3, minb(A)), (4, M1)))     # minimal-length A on purpose
    m4 = untlv(b4); assert m4[6] == b'\x04' and 7 not in m4, ('transient M4', m4)
    assert m4[4] == H(pad(A), M1, K)
    c.start_encryption(K)
    print('transient pair-setup OK (A sent as %d bytes)' % len(minb(A)))

pin = b'3939' if len(sys.argv) < 3 else sys.argv[2].encode()
c4 = Conn()
pair_setup_transient(c4)
head, body = c4.get('/info'); check_info(head, body)
setup1 = {'deviceID': 'AA:BB:CC:DD:EE:FF', 'name': 'Loopback iPhone', 'model': 'iPhone15,2', 'osBuildVersion': '22A3354', 'keepAliveLowPower': True,
          'sourceVersion': '860.7.1', 'timingPort': TIMING_PORT, 'sessionUUID': 'loop'}
head, body = c4.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(setup1, fmt=plistlib.FMT_BINARY))
assert head.startswith(b'RTSP/1.0 200'), head
r1 = plistlib.loads(body); assert r1['eventPort'] and r1['timingPort'], r1
IAP_SOCK = os.environ.get('LOOPBACK_IAP')     # D-071: the daemon runs with -Y <engine socket>
assert r1.get('enabledFeatures') == (['iAPChannel', 'viewAreas'] if IAP_SOCK else ['viewAreas']), r1   # D-067 / D-071
# D-066: keepAliveLowPower requested -> keepAlivePort answered; a keepalive datagram reaches it
assert r1.get('keepAlivePort'), ('no keepAlivePort', r1)
ka = socket.socket(socket.AF_INET6 if ':' in HOST else socket.AF_INET, socket.SOCK_DGRAM)
ka.sendto(b'\x00' * 8, (HOST, r1['keepAlivePort']))
ka.close()
print('keepAlivePort %d answered and fed' % r1['keepAlivePort'])
# transient pairing has no pair-verify secret: streams are accepted but stay counted-only (LIVI refuses them)
setup2t = {'streams': [{'type': 110, 'streamConnectionID': 99}]}
head, body = c4.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(setup2t, fmt=plistlib.FMT_BINARY))
assert head.startswith(b'RTSP/1.0 200'), head
head, _ = c4.rtsp('TEARDOWN', 'rtsp://127.0.0.1/1'); assert head.startswith(b'RTSP/1.0 200'), head
c4.s.close()

# ---- D-068: a pair-verified session with the CarPlay stream formats (cpstream.h; LIVI 3fb5210f)
def ds_key(shared, scid, info=b'DataStream-Output-Encryption-Key'):
    return hk(shared, b'DataStream-Salt%d' % scid, info)
def ev_keys(shared):                               # phone side: writes with Events-Read, reads with Events-Write
    return hk(shared, b'Events-Salt', b'Events-Read-Encryption-Key'), hk(shared, b'Events-Salt', b'Events-Write-Encryption-Key')
def nonce64(n): return b'\0\0\0\0' + struct.pack('<Q', n)
def scr_header(body_len, op, w=0.0, h=0.0):
    hd = bytearray(128); struct.pack_into('<I', hd, 0, body_len); hd[4] = op; struct.pack_into('<ff', hd, 16, w, h)
    return bytes(hd)
c5 = Conn()
pair_verify(c5, acc_id, acc_pk)
head, body = c5.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(setup1, fmt=plistlib.FMT_BINARY))
assert head.startswith(b'RTSP/1.0 200'), head
r1 = plistlib.loads(body)
SCID_SCR, SCID_AUD = 0xF00DCAFE12345678, 0xC0FFEE0000000001   # >= 2^63: CF/plistlib send 16-byte ints
IAP_UUID = 'E9459FD0-BCAD-4C45-820F-1E72447EF2F2'
IAP_SEED = -5224677890603303958                                  # salt text = the unsigned 64-bit value (LIVI id_text)
IAP_SALT = b'DataStream-Salt%d' % (IAP_SEED & 0xFFFFFFFFFFFFFFFF)
setup2 = {'streams': [{'type': 110, 'streamConnectionID': SCID_SCR}, {'type': 100, 'audioType': 'media', 'audioFormat': 0x8000, 'spf': 480,
                       'streamConnectionID': SCID_AUD},
                      # D-073: the trial-27 shape - the kind is in clientTypeUUID, the seed a negative 8-byte int
                      {'type': 130, 'controlType': 2, 'channelID': '02:00:5E:00:B3:01-RCS-3', 'seed': IAP_SEED,
                       'clientUUID': '00000000-5555-4666-8777-888888888888', 'clientTypeUUID': IAP_UUID,
                       'wantsDedicatedSocket': True, 'sendMessageAsIs': True},
                      {'type': 130, 'clientTypeUUID': '00000000-0000-0000-0000-000000000000'}]}
head, body = c5.rtsp('SETUP', 'rtsp://127.0.0.1/1', plistlib.dumps(setup2, fmt=plistlib.FMT_BINARY))
r2 = plistlib.loads(body); st = {d['type']: d for d in r2['streams']}
assert set(st) == ({110, 100, 130} if IAP_SOCK else {110, 100}) and st[100]['dataPort'] and st[100]['controlPort'] and st[110]['dataPort'], r2
assert st[100]['streamConnectionID'] == SCID_AUD and 'streamConnectionID' not in st[110], r2
head, _ = c5.rtsp('RECORD', 'rtsp://127.0.0.1/1'); assert head.startswith(b'RTSP/1.0 200'), head
assert b'Audio-Latency' not in head, head   # D-083: plain 200, as LIVI and DiPlay
# D-074: the phone asks the car to drop Bluetooth (trial 27/28 shape); the address must reach the status file
head, _ = c5.rtsp('POST', '/command', plistlib.dumps({'type': 'disableBluetooth', 'params': {'deviceID': '02:00:5e:0e:1a:38'}},
                                                     fmt=plistlib.FMT_BINARY))
assert head.startswith(b'RTSP/1.0 200'), head
stp = os.environ.get('LOOPBACK_STATUS')
if stp:
    for _ in range(50):
        if 'cpbt=02:00:5e:0e:1a:38\n' in open(stp).read(): break
        time.sleep(0.05)
    assert 'cpbt=02:00:5e:0e:1a:38\n' in open(stp).read(), open(stp).read()
    print('disableBluetooth: status cpbt= carries the phone address for stage H')
bcp = os.environ.get('LOOPBACK_BTCLOSE')
if bcp:
    for _ in range(50):
        if os.path.exists(bcp): break
        time.sleep(0.05)
    assert os.path.exists(bcp), 'D-078: no iAP2 Bluetooth close request after disableBluetooth'
    print('disableBluetooth: close request for libbtiap written (D-078)')
# D-114: the shell's "Wi-Fi details sent" notice can arrive after the session is up; it must not take the session's stage back
bts = os.environ.get('LOOPBACK_BTSTAGE')
if bts and stp:
    with open(bts, 'w') as f: f.write('BT_WIFI\n')
    time.sleep(2.5)                                    # the daemon looks at the file once a second
    t = open(stp).read(); g = int(t.split('\nstage=')[1].split('\n')[0])
    assert g >= 7, 'D-114: a late BT_WIFI set the stage to %d while the session is up' % g
    print('late Bluetooth notice: stage %d kept' % g)
# event channel: one sealed request from the phone must come back as a sealed 200 with its CSeq
ev = socket.create_connection((HOST, r1['eventPort']))
ev_w, ev_r = ev_keys(c5.shared)
req = plistlib.dumps({'type': 'modesChanged', 'params': {'appStates': []}}, fmt=plistlib.FMT_BINARY)
msg = ('POST /command RTSP/1.0\r\nCSeq: 7\r\nContent-Type: application/x-apple-binary-plist\r\nContent-Length: %d\r\n\r\n' % len(req)).encode() + req
al = struct.pack('<H', len(msg))
ev.sendall(al[:1]); time.sleep(0.05)                # split mid-frame like TCP may
ev.sendall(al[1:] + ChaCha20Poly1305(ev_w).encrypt(nonce64(0), msg, al))
ev.settimeout(5); eb = b''
while len(eb) < 2 or len(eb) < 18 + struct.unpack('<H', eb[:2])[0]: eb += ev.recv(4096)
n = struct.unpack('<H', eb[:2])[0]
rep = ChaCha20Poly1305(ev_r).decrypt(nonce64(0), eb[2:18 + n], eb[:2])
assert rep.startswith(b'RTSP/1.0 200') and b'CSeq: 7' in rep, rep
print('event channel sealed both ways (Events-* keys): %r' % rep.split(b'\r\n')[0])
# D-068: an HMI touch (the input seam line stage H writes) reaches the phone as a sealed hidSendReport
inp = os.environ.get('LOOPBACK_INPUT')
rc, buf = 1, eb[18 + n:]                         # the phone's event-channel read state (reply 0 consumed)
def ev_next_cmd(want, timeout=5):
    global rc, buf
    deadline = time.time() + timeout
    while time.time() < deadline:
        while len(buf) >= 2 and len(buf) >= 18 + struct.unpack('<H', buf[:2])[0]:
            fl = struct.unpack('<H', buf[:2])[0]
            m = ChaCha20Poly1305(ev_r).decrypt(nonce64(rc), buf[2:18 + fl], buf[:2]); rc += 1; buf = buf[18 + fl:]
            cmdp = plistlib.loads(m.split(b'\r\n\r\n', 1)[1])
            if cmdp.get('type') == want: return cmdp
        ev.settimeout(max(0.05, deadline - time.time()))
        try: buf += ev.recv(4096)
        except socket.timeout: pass
    return None
if inp:
    with open(inp, 'w') as f: f.write('T 600 300 1\n')
    got = None
    got = ev_next_cmd('hidSendReport')
    assert got and len(got['hidReport']) == 12 and got['hidReport'][1] == 1, got
    x = got['hidReport'][2] | (got['hidReport'][3] << 8); y = got['hidReport'][4] | (got['hidReport'][5] << 8)
    assert (x, y) == (600, 300), (x, y)
    print('touch from the input seam -> sealed hidSendReport (%d,%d) on the event channel' % (x, y))
# D-073: the event stream - every point as a localhost datagram, forwarded at once and in order; two lines in one
# datagram, and a repeated identical point is still sent (no change-only filter)
udp_port = int(os.environ.get('LOOPBACK_UDP', '0'))
if udp_port:
    us = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    us.sendto(b'T 610 310 0 1 1000\nT 620 312 1 2 1008\n', ('127.0.0.1', udp_port))
    us.sendto(b'T 620 312 1 3 1016\n', ('127.0.0.1', udp_port))
    us.sendto(b'T 625 315 2 4 1020\n', ('127.0.0.1', udp_port))
    want = [(1, 610, 310), (1, 620, 312), (1, 620, 312), (0, 625, 315)]
    for tip, wx, wy in want:
        got = ev_next_cmd('hidSendReport')
        assert got and len(got['hidReport']) == 12, got
        r = got['hidReport']
        assert (r[1], r[2] | (r[3] << 8), r[4] | (r[5] << 8)) == (tip, wx, wy), (r, tip, wx, wy)
    print('touch event stream (UDP): 4 points -> 4 sealed hidSendReports in order, repeat kept, release last')
# D-079: the car's day/night from stage H -> setNightMode + ui/map appearance on the event channel
ngt = os.environ.get('LOOPBACK_NIGHT')
if ngt:
    with open(ngt, 'w') as f: f.write('night=1\n')
    got = ev_next_cmd('setNightMode')
    assert got and got['params']['nightMode'] is True, got
    for kind in ('uiAppearanceUpdate', 'mapAppearanceUpdate'):
        a = ev_next_cmd(kind)
        assert a and a['params']['appearanceMode'] == 1 and a['params']['appearanceSetting'] == 0 and len(a['params']['uuid']) == 36, a
    print('night mode: night=1 from stage H -> setNightMode + ui/map appearance (mode 1) on the event channel')
    with open(ngt, 'w') as f: f.write('night=0\n')
    got = ev_next_cmd('setNightMode')
    assert got and got['params']['nightMode'] is False, got
    for kind in ('uiAppearanceUpdate', 'mapAppearanceUpdate'):
        a = ev_next_cmd(kind); assert a and a['params']['appearanceMode'] == 0, a
    print('night mode: back to day -> setNightMode false + appearance mode 0')
# D-079: the car's navigation takes turn-by-turn -> changeModes appState 3 state true
nrq = os.environ.get('LOOPBACK_NAVREQ')
if nrq:
    with open(nrq, 'w') as f: f.write('tbt=1\nseq=1\n')
    got = ev_next_cmd('changeModes')
    a3 = got and got['params']['appStates'][0]
    assert a3 and a3['appStateID'] == 3 and a3['state'] is True and got['params']['reasonStr'], got
    print('navigation hand-over: tbt=1 from stage H -> changeModes {appStateID 3, state true}')
    with open(nrq, 'w') as f: f.write('tbt=-1\nseq=2\n')
    got = ev_next_cmd('changeModes')
    assert got and got['params']['appStates'][0]['state'] is False, got
    print('navigation hand-over: tbt=-1 -> changeModes {appStateID 3, state false} (turn-by-turn given back)')
# D-079: the phone guides (any navigation app): modesChanged turnByTurn entity 1 -> status nav=1 for stage H
if stp:
    mc = {'type': 'modesChanged', 'params': {'appStates': [{'appStateID': 3, 'entity': 1}, {'appStateID': 2, 'entity': 0},
          {'appStateID': 1, 'entity': 0, 'speechMode': 2}], 'resources': [{'resourceID': 1, 'entity': 1}, {'resourceID': 2, 'entity': '1'}]}}
    head, _ = c5.rtsp('POST', '/command', plistlib.dumps(mc, fmt=plistlib.FMT_BINARY)); assert head.startswith(b'RTSP/1.0 200'), head
    for _ in range(50):
        t = open(stp).read()
        if 'nav=1\n' in t: break
        time.sleep(0.05)
    t = open(stp).read()
    assert 'nav=1\n' in t and 'speech=2\n' in t and 'mscr=1\n' in t and 'maud=1\n' in t and 'call=0\n' in t, t
    print('modesChanged: phone owns turn-by-turn -> status nav=1 speech=2 mscr=1 maud=1 (string entity parsed)')
# D-089: the user picked another car source while the phone owns the main audio -> the stock take (changeModes main
# audio, take, userInitiated 500, constraints anytime 100); while the car owns it, a further request is not sent
arq = os.environ.get('LOOPBACK_AUDREQ')
if arq and stp:
    with open(arq, 'w') as f: f.write('take=1\nseq=1\n')
    got = ev_next_cmd('changeModes')
    rd = got and got['params']['resources'][0]
    assert rd and (rd['resourceID'], rd['transferType'], rd['transferPriority'], rd['takeConstraint'], rd['borrowConstraint'],
                   rd['unborrowConstraint']) == (2, 1, 500, 100, 100, 100) and got['params']['reasonStr'], got
    assert 'appStates' not in got['params'], got
    print('main audio take: take=1 from stage H -> changeModes {resourceID 2, take, priority 500, constraints 100}')
    mc = {'type': 'modesChanged', 'params': {'appStates': [], 'resources': [{'resourceID': 2, 'entity': 2}]}}
    head, _ = c5.rtsp('POST', '/command', plistlib.dumps(mc, fmt=plistlib.FMT_BINARY)); assert head.startswith(b'RTSP/1.0 200'), head
    for _ in range(50):
        if 'maud=2\n' in open(stp).read(): break
        time.sleep(0.05)
    assert 'maud=2\n' in open(stp).read()
    with open(arq, 'w') as f: f.write('take=1\nseq=2\n')
    assert ev_next_cmd('changeModes', timeout=1.5) is None
    print('main audio take: the car already owns it (maud=2) -> request #2 not sent')
    mc = {'type': 'modesChanged', 'params': {'appStates': [], 'resources': [{'resourceID': 2, 'entity': 1}]}}
    head, _ = c5.rtsp('POST', '/command', plistlib.dumps(mc, fmt=plistlib.FMT_BINARY)); assert head.startswith(b'RTSP/1.0 200'), head
    for _ in range(50):
        if 'maud=1\n' in open(stp).read(): break
        time.sleep(0.05)
    assert 'maud=1\n' in open(stp).read()
    print('main audio take: the phone took it back (play in CarPlay) -> status maud=1 for stage H')
# D-071: iAP2 inside the session. A fake engine on the -Y socket; the phone's 'comm' package on the sealed type-130
# tunnel reaches it, and its reply comes back to the phone as a sealed iAPSendMessage on the event channel.
if IAP_SOCK:
    eng = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    for _ in range(50):
        try: eng.connect(IAP_SOCK); break
        except OSError: time.sleep(0.1)
    eng.settimeout(5)
    tkey = hk(c5.shared, IAP_SALT, b'DataStream-Output-Encryption-Key')
    tun = socket.create_connection((HOST, st[130]['dataPort']))
    def pkg(kind, mtype, body): return struct.pack('>II8xIQ4x', 32 + len(body), kind, mtype, 0) + body
    plain = pkg(0x6173796e, 0x636f6d6d, b'\xff\x55\x02\x00\xee\x10') + pkg(0x6173796e, 0x12345678, b'ignored') + pkg(0x6173796e, 0x636f6d6d, b'second')
    tw = 0; sealed = b''
    for i in range(0, len(plain), 40):                # several sealed frames, split at odd points
        c = plain[i:i + 40]; al = struct.pack('<H', len(c))
        sealed += al + ChaCha20Poly1305(tkey).encrypt(nonce64(tw), c, al); tw += 1
    tun.sendall(sealed[:7]); time.sleep(0.05); tun.sendall(sealed[7:])
    got = b''
    while len(got) < 12: got += eng.recv(64)
    assert got == b'\xff\x55\x02\x00\xee\x10second', got
    eng.sendall(b'\xff\x5a\x00\x0a\x80\x01\x02\x03')     # the engine answers (link bytes)
    cmdp = ev_next_cmd('iAPSendMessage')
    assert cmdp and cmdp['params']['data'] == b'\xff\x5a\x00\x0a\x80\x01\x02\x03', cmdp
    print('iAP2 tunnel: phone comm packages -> engine, engine bytes -> sealed iAPSendMessage')
# audio: [RTP][ciphertext][tag][8-byte nonce], AAD = RTP 4..12, PCM S16BE
akey = ds_key(c5.shared, SCID_AUD)
u = socket.socket(UFAM, socket.SOCK_DGRAM)
for seq in range(5):
    rtp = bytes([0x80, 0x60]) + struct.pack('>HII', 1000 + seq, 480 * seq, 0x11223344)
    u.sendto(rtp + ChaCha20Poly1305(akey).encrypt(nonce64(seq), os.urandom(64), rtp[4:]) + struct.pack('<Q', seq), (HOST, st[100]['dataPort']))
# screen: 128-byte headers; config in the clear, frames sealed with counter 0, 1 (AAD = the header)
skey = ds_key(c5.shared, SCID_SCR)
scr = socket.create_connection((HOST, st[110]['dataPort']))
avcc = bytes([1, 0x64, 0, 0x1f, 0xff, 0xe1, 0, 4, 0x67, 0x64, 0, 0x1f, 1, 0, 2, 0x68, 0xeb])
scr.sendall(scr_header(len(avcc), 1, 1264.0, 640.0) + avcc)
for i, nal in enumerate([b'\x65' + os.urandom(500), b'\x41' + os.urandom(300)]):
    pt = struct.pack('>I', len(nal)) + nal
    hd = scr_header(len(pt) + 16, 0)
    fr = hd + ChaCha20Poly1305(skey).encrypt(nonce64(i), pt, hd)
    scr.sendall(fr[:70]); time.sleep(0.05); scr.sendall(fr[70:])   # header split across reads
time.sleep(0.5)
head, _ = c5.rtsp('TEARDOWN', 'rtsp://127.0.0.1/1'); assert head.startswith(b'RTSP/1.0 200'), head
scr.close(); ev.close(); u.close(); c5.s.close()
if IAP_SOCK:
    time.sleep(0.3)
    assert eng.recv(16) == b'', 'the engine must be closed when the session ends (fresh link next session)'
    tun.close(); eng.close()
print('session flow OK: SETUP (event/timing) + SETUP (screen 110, audio 100; 130 skipped) + RECORD + data + TEARDOWN')
assert timing_answered[0] >= 1, 'the daemon never asked our timing port (D-064)'
print('daemon timing client asked our timing port first: %d answer(s)' % timing_answered[0])

# wrong PIN must be refused on a fresh connection
pin_bad = b'0000' if pin != b'0000' else b'1111'
pin = pin_bad
c3 = Conn()
try:
    pair_setup(c3); print('FAIL: wrong PIN accepted'); sys.exit(1)
except AssertionError as ex:
    print('wrong PIN rejected as expected:', str(ex)[:60])
print('LOOPBACK PASS')
