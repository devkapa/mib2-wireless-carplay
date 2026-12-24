#!/usr/bin/env python3
"""Independent fake iPhone for the iAP2-over-Bluetooth accessory engine.

Written from the iAP2 wire format as seen in the stock driver log (work/captures/2026-10-08_w2-trial3/wcar/w2/
iap2_01_3453051.log) and LIVI, with no code shared with the C engine. It uses the *phone's* link parameters and
session ids exactly as captured from a real iPhone (control session id 1, not the 10 the accessory proposes),
so it also checks that the engine adopts the phone's session ids.

    phone_sim.py <port> [--simplified] [--phone-detect-first] [--drop PCT] [--seed N]
Test credentials only. The passphrase is compared but never printed.
"""
import argparse, os, random, socket, struct, sys, time

TEST_PASS = b"TESTPASS-do-not-use-1234\x00"
TEST_SSID = b"VW_WLAN_TEST\x00"
DETECT = bytes([0xFF, 0x55, 0x02, 0x00, 0xEE, 0x10])


def ck(b):
    return (-sum(b)) & 0xFF


def pkt(ctrl, seq, ack, sess, payload=b""):
    total = 9 + (len(payload) + 1 if payload else 0)
    h = bytes([0xFF, 0x5A, total >> 8, total & 0xFF, ctrl, seq, ack, sess])
    h += bytes([ck(h)])
    return h + (payload + bytes([ck(payload)]) if payload else b"")


def csm(msgid, params=b""):
    return b"\x40\x40" + struct.pack(">HH", 6 + len(params), msgid) + params


def prm(pid, val=b""):
    return struct.pack(">HH", 4 + len(val), pid) + val


def parse_params(b):
    out, i = [], 0
    while i < len(b):
        l, pid = struct.unpack(">HH", b[i:i + 4])
        assert l >= 4 and i + l <= len(b), "bad param length"
        out.append((pid, b[i + 4:i + l]))
        i += l
    return out


def first(params, pid):
    for p, v in params:
        if p == pid:
            return v
    return None


def fake_sign(chal):
    return bytes((chal[i % len(chal)] ^ ((0xA5 + i) & 0xFF)) for i in range(128))


class Phone:
    # parameters the real iPhone answered with in the stock log: 01 7F FF FF 07 D0 00 16 1E 01 + sessions 1/0/2 2/1/1 3/2/1
    SYN_PAYLOAD = bytes.fromhex("01 7F FF FF 07D0 0016 1E 01 010002 020101 030201".replace(" ", ""))
    CTRL_SESS = 1

    def __init__(self, port, drop, seed, detect_first):
        self.s = socket.create_connection(("127.0.0.1", port))
        self.s.setblocking(False)
        self.rng = random.Random(seed)
        self.drop = drop
        self.detect_first = detect_first
        self.buf = b""
        self.seq = 0x77
        self.rx_seq = None
        self.unacked = []           # [seq, bytes, t_sent]
        self.up = False
        self.msgs = []              # received CSMs (msgid, params)
        self.t0 = time.time()
        self.stats = dict(dropped_tx=0, dropped_rx=0, retx=0, bad=0)
        self.sent_syn_ack = False
        self.finishing = False

    def raw(self, b, droppable=True):
        if droppable and self.drop and self.rng.random() * 100 < self.drop:
            self.stats["dropped_tx"] += 1
            return
        self.s.sendall(b)

    def send_msg(self, msgid, params=b""):
        self.seq = (self.seq + 1) & 0xFF
        p = pkt(0x40, self.seq, self.rx_seq, self.CTRL_SESS, csm(msgid, params))
        self.unacked.append([self.seq, p, time.time()])
        self.raw(p)

    def pump(self, timeout=0.05):
        import select
        r, _, _ = select.select([self.s], [], [], timeout)
        if r:
            d = self.s.recv(4096)
            if not d:
                if self.finishing:
                    return
                raise SystemExit("peer closed")
            self.buf += d
        self.parse()
        now = time.time()
        for u in self.unacked:
            if now - u[2] > 1.0:
                u[2] = now
                self.stats["retx"] += 1
                self.raw(u[1])

    def parse(self):
        while True:
            if not self.buf:
                return
            if self.buf[0] != 0xFF:
                self.buf = self.buf[1:]
                continue
            if len(self.buf) < 2:
                return
            if self.buf[1] == 0x55:
                if len(self.buf) < 6:
                    return
                if self.buf[:6] == DETECT:
                    self.buf = self.buf[6:]
                    self.on_detect()
                else:
                    self.buf = self.buf[1:]
                continue
            if self.buf[1] != 0x5A:
                self.buf = self.buf[1:]
                continue
            if len(self.buf) < 9:
                return
            if ck(self.buf[:8]) != self.buf[8]:
                self.stats["bad"] += 1
                self.buf = self.buf[1:]
                continue
            n = struct.unpack(">H", self.buf[2:4])[0]
            if len(self.buf) < n:
                return
            p, self.buf = self.buf[:n], self.buf[n:]
            ctrl, seq, ack, sess = p[4], p[5], p[6], p[7]
            payload = p[9:n - 1] if n > 9 else b""
            if payload and ck(payload) != p[n - 1]:
                self.stats["bad"] += 1
                continue
            if self.drop and self.rng.random() * 100 < self.drop:
                self.stats["dropped_rx"] += 1
                continue
            self.on_packet(ctrl, seq, ack, sess, payload)

    def on_detect(self):
        if not self.detect_first:
            self.raw(DETECT, droppable=False)     # the stock phone echoes the probe

    def on_packet(self, ctrl, seq, ack, sess, payload):
        if ctrl & 0x80:                           # SYN from accessory: answer SYN+ACK with the captured iPhone parameters
            assert payload[0] == 1 and len(payload) >= 10, "bad SYN"
            self.acc_syn = payload
            self.rx_seq = seq
            self.raw(pkt(0xC0, 0x77, seq, 0, self.SYN_PAYLOAD), droppable=False)
            return
        if ctrl & 0x40:
            self.unacked = [u for u in self.unacked if ((ack - u[0]) & 0xFF) >= 0x80]
            if not self.up:
                self.up = True
        if payload:
            expect = (self.rx_seq + 1) & 0xFF
            if seq == expect:
                self.rx_seq = seq
                assert sess == self.CTRL_SESS, "accessory used session %d, phone SYN+ACK said %d" % (sess, self.CTRL_SESS)
                assert payload[:2] == b"\x40\x40" and struct.unpack(">H", payload[2:4])[0] == len(payload)
                self.msgs.append((struct.unpack(">H", payload[4:6])[0], payload[6:]))
            # always acknowledge (cumulative)
            self.raw(pkt(0x40, self.seq, self.rx_seq, 0))

    def wait_msg(self, msgid, timeout=40):
        end = time.time() + timeout
        while time.time() < end:
            for i, (m, p) in enumerate(self.msgs):
                if m == msgid:
                    del self.msgs[i]
                    return p
            self.pump()
        raise SystemExit("TIMEOUT waiting for %04X" % msgid)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port", type=int)
    ap.add_argument("--simplified", action="store_true")
    ap.add_argument("--daemon", action="store_true", help="the real iap2btd (in the emulator) instead of iap2_bt_host")
    ap.add_argument("--phone-detect-first", action="store_true")
    ap.add_argument("--drop", type=float, default=0)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()
    ph = Phone(a.port, a.drop, a.seed, a.phone_detect_first)
    if a.phone_detect_first:
        ph.raw(DETECT, droppable=False)
    # wait for the accessory's SYN, which establishes the link
    end = time.time() + 30
    while ph.rx_seq is None and time.time() < end:
        ph.pump()
        if a.phone_detect_first and ph.rx_seq is None and int(time.time() * 2) % 2 == 0:
            pass
    assert ph.rx_seq is not None, "no SYN from accessory"
    t = time.time()
    while not ph.up and time.time() - t < 10:
        ph.pump()
    ph.send_msg(0x1D00)

    ident = parse_params(ph.wait_msg(0x1D01))
    ids = [p for p, _ in ident]
    assert first(ident, 0) == b"Test Car\x00", "ident name"
    sent = first(ident, 6)
    recv = first(ident, 7)
    sent_ids = {struct.unpack(">H", sent[i:i + 2])[0] for i in range(0, len(sent), 2)}
    recv_ids = {struct.unpack(">H", recv[i:i + 2])[0] for i in range(0, len(recv), 2)}
    assert 0x5703 in sent_ids and {0x5702, 0x4E0D, 0x4E0E} <= recv_ids, (sent_ids, recv_ids)
    assert (0x4301 in sent_ids) == a.simplified and (0x4300 in recv_ids) == a.simplified
    assert 16 not in ids, "USB host component must not be identified over Bluetooth"
    bt = parse_params(first(ident, 17))
    assert first(bt, 1) == (b"Bluetooth\x00" if a.daemon else b"blue\x00") and first(bt, 2) == b"" and first(bt, 3) == bytes.fromhex("001A7DDA7113"), bt
    wcp = parse_params(first(ident, 24))
    assert first(wcp, 2) == b"" and first(wcp, 4) == b"" and first(wcp, 1) == TEST_SSID
    print("ident OK: BT component + WirelessCarPlay component present, lists consistent")

    ph.send_msg(0x1D02)
    ph.send_msg(0xAA00)
    cert = first(parse_params(ph.wait_msg(0xAA01)), 0)
    assert cert[:2] == b"\x30\x82" and len(cert) == 918
    chal = os.urandom(20)
    ph.send_msg(0xAA02, prm(0, chal))
    sig = first(parse_params(ph.wait_msg(0xAA03)), 0)
    assert sig == fake_sign(chal), "signature mismatch"
    ph.send_msg(0xAA05)
    print("auth OK: certificate %d bytes, challenge response matches" % len(cert))

    ae = parse_params(ph.wait_msg(0xAE00))
    assert sorted(p for p, _ in ae) == [0, 1, 5, 6], ae
    ph.send_msg(0x5702)
    wifi = parse_params(ph.wait_msg(0x5703))
    assert first(wifi, 1) == TEST_SSID and first(wifi, 2) == TEST_PASS
    assert first(wifi, 3) == b"\x02" and first(wifi, 4) == b"\x24"
    print("wifi OK: 5703 ssid=%s security=WPA2 channel=36 passphrase=<redacted, matches>" % TEST_SSID[:-1].decode())

    ph.send_msg(0x4E0A, prm(0, b"en\x00"))
    ph.send_msg(0x4E0D, prm(0, b"\x01"))
    ph.send_msg(0x4E0E, prm(0, bytes.fromhex("AABBCCDDEEFF")))
    if a.simplified:
        grp = prm(0, b"\x01") + prm(1, b"AA:BB:CC:DD:EE:FF\x00")
        ph.send_msg(0x4300, prm(1, grp))
        st = parse_params(ph.wait_msg(0x4301))
        w = parse_params(first(st, 1))
        assert first(w, 0) == TEST_SSID and first(w, 1) == TEST_PASS and first(w, 2) == b"\x24"
        # param 4 (CarPlayWiFiSecurityType: 3/4 = WPA3 only) is omitted for WPA2 (LIVI bringup.rs)
        assert first(w, 3) == b"fe80::1\x00" and first(w, 4) is None
        assert struct.unpack(">I", first(st, 2))[0] == 5100
        assert first(st, 3) == b"02:00:5E:00:B3:01\x00" and first(st, 5) == b"320.17.3\x00"
        print("4301 OK: wireless attributes, port 5100, device id, source version")
    # give the accessory time to log 4E0D/4E0E and finish
    t = time.time()
    ph.finishing = True
    while time.time() - t < 1.0:
        ph.pump()
    print("PHONE-SIM PASS stats=%s" % ph.stats)


if __name__ == "__main__":
    main()
