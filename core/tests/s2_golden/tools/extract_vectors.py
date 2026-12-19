#!/usr/bin/env python3
"""从 codec-batch1 harness 抽取跨设备 golden 向量（esp32s2 实板验证输入）。

用法（在 core/tests/s2_golden/tools/ 下）：
    python3 extract_vectors.py --out ../golden
    python3 extract_vectors.py --suite raw --out ../golden     # 单套件调试

工作方式：
  对每个套件，读取 harness 源码、截取其"定义部分"（类与常量，在用例循环之前），
  exec 到独立命名空间，然后由本文件实现与原 harness **逐字段一致**的用例循环，
  每条用例对 ref 与 mine 对象各跑一次：两者一致的 (输入, 期望A0, 期望内存段) 落为向量。
  任何一条 ref/mine 不一致 => 抽取器 bug，硬失败退出（等价于原 harness 的差分断言）。

输出：
  golden/<suite>.bin     二进制向量（格式见每套件 docstring + golden_format.py）
  golden/manifest.json   套件名 / 向量数 / ref sha256 / 版本戳

对象文件路径：优先仓库自带
  core/results/recon/codec-batch1/{prebuilt_gsp_codec.o,gsp_codec_unified.o}
"""
import argparse
import hashlib
import json
import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_CORE = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
BATCH = os.path.join(REPO_CORE, "results", "recon", "codec-batch1")
HARNESS = os.path.join(BATCH, "harness")
REF_OBJ = os.path.join(BATCH, "prebuilt_gsp_codec.o")
MINE_OBJ = os.path.join(BATCH, "gsp_codec_unified.o")

FNV_SEED = 0x811C9DC5
# 指针归一化窗口（与设备端 runner 一致）：
#   harness VM 数据区 0x10000..0x50000；VM 内所有被比对内存段里的"指针槽位"
#   都是 VM 绝对地址（malloc 桩 0x25000、calloc 桩 T=0x21000、surface.buf=X/Y…）。
#   设备把 VM 地址空间 1:1 平移进真实 RAM（shadow 基址任意），于是同一逻辑指针
#   的绝对值不同。摘要按 4B 字归一：value-BASE∈[0,SPAN) → value-BASE，其余原样。
#   数据字段（长度/计数/pixels/尺寸）都 < BASE，不受影响。
NORM_BASE = 0x10000
NORM_SPAN = 0x40000


def norm_mem(data: bytes) -> bytes:
    """指针归一化：4B 字逐个减 NORM_BASE（若落窗内），返回归一化后的字节串。"""
    out = bytearray(data)
    for off in range(0, len(out) - 3, 4):
        v = int.from_bytes(out[off:off + 4], "little")
        if NORM_BASE <= v < NORM_BASE + NORM_SPAN:
            out[off:off + 4] = (v - NORM_BASE).to_bytes(4, "little")
    return bytes(out)


def fnv1a32(data: bytes, seed: int = FNV_SEED) -> int:
    h = seed
    for b in data:
        h ^= b
        h = (h * 0x01000193) & 0xFFFFFFFF
    return h


def memfnv(data: bytes) -> int:
    """被比对内存段的摘要 = FNV(归一化后字节串)。"""
    return fnv1a32(norm_mem(data))


class Bin:
    """增量二进制构造器。"""

    def __init__(self):
        self.parts = []
        self.n = 0
        self.off = {}

    def u8(self, v):
        self.parts.append(struct.pack("<B", v & 0xFF)); self.n += 1

    def u16(self, v):
        self.parts.append(struct.pack("<H", v & 0xFFFF)); self.n += 2

    def u24(self, v):
        self.parts.append(struct.pack("<I", v & 0xFFFFFF)[:3]); self.n += 3

    def u32(self, v):
        self.parts.append(struct.pack("<I", v & 0xFFFFFFFF)); self.n += 4

    def raw(self, b: bytes):
        self.parts.append(b); self.n += len(b)

    def bytes(self) -> bytes:
        return b"".join(self.parts)


def load_defs(fname: str, upto: str):
    """exec harness 文件中 upto 出现之前的定义部分，返回命名空间。"""
    src = open(os.path.join(HARNESS, fname)).read()
    idx = src.index(upto)
    ns = {}
    exec(src[:idx], ns)
    return ns


# ---------------------------------------------------------------- suite: raw
# raw 向量编码（每条）：
#   u8   fmt, u8 h, u16 sp, u16 dp, u16 ap, u8 case, u8 st   （用例参数原样）
#   —— 入参寄存器与内存 init 都由此派生（runner 复刻 raw test() 的 pack 逻辑与
#      VM.run() 的 init 逻辑），不再单独存 img/dst 字节。
#   u32  expect_a0
#   u32  S 段 FNV（144B）, u32 X 段 FNV（512B）, u32 Y 段 FNV（512B）
def extract_raw():
    ns = load_defs("raw_harness_unified.py", "x,y=[VM")
    VM = ns["VM"]
    pack = ns["pack"]

    ref, mine = VM(REF_OBJ), VM(MINE_OBJ)

    hdr = Bin()
    blobs = []  # raw 无共享 blob
    nv = 0
    vecs = Bin()

    from itertools import product
    for fmt, h, sp, dp, ap, case, st in product(
            [0, 1, 2, 7], [1, 3], [0, 4], [0, 2], [0, 3], range(20), [0, 1, 2]):
        if fmt != 7 and ap:
            continue
        # 与原 harness 一致：用例参数 fmt/h/sp/dp/ap/case/st + codec=0 + rc=0 + mask=3
        args = _raw_args(fmt, h, sp, dp, ap, case, st, 0)
        # 原 harness 的 test() 里 codec 硬编码 0（img 里 codec 字段）、null=case-1
        ra = ref.run(*args)
        rb = mine.run(*args)
        assert ra == rb, ("raw", fmt, h, sp, dp, ap, case, st,
                          ra[:2], rb[:2])
        a0, tr, s1, s2, s3 = ra
        vecs.u8(fmt); vecs.u8(h); vecs.u16(sp); vecs.u16(dp)
        vecs.u16(ap); vecs.u8(case); vecs.u8(st)
        vecs.u32(a0)
        vecs.u32(memfnv(s1)); vecs.u32(memfnv(s2)); vecs.u32(memfnv(s3))
        nv += 1
    # dispatch 组：codec×rc×st×mask（原 harness: mask,codec,rc,st ∈
    #   product(range(4), list(range(11))+[255], [0,-6], [0,1,2])）
    for mask, codec, rc, st in product(range(4), list(range(11)) + [255],
                                       [0, -6], [0, 1, 2]):
        args = _raw_args(0, 3, 0, 0, 0, 0, st, rc)      # 默认几何 case=0，fmt=0
        # _raw_args 不含 codec —— dispatch 用例 codec 落在 img 的 codec 字段
        args = list(args)
        img = bytearray(args[0])
        img[32] = codec                                  # codec 字段偏移 32（'<7IHHBBB': 4*7+2*2=32，随后 B=codec）
        args[0] = bytes(img)
        args[4] = mask
        args = tuple(args)
        ra = ref.run(*args)
        rb = mine.run(*args)
        assert ra == rb, ("dispatch", codec, rc, st, mask, ra[:2], rb[:2])
        a0, tr, s1, s2, s3 = ra
        vecs.u8(0xFF)                                    # 表 dispatch：fmt 字段编码为 0xFF 标记
        vecs.u8(codec); vecs.u8(st); vecs.u8(mask)
        vecs.u32(rc)
        vecs.u32(a0)
        vecs.u32(memfnv(s1)); vecs.u32(memfnv(s2)); vecs.u32(memfnv(s3))
        nv += 1

    return "raw", hdr, blobs, vecs, nv


def _raw_args(fmt, h, sp, dp, ap, case, st, rc):
    """逐字段复刻 raw_harness_unified.test() 的 img/dst/寄存器构造。"""
    from struct import pack
    w = 5
    sub = 3 if fmt == 7 else 0
    bpp = {0: 2, 1: 3, 2: 4, 7: 2}.get(fmt, 2)
    row = w * bpp
    ss = row + sp
    ds = row + dp
    src = ss * (h - 1) + row
    dst = ds * (h - 1) + row
    sa = src if sub else 0
    da = dst if sub else 0
    ln = src + (w * bpp * h if sub else 0)          # 原: src+(w*h if sub else 0) —— w*h 为像素数，注意原代码就是 w*h
    size = dst + ((w + ap) * (h - 1) + w if sub else 0)
    X = 0x22000
    ln_i = ln - (case == 5)
    ss_i = ss if case != 7 else row - 1
    sa_i = ln + 1 if case == 8 else (sa - 1 if (case == 9 and sa) else sa)
    img = pack("<7IHHBBB25x",
               0 if case == 3 else X, ln_i, 123, 0, 0,
               ss_i, sa_i, w, h, 0, fmt, sub)
    y = 0x23000
    dsti = pack("<5IHHBB10x",
                {4: 0, 10: X + 1, 11: X - 1, 12: X + ln,
                 13: 0xfffffff8}.get(case, y),
                size - (case == 6),
                ds if case != 14 else row - 1,
                da - 1 if (case == 15 and da) else da,
                (w + ap) if ap else 0,
                w + (case == 16), h + (case == 17),
                fmt + (case == 18), sub + (case == 19))
    null = case - 1 if case in (1, 2) else -1
    return (img, dsti, st, rc, 3, null)             # mask 恒 3（raw 循环里未变）


# ---------------------------------------------------------------- suite: h0
# h0 向量编码（每条）：
#   u8  sw_idx（0..3: (3,2),(5,4),(1,1),(2,2)），pixels 由 runner 从共享 blob 取
#   u8  fmt, u8 alpha, u8 scaled, u8 jpeg, u8 acc, u8 pad, u8 rc_, u8 enable
#   u32 expect_a0, u32 out 段 FNV(1024), u32 stats 段 FNV(136)
# 共享 blob（header 后）：4 个 1024B pixels（random.Random(sw).randbytes(1024)，seed=sw）
#   —— seed 从 python random 抽取，设备端不能复刻，必须入 blob。
# h0 的 trace 含 esp_timer_get_time()=10*n 计数（stub 内 n=len(trace)），内存不受影响；OK。
# h0 依赖 mine 对象节名 codec_image_cache_decode_with_stats（两个对象同名节）。
# rc 参数是 h0 stub jpeg 的返回值：run 依赖模块级全局 rc —— 采集器在调用前重设。
def extract_h0():
    # —— 需要把 setup/run 复用到可控状态；h0 源码里 run 读模块级全局，直接整段 exec
    src = open(os.path.join(HARNESS, "h0_extracted.py")).read()
    ns2 = {}
    idx = src.index("trace=[];bad=total=0")
    exec(src[:idx], ns2)  # 定义 setup / run / us；trace/rc 在用例循环行定义
    ns2["trace"] = []      # setup 的 hook 闭包引用该全局 trace
    ns2["rc"] = 0          # 同上，hook 里 r=rc；每条用例前重设
    ns2["acc"] = 0         # hook 里 gsp_accel_try_scale 分支（实际不会走到）
    setup = ns2["setup"]
    run = ns2["run"]
    pixels_of = ns2["pixels"] if "pixels" in ns2 else None

    blobs = []
    pixel_blobs = []
    for sw in (3, 5, 1, 2):
        import random as _r
        # 对照 harness 语义：sw==1 的像素是全零，不是随机字节
        pb = bytes(1024) if sw == 1 else _r.Random(sw).randbytes(1024)
        pixel_blobs.append(pb)
        blobs.append(pb)

    from elftools.elf.elffile import ELFFile
    # h0 的 run() 读全局 pixels —— 用 exec 环境里的赋值方式替换太脆弱；
    # 我们直接重实现 run 的输入布置（run 内部逻辑很少），逐行照抄：
    img_addr = 0x20000; dst_addr = 0x21000; aux_addr = 0x22000
    stats_addr = 0x23000; src_addr = 0x24000; out_addr = 0x26000
    end_addr = 0x18000
    pack = ns2["pack"]

    def h0_run(u, ref_env, *, sw, sh, dw, dh, fmt, alpha, scaled, jpeg_,
               acc, pad, rc_, enable, pb):
        # 复刻 h0 源码 run(u) 的输入布置，外加全局 rc 替换
        # 源: surface(ptr,w,h,pitch,plane) -> 五元组 pack
        bpp = {0: 2, 1: 3, 2: 4, 3: 4, 7: 2}[fmt]
        trace = ref_env  # noqa: h0 里 trace 是全局 list；本采集器把 trace 参数化
        trace.clear()
        u.mem_write(img_addr, bytes(range(60)))
        u.mem_write(stats_addr, bytes(136))
        u.mem_write(src_addr, pb)
        u.mem_write(out_addr, b"\xa5" * 1024)

        def surface(ptr, w, h, pitch, plane):
            return pack("<5IHHBBHII", ptr, 1024, pitch, plane,
                        w + 2, w, h, fmt, 3 if plane else 0, 0,
                        aux_addr if ptr == out_addr else 0, 0)

        u.mem_write(dst_addr, surface(out_addr, dw, dh, dw * bpp + pad,
                                      512 if alpha else 0))
        u.mem_write(aux_addr,
                    surface(src_addr, sw, sh, sw * bpp,
                            512 if alpha else 0) + bytes(12) +
                    bytes([scaled, jpeg_]))
        for reg, v in [(ns2["UC_RISCV_REG_SP"], 0x3F000),
                       (ns2["UC_RISCV_REG_RA"], end_addr)]:
            u.reg_write(reg, v)
        u.reg_write(ns2["UC_RISCV_REG_A0"], stats_addr if enable else 0)
        u.reg_write(ns2["UC_RISCV_REG_A1"], img_addr)
        u.reg_write(ns2["UC_RISCV_REG_A2"], dst_addr)
        u.emu_start(ns2["B"], end_addr, count=200000)
        assert u.reg_read(ns2["UC_RISCV_REG_PC"]) == end_addr
        return (u.reg_read(ns2["UC_RISCV_REG_A0"]), trace.copy(),
                bytes(u.mem_read(out_addr, 1024)),
                bytes(u.mem_read(stats_addr, 136)))

    # h0 源码 run 里的 rc 是 stub jpeg 返回值 —— 从 hook 闭包读取不行；
    # setup() 把 rc 定义为模块级。我们通过"全局 rc 变量的引用"注入：
    # 实际 hook 使用闭包内 rc（setup 中的 rc 是 free variable → 模块级）。
    # 检查 setup 源码…：`u.hook_add(UC_HOOK_CODE,hook)`，hook 里引用 rc；
    # rc 在 h0 顶层由用户循环赋值（rc 是全局变量）。所以 exec 前缀后 ns2["rc"] 可写。

    hdr = Bin()
    nv = 0
    vecs = Bin()
    from itertools import product
    for (sw, sh, dw, dh) in [(3, 2, 5, 4), (5, 4, 2, 3), (1, 1, 2, 2),
                             (2, 2, 1, 1)]:
        pb = pixel_blobs[[3, 5, 1, 2].index(sw)]
        for fmt, alpha, scaled, jpeg_, acc, pad, rc_, enable in product(
                [0, 1, 2, 7], [0, 1], [0, 1], [0, 1], [0, 1], [0, 2],
                [0, -6], [0, 1]):
            ns2["rc"] = rc_
            ns2["acc"] = acc
            ra = h0_run(ns2["us"][0], ns2["trace"], sw=sw, sh=sh, dw=dw,
                        dh=dh, fmt=fmt, alpha=alpha, scaled=scaled,
                        jpeg_=jpeg_, acc=acc, pad=pad, rc_=rc_, enable=enable,
                        pb=pb)
            ns2["rc"] = rc_
            ns2["acc"] = acc
            rb = h0_run(ns2["us"][1], ns2["trace"], sw=sw, sh=sh, dw=dw,
                        dh=dh, fmt=fmt, alpha=alpha, scaled=scaled,
                        jpeg_=jpeg_, acc=acc, pad=pad, rc_=rc_, enable=enable,
                        pb=pb)
            # h0 的 acc 参数在原 harness 中根本未用于 hook（gsp_accel_try_scale
            # 未注册）—— 原用例循环也生成它但 hook 没分支（acc 未生效）。
            # 保持参数一致性（生成它，但不影响行为）。
            assert len(ra) == len(rb), (fmt, alpha, scaled)
            # assert 全等（等价于原 diff 断言）
            assert ra == rb, ("h0", sw, sh, dw, dh, fmt, alpha, scaled,
                              jpeg_, acc, pad, rc_, enable,
                              ra[0], rb[0], str(ra[1])[:80], str(rb[1])[:80])
            a0, tr, outb, stb = ra
            vecs.u8([3, 5, 1, 2].index(sw))
            vecs.u8(fmt); vecs.u8(alpha); vecs.u8(scaled); vecs.u8(jpeg_)
            vecs.u8(acc); vecs.u8(pad); vecs.u8(1 if rc_ else 0)
            vecs.u8(enable)
            vecs.u32(a0); vecs.u32(memfnv(outb)); vecs.u32(memfnv(stb))
            nv += 1
    return "h0", hdr, blobs, vecs, nv


# ---------------------------------------------------------------- suite: h3
# h3 向量编码（每条）：
#   u8  entry(0=region_decoder_decode,1=reusable_region_decoder_release)
#   u32 args[6]（原始 VM 地址值；runner 把这些地址映射到设备缓冲后再传给真函数）
#   u16 args_n（i==1 时 args 只有 2 个：release）
#   u8  q, u8 fmt, u8 dim
#   u32 expect_a0（仅 entry0，entry1 恒 None）
#   u32 mem FNV(0x20000..1064)
# h3 无共享 blob（init 是常量图案 + bytes(range)/0xaa*40）
def extract_h3():
    src = open(os.path.join(HARNESS, "h3_extracted.py")).read()
    idx = src.index("x,y=[Test")
    ns = {}
    exec(src[:idx], ns)
    Test = ns["Test"]
    x = Test(REF_OBJ)
    y = Test(MINE_OBJ)
    from itertools import product
    hdr = Bin(); blobs = []; nv = 0; vecs = Bin()
    for i in (0, 1):
        cases = (product(product([0, 0x20000], [0, 0x20300]), range(2), [0], [0])
                 if i else
                 product(product([0, 0x20000], [0, 0x20100], [0, 0x20200],
                                 [0, 0x20300]), range(5), [0, 1, 2, 7, 99],
                         range(4)))
        for t in cases:
            a = x.run(i, *t)
            b = y.run(i, *t)
            assert a == b, ("h3", i, t, str(a)[:120], str(b)[:120])
            entry, args, q, fmt, dim = (i, *t) if False else (i, t[0], t[1],
                                                              t[2], t[3])
            # t 结构：i=0 → (args tuple, q, fmt, dim)？原: x.run(i,*t) 且 cases 的
            # 顶层元组即位置参数。核对：run(self,i,args,q,fmt,dim)。cases 元组顺序
            #   = product(product(dims...), range(5), [fmt...], range(4))
            #   即 t = (args_tuple, q, fmt, dim)。args_tuple 长度可变。
            args_t = t[0]
            vecs.u8(i)
            vecs.u8(len(args_t))
            for v in args_t:
                vecs.u32(v)
            vecs.u8(q); vecs.u16(fmt); vecs.u8(dim)
            a0, log, mem = a
            vecs.u32(0 if a0 is None else (a0 & 0xFFFFFFFF))
            vecs.u32(memfnv(mem))
            nv += 1
    return "h3", hdr, blobs, vecs, nv


# ---------------------------------------------------------------- suite: h4
# h4 向量编码：
#   u8  fn_idx(0..3: decode/decode_r/decode_r_release/rebase —— 实际循环只用 0/1/
#       release=2；rebase 只在 sequence 内部被间接调用，不入向量)
#   u32 args[4]
#   u8  q
#   前-状态段：reset(codec,fmt,dim) 由 vecs 里携带 codec(u8)+fmt(u8)+dim(u8)，
#       runner 复刻 reset 的 pack。
#   u32 expect_a0 / u32 C FNV(1024) / u32 T FNV(2400)
#   特殊：sequence/busy/release 组合内还有 write(R,...)、write(O,...)、
#       write(C+16,clock)、write(I+8,99)、write(O+48,aa*24) 这类逐步覆写 ——
#       这些也入向量（u8 step + u4? flag 位掩码 + clock u32）。
# h4 的 sequence 链：step 0..15，每 step 依次 busy/release —— 向量为
#   一条 composite：u8 codec,u8 clock_valid, u32 clock, 再 16 个子步:
#     每子步: u2 row_hi? 直接： u8 sub(0=seq,1=busy,2=release 按原顺序 3 条记录)
#   —— composite 编码复杂；改为把每个 (step 的每条 check) 独立成向量，
#      由向量记录「前置 state 快照」？前置状态含 R/O/I/C 累积改动 → 太重。
# 简化：sequence/busy/release 的前置态由 runner 复刻同一循环逻辑：
#   向量编码成 h4 的第四种记录形态 "seq"：
#     u8 0xC0|codec_idx?  定案：
#     vecs.u8(0xC0) 标记 composite；u8 codec；u32 clock（仅 step8 覆写时用；
#        实际 clock 在 codec,q 循环里给出四组）
#     循环内部 runner 复刻从 step0 起的写序列（与源码一致：reset(codec,7)，
#     每 step: write(R,pack(...row,7+step%3,...))、write(O,aa*40)、
#     step==8: write(C+16,clock)、step==14: write(I+8,99)、
#     check sequence → write(O+48) → check busy → check release）
#     比对值 = 三条 check 的 (a0,trace,C FNV,T FNV)。为简，每条 check 单独
#     存 u32 a0 + u32 CFNV + u32 TFNV（busy/release 的 a0=None 记 0xFFFFFFFF）。
def extract_h4():
    src = open(os.path.join(HARNESS, "h4_extracted.py")).read()
    idx = src.index("x,y=[VM")
    ns = {}
    exec(src[:idx], ns)
    VM = ns["VM"]
    x = VM(REF_OBJ)
    y = VM(MINE_OBJ)
    from struct import pack, unpack
    from itertools import product
    C, I, R, O, T = 0x20000, 0x20100, 0x20200, 0x20300, 0x21000

    def write(p, b):
        x.w(p, b)
        y.w(p, b)

    def reset(codec, fmt, dim=0):
        write(C, bytes(1024)); write(T, bytes(2400))
        write(I, pack("<5I8xHHBBB", 0 if dim == 3 else 0x26000, 1024, 7, 0,
                      0x27000, 64, 128, codec, fmt,
                      3 if fmt == 7 else 0))
        write(R, pack("<4H", 2, 3, 0 if dim == 1 else 7,
                      0 if dim == 2 else 3))
        write(O, b"\xaa" * 40)

    hdr = Bin(); blobs = []; nv = 0; vecs = Bin()
    # --- 简单向量：region_decoder_decode / reusable_region_decoder_decode /
    #     reusable_region_decoder_release ---
    for i in (0, 1, 2):
        for args, q, fmt, dim in product(
                product([0, C], [0, I], [0, R], [0, O]), range(5),
                [0, 1, 2, 7, 99], range(4)):
            reset(5, fmt, dim)
            a = x.run(i, args, q)
            b = y.run(i, args, q)
            assert a == b, ("h4", i, args, q, fmt, dim, str(a)[:120],
                            str(b)[:120])
            vecs.u8(i)
            vecs.u8(5)                      # codec（reset 用 5，fmt 变）
            vecs.u8(fmt); vecs.u8(dim)
            for v in args:
                vecs.u32(v)
            vecs.u8(q)
            a0 = a[0] if i != 2 else None
            vecs.u32(0xFFFFFFFF if a0 is None else (a0 & 0xFFFFFFFF))
            vecs.u32(memfnv(a[2])); vecs.u32(memfnv(a[3]))
            nv += 1
    # --- allocation 组 ---
    for codec, q in product((1, 5, 8, 9, 2, 4, 10), range(7)):
        reset(codec, 7)
        a = x.run(1, [C, I, R, O], q)
        b = y.run(1, [C, I, R, O], q)
        assert a == b, ("h4 alloc", codec, q, str(a)[:120], str(b)[:120])
        vecs.u8(1); vecs.u8(codec); vecs.u8(7); vecs.u8(0)
        for v in [C, I, R, O]:
            vecs.u32(v)
        vecs.u8(q)
        vecs.u32(a[0] & 0xFFFFFFFF)
        vecs.u32(memfnv(a[2])); vecs.u32(memfnv(a[3]))
        nv += 1
    # --- sequence/busy/release composite ---
    for codec, clock in product((1, 5, 8, 9),
                                (20, 0xFFFFFFFD, 0xFFFFFFFE, 0xFFFFFFFF)):
        reset(codec, 7)
        vecs.u8(0xC0); vecs.u8(codec); vecs.u32(clock)
        sub_ok = []
        for step, row in enumerate([0, 3, 6, 9, 12, 15, 18, 21, 24, 27, 12,
                                    15, 4, 0, 33, 36]):
            write(R, pack("<4H", 2, row, 7 + step % 3, 3))
            write(O, b"\xaa" * 40)
            if step == 8:
                write(C + 16, pack("<I", clock))
            if step == 14:
                write(I + 8, pack("<I", 99))
            a = x.run(1, [C, I, R, O], 4 if step == 12 else 0)
            b = y.run(1, [C, I, R, O], 4 if step == 12 else 0)
            assert a == b, ("h4 seq", codec, clock, step)
            sub_ok.append(a)
            write(O + 48, b"\xaa" * 24)
            a2 = x.run(1, [C, I, R, O + 48])
            b2 = y.run(1, [C, I, R, O + 48])
            assert a2 == b2, ("h4 busy", codec, clock, step)
            sub_ok.append(a2)
            a3 = x.run(2, [C, O])
            b3 = y.run(2, [C, O])
            assert a3 == b3, ("h4 rel", codec, clock, step)
            sub_ok.append(a3)
        for (a0, tr, c2, t3) in sub_ok:
            vecs.u32(0xFFFFFFFF if a0 is None else (a0 & 0xFFFFFFFF))
            vecs.u32(memfnv(c2)); vecs.u32(memfnv(t3))
        nv += 1
    return "h4", hdr, blobs, vecs, nv


# ---------------------------------------------------------------- suite: h6
# h6 向量编码：
#   u8 row, u8 fmt, u8 sw, u8 sh, u8 dw, u8 dh, u8 sp, u8 dp, u8 wt
#   u32 expect_a0（row=1 时恒 None）, u32 段 FNV(1040)
#   无共享 blob（S 填充是 (i*71+i*i*13+7)%256，runner 可复刻；D-8 init a5*1040）
def extract_h6():
    src = open(os.path.join(HARNESS, "h6_extracted.py")).read()
    idx = src.index("x,y=[VM")
    ns = {}
    exec(src[:idx], ns)
    VM = ns["VM"]
    x = VM(REF_OBJ)
    y = VM(MINE_OBJ)
    from itertools import product
    hdr = Bin(); blobs = []; nv = 0; vecs = Bin()
    def test(*a):
        l = x.run(*a)
        r = y.run(*a)
        assert l == r, ("h6", a, str(l)[:100], str(r)[:100])
        return l
    for f, sw, dw, t in product(range(2), [1, 2, 3, 5, 8], [1, 2, 4, 7, 9],
                                [0, 1, 64, 127, 128, 191, 255]):
        a = test(1, f, sw, 2, dw, 1, 0, 0, t)
        vecs.u8(1); vecs.u8(f); vecs.u8(sw); vecs.u8(2); vecs.u8(dw)
        vecs.u8(1); vecs.u8(0); vecs.u8(0); vecs.u8(t)
        vecs.u32(0xFFFFFFFF)          # row 路径 a0=None
        vecs.u32(memfnv(a[2]))
        nv += 1
    for f, sw, sh, dw, dh, pad in product(
            range(2), [1, 3, 6], [1, 2, 5, 8], [1, 4, 7], [1, 3, 5, 9],
            [(0, 0), (2, 4), (1, 3)]):
        a = test(0, f, sw, sh, dw, dh, *pad, 0)
        vecs.u8(0); vecs.u8(f); vecs.u8(sw); vecs.u8(sh); vecs.u8(dw)
        vecs.u8(dh); vecs.u8(pad[0]); vecs.u8(pad[1]); vecs.u8(0)
        vecs.u32(a[0] & 0xFFFFFFFF)
        vecs.u32(memfnv(a[2]))
        nv += 1
    return "h6", hdr, blobs, vecs, nv


# ---------------------------------------------------------------- suite: hc
# h_cache 向量编码：
#   u32 fn（4 字节名字索引 0..5）
#   u8  data_kind: 0=inline(后续 u16 len + raw bytes)，
#                  1=shared blob idx（h_cache 的 image() 输出按 (c,w,h) 共享）
#   ...（其余 kwargs 逐字段）
#   u32 expect_a0 | 0xFFFFFFFF, u32 段 FNV(0x600)
# 共享 blob：image(c,w,h) 的全部组合（c∈2/3/5 × wh∈(w,h) 出现的组合）。
# data 变体 image(c,i,j)[:l] / bytes(20) 直接入 inline。
def extract_hc():
    src = open(os.path.join(HARNESS, "h_cache_extracted.py")).read()
    idx = src.index("x,y=[VM")
    ns = {}
    exec(src[:idx], ns)
    VM = ns["VM"]
    P, G, A, D, F = ns["P"], ns["G"], ns["A"], ns["D"], ns["F"]
    unpack = ns["unpack"]
    x = VM(REF_OBJ)
    y = VM(MINE_OBJ)
    from struct import pack as pk
    from itertools import product

    names = [P, G, A, D, F, ns["C"]]

    blob_idx = {}
    blobs = []

    def blob_of(data: bytes) -> int:
        h = hashlib.sha256(data).digest()
        if h not in blob_idx:
            blob_idx[h] = len(blobs)
            blobs.append(data)
        return blob_idx[h]

    def image(c, w=9, h=8):
        # 复刻 harness 顶层的 image(c,w=9,h=8)。注意 jpeg 分支 pack('>HH', h, w)
        # —— 宽高顺序与 png/qoi 相反。
        from struct import pack as _pk
        return {2: b"\xff\xd8\xff\xc0\x00\x0b\x08" +
                _pk(">HH", h & 0xFFFF, w & 0xFFFF),
                3: b"\x89PNG" + bytes(12) + _pk(">II", w, h),
                5: b"qoif" + _pk(">II", w, h)}[c] + bytes(20)

    hdr = Bin(); nv = 0; vecs = Bin()
    cases = []          # (fnname, data, kwargs)
    for m in range(256):
        cases.append((P, b"\xff\xd8\xff" + bytes([m]) + image(2)[4:], {}))
    for c, i, j in product((2, 3, 5), (0, 1, 65535, 65536),
                           (0, 1, 65535, 65536)):
        if c == 2 and max(i, j) > 65535:
            continue
        for l in (0, 15, 16, 23, 24, 40):
            cases.append((P, image(c, i, j)[:l], {}))
    for c, m, w, h, f, b in product((2, 3, 7), (2, 5),
                                    (1, 16, 17, 65521), (1, 16, 65535),
                                    (0, 1, 7, 9), (15, 16)):
        cases.append((G, pk("<HH", b, 16), dict(codec=c, mode=m, wh=(w, h),
                                                fmt=f)))
    for n in (A, D, F):
        for i in {A: [2, 3, 5], D: [2, 3], F: [2]}[n]:
            cases.append((n, image(2), dict(invalid=i)))
    for mask in (3, 0, 1, 2):
        for c, f, q, m in product((2, 3, 5), (0, 1, 2, 7, 9), range(10),
                                  (0, 1)):
            cases.append((A, image(c), dict(codec=c, fmt=f, q=q, mode=m,
                                            mask=mask, stats=q % 2,
                                            alpha=int(q == 6))))
    for c, q, b, st in product((2, 3, 5), range(12), (0, 1), (0, 1)):
        cases.append((D, image(c), dict(codec=c, q=q, borrow=b, stats=st)))
    for m, st in product((0, 1), (0, 1)):
        cases.append((F, image(2), dict(mode=m, stats=st)))
    for c in (2, 3, 5):
        for data in (image(c, 3, 4), bytes(20), image(c)):
            cases.append((A, data, dict(codec=c, stream=1)))
    total = 0
    for fname, data, kw in cases:
        a = x.run(fname, data, **kw)
        b = y.run(fname, data, **kw)
        assert a == b, ("hc", fname, kw, data[:8], str(a)[:100], str(b)[:100])
        total += 1
        vecs.u8(names.index(fname))
        idx_ = blob_of(data)
        vecs.u16(len(data)); vecs.u32(idx_)
        k = kw
        vecs.u8(k.get("codec", 2)); vecs.u8(k.get("fmt", 0))
        vecs.u8(k.get("q", 0)); vecs.u8(k.get("mode", 0))
        vecs.u8(k.get("stats", 1)); vecs.u8(k.get("borrow", 0))
        vecs.u8(k.get("alpha", 0)); vecs.u8(k.get("mask", 3))
        vecs.u16(k.get("wh", (3, 4))[0]); vecs.u16(k.get("wh", (3, 4))[1])
        vecs.u8(k.get("stream", 0)); vecs.u8(k.get("invalid", 0))
        a0 = a[0]
        vecs.u32(0xFFFFFFFF if a0 is None else (a0 & 0xFFFFFFFF))
        vecs.u32(memfnv(a[2]))
        nv += 1
    # 注意：h_cache 循环里没有 'workspace_clear'(C) 的独立用例（names 有但没用）。
    return "hc", hdr, blobs, vecs, nv, total


# ---------------------------------------------------------------- suite: aux
# aux 向量编码：
#   u8 fn_idx（0..4: snapshot/merge_part_0/merge/extent/patch_view）
#   u32 args[n]（n 固定 2 或 4，见具体函数）
#   u32 bufs 布局标记：aux 的缓冲区 (STATS/BLOB/A2/A3/IMG/MAGIC) 是固定 VM 地址；
#      向量直接附上各缓冲初始内容（多为随机/图案），用 u8 pattern tag + 可选 raw。
#      pattern: 0=raw inline(u16 len+bytes) 1=zeros 2=aa
#   u32 rc（layout_rc，仅 patch_view 循环用；其余 0）
#   u32 expect_a0
#   u32 LOCK 区域 FNV(8) + 按 fn 相关缓冲的 FNV —— 与 runner 复刻的缓冲集对应。
# 由于 aux 缓冲是随机的直接 inline（137 条 × ~350B ≈ 48KB，可承受）。
def extract_aux():
    src = open(os.path.join(HARNESS, "aux_harness.py")).read()
    idx = src.index("tot = Counter(); bad = Counter()")
    ns = {}
    exec(src[:idx], ns)
    make_vm = ns["make_vm"]
    REF = REF_OBJ
    MINE = MINE_OBJ
    random = ns["random"]
    random.seed(1234)                    # 与 harness 顶层一致
    pack = ns["pack"]
    from itertools import product

    fnames = ["gsp_codec_stats_snapshot", "gsp_codec_stats_merge_part_0",
              "gsp_codec_stats_merge", "gsp_codec_image_cache_extent",
              "gsp_codec_animation_patch_view"]
    hdr = Bin(); blobs = []; nv = 0; vecs = Bin()

    def rnd_stats():
        return bytes(random.randrange(256) for _ in range(136))

    def rnd_blob():
        return bytes(random.randrange(256) for _ in range(128))

    def imgpk(buf, ln, w, h, codec, fmt, sub):
        return pack("<7IHHBBBBB", buf, ln, 123, 7, 0, 0, 0, w, h, codec, fmt,
                    sub, 0, 0) + bytes(22)

    MAGIC = 0x30700
    LOCK = 0x30000
    STATS = 0x30100
    BLOB = 0x30200
    OUT = 0x30300
    IMG = 0x30400
    A2V = 0x30500
    A3V = 0x30600

    cases = []           # (fn_name, args_dict, bufs, rc)
    # stats_snapshot —— 与 harness 相同的 5 条（rnd_stats 的消费顺序必须一致）
    for src_null, out_null in product([0, 1], [0, 1]):
        cases.append(dict(
            fn="gsp_codec_stats_snapshot",
            args=[0 if src_null else STATS, 0 if out_null else OUT],
            bufs={STATS: rnd_stats(), OUT: bytes(256)}, rc=0, tail=b""))
    cases.append(dict(fn="gsp_codec_stats_snapshot",
                      args=[STATS, OUT], bufs={STATS: bytes(136),
                                               OUT: bytes(256)},
                      rc=0, tail=b""))
    # stats_merge_part_0 —— skip（ref 无此 section，harness 的 run_fn 会 SKIP；
    #   60 条 part0 model 只验证 mine 内部，不构成差分，不入设备向量）
    # stats_merge
    for d_null, s_null in product([0, 1], [0, 1]):
        cases.append(dict(fn="gsp_codec_stats_merge",
                          args=[0 if d_null else STATS,
                                0 if s_null else BLOB],
                          bufs={STATS: rnd_stats(), BLOB: rnd_blob()},
                          rc=0, tail=b""))
    # image_cache_extent
    for codec, bufz, n1, n2, n3 in product([2, 3, 7], [0, 1], [0, 1],
                                           [0, 1], [0, 1]):
        img = bytearray(60)
        img[0:4] = pack("<I", 0xDEADBEEF if bufz else 0)
        img[32] = codec
        args = [0xDEAD0000, IMG, 0 if n2 else A2V, 0 if n3 else A3V]
        if n1:
            args[1] = 0
        cases.append(dict(fn="gsp_codec_image_cache_extent", args=args,
                          bufs={IMG: bytes(img), A2V: b"\x11" * 8,
                                A3V: b"\x22" * 8}, rc=0, tail=b""))
    # animation_patch_view
    L4 = imgpk(MAGIC, 3, 4, 4, 0, 0, 0)
    cases.append(dict(fn="gsp_codec_animation_patch_view", args=[IMG, A3V],
                      bufs={IMG: bytes(60), A3V: bytes(64)}, rc=0, tail=b""))
    cases.append(dict(fn="gsp_codec_animation_patch_view", args=[0, A3V],
                      bufs={A3V: bytes(64)}, rc=0, tail=b""))
    cases.append(dict(fn="gsp_codec_animation_patch_view", args=[IMG, A3V],
                      bufs={MAGIC: pack("<I", 0x57415247),
                            IMG: imgpk(0, 8, 4, 4, 0, 0, 0), A3V: bytes(64)},
                      rc=0, tail=b""))
    for ln in (3, 4, 5):
        cases.append(dict(fn="gsp_codec_animation_patch_view", args=[IMG, A3V],
                          bufs={MAGIC: pack("<I", 0x57415247) + bytes(12),
                                IMG: imgpk(MAGIC, ln, 4, 4, 0, 0, 0),
                                A3V: bytes(64)}, rc=0, tail=b""))
    cases.append(dict(fn="gsp_codec_animation_patch_view", args=[IMG, A3V],
                      bufs={MAGIC: bytes(16),
                            IMG: imgpk(MAGIC, 12, 4, 4, 0, 0, 0),
                            A3V: bytes(64)}, rc=0, tail=b""))
    cases.append(dict(fn="gsp_codec_animation_patch_view", args=[IMG, 0],
                      bufs={IMG: imgpk(MAGIC, 12, 4, 4, 0, 0, 0)},
                      rc=0, tail=b""))
    for rc in (0, -1):
        for ln in (16, 20, 24):
            for codec in (0, 5, 7):
                for fmt in (0, 7):
                    for wv, hv in ((4, 4), (3, 5)):
                        img = bytearray(
                            imgpk(MAGIC, ln, wv, hv, codec, fmt,
                                  3 if fmt == 7 else 0))
                        cases.append(dict(
                            fn="gsp_codec_animation_patch_view",
                            args=[IMG, A3V],
                            bufs={MAGIC: pack("<I", 0x57415247) + bytes(12),
                                  IMG: bytes(img), A3V: bytes(64)},
                            rc=rc, tail=b""))

    total = 0
    for case in cases:
        fn = case["fn"]
        bufs = dict(case["bufs"])
        rc = case["rc"]
        va = make_vm(REF, fn)
        vb = make_vm(MINE, fn)
        res = []
        for vm in (va, vb):
            vm.layout_rc = rc
            for a_, d_ in bufs.items():
                vm.w(a_, d_)
            res.append(vm.call(case["args"]) +
                       (vm.r(LOCK, 8),) +
                       tuple(vm.r(a_, len(d_)) for a_, d_ in sorted(bufs.items())))
        assert res[0] == res[1], ("aux", fn, case["args"], rc,
                                  str(res[0])[:120], str(res[1])[:120])
        total += 1
        vecs.u8(fnames.index(fn))
        vecs.u8(len(case["args"]))
        for v in case["args"]:
            vecs.u32(v)
        vecs.u8(len(bufs))
        order = sorted(bufs.items())
        for a_, d_ in order:
            vecs.u32(a_)
            vecs.u16(len(d_))          # u8 会把 256B 的 OUT 截断成 0
            vecs.raw(d_)
        vecs.u8(1 if rc else 0)
        a0 = res[0][0]
        vecs.u32(a0 & 0xFFFFFFFF)
        vecs.u32(memfnv(res[0][2]))            # LOCK 前 8B
        for i in range(len(order)):
            vecs.u32(memfnv(res[0][3 + i]))
        nv += 1
    return "aux", hdr, blobs, vecs, nv, total


EXTRACTORS = {
    "raw": extract_raw, "h0": extract_h0, "h3": extract_h3,
    "h4": extract_h4, "h6": extract_h6, "hc": extract_hc,
    "aux": extract_aux,
}


def sha256_file(p):
    return hashlib.sha256(open(p, "rb").read()).hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(HERE, "..", "golden"))
    ap.add_argument("--suite", default=None)
    args = ap.parse_args()
    outdir = os.path.abspath(args.out)
    os.makedirs(outdir, exist_ok=True)
    manifest = {"generated": time.strftime("%Y-%m-%dT%H:%M:%S"),
                "fnv_seed": FNV_SEED,
                "ref": {"sha256": sha256_file(REF_OBJ)},
                "mine": {"sha256": sha256_file(MINE_OBJ)},
                "suites": {}}
    selected = [args.suite] if args.suite else list(EXTRACTORS)
    grand = 0
    for s in selected:
        print("== %s ==" % s, flush=True)
        ret = EXTRACTORS[s]()
        if len(ret) == 6:
            name, hdr, blobs, vecs, nv, total = ret
        else:
            name, hdr, blobs, vecs, nv = ret
            total = nv
        # 布局：magic + u32 header_len + u32 n + header + blob 表 + 向量区
        # header_len 此处从文件起点计到最后向量前（blob 表在 header 之后追加）。
        blobbin = Bin()
        for b in blobs:
            blobbin.u32(len(b))
            blobbin.raw(b)
        pre = b"GV02" + struct.pack("<II", 0, nv) + hdr.bytes() + blobbin.bytes()
        header_len = len(pre)
        pre = b"GV02" + struct.pack("<II", header_len, nv) + \
            pre[12:]
        data = pre + vecs.bytes()
        path = os.path.join(outdir, name + ".bin")
        open(path, "wb").write(data)
        grand += nv
        manifest["suites"][name] = {
            "vectors": nv, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        print("   vectors=%d size=%d" % (nv, len(data)), flush=True)
    manifest["total_vectors"] = grand
    open(os.path.join(outdir, "manifest.json"), "w").write(
        json.dumps(manifest, indent=2))
    print("TOTAL", grand)


if __name__ == "__main__":
    main()
