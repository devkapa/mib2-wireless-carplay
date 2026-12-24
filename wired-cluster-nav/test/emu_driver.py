#!/usr/bin/env python3
"""Runs the built libwirednav.so inside this unit's real iAP2 driver and USB transport (ARM code, emulated).
usage: emu_driver.py libwirednav.so <folder with ipod-drvr-iap2.so and ipod-transport-usbdevice.so>
The stock files are read, never written. Only libc and the two mm-ipod log functions are replaced."""
import re, struct, sys
from elftools.elf.elffile import ELFFile
from unicorn import *
from unicorn.arm_const import *

LIB, DLL = sys.argv[1:3]
REGS = [UC_ARM_REG_R0 + i for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR]
checks = fails = 0
def check(ok, what):
    global checks, fails
    checks += 1
    if not ok: fails += 1
    print(('  ok   ' if ok else '  FAIL ') + what)

class World:
    """one mm-ipod process: modules, a fake libc, a driver context with real packet lists"""
    def __init__(self, preload=True, patch=None):
        uc = self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.sym, self.imp, self.byaddr, self.files, self.fds = {}, {}, {}, {}, {}
        self.log, self.sent, self.threads, self.inbox = [], [], [], b''
        self.brk = 0x50000000
        uc.mem_map(0x50000000, 0x400000); uc.mem_map(0x60000000, 0x100000); uc.mem_map(0x70000000, 0x10000)
        self.stubs = 0x70000000
        self.base = {}
        mods = [('drv', DLL + '/ipod-drvr-iap2.so', 0x10000000), ('tsp', DLL + '/ipod-transport-usbdevice.so', 0x20000000)]
        if preload: mods.append(('wn', LIB, 0x30000000))
        elfs = []
        for name, path, base in mods:
            f = ELFFile(open(path, 'rb')); self.base[name] = base
            uc.mem_map(base, 0x200000)
            for s in f.iter_segments():
                if s['p_type'] == 'PT_LOAD': uc.mem_write(base + s['p_vaddr'], s.data())
            ds = f.get_section_by_name('.dynsym'); syms = {}
            for s in ds.iter_symbols():
                if s['st_shndx'] != 'SHN_UNDEF' and s.name: syms[s.name] = base + s['st_value']
            self.sym[name] = syms; elfs.append((name, f, base))
        for name, f, base in elfs:
            for sec in f.iter_sections():
                if sec['sh_type'] != 'SHT_REL': continue
                ds = f.get_section(sec['sh_link'])
                for r in sec.iter_relocations():
                    at, t = base + r['r_offset'], r['r_info_type']
                    if t == 23: self.w32(at, self.r32(at) + base); continue
                    s = ds.get_symbol(r['r_info_sym'])
                    v = base + s['st_value'] if s['st_shndx'] != 'SHN_UNDEF' else self.extern(s.name)
                    self.w32(at, v + (self.r32(at) if t == 2 else 0))
        if patch: patch(self)
        uc.hook_add(UC_HOOK_CODE, self.on_stub, begin=0x70000000, end=0x7000ffff)
        uc.hook_add(UC_HOOK_CODE, self.on_send, begin=self.base['drv'] + 0x1105c, end=self.base['drv'] + 0x1105c)
        self.make_ctx()
        if preload:
            f = elfs[-1][1]; ia = f.get_section_by_name('.init_array')
            for i in range(ia['sh_size'] // 4): self.call(self.r32(self.base['wn'] + ia['sh_addr'] + 4 * i))
    # memory
    def r32(self, a): return struct.unpack('<I', self.uc.mem_read(a, 4))[0]
    def w32(self, a, v): self.uc.mem_write(a, struct.pack('<I', v & 0xffffffff))
    def cstr(self, a):
        b = b''
        while (c := bytes(self.uc.mem_read(a, 1))) != b'\0': b += c; a += 1
        return b.decode('utf-8', 'replace')
    def alloc(self, n): a = self.brk; self.brk += (n + 15) & ~15; return a
    def extern(self, name):
        for m in ('drv', 'tsp'):
            if name in self.sym.get(m, {}): return self.sym[m][name]
        if name not in self.imp:
            a = self.stubs; self.stubs += 16
            self.uc.mem_write(a, struct.pack('<I', 0xe12fff1e)); self.imp[name] = a; self.byaddr[a] = name
        return self.imp[name]
    # calling
    def call(self, fn, *args, stack=0x600f0000):
        uc = self.uc
        for i, v in enumerate(args[:4]): uc.reg_write(UC_ARM_REG_R0 + i, v & 0xffffffff)
        uc.reg_write(UC_ARM_REG_SP, stack)
        for i, v in enumerate(args[4:]): self.w32(stack + 4 * i, v)
        uc.reg_write(UC_ARM_REG_LR, 0x7000f000); self.paused = False
        uc.emu_start(fn, 0x7000f000)
        return uc.reg_read(UC_ARM_REG_R0)
    def run_worker(self, ticks):
        """lets the library's thread run until it has slept that many times"""
        uc = self.uc
        self.naps = ticks
        if self.threads and self.threads[0].get('regs'):
            for r, v in zip(REGS, self.threads[0]['regs']): uc.reg_write(r, v)
            pc = self.threads[0]['regs'][15]
        else:
            pc = self.threads[0]['fn']; uc.reg_write(UC_ARM_REG_SP, 0x60080000); uc.reg_write(UC_ARM_REG_LR, 0x7000f000); uc.reg_write(UC_ARM_REG_R0, 0)
        self.in_worker = True
        uc.emu_start(pc, 0x7000f000)
        self.threads[0]['regs'] = [uc.reg_read(r) for r in REGS]
        self.ended = uc.reg_read(UC_ARM_REG_PC) == 0x7000f000
        self.in_worker = False
    # libc
    def fmt(self, f, args):
        args = iter(args)
        def one(m):
            flags, conv = m.group(1), m.group(3)
            if conv == '%': return '%'
            if '*' in flags: flags = flags.replace('*', str(next(args)), 1)
            if m.group(2) == 'll': raise ValueError
            v = next(args)
            if conv == 's': return ('%' + flags + 's') % (self.cstr(v) if v else '(null)')
            if conv in 'di': v = v - (1 << 32) if v >> 31 else v
            return ('%' + flags + {'p': 'x', 'u': 'd', 'i': 'd'}.get(conv, conv)) % (chr(v & 255) if conv == 'c' else v)
        return re.sub(r'%([-+ #0-9.*]*)(ll|l|hh|h)?([a-zA-Z%])', one, f)
    def vargs(self, fmt, first):
        """AAPCS soft-float variadic arguments, 64-bit ones in even pairs; returns the formatted text"""
        n = [first]; sp = self.uc.reg_read(UC_ARM_REG_SP)
        def word():
            i = n[0]; n[0] += 1
            return self.uc.reg_read(UC_ARM_REG_R0 + i) if i < 4 else self.r32(sp + 4 * (i - 4))
        def one(m):
            if m.group(3) == '%': return '%'
            if m.group(2) == 'll':
                if n[0] & 1: n[0] += 1
                lo = word(); v = lo | word() << 32
                return str(v - (1 << 64) if v >> 63 else v)
            return self.fmt(m.group(0), [word() for _ in range(1 + m.group(1).count('*'))])
        return re.sub(r'%([-+ #0-9.*]*)(ll|l|hh|h)?([a-zA-Z%])', one, fmt)
    def on_send(self, uc, addr, size, _):                  # link_send_pkt(ctx, pkt, control, session): on the wire
        p = uc.reg_read(UC_ARM_REG_R1); k, n = self.r32(p + 0x24), struct.unpack('<H', uc.mem_read(p + 0x28, 2))[0]
        if k: self.sent.append(bytes(uc.mem_read(k, n)))
        uc.reg_write(UC_ARM_REG_R0, 0); uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
    def on_stub(self, uc, addr, size, _):
        name = self.byaddr.get(addr)
        if not name: return
        r = [uc.reg_read(UC_ARM_REG_R0 + i) for i in range(4)]; ret = 0
        if name in ('memcpy', 'memmove', '__aeabi_memcpy'): uc.mem_write(r[0], bytes(uc.mem_read(r[1], r[2]))) if r[2] else 0; ret = r[0]
        elif name == 'memset': uc.mem_write(r[0], bytes([r[1] & 255]) * r[2]) if r[2] else 0; ret = r[0]
        elif name == 'memcmp':
            a, b = bytes(uc.mem_read(r[0], r[2])), bytes(uc.mem_read(r[1], r[2])); ret = (a > b) - (a < b)
        elif name == 'strlen': ret = len(self.cstr(r[0]).encode())
        elif name in ('calloc', 'malloc'): ret = self.alloc(r[0] * r[1] if name == 'calloc' else r[0])
        elif name in ('strtoul', 'strtol', 'atoi'):
            t = self.cstr(r[0]).strip(); base = 10 if name == 'atoi' else r[2]
            m = re.match(r'0[xX][0-9a-fA-F]+|[0-9a-fA-F]+' if base in (0, 16) else r'[0-9]+', t); t = m.group(0) if m else '0'
            ret = int(t, 16 if base == 16 or t[:2].lower() == '0x' else 8 if base == 8 or (base == 0 and t[0] == '0') else 10)
            if name != 'atoi' and r[1]: self.w32(r[1], r[0] + (len(m.group(0)) if m else 0))
        elif name == 'strstr': i = self.cstr(r[0]).find(self.cstr(r[1])); ret = r[0] + i if i >= 0 else 0
        elif name == 'strdup': t = self.cstr(r[0]).encode() + b'\0'; ret = self.alloc(len(t)); uc.mem_write(ret, t)
        elif name == 'getenv': ret = 0
        elif name == 'ipod_cfg_find': ret = self.cfg.get((self.cstr(r[1]), self.cstr(r[2])), 0)
        elif name in ('ipod_log', 'ipod_log_threadid'):
            if self.verbose >= r[1]: self.log.append(self.vargs(self.cstr(r[2]), 3))
        elif name == 'ipod_print_bytes': self.log.append(bytes(uc.mem_read(r[1], r[2])).hex(' ').upper())
        elif name in ('snprintf', 'sprintf'):
            i = 1 if name == 'snprintf' else 0
            t = self.vargs(self.cstr(r[i + 1]), i + 2).encode(); ret = len(t)
            if i == 0 or r[1]: uc.mem_write(r[0], (t[:r[1] - 1] if i else t) + b'\0')
        elif name == 'dlsym':
            check_lr = uc.reg_read(UC_ARM_REG_LR)          # the unit's dlsym picks the scope by the caller
            if not self.base['wn'] <= check_lr < self.base['wn'] + 0x200000: raise SystemExit('dlsym called from outside the library')
            ret = next((self.sym[m][self.cstr(r[1])] for m in ('drv', 'tsp') if self.cstr(r[1]) in self.sym[m]), 0) if self.loaded else 0
        elif name == 'dlopen': ret = 0xfffffffe
        elif name == 'pthread_create': self.threads.append({'fn': r[2]})
        elif name == 'usleep':
            self.naps -= 1
            if self.naps <= 0: uc.reg_write(UC_ARM_REG_R0, 0); uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR)); uc.emu_stop(); return
        elif name == 'open':
            p = self.cstr(r[0]); fd = len(self.fds) + 3
            if r[1] & 0x200 or p not in self.files: self.files[p] = b''
            self.fds[fd] = p; ret = fd
        elif name == 'write' and r[0] not in self.fds: ret = r[2]      # the driver's own devices
        elif name == 'write': self.files[self.fds[r[0]]] += bytes(uc.mem_read(r[1], r[2])); ret = r[2]
        elif name == 'rename': self.files[self.cstr(r[1])] = self.files.pop(self.cstr(r[0]))
        elif name == 'unlink': self.files.pop(self.cstr(r[0]), None)
        elif name == '__stackavail': ret = 0x10000
        elif name == 'free': ret = 0
        elif name in ('strcpy', '__strcpy_chk'): uc.mem_write(r[0], self.cstr(r[1]).encode() + b'\0'); ret = r[0]
        elif name in ('strcmp', 'strcasecmp', 'stricmp'):
            a, b = self.cstr(r[0]), self.cstr(r[1])
            if name != 'strcmp': a, b = a.lower(), b.lower()
            ret = (a > b) - (a < b)
        elif name in ('strncmp', 'strncasecmp', 'strnicmp'): a, b = self.cstr(r[0])[:r[2]], self.cstr(r[1])[:r[2]]; ret = (a > b) - (a < b)
        elif name == 'strchr': i = (self.cstr(r[0]) + '\0').find(chr(r[1] & 255)); ret = r[0] + i if i >= 0 else 0
        elif name in ('strsep', 'strtok_r', 'strtok'):
            keep = r[0] if name == 'strsep' else r[2] if name == 'strtok_r' else self.errno + 8
            at = self.r32(keep) if name == 'strsep' or not r[0] else r[0]
            if at:
                t, sep = self.cstr(at), self.cstr(r[1]); skip = 0
                if name != 'strsep': skip = len(t) - len(t.lstrip(sep)); t = t[skip:]
                if t or name == 'strsep':
                    n = min([t.find(c) for c in sep if c in t] or [-1]); ret = at + skip
                    if n >= 0: uc.mem_write(ret + n, b'\0'); self.w32(keep, ret + n + 1)
                    else: self.w32(keep, 0)
                else: self.w32(keep, 0)
        elif name == '__get_errno_ptr': ret = self.errno
        elif name == 'exit': raise SystemExit('the driver called exit()')
        elif name.startswith('pthread_') or name in ('close', 'systime_ms', 'TimerSettime', 'TimerSettime_r', 'pps_write'): ret = 0
        else: self.unknown.add(name)
        uc.reg_write(UC_ARM_REG_R0, ret & 0xffffffff)
    # a driver context: only the fields the code under test reads
    def packet(self, size):
        p = self.alloc(64); self.w32(p + 24, self.alloc(size)); self.w32(p + 32, size); return p
    def make_ctx(self):
        self.verbose, self.loaded, self.cfg, self.unknown, self.errno, self.naps, self.in_worker = 0, True, {}, set(), self.alloc(16), 0, False
        c = self.ctx = self.alloc(0x400); d = self.dev = self.alloc(0x100); l = self.link = self.alloc(0x200)
        for i in range(c, c + 0x400, 4): self.w32(i, 0)
        self.w32(c + 20, d); self.w32(c + 124, l)
        self.w32(d + 64, self.base['tsp'] + 0x4070)       # as device_transport_init does
        tp = self.tpriv = self.alloc(0x100); self.w32(self.base['tsp'] + 0x4070 + 16, tp); self.w32(tp + 116, self.alloc(0x20000))
        for head, cnt, num, size in ((136, 140, 3, 2048), (148, 152, 3, 0x10000)):
            prev = 0
            for _ in range(num):
                p = self.packet(size); self.w32(p + 48, prev); prev = p
            self.w32(c + head, prev); self.w32(c + cnt, num)
        self.w32(c + 144, self.r32(c + 136))
        self.w32(c + 156, self.r32(c + 148))
        rb = self.alloc(0x10000); self.w32(l + 68, rb); self.w32(l + 72, rb + 0x10000); self.w32(l + 76, rb); self.w32(l + 80, rb)
        self.w32(c + 92, 2)                               # the probe exchange is over
        self.uc.mem_write(l + 38, bytes([1, 0, 1])); self.uc.mem_write(l + 47, b'\x01')   # SYN: session 1 = control, version 1
    def buffers(self): return self.r32(self.ctx + 152)
    def cfgset(self, sec, key, val):
        a = self.alloc(len(val) + 1); self.uc.mem_write(a, val.encode() + b'\0'); self.cfg[(sec, key)] = a
    # the phone sends a control message through the real transport and the real receive path
    seq = 10
    def frame(self, body, ctl=0x40):
        self.seq = (self.seq + 1) & 255
        n = 10 + len(body); h = bytes([0xff, 0x5a, n >> 8, n & 255, ctl, self.seq, 0, 1])
        return h + bytes([-sum(h) & 255]) + body + bytes([-sum(body) & 255])
    def usb(self, raw):
        self.uc.mem_write(self.r32(self.tpriv + 116), raw); self.w32(self.tpriv + 124, len(raw))
        self.uc.mem_write(self.link + 21, bytes([(self.seq - 1) & 255]))
        return self.call(self.base['drv'] + 0x2121c, self.ctx)
    def phone(self, body, ctl=0x40): return self.usb(self.frame(body, ctl))

def csm(mid, *params):
    b = b''.join(struct.pack('>HH', 4 + len(v), i) + v for i, v in params)
    return struct.pack('>HHH', 0x4040, 6 + len(b), mid) + b
def params(m):
    out, p = [], 6
    while p < len(m): n, i = struct.unpack_from('>HH', m, p); out.append((i, m[p + 4:p + n])); p += n
    return out
u8 = lambda v: bytes([v]); u16 = lambda v: struct.pack('>H', v); u32 = lambda v: struct.pack('>I', v); st = lambda s: s.encode() + b'\0'
# the feature bits that reproduce the car's own list (iap2.log, trial 3)
FEATURES = 0x8000 | 0x1000 | 0x400 | 0x200 | 0x80 | 0x20 | 0x8
SENT = 'ea0350005002 5003ae00ae02ae03fffb41544156415741595700 5703'.replace(' ', '')
RECV = 'ea00ea015001ae01fffafffc415541584e094e0a57015702'
CFG = {('accessory', 'name'): 'VOLKSWAGEN', ('accessory', 'model'): 'CLU8', ('accessory', 'manufacturer'): 'HARMAN', ('accessory', 'serial'): 'TEST',
       ('accessory', 'firmware_version'): '1.0.0', ('accessory', 'hardware_version'): '1.0.0', ('accessory', 'current_language'): 'en',
       ('accessory', 'supported_languages'): 'en,fr', ('transport', 'name'): 'Lightning Connector', ('transport', 'id'): '1234',
       ('location', 'name'): 'Location', ('location', 'id'): '1234', ('location', 'types'): 'GPGGA,GPRMC', ('power', 'current'): '1000',
       ('WiFi', 'id'): '000000000001', ('WiFi', 'name'): 'CarPlay', ('WiFi', 'carplay'): 'yes', ('WiFi', 'enable'): 'yes'}
def identify(w):
    for (a, b), v in CFG.items(): w.cfgset(a, b, v)
    w.w32(w.ctx + 164, FEATURES | w.r32(w.ctx + 164)); w.sent.clear()
    r = w.call(w.base['drv'] + 0xe0ac, w.ctx); return r, w.sent[-1][:-1] if w.sent else b''
upd = lambda d, road='First Street': csm(0x5201, (0, u16(0x5200)), (1, u8(1)), (3, st(road)), (10, u32(d)), (13, u16(0)), (15, u8(1)))
man = csm(0x5202, (0, u16(0x5200)), (1, u16(0)), (3, u8(2)), (4, st('Second Street')), (5, u32(1500)))
lane = csm(0x5204, (0, u16(0x5200)), (1, u16(0)))
OUT, LOG, OFF = '/dev/shmem/wcar_rgw.txt', '/dev/shmem/wcar_rgw.log', '/dev/shmem/wcar_rgw.off'

print('stock driver')
s = World(preload=False)
r, stock = identify(s); sp = params(stock)
check(r == 0 and stock[4:6] == b'\x1d\x01', 'identification is built')
check(dict(sp)[6].hex() == SENT and dict(sp)[7].hex() == RECV, 'both message lists equal the ones this car sent (trial 3 log)')
for i in range(3): s.phone(upd(100 + i))
check(s.buffers() == 0, 'three unknown messages cost all three receive buffers (%d left)' % s.buffers())

print('with libwirednav')
w = World()
check(len(w.threads) == 1 and not w.files, 'the start path only creates a thread')
w.loaded = False; w.run_worker(20)
check(w.r32(w.base['tsp'] + 0x409c) == w.base['tsp'] + 0x1260, 'modules not loaded yet: nothing changed')
w.loaded = True; w.run_worker(5)
check(b'armed' in w.files.get(LOG, b''), 'armed: ' + w.files.get(LOG, b'').decode().strip())
check(b'live=0' in w.files[OUT], 'empty snapshot written')
r, mine = identify(w); mp = params(mine)
check(r == 0 and [p for p in mp if p[0] not in (6, 7, 30)] == [p for p in sp if p[0] not in (6, 7)], 'every other parameter is unchanged')
check(dict(mp)[6] == dict(sp)[6] + bytes.fromhex('52005203') and dict(mp)[7] == dict(sp)[7] + bytes.fromhex('520152025204'), 'message lists extended')
check(mp[-1][0] == 30 and mp[-1][1][:6] == bytes.fromhex('000600005200'), 'route guidance component is the last parameter')
check(struct.unpack_from('>H', mine, 2)[0] == len(mine) and sum(w.sent[-1]) & 255 == 0, 'length and checksum are right')
w.sent.clear()
w.phone(csm(0xaa05)); w.run_worker(40)
check(not [m for m in w.sent if m[4:6] == b'\x52\x00'], 'nothing is asked before the identification is accepted')
w.phone(csm(0x1d02)); w.sent.clear(); w.run_worker(20)
check([m.hex() for m in w.sent] == ['4040001852000006000052000004000100040002000400038a'[:48] + w.sent[0][-1:].hex()] if w.sent else False, '0x5200 sent once, through the stock driver')
left = w.buffers()
for i in range(40):
    w.phone(man if i % 3 == 0 else lane if i % 3 == 1 else upd(2000 - i))
    if i % 5 == 4: w.run_worker(2)
check(left == 3 and w.buffers() == 3, '40 route messages: all receive buffers come back')
w.phone(upd(640)); w.run_worker(3); t = w.files[OUT].decode()
check(all(x in t for x in ('live=1\n', 'state=1\n', 'man_dist_m=640\n', 'm1_type=2\n', 'm1_after=Second Street\n', 'road=First Street\n', 'version=wirednav-1\n')), 'snapshot is right')
w.sent.clear(); w.run_worker(400); check(not w.sent, 'the phone answers: no further requests')
check('Street' not in w.files[LOG].decode(), 'no road name in our log')
w.verbose = 6; w.w32(w.dev + 72, 6); w.log.clear(); w.phone(upd(630, 'Hidden Road')); shown = ''.join(w.log); w.verbose = 0; w.w32(w.dev + 72, 0)
hexed = 'Hidden'.encode().hex(' ').upper()
print('  note   stock verbose log of a route message: ' + repr(shown)[:400])
print('  note   road name in the stock verbose log: text %s, hex %s' % ('Hidden' in shown, hexed in shown))

print('refused')
w = World(); w.run_worker(5); identify(w)
w.sent.clear(); w.phone(csm(0x1d03, (30, b''))); again = params(w.sent[-1][:-1])
check(again == sp, 'the next identification is exactly the stock one')
w.run_worker(5); check(OFF in w.files, 'switched off for this ignition cycle')
w.phone(csm(0xaa05)); w.phone(csm(0x1d02)); w.sent.clear(); w.run_worker(200); check(not w.sent, 'and nothing is asked')

print('another driver build')
for what, mod, at in (('driver', 'drv', 0x13000), ('transport', 'tsp', 0x1300)):
    def flip(x): a = x.base[mod] + at; x.w32(a, x.r32(a) ^ 1)
    w = World(patch=flip); w.run_worker(20)
    check(b'not the known' in w.files[LOG] and w.r32(w.base['tsp'] + 0x409c) == w.base['tsp'] + 0x1260 and w.r32(w.base['drv'] + 0xace80 + 12 * 0x52) == 0
          and w.r32(w.base['drv'] + 0xa9af0 + 52) == w.base['drv'] + 0xc454, 'changed %s: nothing touched' % what)
if w.unknown: print('  note   ignored imports: ' + ' '.join(sorted(w.unknown)))
print('emu_driver: %d checks, %d failed' % (checks, fails)); sys.exit(fails != 0)
