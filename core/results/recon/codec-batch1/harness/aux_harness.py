#!/usr/bin/env python3
"""Generic Unicorn differential harness for the aux/stats functions:
gsp_codec_stats_snapshot / stats_merge / stats_merge_part_0 /
gsp_codec_image_cache_extent / gsp_codec_animation_patch_view."""
from unicorn import *
from unicorn.riscv_const import *
A0,A1,A2,A3=UC_RISCV_REG_A0,UC_RISCV_REG_A1,UC_RISCV_REG_A2,UC_RISCV_REG_A3
from elftools.elf.elffile import ELFFile
from struct import pack
from itertools import product
from collections import Counter
import random

B = 0x10000          # function code
D = 0x30000          # data scratch (lock, buffers, providers, layout)
E = 0x18000          # exit
W = lambda v: pack('<I', v & 0xffffffff)
random.seed(1234)

STUBS = ['memset', 'xPortEnterCriticalTimeout', 'vPortExitCriticalMultiCore',
         'gsp_image_layout_compute', 'jpeg9', 'gsp_codec_stats_merge_part_0']

def load_vm(path):
    vm = type('VM', (), {})()
    u = vm.u = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
    u.mem_map(B, 0x30000)
    w = vm.w = u.mem_write
    vm.r = lambda a, n: bytes(u.mem_read(a, n))
    vm.calls = {}
    vm.ret = 0            # layout_compute configurable return
    e = ELFFile(open(path, 'rb'))
    sy = e.get_section_by_name('.symtab')

    # data-area allocator + symbol placement
    vm.data = {}
    cur = D
    def place(name):
        if name in vm.data: return vm.data[name]
        nonlocal_placeholder = None
    # first pass: collect defined non-text symbols we need
    need = {}
    for s in sy.iter_symbols():
        n = s.name
        if n in ('s_codec_stats_lock', 'gsp_codec_jpeg_provider',
                 'gsp_codec_png_provider') and s['st_shndx'] != 'SHN_UNDEF':
            need[n] = s
    for n, s in need.items():
        sz = max(s['st_size'], 4)
        vm.data[n] = cur
        w(cur, bytes(sz))
        cur += (sz + 15) & ~15
    # provider tables (fake, filled with recognizable stub pointers)
    for tbl, base in (('jpeg_tbl', 0x26000), ):
        pass
    vm.jpeg_tbl = 0x26000
    vm.png_tbl = 0x26040
    for t in (vm.jpeg_tbl, vm.png_tbl):
        w(t, bytes(64))
    pc9 = 0x19100                       # jpeg provider slot[9] stub
    w(vm.jpeg_tbl + 36, W(pc9))
    vm.calls[pc9] = 'jpeg9'
    w(pc9, W(0x8067))                   # ret

    name = None
    for cand in ('gsp_codec_stats_snapshot', 'gsp_codec_stats_merge',
                 'gsp_codec_stats_merge_part_0', 'gsp_codec_image_cache_extent',
                 'gsp_codec_animation_patch_view'):
        sec = e.get_section_by_name('.text.' + cand)
        if sec is not None:
            name = cand; break
    vm.name = name
    w(B, sec.data())

    rt = e.get_section_by_name('.rela.text.' + name)
    if rt:
        for z in rt.iter_relocations():
            k = z['r_info_type']; i = z['r_offset']
            s = sy.get_symbol(z['r_info_sym']); t = s.name
            x = int.from_bytes(sec.data()[i:i+4], 'little')
            if k == 19:   # CALL_PLT
                pc = 0x19000 + len(vm.calls) * 4
                vm.calls[pc] = t
                w(pc, W(0x8067))
                w(i + B, W(pc))
            elif k in (26, 27):
                if t in vm.data: a = vm.data[t]
                elif t == 'gsp_codec_jpeg_provider': a = vm.jpeg_tbl
                elif t == 'gsp_codec_png_provider': a = vm.png_tbl
                else: a = 0x17000 + s['st_value']  # rodata/strings (rare here)
                w(i + B, W((x & 4095) | ((a + 2048) & ~4095)) if k == 26
                       else W((x & 0xfffff) | ((a & 4095) << 20)))
            else:
                assert k in (16, 17, 44, 45, 51), (name, t, k)

    for p, t in vm.calls.items():
        if isinstance(t, tuple): continue
        u.hook_add(UC_HOOK_CODE, vm.hook, begin=p, end=p)

    def hook(u, p, sz, _):
        t = vm.calls[p]
        if isinstance(t, tuple): return
        t = t
        args = [u.reg_read(A0 + i) for i in range(6)]
        log = vm.trace.append
        if t == 'memset':
            dst, val, n = args[0], args[1] & 0xff, args[2]
            assert n <= 4096
            vm.w(dst, bytes([val]) * n)
            vm.ret = dst; log((t, dst, val, n))
        elif t == 'xPortEnterCriticalTimeout':
            vm.ret = 0x99; log((t, hex(args[0]), args[1]))
        elif t == 'vPortExitCriticalMultiCore':
            vm.ret = 0; log((t, hex(args[0])))
        elif t == 'gsp_image_layout_compute':
            fmt, wv, hv, flag, plane, out = args
            rec = pack('<6I', 0x111, 0x222, 0x333, 0x444, 0x555,
                       (wv * hv * 3) & 0xffffffff)
            vm.w(out, rec)
            vm.ret = vm.layout_rc; log((t, fmt, wv, hv, flag, plane))
        elif t == 'jpeg9':
            vm.ret = 0x77; log((t, hex(args[0]), hex(args[1]), hex(args[2])))
        elif t == 'gsp_codec_stats_merge_part_0':
            vm.ret = 0; log((t, hex(args[0]), hex(args[1])))
            # emulate: not executed (stub) — both sides stubbed identically
        else:
            raise AssertionError('unhandled stub ' + t)
        u.reg_write(A0, vm.ret & 0xffffffff)
        u.reg_write(UC_RISCV_REG_PC, u.reg_read(UC_RISCV_REG_RA)
                    if p >= 0x19000 else p + 8)
    vm.hook = hook

    def call(fn, args, addrs):
        u = vm.u
        vm.trace = []
        for a, v in zip([A0, A1, A2, A3], args):
            u.reg_write(a, v)
        u.reg_write(UC_RISCV_REG_SP, 0x3f000)
        u.reg_write(UC_RISCV_REG_RA, E)
        u.emu_start(B, E, count=20000)
        assert u.reg_read(UC_RISCV_REG_PC) == E, vm.name
        return u.reg_read(A0), tuple(vm.trace)
    vm.call = call
    return vm

def fnsec(path, name):
    e = ELFFile(open(path, 'rb'))
    return e.get_section_by_name('.text.' + name)

# We need per-function VMs (code differs). Build VM lazily per (obj, fn).
def build(path, fn):
    vm = load_vm.__wrapped__(path) if hasattr(load_vm, '__wrapped__') else None
build = None


def load_relocs(e, sy, sec, base, vm):
    """Resolve HI20/LO12/CALL_PLT relocs of an already-loaded text section."""
    w = vm.w
    rt = e.get_section_by_name('.rela' + sec.name)
    if not rt: return
    for z in rt.iter_relocations():
        k = z['r_info_type']; i = z['r_offset']
        s = sy.get_symbol(z['r_info_sym']); t = s.name
        x = int.from_bytes(sec.data()[i:i+4], 'little')
        if k == 19:
            shn = s['st_shndx']
            tgt = None
            try: tgt = (list(e.iter_sections())[shn] if isinstance(shn, int) and shn < len(list(e.iter_sections())) else None)
            except Exception: tgt = None
            insn = int.from_bytes(sec.data()[i:i+4], 'little')
            if (insn & 0x7f) == 0x17:
                # relaxed tail pair: auipc tN,imm20 ; jalr/jr tN
                if tgt is None:
                    stub = vm.next_plt; vm.next_plt += 4
                    vm.calls[stub] = t
                    w(stub, W(0x8067))
                    nb = stub
                else:
                    nb = vm.next_text; vm.next_text += 0x2000
                    w(nb, tgt.data())
                    load_relocs(e, sy, tgt, nb, vm)
                # patch auipc imm20 + paired jalr lo12 such that
                # va + (imm20<<12) + sext(lo12) == nb (RISC-addring)
                va = base + i
                delta = nb - va
                imm20 = ((delta + 0x800) >> 12) & 0xfffff
                lo12 = delta - (imm20 << 12)
                if lo12 >= 0x800: lo12 -= 0x1000; imm20 = (imm20 + 1) & 0xfffff
                assert -0x800 <= lo12 < 0x800
                w(i + base, W((insn & 0xfffff) | (imm20 << 12)))
                j_insn = int.from_bytes(sec.data()[i+4:i+8], 'little')
                assert (j_insn & 0x7f) == 0x67, hex(j_insn)
                w(i + 4 + base, W((j_insn & 0xfffff) | ((lo12 & 0xfff) << 20)))
            else:
                pc = vm.next_plt; vm.next_plt += 4
                if tgt is not None and tgt.name.startswith('.text.'):
                    nb = vm.next_text; vm.next_text += 0x2000
                    w(nb, tgt.data())
                    load_relocs(e, sy, tgt, nb, vm)
                    off = nb - pc
                    assert -(1 << 20) <= off < (1 << 20) and off % 2 == 0
                    def jtype(o):
                        return (((o >> 20) & 1) << 31) | (((o >> 1) & 0x3ff) << 21) \
                               | (((o >> 11) & 1) << 20) | (((o >> 12) & 0xff) << 12)
                    w(pc, W(jtype(off)))
                    w(i + base, W(pc)); vm.calls[pc] = ('jmp', nb)
                else:
                    vm.calls[pc] = t
                    w(pc, W(0x8067))
                    w(i + base, W(pc))
        elif k in (26, 27):
            shn = s['st_shndx']
            try: shsec = (list(e.iter_sections())[shn] if isinstance(shn, int) and shn < len(list(e.iter_sections())) else None)
            except Exception: shsec = None
            shname = shsec.name if shsec is not None and shsec.header['sh_type'] != 'SHT_NULL' else ''
            if t in vm.data: a = vm.data[t]
            elif t == 'gsp_codec_jpeg_provider': a = vm.jpeg_tbl
            elif t == 'gsp_codec_png_provider': a = vm.png_tbl
            elif shname.startswith('.text.'):
                a = vm.next_text; vm.next_text += 0x2000
                w(a, shsec.data())
                load_relocs(e, sy, shsec, a, vm)
            else: a = 0x17000 + s['st_value']
            w(i + base, W((x & 4095) | ((a + 2048) & ~4095)) if k == 26
                   else W((x & 0xfffff) | ((a & 4095) << 20)))
        else:
            assert k in (16, 17, 44, 45, 51), (sec.name, t, k)

def make_vm(path, fn):
    # light re-do of load_vm but selecting a specific function
    vm = type('VM', (), {})()
    u = vm.u = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
    u.mem_map(B, 0x30000)
    w = vm.w = u.mem_write
    vm.r = lambda a, n: bytes(u.mem_read(a, n))
    vm.calls = {}
    vm.layout_rc = 0
    e = ELFFile(open(path, 'rb'))
    sy = e.get_section_by_name('.symtab')
    sec = e.get_section_by_name('.text.' + fn)
    vm.name = fn
    w(B, sec.data())
    vm.data = {}
    cur = D
    for s in sy.iter_symbols():
        n = s.name
        if n in ('s_codec_stats_lock',) and s['st_shndx'] != 'SHN_UNDEF':
            sz = max(s['st_size'], 4)
            vm.data[n] = cur
            w(cur, bytes(sz))
            cur += (sz + 15) & ~15
    vm.jpeg_tbl = 0x26000
    vm.next_plt = 0x19000
    vm.next_text = 0x19500
    w(vm.jpeg_tbl, bytes(64))
    pc9 = 0x19100
    w(vm.jpeg_tbl + 36, W(pc9))
    vm.calls[pc9] = 'jpeg9'
    w(pc9, W(0x8067))
    load_relocs(e, sy, sec, B, vm)
    def hook(u, p, sz, _):
        t = vm.calls[p]
        a = [u.reg_read(A0 + i) for i in range(6)]
        log = vm.trace.append
        if t == 'memset':
            assert a[2] <= 4096
            vm.w(a[0], bytes([a[1] & 0xff]) * a[2]); vm.ret = a[0]
            log((t, hex(a[0]), a[1] & 0xff, a[2]))
        elif t == 'xPortEnterCriticalTimeout':
            vm.ret = 0x99; log((t, hex(a[0]), a[1]))
        elif t == 'vPortExitCriticalMultiCore':
            log((t, hex(a[0])))
            u.reg_write(UC_RISCV_REG_PC, u.reg_read(UC_RISCV_REG_RA))
            return   # tail-jump: leaves A0 untouched
        elif t == 'gsp_image_layout_compute':
            vm.w(a[5], pack('<6I', 0x111, 0x222, 0x333, 0x444, 0x555,
                            (a[1] * a[2] * 3) & 0xffffffff))
            vm.ret = vm.layout_rc; log((t, a[0], a[1], a[2], a[3], a[4]))
        elif t == 'jpeg9':
            vm.ret = 0x77; log((t, hex(a[0]), hex(a[1]), hex(a[2])))
        elif t == 'gsp_codec_stats_merge_part_0':
            dst, blob = a[0], a[1]
            raw = vm.r(dst + 8, 128)
            bl = vm.r(blob, 128)
            c = [int.from_bytes(raw[i*4:(i+1)*4], 'little') for i in range(32)]
            b = [int.from_bytes(bl[i*4:(i+1)*4], 'little') for i in range(32)]
            c[0] = (c[0] + b[0]) & 0xffffffff
            for k in (2, 4, 6, 8, 22, 28):
                lo = c[k] + b[k]
                c[k] = lo & 0xffffffff
                c[k+1] = (c[k+1] + b[k+1] + (lo >> 32)) & 0xffffffff
            for k in (10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21,
                      24, 25, 26, 30, 31):
                c[k] = (c[k] + b[k]) & 0xffffffff
            vm.w(dst + 8, pack('<32I', *c))
            vm.ret = 0; log((t, hex(dst), hex(blob)))
        else:
            raise AssertionError('unhandled ' + t)
        u.reg_write(A0, vm.ret & 0xffffffff)
        u.reg_write(UC_RISCV_REG_PC, u.reg_read(UC_RISCV_REG_RA)
                    if p >= 0x19000 else p + 8)
    vm.hook = hook
    for p in list(vm.calls):
        u.hook_add(UC_HOOK_CODE, vm.hook, begin=p, end=p)

    def call(fnargs):
        u.reg_write(UC_RISCV_REG_SP, 0x3f000)
        u.reg_write(UC_RISCV_REG_RA, E)
        for j, v in enumerate(fnargs):
            u.reg_write(A0 + j, v)
        vm.trace = []
        u.emu_start(B, E, count=20000)
        assert u.reg_read(UC_RISCV_REG_PC) == E, fn
        return u.reg_read(A0), tuple(vm.trace)
    vm.call = call
    return vm

import os
REF = '/tmp/recon2/prebuilt_gsp_codec.o'
MINE = os.environ.get('MINE_OBJ', '/tmp/recon_build/gsp_codec_stats_check.o')

tot = Counter(); bad = Counter()
def check(group, fn, args, bufs):
    global vms
    res = []
    rc = bufs.pop('_rc', 0)
    for side, vm in vms.items():
        vm.layout_rc = rc
        for a, d in bufs.items():
            vm.w(a, d)
        res.append(vm.call(args) + (vm.r(LOCK, 8), ) +
                   tuple(vm.r(a, len(d)) for a, d in bufs.items()))
    tot[group] += 1
    if res[0] != res[1]:
        if bad[group] < 2:
            print('DIFF', group, fn, [hex(x) if isinstance(x, int) else x
                                      for x in args], 'rc=', rc,
                  'ref_trace=', res[0][1])
            for i in range(len(res[0])):
                if res[0][i] != res[1][i]:
                    print('  field', i, '\n   ref ', res[0][i], '\n   mine', res[1][i])
        bad[group] += 1

vms = {}  # per-function VMs, rebuilt in run_fn

def run_fn(fn, cases):
    run_fn_both(fn, fn, cases)

def run_fn_both(fn_ref, fn_mine, cases):
    global vms
    have = {}
    for side, path, nm in (('ref', REF, fn_ref), ('mine', MINE, fn_mine)):
        e = ELFFile(open(path, 'rb'))
        if e.get_section_by_name('.text.' + nm) is None:
            print('SKIP', nm, 'not in', side); return
        have[side] = make_vm(path, nm)
    vms = have
    for c in cases:
        check(fn_ref, fn_ref, c['args'], c['bufs'])

LOCK = 0x30000
STATS = 0x30100      # 136B
BLOB = 0x30200       # 128B
OUT = 0x30300        # 256B
IMG = 0x30400        # 60B
A2 = 0x30500
A3 = 0x30600

def rnd_stats(): return bytes(random.randrange(256) for _ in range(136))
def rnd_blob(): return bytes(random.randrange(256) for _ in range(128))

# ---- stats_snapshot ----
cases = []
for src_null, out_null in product([0, 1], [0, 1]):
    cases.append({'args': [0 if src_null else STATS, 0 if out_null else OUT],
                  'bufs': {STATS: rnd_stats(), OUT: bytes(256)}})
cases.append({'args': [STATS, OUT],
              'bufs': {STATS: bytes(136), OUT: bytes(256)}})
run_fn('gsp_codec_stats_snapshot', cases)

# ---- stats_merge_part_0 ----
cases = []
for _ in range(40):
    st = bytearray(rnd_stats()); bl = bytearray(rnd_blob())
    # inject carry-prone values
    if _ % 4 == 0:
        st[8:40] = bytes([0xff] * 32)
        bl[8:40] = bytes([0x0f] * 32)
    cases.append({'args': [STATS, BLOB],
                  'bufs': {STATS: bytes(st), BLOB: bytes(bl)}})
cases.append({'args': [STATS, BLOB],
              'bufs': {STATS: bytes(136), BLOB: bytes(128)}})
run_fn_both('gsp_codec_stats_merge_part_0', 'gsp_codec_stats_merge.part.0', cases)

# ---- stats_merge ----
cases = []
for d_null, s_null in product([0, 1], [0, 1]):
    cases.append({'args': [0 if d_null else STATS, 0 if s_null else BLOB],
                  'bufs': {STATS: rnd_stats(), BLOB: rnd_blob()}})
run_fn('gsp_codec_stats_merge', cases)

# ---- image_cache_extent (4-arg: (drop, img, out, a3)) ----
cases = []
for codec, bufz, n1, n2, n3 in product([2, 3, 7], [0, 1], [0, 1], [0, 1], [0, 1]):
    img = bytearray(60)
    img[0:4] = pack('<I', 0xdeadbeef if bufz else 0)
    img[32] = codec
    cases.append({'args': [0xDEAD0000, IMG, 0 if n2 else A2, 0 if n3 else A3]
                  if not n1 else
                  [0xDEAD0000, 0, 0 if n2 else A2, 0 if n3 else A3],
                  'bufs': {IMG: bytes(img), A2: b'\x11' * 8, A3: b'\x22' * 8}})
run_fn('gsp_codec_image_cache_extent', cases)

MAGIC = 0x30700   # mapped data page holding the 4B GRAW header

# ---- animation_patch_view ----
def imgpk(buf, ln, w, h, codec, fmt, sub):
    return pack('<7IHHBBBBB', buf, ln, 123, 7, 0, 0, 0, w, h, codec, fmt, sub,
                0, 0) + bytes(22)
cases = []
L4 = imgpk(MAGIC, 3, 4, 4, 0, 0, 0)
cases.append({'args': [IMG, A3], 'bufs': {IMG: bytes(60), A3: bytes(64)}})
cases.append({'args': [0, A3], 'bufs': {A3: bytes(64)}})
cases.append({'args': [IMG, A3], 'bufs': {MAGIC: pack('<I',0x57415247), IMG: imgpk(0, 8, 4, 4, 0, 0, 0),
                                          A3: bytes(64)}})
for ln in (3, 4, 5):
    cases.append({'args': [IMG, A3],
                  'bufs': {MAGIC: pack('<I', 0x57415247) + bytes(12),
                           IMG: imgpk(MAGIC, ln, 4, 4, 0, 0, 0),
                           A3: bytes(64)}})
cases.append({'args': [IMG, A3],
              'bufs': {MAGIC: bytes(16),
                       IMG: imgpk(MAGIC, 12, 4, 4, 0, 0, 0),
                       A3: bytes(64)}})   # magic != GRAW (zeroed page)
cases.append({'args': [IMG, 0],
              'bufs': {IMG: imgpk(MAGIC, 12, 4, 4, 0, 0, 0)}})
for rc in (0, -1):
    for ln in (16, 20, 24):
        for codec in (0, 5, 7):
            for fmt in (0, 7):
                for wv, hv in ((4, 4), (3, 5)):
                    img = bytearray(imgpk(MAGIC, ln, wv, hv, codec, fmt, 3 if fmt==7 else 0))
                    cases.append({'args': [IMG, A3],
                                  'bufs': {MAGIC: pack('<I', 0x57415247) +
                                           bytes(12),
                                           IMG: bytes(img), A3: bytes(64),
                                           '_rc': rc}})
run_fn('gsp_codec_animation_patch_view', cases)

# ---- part.0 vs Python model (mine side only; ref has no .part.0 section) ----
import importlib
vm = make_vm(MINE, 'gsp_codec_stats_merge_part_0')
part_ok = 0
for _ in range(60):
    st = bytearray(random.randrange(256) for _ in range(136))
    bl = bytearray(random.randrange(256) for _ in range(128))
    if _ % 4 == 0:
        st[8:40] = b'\xff' * 32; bl[8:40] = b'\x0f' * 32
    vm.w(STATS, bytes(st)); vm.w(BLOB, bytes(bl))
    ret, tr = vm.call([STATS, BLOB])
    got = vm.r(STATS + 8, 128)
    # model
    c = [int.from_bytes(st[8+i*4:12+i*4], 'little') for i in range(32)]
    b = [int.from_bytes(bl[i*4:i*4+4], 'little') for i in range(32)]
    c[0] = (c[0] + b[0]) & 0xffffffff
    for k in (2, 4, 6, 8, 22, 28):
        lo = c[k] + b[k]; c[k] = lo & 0xffffffff
        c[k+1] = (c[k+1] + b[k+1] + (lo >> 32)) & 0xffffffff
    for k in (10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21,
              24, 25, 26, 30, 31):
        c[k] = (c[k] + b[k]) & 0xffffffff
    exp = pack('<32I', *c)
    assert got == exp, (hex(got[0]),)
    assert tr and tr[-1][0] == 'vPortExitCriticalMultiCore', tr
    part_ok += 1
print('part.0 model matches:', part_ok)
print('tests', dict(tot), 'mismatches', dict(bad)); assert not bad
