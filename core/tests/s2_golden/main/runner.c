/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 */
/*
 * s2_golden runner — 嵌入向量在真 ESP32-S2 上逐条执行并比对。
 *
 * 向量格式的唯一权威 = core/tests/s2_golden/tools/extract_vectors.py
 * （2026-12-18 对全部 7 个 .bin 的 stride 穿走 + 关键字节复核定稿）：
 *   raw : 26B 主记录（10B 头 u8 fmt,u8 h,u16 sp,u16 dp,u16 ap,u8 case,
 *         u8 st + u32 a0 + u32 S(144)/X(512)/Y(512) 三个段摘要）
 *         / 0xFF 开头 24B dispatch（u8 codec,u8 st,u8 mask + u32 rc +
 *         同 16B 尾）；2688 条
 *   h0  : 21B [u8 sw_idx,u8 fmt,u8 alpha,u8 scaled,u8 jpeg,u8 acc,u8 pad,
 *         u8 rc01,u8 enable] + u32 a0 + u32 out(1024) + u32 stats(136)；
 *         共享 blob 表（header 区 (u32 len,bytes)）= 4×1024B pixels，
 *         按 sw_idx 取（rec0 与 blob 表偏移已对真 .bin 复核）
 *   h3  : u8 entry,u8 nargs,nargs×u32 args,u8 q,u16 fmt,u8 dim,
 *         u32 a0,u32 mem(1064)；entry0（nargs=4）30B / entry1（nargs=2）
 *         22B —— 1600+8=1608 条
 *   h4  : simple 33B [u8 fn,u8 codec,u8 fmt,u8 dim,4×u32 args,u8 q,
 *         u32 a0,u32 Cfnv,u32 Tfnv]（fn=2 也编码 4 个 args 槽）；
 *         composite 582B [u8 0xC0,u8 codec,u32 clock] + 48×12B
 *         （16 步 × seq/busy/release）；4849+16=4865 条
 *   h6  : 17B [u8 row,u8 fmt,u8 sw,u8 sh,u8 dw,u8 dh,u8 sp,u8 dp,u8 wt]
 *         + u32 a0 + u32 D-8 段；350 row + 864 full = 1214 条
 *   hc  : 29B [u8 fn,u16 dlen,u32 blob_idx,u8 codec,u8 fmt,u8 q,u8 mode,
 *         u8 stats,u8 borrow,u8 alpha,u8 mask,u16 wh_w,u16 wh_h,
 *         u8 stream,u8 invalid,u32 a0,u32 Ifnv]；blob 表 436 项
 *   aux : 变长 [u8 fn,u8 nargs,nargs×u32,u8 nbuf,nbuf×(u32 addr,
 *         u16 len,bytes),u8 rc01,u32 a0,u32 LOCKfnv,nbuf×u32 buffnv]；
 *         137 条（实测分布 snapshot5/merge4/extent48/patch80；fn=1 不入）
 *
 * None-编码（extract_vectors.py 逐套件核实）：h3 a0 None→0；h4/hc/h6 →
 * 0xFFFFFFFF；aux 直接编码真实值（snapshot &lock → 0x30000）；raw 恒真值。
 *
 * 摘要 = FNV-1a32 且先做 4B 字级指针归一（设备指针 ∈ [shadow,+size) →
 * VM 逻辑值）。A0 走同一 norm。harness"fresh VM per vector"= 每向量全
 * shadow 清零（vm_fresh）——aux 的未写缓冲（如 MAGIC）读 stale-zero 也一致。
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>

#include "harness_replica.h"
#include <stdio.h>

/* ---- 真函数入口（被测 TU / harness_replica.c 提供） ------------------- */
extern int  region_decoder_decode(void *self, const void *img,
                                  const void *rect, void *out);
extern int  reusable_region_decoder_decode(void *self, const void *img,
                                           const void *rect, void *out);
extern void reusable_region_decoder_release(void *self, void **slotp);
extern long gsp_codec_scale_row(uint8_t *dst, long w, const uint8_t *s0,
                                const uint8_t *s1, long sw, long w1,
                                long fmt);
extern int  gsp_image_probe(const uint8_t *data, uint32_t len,
                            uint8_t *out_codec, uint16_t *out_w,
                            uint16_t *out_h);
extern int  gsp_codec_probe_geometry_unusable(const void *img, int codec,
                                              int pw, int ph);
extern int  gsp_codec_image_cache_prepare(void *stats, void *img, void *dst,
                                          long mode, void **out_ws);
extern int  gsp_codec_image_cache_decode(void *stats, void *img, void *dst);
extern void gsp_codec_image_cache_release(void *ctx, void *ws);
extern void *gsp_codec_stats_snapshot(void *src, void *out);
extern void  gsp_codec_stats_merge(void *dst, const void *src);
extern int   gsp_codec_image_cache_extent(void *unused_a0, const void *img,
                                          void *out, void *a3);
extern int   gsp_codec_animation_patch_view(void *img, void *out);
extern const void *golden_stats_lock_addr(void);
extern int   gsp_golden_raw_dsws(const void *img, void *dst, void *stats);
extern int   gsp_golden_cicdws(uint32_t *stats, void *img, void *dst);
extern long  gsp_golden_scale_software_true(void *dstbuf, long dw, long dh,
                                            long dstride,
                                            const uint8_t *srcbuf,
                                            long sw, long sh, long srclen,
                                            uint8_t fmt);

/* ---- 嵌入向量（target_add_binary_data → _binary_<pathname>_start/end） ----
 * 符号名由 CMake 按文件路径生成（'/' 和 '.' → '_'）；这里显式声明真名并
 * 以宏映射到 runner 里的 golden_*_bin 引用（避免依赖生成器的别名机制）。 */
extern const uint8_t _binary_golden_raw_bin_start[];
extern const uint8_t _binary_golden_h0_bin_start[];
extern const uint8_t _binary_golden_h3_bin_start[];
extern const uint8_t _binary_golden_h4_bin_start[];
extern const uint8_t _binary_golden_h6_bin_start[];
extern const uint8_t _binary_golden_hc_bin_start[];
extern const uint8_t _binary_golden_aux_bin_start[];

#define golden_raw_bin _binary_golden_raw_bin_start
#define golden_h0_bin  _binary_golden_h0_bin_start
#define golden_h3_bin  _binary_golden_h3_bin_start
#define golden_h4_bin  _binary_golden_h4_bin_start
#define golden_h6_bin  _binary_golden_h6_bin_start
#define golden_hc_bin  _binary_golden_hc_bin_start
#define golden_aux_bin _binary_golden_aux_bin_start

/* ---- FNV-1a32（与宿主 extract_vectors.py 的 fnv1a32 一致） ------------- */
static uint32_t fnv1a(const uint8_t *p, size_t n)
{
    uint32_t h = 0x811C9DC5u;
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x01000193u;
    }
    return h;
}

/* ---- 段摘要：先把 4B 字内的设备指针归一为 VM 值再 FNV ------------------ */
static uint32_t memfnv(const void *p, size_t n)
{
    static uint8_t scratch[4096];   /* 最大段 0x600/1024/2400 → 4096 足够   */
    const uint8_t *b = (const uint8_t *)p;
    size_t off;
    if (n > sizeof(scratch)) { return 0xFFFFFFFFu; }   /* 不应到达          */
    memcpy(scratch, b, n);
    for (off = 0; off + 4 <= n; off += 4) {
        uint32_t v = (uint32_t)scratch[off] |
                     ((uint32_t)scratch[off + 1] << 8) |
                     ((uint32_t)scratch[off + 2] << 16) |
                     ((uint32_t)scratch[off + 3] << 24);
        if (v >= (uint32_t)(uintptr_t)g_vm_buf &&
            v < (uint32_t)(uintptr_t)g_vm_buf + (uint32_t)g_vm_size) {
            uint32_t vmv = (v - (uint32_t)(uintptr_t)g_vm_buf) + VM_B;
            scratch[off]     = (uint8_t)(vmv & 0xFF);
            scratch[off + 1] = (uint8_t)((vmv >> 8) & 0xFF);
            scratch[off + 2] = (uint8_t)((vmv >> 16) & 0xFF);
            scratch[off + 3] = (uint8_t)((vmv >> 24) & 0xFF);
        }
    }
    return fnv1a(scratch, n);
}

/* ---- A0 归一化：got==0 → 0；shadow 窗内 → +0x10000；else 原样 ---------- */
static uint32_t norm_a0(uint32_t got)
{
    if (got == 0) { return 0; }
    if (got >= (uint32_t)(uintptr_t)g_vm_buf &&
        got < (uint32_t)(uintptr_t)g_vm_buf + (uint32_t)g_vm_size) {
        return (got - (uint32_t)(uintptr_t)g_vm_buf) + NORM_BASE;
    }
    return got;
}

#define SKIP_A0 0xFFFFFFFFu   /* golden 的编码 → 不比对 a0                */
#define FAIL_HDR_BIT 0x10000u /* 共享 blob/记录头失配标志                 */

/* ---- 读写帮助 ---------------------------------------------------------- */
static inline uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

/* ---- 比对：返回 0 = 全过；非 0 = 位图（bit0=a0 / bit8+k 第 k 段）-------- */
static uint32_t cmp_a0_segs(suite_stat_t *st, uint32_t vec_idx,
                            uint32_t got_a0, uint32_t exp_a0,
                            const uint32_t *exp, const void *const *ptrs,
                            const size_t *lens, int nseg)
{
    uint32_t bad = 0;
    int k;
    if (exp_a0 != SKIP_A0) {
        if (norm_a0(got_a0) != exp_a0) { bad |= 1u; }
    }
    for (k = 0; k < nseg; k++) {
        if (memfnv(ptrs[k], lens[k]) != exp[k]) { bad |= (1u << (8 + k)); }
    }
    if (bad) {
        if (st->fail == 0) {
            st->first_fail_idx = (int)vec_idx;
            st->u.fail_field = (int)bad;
        }
        st->fail++;
        return bad;
    }
    st->pass++;
    return 0;
}

/* 记录头/共享 blob 失配的统一记账                                          */
static void hdr_fail(suite_stat_t *st, uint32_t vec_idx)
{
    st->fail++;
    if (st->fail == 1) {
        st->first_fail_idx = (int)vec_idx;
        st->u.fail_field = (int)FAIL_HDR_BIT;
    }
}

/* 每向量全 shadow 清零（harness 的 fresh-VM-per-vector 等价）              */
static void vm_fresh(void)
{
    memset(g_vm_buf, 0, g_vm_size);
}

/* 共享 blob 表定位：base+12 起 (u32 len,bytes)，返回第 idx 项的数据指针。 */
static const uint8_t *blob_at(const uint8_t *base, uint32_t idx)
{
    const uint8_t *bl = base + 12;
    uint32_t k;
    for (k = 0; k < idx; k++) { bl += 4 + rd32(bl); }
    return bl + 4;
}

/* =====================================================================  */
/* raw 套件                                                                */
/* =====================================================================  */
static const uint32_t RAW_BPP[4] = {2, 3, 4, 2};   /* {0:2,1:3,2:4,7:2}  */
#define RAW_W 5

static size_t run_raw_vector(suite_stat_t *st, const uint8_t *v, uint32_t idx)
{
    uint8_t  codec = 0, st_mode = 1, mask = 3;
    uint8_t  fmt2 = 0, hh = 3, case2 = 0;
    uint16_t sp2 = 0, dp2 = 0, ap2 = 0;
    uint32_t rc = 0;
    uint32_t exp0, expS, expX, expY;
    const uint8_t *tail;
    const int is_dispatch = (v[0] == 0xFF);
    uint8_t  img[60], dsti[36];
    int      null;
    uint32_t ret;
    uint32_t exps[3];
    const void *pp[3];
    size_t ll[3];

    if (is_dispatch) {
        codec = v[1]; st_mode = v[2]; mask = v[3]; rc = rd32(v + 4);
        tail  = v + 8;
        fmt2 = 0; hh = 3; sp2 = 0; dp2 = 0; ap2 = 0; case2 = 0;
    } else {
        fmt2 = v[0]; hh = v[1];
        sp2 = rd16(v + 2); dp2 = rd16(v + 4); ap2 = rd16(v + 6);
        case2 = v[8]; st_mode = v[9];
        tail = v + 10;
    }
    exp0 = rd32(tail); expS = rd32(tail + 4);
    expX = rd32(tail + 8); expY = rd32(tail + 12);

    {
        const uint16_t w = RAW_W;
        const unsigned sub = (fmt2 == 7) ? 3u : 0u;
        const unsigned bpp = (fmt2 <= 2) ? RAW_BPP[fmt2] : 2u;
        const uint32_t row = w * bpp;
        const uint32_t ss = row + sp2, ds = row + dp2;
        const uint32_t src = ss * (hh - 1) + row;
        const uint32_t dst = ds * (hh - 1) + row;
        const uint32_t sa = (sub != 0) ? src : 0;
        const uint32_t da = (sub != 0) ? dst : 0;
        /* _raw_args 实现：ln = src + (w*bpp*h if sub else 0) —— 以实现
         * （golden .bin 产物）为准逐字复刻。                              */
        const uint32_t ln = src + ((sub != 0) ? (uint32_t)(w * bpp * hh) : 0u);
        const uint32_t size = dst + ((sub != 0) ?
                                     ((uint32_t)(w + ap2) * (hh - 1) + w)
                                     : 0u);

        /* img = pack('<7IHHBBB25x', …) 60B                                */
        {
            uint32_t i0 = (case2 == 3) ? 0 : VM_RAW_X;
            uint32_t i1 = ln - (case2 == 5);
            uint32_t i5 = (case2 != 7) ? ss : (row - 1);
            uint32_t i6;
            if (case2 == 8)                 { i6 = ln + 1; }
            else if (case2 == 9 && sa != 0) { i6 = sa - 1; }
            else                            { i6 = sa; }
            memset(img, 0, sizeof(img));
            *(uint32_t *)(img + 0)  = i0;
            *(uint32_t *)(img + 4)  = i1;
            *(uint32_t *)(img + 8)  = 123;
            *(uint32_t *)(img + 12) = 0;
            *(uint32_t *)(img + 16) = 0;
            *(uint32_t *)(img + 20) = i5;
            *(uint32_t *)(img + 24) = i6;
            *(uint16_t *)(img + 28) = w;
            *(uint16_t *)(img + 30) = hh;
            img[32] = codec;
            img[33] = fmt2;
            img[34] = (uint8_t)sub;
        }
        /* dsti = pack('<5IHHBB10x', …) 36B                                */
        {
            uint32_t d0;
            switch (case2) {
            case 4:  d0 = 0; break;
            case 10: d0 = VM_RAW_X + 1; break;
            case 11: d0 = VM_RAW_X - 1; break;
            case 12: d0 = VM_RAW_X + ln; break;
            case 13: d0 = 0xfffffff8u; break;
            default: d0 = VM_RAW_Y; break;
            }
            uint32_t d1 = size - (case2 == 6);
            uint16_t d2 = (case2 != 14) ? (uint16_t)ds : (uint16_t)(row - 1);
            uint16_t d3 = ((case2 == 15) && (da != 0)) ? (uint16_t)(da - 1)
                                                       : (uint16_t)da;
            uint16_t d4 = (ap2 != 0) ? (uint16_t)(w + ap2) : 0u;
            memset(dsti, 0, sizeof(dsti));
            *(uint32_t *)(dsti + 0)  = d0;
            *(uint32_t *)(dsti + 4)  = d1;
            *(uint16_t *)(dsti + 8)  = d2;
            *(uint16_t *)(dsti + 10) = d3;
            *(uint16_t *)(dsti + 12) = d4;
            dsti[14] = (uint8_t)(w + (case2 == 16));
            dsti[15] = (uint8_t)(hh + (case2 == 17));
            dsti[16] = (uint8_t)(fmt2 + (case2 == 18));
            dsti[17] = (uint8_t)(sub + (case2 == 19));
            memset(dsti + 18, 0, 10);
        }
        null = ((case2 == 1) || (case2 == 2)) ? (int)case2 - 1 : -1;

        vm_fresh();
        hooks_providers_set_raw((int)mask);
        g_sm.rc = (int)rc;
        g_sm.bpp_mode = 0;      /* raw 是真表 {0,1,2,3,7} —— 桩模式关闭    */
        g_sm.timer_mode = 0;
        g_sm.layout_mode = 0;
        g_sm.malloc_mode = 0;
        g_sm.resume_mode = 0;
        g_sm.part0_noop = 0;
        {
            uint8_t *x = VM_PTR(VM_RAW_X);
            int i;
            for (i = 0; i < 256; i++) { x[i] = (uint8_t)i; }
            memcpy(x + 256, x, 256);
        }
        memset(VM_PTR(VM_RAW_Y), 0xaa, 512);
        memset(VM_PTR(VM_RAW_S), (st_mode == 2) ? 255 : 0, 144);
        memcpy(VM_PTR(VM_RAW_I), img, sizeof(img));
        memcpy(VM_PTR(VM_RAW_D), dsti, sizeof(dsti));
        {
            void *a0p = (null == 0) ? NULL : VM_PTR(VM_RAW_I);
            void *a1p = (null == 1) ? NULL : VM_PTR(VM_RAW_D);
            void *a2p = (st_mode != 0) ? VM_PTR(VM_RAW_S) : NULL;
            if (null == 2) { a2p = NULL; }
            ret = (uint32_t)gsp_golden_raw_dsws(a0p, a1p, a2p);
        }
        exps[0] = expS; exps[1] = expX; exps[2] = expY;
        pp[0] = VM_PTR(VM_RAW_S); pp[1] = VM_PTR(VM_RAW_X);
        pp[2] = VM_PTR(VM_RAW_Y);
        ll[0] = 144; ll[1] = 512; ll[2] = 512;
        (void)cmp_a0_segs(st, idx, ret, exp0, exps, pp, ll, 3);
    }
    return is_dispatch ? 24u : 26u;
}

/* =====================================================================  */
/* h0 套件                                                                 */
/* =====================================================================  */
/* surface 36B = pack('<5IHHBBHII', 12 值 12 槗，对齐安全的逐槽写）：
 *   @0 ptr(I) @4 1024(I) @8 pitch(I) @12 plane(I) @16 w+2(I) @20 w(H)
 *   @22 h(H) @24 fmt(B) @25 pflag(B) @26 零(H) @28 aux-or-0(I) @32 零(I)
 * dst 记录（ptr==out）的 @28 = aux_addr；aux 记录（ptr==src）@28 = 0。    */
static void h0_surface_pack(uint8_t *out, uint32_t ptr, uint16_t w,
                            uint16_t h, uint16_t pitch, uint32_t plane,
                            uint8_t fmt)
{
    uint8_t *p = out;
    memset(out, 0, 36);
    *(uint32_t *)(p + 0)  = ptr;
    *(uint32_t *)(p + 4)  = 1024;
    *(uint32_t *)(p + 8)  = pitch;
    *(uint32_t *)(p + 12) = plane;
    *(uint32_t *)(p + 16) = (uint32_t)(w + 2);
    *(uint16_t *)(p + 20) = w;
    *(uint16_t *)(p + 22) = h;
    p[24] = fmt;
    p[25] = (uint8_t)((plane != 0) ? 3u : 0u);
    *(uint16_t *)(p + 26) = 0;
    *(uint32_t *)(p + 28) = (ptr == VM_H0_OUT) ? VM_H0_AUX : 0u;
    *(uint32_t *)(p + 32) = 0;
}

static size_t run_h0_vector(suite_stat_t *st, const uint8_t *v,
                            uint32_t idx, const uint8_t *base)
{
    const uint8_t sw_idx = v[0];
    const uint8_t fmt = v[1], alpha = v[2], scaled = v[3], jpeg_ = v[4];
    const uint8_t acc = v[5], pad = v[6], rc01 = v[7], enable = v[8];
    const uint32_t exp0 = rd32(v + 9), expOut = rd32(v + 13),
                   expSt = rd32(v + 17);
    static const uint16_t BPP_TAB[5] = {2, 3, 4, 4, 2}; /* fmt 0,1,2,3,7 */
    const unsigned bpp = (fmt == 7) ? 2u : (unsigned)BPP_TAB[fmt];
    const uint32_t rcv = rc01 ? (uint32_t)-6 : 0;
    uint16_t dw, dh, sw, sh, pitch;
    uint16_t sh_idx;
    const uint8_t *pix;
    uint32_t ret;

    switch (sw_idx) {
    case 0: sw = 3; sh = 2; dw = 5; dh = 4; break;
    case 1: sw = 5; sh = 4; dw = 2; dh = 3; break;
    case 2: sw = 1; sh = 1; dw = 2; dh = 2; break;
    default: sw = 2; sh = 2; dw = 1; dh = 1; break;
    }
    sh_idx = sw;                                   /* pixels 索引 = sw 值  */
    pix = blob_at(base, sh_idx);

    vm_fresh();
    /* mem init：img=bytes(range(60)) / stats=bytes(136) / src=pixels /
     * out=aa*1024                                                          */
    {
        uint8_t *p = VM_PTR(VM_H0_IMG);
        int i;
        for (i = 0; i < 60; i++) { p[i] = (uint8_t)i; }
    }
    memset(VM_PTR(VM_H0_STATS), 0, 136);
    memcpy(VM_PTR(VM_H0_SRC), pix, 1024);
    memset(VM_PTR(VM_H0_OUT), 0xa5, 1024);
    pitch = (uint16_t)(dw * bpp + pad);
    {
        uint8_t surf[36];
        uint8_t *au = VM_PTR(VM_H0_AUX);
        h0_surface_pack(surf, VM_H0_OUT, dw, dh, pitch,
                        (alpha != 0) ? 512u : 0u, fmt);
        memcpy(VM_PTR(VM_H0_DST), surf, 36);
        h0_surface_pack(au, VM_H0_SRC, sw, sh, (uint16_t)(sw * bpp),
                        (alpha != 0) ? 512u : 0u, fmt);
        memset(au + 36, 0, 12);                     /* bytes(12)             */
        au[48] = scaled;                            /* [scaled, jpeg]        */
        au[49] = jpeg_;
    }
    hooks_providers_set_h0();
    g_sm.rc = (int)rcv;
    g_sm.acc = acc;
    g_sm_cic_mode = GSP_HOOK_CIC_H0;
    g_hook_provider_mask = 3;
    g_sm.bpp_mode = 0;      /* h0 与 raw 同一张真表                    */
    g_sm.timer_mode = 1;    /* h0：timer = 10×trace_len                */
    g_sm.layout_mode = 0;
    g_sm.malloc_mode = 0;
    g_sm.resume_mode = 0;
    g_sm.part0_noop = 0;
    g_sm.trace_len = 0;                             /* 每向量清零 trace      */

    {
        uint32_t exps[2];
        const void *pp[2];
        size_t ll[2];
        exps[0] = expOut; exps[1] = expSt;
        pp[0] = VM_PTR(VM_H0_OUT); pp[1] = VM_PTR(VM_H0_STATS);
        ll[0] = 1024; ll[1] = 136;
        ret = (uint32_t)gsp_golden_cicdws(
            enable ? (uint32_t *)VM_PTR(VM_H0_STATS) : NULL,
            VM_PTR(VM_H0_IMG), VM_PTR(VM_H0_DST));
        (void)cmp_a0_segs(st, idx, ret, exp0, exps, pp, ll, 2);
    }
    return 21u;
}

/* =====================================================================  */
/* h3 套件                                                                 */
/* =====================================================================  */
static size_t run_h3_vector(suite_stat_t *st, const uint8_t *v, uint32_t idx)
{
    const uint8_t entry = v[0], nargs = v[1];
    uint32_t args[4];
    const uint8_t q = v[2 + 4 * nargs];
    const uint16_t fmt = rd16(v + 2 + 4 * nargs + 1);
    const uint8_t dim = v[2 + 4 * nargs + 3];
    const uint32_t exp0 = rd32(v + 2 + 4 * nargs + 4);
    const uint32_t expM = rd32(v + 2 + 4 * nargs + 8);
    const void *pp[1];
    size_t ll[1];
    uint32_t ex[1];
    uint8_t *C = VM_PTR(VM_H34_C), *I = VM_PTR(VM_H34_I),
            *R = VM_PTR(VM_H34_R), *O = VM_PTR(VM_H34_O);
    void *a[4];
    int k;

    vm_fresh();
    for (k = 0; k < (int)nargs; k++) { args[k] = rd32(v + 2 + 4 * k); }
    /* init（harness Test.run 初值逐字复刻）                               */
    memset(C, 0, 1024);
    *(uint32_t *)C = VM_ALLOCP;                     /* pack('<I4xB',0x25000,1) */
    C[8] = 1;
    {
        uint8_t ih[35];
        memset(ih, 0, 35);
        *(uint32_t *)(ih + 0) = (dim == 3) ? 0 : 0x26000;
        ih[32] = 5;
        ih[33] = (uint8_t)fmt;
        ih[34] = (fmt == 7) ? 3 : 0;
        memcpy(I, ih, 35);
    }
    {
        uint8_t r8[8];
        *(uint16_t *)(r8 + 0) = 2;
        *(uint16_t *)(r8 + 2) = 3;
        *(uint16_t *)(r8 + 4) = (dim == 1) ? 0 : 7;
        *(uint16_t *)(r8 + 6) = (dim == 2) ? 0 : 3;
        memcpy(R, r8, 8);
    }
    memset(O, 0xaa, 40);
    if (entry) { *(uint32_t *)O = VM_ALLOCP + q; }  /* 覆写 O[0:4]           */

    g_sm.q = q;
    g_sm.bpp_mode = 2;
    g_sm.layout_mode = 3;
    g_sm.malloc_mode = 0;
    g_sm.resume_mode = 0;
    g_sm.timer_mode = 0;
    g_sm.part0_noop = 0;

    for (k = 0; k < (int)nargs; k++) {
        a[k] = (args[k] == 0) ? NULL : VM_PTR(args[k]);
    }
    if (entry == 0) {
        /* entry0 = region_decoder_decode(self, img, rect, out)            */
        uint32_t ret = (uint32_t)region_decoder_decode(a[0], a[1], a[2],
                                                       a[3]);
        pp[0] = C; ll[0] = 1064; ex[0] = expM;
        (void)cmp_a0_segs(st, idx, ret, exp0, ex, pp, ll, 1);
    } else {
        /* entry1 = reusable_region_decoder_release(self, slotp)；
         * 真函数 void → harness a0=None（编码 0——用 SKIP_A0 跳过比对）。  */
        reusable_region_decoder_release(a[0], a[1]);
        pp[0] = C; ll[0] = 1064; ex[0] = expM;
        (void)cmp_a0_segs(st, idx, 0, SKIP_A0, ex, pp, ll, 1);
    }
    return (size_t)(2 + 4 * nargs + 12);
}

/* =====================================================================  */
/* h4 套件                                                                 */
/* =====================================================================  */
static void h4_reset(uint8_t codec, uint8_t fmt, uint8_t dim)
{
    uint8_t ih[35];
    memset(VM_PTR(VM_H34_C), 0, 1024);
    memset(VM_PTR(VM_H4_T), 0, 2400);
    memset(ih, 0, 35);
    *(uint32_t *)(ih + 0)  = (dim == 3) ? 0 : 0x26000;
    *(uint32_t *)(ih + 4)  = 1024;
    *(uint32_t *)(ih + 8)  = 7;
    *(uint32_t *)(ih + 12) = 0;
    *(uint32_t *)(ih + 16) = 0x27000;
    *(uint16_t *)(ih + 20) = 64;
    *(uint16_t *)(ih + 22) = 128;
    ih[24] = codec; ih[25] = fmt;
    ih[26] = (fmt == 7) ? 3 : 0;
    memcpy(VM_PTR(VM_H34_I), ih, 35);
    {
        uint8_t r8[8];
        *(uint16_t *)(r8 + 0) = 2;
        *(uint16_t *)(r8 + 2) = 3;
        *(uint16_t *)(r8 + 4) = (dim == 1) ? 0 : 7;
        *(uint16_t *)(r8 + 6) = (dim == 2) ? 0 : 3;
        memcpy(VM_PTR(VM_H34_R), r8, 8);
    }
    memset(VM_PTR(VM_H34_O), 0xaa, 40);
}

/* 单次 check：真函数执行 + C(1024)/T(2400) 两段摘要。                      */
static void h4_run_check(suite_stat_t *st, uint32_t idx, int fn,
                         const uint32_t *args, uint8_t q, uint32_t exp0,
                         uint32_t expC, uint32_t expT, int skip_a0)
{
    uint32_t ret = 0;
    uint32_t ex[2];
    const void *pp[2];
    size_t ll[2];
    pp[0] = VM_PTR(VM_H34_C); pp[1] = VM_PTR(VM_H4_T);
    ll[0] = 1024; ll[1] = 2400;
    ex[0] = expC; ex[1] = expT;
    g_sm.q = q;
    if (fn == 0) {
        ret = (uint32_t)region_decoder_decode(
            (args[0] == 0) ? NULL : VM_PTR(args[0]),
            (args[1] == 0) ? NULL : VM_PTR(args[1]),
            (args[2] == 0) ? NULL : VM_PTR(args[2]),
            (args[3] == 0) ? NULL : VM_PTR(args[3]));
    } else if (fn == 1) {
        ret = (uint32_t)reusable_region_decoder_decode(
            (args[0] == 0) ? NULL : VM_PTR(args[0]),
            (args[1] == 0) ? NULL : VM_PTR(args[1]),
            (args[2] == 0) ? NULL : VM_PTR(args[2]),
            (args[3] == 0) ? NULL : VM_PTR(args[3]));
    } else {
        /* release 只消费前 2 个 args（harness run(2,[C,O])）              */
        reusable_region_decoder_release(
            (args[0] == 0) ? NULL : VM_PTR(args[0]),
            (args[1] == 0) ? NULL : VM_PTR(args[1]));
        ret = 0;
    }
    (void)cmp_a0_segs(st, idx, ret, skip_a0 ? SKIP_A0 : exp0, ex, pp, ll, 2);
}

static size_t run_h4_vector(suite_stat_t *st, const uint8_t *v, uint32_t idx)
{
    if (v[0] == 0xC0) {
        /* composite 582B：codec/clock + 16 步 × (seq, busy, release)      */
        const uint8_t codec = v[1];
        const uint32_t clock = rd32(v + 2);
        static const uint8_t rows[16] = {0, 3, 6, 9, 12, 15, 18, 21,
                                         24, 27, 12, 15, 4, 0, 33, 36};
        int step, chkoff = 6;
        uint32_t a4[4];

        vm_fresh();
        h4_reset(codec, 7, 0);                         /* composite 只 reset 一次 */
        g_sm.bpp_mode = 2; g_sm.layout_mode = 4;
        g_sm.malloc_mode = 0; g_sm.resume_mode = 1;
        g_sm.timer_mode = 0; g_sm.part0_noop = 0;
        a4[0] = VM_H34_C; a4[1] = VM_H34_I;
        a4[2] = VM_H34_R; a4[3] = VM_H34_O;
        for (step = 0; step < 16; step++) {
            uint8_t rp[8];
            *(uint16_t *)(rp + 0) = 2;
            *(uint16_t *)(rp + 2) = rows[step];
            *(uint16_t *)(rp + 4) = (uint8_t)(7 + (step % 3));
            *(uint16_t *)(rp + 6) = 3;
            memcpy(VM_PTR(VM_H34_R), rp, 8);
            memset(VM_PTR(VM_H34_O), 0xaa, 40);
            if (step == 8)  { *(uint32_t *)((uint8_t *)VM_PTR(VM_H34_C) + 16) = clock; }
            if (step == 14) { *(uint32_t *)((uint8_t *)VM_PTR(VM_H34_I) + 8) = 99; }
            h4_run_check(st, idx, 1, a4, (step == 12) ? 4 : 0,
                         rd32(v + chkoff), rd32(v + chkoff + 4),
                         rd32(v + chkoff + 8), 0);
            chkoff += 12;
            /* busy: O+48 = aa*24（write(O+48, …) 后以 args=[C,I,R,O+48]） */
            memset((uint8_t *)VM_PTR(VM_H34_O) + 48, 0xaa, 24);
            a4[3] = VM_H34_O + 48;
            h4_run_check(st, idx, 1, a4, 0,
                         rd32(v + chkoff), rd32(v + chkoff + 4),
                         rd32(v + chkoff + 8), 0);
            chkoff += 12;
            /* release: args=[C,O]（args[0..1] 消费）；a0 恒 None skip      */
            {
                uint32_t rel2[4];
                rel2[0] = VM_H34_C; rel2[1] = VM_H34_O;
                rel2[2] = 0; rel2[3] = 0;
                h4_run_check(st, idx, 2, rel2, 0,
                             rd32(v + chkoff), rd32(v + chkoff + 4),
                             rd32(v + chkoff + 8), 1);
            }
            chkoff += 12;
            a4[3] = VM_H34_O;                             /* 恢复             */
        }
        return 582u;
    } else {
        /* simple 33B（fn=2 记录同样编码 4 个 args 槽）                     */
        const uint8_t fn = v[0], codec = v[1], fmt = v[2], dim = v[3];
        uint32_t args[4];
        const uint8_t q = v[20];
        const uint32_t exp0 = rd32(v + 21), expC = rd32(v + 25),
                       expT = rd32(v + 29);
        int k;

        vm_fresh();
        h4_reset(codec, fmt, dim);
        g_sm.bpp_mode = 2; g_sm.layout_mode = 4;
        g_sm.malloc_mode = 0; g_sm.resume_mode = 1;
        g_sm.timer_mode = 0; g_sm.part0_noop = 0;
        for (k = 0; k < 4; k++) { args[k] = rd32(v + 4 + 4 * k); }
        h4_run_check(st, idx, fn, args, q, exp0, expC, expT,
                     (fn == 2) ? 1 : 0);
        return 33u;
    }
}

/* =====================================================================  */
/* h6 套件                                                                 */
/* =====================================================================  */
static size_t run_h6_vector(suite_stat_t *st, const uint8_t *v, uint32_t idx)
{
    const uint8_t row = v[0], fmt = v[1], sw = v[2], sh = v[3];
    const uint8_t dw = v[4], dh = v[5], sp = v[6], dp = v[7], wt = v[8];
    const uint32_t exp0 = rd32(v + 9), expD = rd32(v + 13);
    uint8_t *S = VM_PTR(VM_H6_S), *D = VM_PTR(VM_H6_D);
    const uint32_t ss = (uint32_t)sw * (fmt + 2) + sp;
    const uint32_t ds = (uint32_t)dw * (fmt + 2) + dp;
    const void *pp[1];
    size_t ll[1];
    uint32_t ex[1];
    uint32_t ret = 0;
    int i;

    vm_fresh();
    g_sm.bpp_mode = 0; g_sm.layout_mode = 0; g_sm.timer_mode = 0;
    g_sm.malloc_mode = 0; g_sm.resume_mode = 0; g_sm.part0_noop = 0;
    for (i = 0; i < 1024; i++) {
        S[i] = (uint8_t)(((i * 71) + (i * i) * 13 + 7) & 0xFF);
    }
    memset(D - 8, 0xa5, 1040);
    if (row) {
        /* row=1：scale_row(D, dw, S, S+ss, sw, wt, fmt) —— 7 参           */
        ret = (uint32_t)gsp_codec_scale_row(D, (long)dw,
                                            (const uint8_t *)S,
                                            (const uint8_t *)(S + ss),
                                            (long)sw, (long)wt, (long)fmt);
    } else {
        /* row=0：scale_software(D,dw,dh,ds,S,sw,sh,ss,fmt) —— 9 参
         *（fmt 第 9 参真传参；harness 把 fmt 落栈第 9 参数位 = ABI 等价） */
        ret = (uint32_t)gsp_golden_scale_software_true(
            D, (long)dw, (long)dh, (long)ds, S, (long)sw, (long)sh,
            (long)ss, (uint8_t)fmt);
    }
    pp[0] = D - 8; ll[0] = 1040; ex[0] = expD;
    (void)cmp_a0_segs(st, idx, ret,
                      ((row != 0) || (exp0 == SKIP_A0)) ? SKIP_A0 : exp0,
                      ex, pp, ll, 1);
    return 17u;
}

/* =====================================================================  */
/* hc 套件                                                                 */
/* =====================================================================  */
static size_t run_hc_vector(suite_stat_t *st, const uint8_t *v, uint32_t idx,
                            const uint8_t *base)
{
    const uint8_t fn = v[0];
    const uint16_t dlen = rd16(v + 1);
    const uint32_t blob_idx = rd32(v + 3);
    const uint8_t codec = v[7], fmt = v[8], q = v[9], mode = v[10];
    const uint8_t stats = v[11], borrow = v[12], alpha = v[13];
    const uint8_t mask = v[14], stream = v[19], invalid = v[20];
    const uint32_t exp0 = rd32(v + 21), expI = rd32(v + 25);
    const uint8_t *data = blob_at(base, blob_idx);
    uint32_t st_v;
    uint32_t ret = 0;
    int nret_valid = 1;
    uint32_t k;
    const void *pp[1];
    size_t ll[1];
    uint32_t ex[1];

    if (rd32(data - 4) != dlen) {
        hdr_fail(st, idx);
        return 29u;
    }

    vm_fresh();
    {
        uint32_t *J = VM_PTR(VM_HC_J), *N = VM_PTR(VM_HC_N);
        uint8_t *I = VM_PTR(VM_HC_I), *O = VM_PTR(VM_HC_O);
        uint8_t *Tw = VM_PTR(VM_HC_T), *Wv = VM_PTR(VM_HC_W);
        int j;
        for (j = 0; j < 10; j++) { J[j] = (uint32_t)(VM_HC_J + 0x4000 + 4 * j); }
        for (j = 0; j < 3; j++)  { N[j] = (uint32_t)(VM_HC_N + 0x3100 + 4 * j); }
        memset(I, 0, 0x700);
        memcpy(VM_PTR(VM_HC_B), data, dlen);   /* B 先写、38B I 头后覆写自身区 */
        memset(O, 0xaa, 16);
        {
            uint8_t ih[38];
            memset(ih, 0, 38);
            *(uint32_t *)(ih + 0)  = VM_HC_B;
            *(uint32_t *)(ih + 4)  = dlen;
            *(uint32_t *)(ih + 8)  = 0;
            *(uint32_t *)(ih + 12) = 512;
            *(uint32_t *)(ih + 16) = 0;
            *(uint32_t *)(ih + 20) = 32;
            *(uint32_t *)(ih + 24) = 0;
            *(uint16_t *)(ih + 28) = rd16(v + 15);       /* wh_w             */
            *(uint16_t *)(ih + 30) = rd16(v + 17);       /* wh_h             */
            ih[32] = codec; ih[33] = fmt;
            ih[34] = 0; ih[35] = 0; ih[36] = 0; ih[37] = stream;
            memcpy(I, ih, 38);
        }
        {
            uint8_t th[36];
            memset(th, 0, 36);
            *(uint32_t *)(th + 0)  = 0x37000;
            *(uint32_t *)(th + 4)  = 512;
            *(uint32_t *)(th + 8)  = 6;
            *(uint32_t *)(th + 12) = (uint32_t)(alpha * 24);
            *(uint32_t *)(th + 16) = 0;
            *(uint16_t *)(th + 20) = 3;
            *(uint16_t *)(th + 22) = 4;
            th[24] = fmt;
            th[25] = 0;
            *(uint32_t *)(th + 28) = (borrow != 0) ? VM_HC_W : 0u;
            *(uint32_t *)(th + 32) = borrow;
            memcpy(Tw, th, 36);
        }
        *(uint32_t *)(Wv + 0)  = 0x38000;
        memset(Wv + 4, 0, 32);
        *(uint32_t *)(Wv + 36) = 0x38100;
        *(uint32_t *)(Wv + 40) = 0x38200;
        *(uint32_t *)(Wv + 44) = 128;
        Wv[48] = 1; Wv[49] = 1;
        Wv[50] = (q == 9) ? 1 : 0;
        Wv[51] = mode;
    }
    hooks_providers_set_hc((int)mask);
    g_sm.q = q;
    g_sm.bpp_mode = 1; g_sm.layout_mode = 6;
    g_sm.malloc_mode = 1; g_sm.resume_mode = 1;
    g_sm.part0_noop = 1;
    g_sm.timer_mode = 2;                            /* hc：0xfffffff7+7×n   */
    g_sm.timer_n = 0; g_sm.alloc_cnt = 0; g_sm.dsws_calls = 0;

    st_v = stats ? VM_HC_ST : 0;
    if (fn == 0) {
        /* P: [B, len, O, O+2, O+4]                                        */
        uint8_t oc = 0;
        uint16_t ow = 0, oh = 0;
        uint8_t *o = VM_PTR(VM_HC_O);
        int rc = gsp_image_probe(VM_PTR(VM_HC_B), (uint32_t)dlen, &oc,
                                 &ow, &oh);
        *(uint16_t *)o = ow;
        *(uint16_t *)(o + 2) = oh;
        o[4] = oc;
        ret = (uint32_t)rc;
    } else if (fn == 1) {
        /* G: [I, mode, unpack('<HH',data[:4])[0], [1]] —— pw/ph 两字：
         *    pw = data[0:2]、ph = data[2:4]                                */
        int pw = (int)(uint16_t)(data[0] | ((uint16_t)data[1] << 8));
        int ph = (int)(uint16_t)(data[2] | ((uint16_t)data[3] << 8));
        ret = (uint32_t)gsp_codec_probe_geometry_unusable(
            VM_PTR(VM_HC_I), (int)mode, pw, ph);
    } else if (fn == 2) {
        /* A: [st, I, T, mode, O]；invalid → args[invalid-1] = 0           */
        uint32_t a5[5] = {st_v, VM_HC_I, VM_HC_T, (uint32_t)mode, VM_HC_O};
        void *av[5];
        void *ws = NULL;
        if (invalid) { a5[invalid - 1] = 0; }
        for (k = 0; k < 5; k++) {
            av[k] = (a5[k] == 0) ? NULL : VM_PTR(a5[k]);
        }
        ret = (uint32_t)gsp_codec_image_cache_prepare(av[0], av[1], av[2],
                                                      (long)(int32_t)mode,
                                                      &ws);
        /* POST（harness：无 stats 前提——只要 O 前 4B 回读 == malloc 桩 H
         * 就 release(st,H) 再跑一次；该路径 a0 记 None）                  */
        if (*(uint32_t *)VM_PTR(VM_HC_O) == VM_HC_H) {
            gsp_codec_image_cache_release(VM_PTR(st_v), VM_PTR(VM_HC_H));
            ret = 0;
            nret_valid = 0;
        }
    } else if (fn == 3) {
        /* D: [st, I, T]                                                   */
        uint32_t a3[3] = {st_v, VM_HC_I, VM_HC_T};
        void *av[3];
        if (invalid) { a3[invalid - 1] = 0; }
        for (k = 0; k < 3; k++) {
            av[k] = (a3[k] == 0) ? NULL : VM_PTR(a3[k]);
        }
        ret = (uint32_t)gsp_codec_image_cache_decode(av[0], av[1], av[2]);
    } else {
        /* F: [st, W]；a0 None（该路径 harness 记 None）                   */
        uint32_t a2[2] = {st_v, VM_HC_W};
        void *av[2];
        if (invalid) { a2[invalid - 1] = 0; }
        for (k = 0; k < 2; k++) {
            av[k] = (a2[k] == 0) ? NULL : VM_PTR(a2[k]);
        }
        gsp_codec_image_cache_release(av[0], av[1]);
        ret = 0;
        nret_valid = 0;
    }
    pp[0] = VM_PTR(VM_HC_I); ll[0] = 0x600; ex[0] = expI;
    if (!nret_valid) {
        (void)cmp_a0_segs(st, idx, 0, SKIP_A0, ex, pp, ll, 1);
    } else {
        (void)cmp_a0_segs(st, idx, ret, exp0, ex, pp, ll, 1);
    }
    return 29u;
}

/* =====================================================================  */
/* aux 套件                                                                */
/* =====================================================================  */
/* merge 是 void；ref 二进制的 a0 是尾部寄存器残留（aux 实测分布：
 * dst∧src→&lock；仅 dst→dst；dst NULL→0——见 run_aux_vector 注释）。     */
static uint32_t aux_merge_expected_a0(int dst_ne, int src_ne, uint32_t dstv)
{
    if (!dst_ne)    { return 0; }
    if (!src_ne)    { return dstv; }
    return (uint32_t)(uintptr_t)golden_stats_lock_addr();
}

static size_t run_aux_vector(suite_stat_t *st, const uint8_t *v, uint32_t idx)
{
    const uint8_t fn = v[0], nargs = v[1];
    uint32_t args[4];
    uint32_t bufaddr[8];
    uint16_t buflen[8];
    uint32_t bufn[8];
    int nb, k;
    const uint8_t *p;
    const uint8_t *q2;
    uint8_t rc01;
    uint32_t exp0, expLock;
    uint32_t ret = 0;
    const void *pp[9];
    size_t ll[9];
    uint32_t ex[9];

    /* aux 布局布局：nargs 值来自向量的字节 1（snapshot/merge=2；extent=4；
     * patch=2）——循环步长按 nargs 线性推进（不要用常数 4）。             */
    for (k = 0; k < (int)nargs; k++) { args[k] = rd32(v + 2 + 4 * k); }
    p = v + 2 + 4 * (int)nargs;
    nb = p[0]; p++;
    for (k = 0; k < nb; k++) {
        bufaddr[k] = rd32(p);
        buflen[k] = rd16(p + 4);
        p += 6 + buflen[k];
    }
    rc01 = p[0]; p++;
    exp0 = rd32(p); p += 4;
    expLock = rd32(p); p += 4;
    for (k = 0; k < nb; k++) { bufn[k] = rd32(p + 4 * k); }
    p += 4 * nb;

    vm_fresh();
    q2 = v + 2 + 4 * nargs + 1;
    for (k = 0; k < nb; k++) {
        memcpy(VM_PTR(bufaddr[k]), q2 + 6, buflen[k]);
        q2 += 6 + buflen[k];
    }
    memset(VM_PTR(VM_AUX_LOCK), 0, 8);
    hooks_providers_set_aux();
    g_sm.q = (rc01 != 0) ? -1 : 0;                  /* layout_rc ∈ (0,-1)   */
    g_sm.layout_mode = 7;
    g_sm.part0_noop = 0;
    g_sm.bpp_mode = 0; g_sm.timer_mode = 0; g_sm.malloc_mode = 0;
    g_sm.resume_mode = 0;

    switch (fn) {
    case 0:   /* snapshot：真函数显式 return（&lock/out/NULL）            */
        ret = (uint32_t)(uintptr_t)gsp_codec_stats_snapshot(
            (args[0] == 0) ? NULL : VM_PTR(args[0]),
            (args[1] == 0) ? NULL : VM_PTR(args[1]));
        break;
    case 2:   /* merge：void；a0 用双核形态语义复现                        */
        gsp_codec_stats_merge((args[0] == 0) ? NULL : VM_PTR(args[0]),
                              (args[1] == 0) ? NULL : VM_PTR(args[1]));
        ret = aux_merge_expected_a0(args[0] != 0, args[1] != 0, args[0]);
        break;
    case 3:   /* extent */
        ret = (uint32_t)gsp_codec_image_cache_extent(
            (args[0] == 0) ? NULL : VM_PTR(args[0]),
            (args[1] == 0) ? NULL : VM_PTR(args[1]),
            (nargs > 2 && args[2] != 0) ? VM_PTR(args[2]) : NULL,
            (nargs > 3 && args[3] != 0) ? VM_PTR(args[3]) : NULL);
        break;
    case 4:   /* patch_view */
        ret = (uint32_t)gsp_codec_animation_patch_view(
            (args[0] == 0) ? NULL : VM_PTR(args[0]),
            (args[1] == 0) ? NULL : VM_PTR(args[1]));
        break;
    default:                                        /* fn=1 不入向量        */
        hdr_fail(st, idx);
        return (size_t)(p - v);
    }
    pp[0] = VM_PTR(VM_AUX_LOCK); ll[0] = 8; ex[0] = expLock;
    for (k = 0; k < nb; k++) {
        pp[k + 1] = VM_PTR(bufaddr[k]);
        ll[k + 1] = buflen[k];
        ex[k + 1] = bufn[k];
    }
    (void)cmp_a0_segs(st, idx, ret, exp0, ex, pp, ll, nb + 1);
    return (size_t)(p - v);
}

/* =====================================================================  */
/* 套件分发                                                                */
/* =====================================================================  */
int run_suite(const char *name, const uint8_t *base, size_t size,
              suite_stat_t *st)
{
    const uint32_t hdr_len = rd32(base + 4);
    const uint32_t n = rd32(base + 8);
    const uint8_t *vecs = base + hdr_len;
    uint32_t idx;
    int si = -1;
    int i;
    static const char *SUITE_NAMES[7] = {
        "raw", "h0", "h3", "h4", "h6", "hc", "aux"
    };
    for (i = 0; i < 7; i++) {
        if (strcmp(SUITE_NAMES[i], name) == 0) { si = i; break; }
    }
    if (si < 0) { return -1; }
    (void)size;
    st->pass = 0; st->fail = 0;
    st->first_fail_idx = -1; st->u.fail_field = 0;

    for (idx = 0; idx < n; idx++) {
        size_t used;
        switch (si) {
        case 0: used = run_raw_vector(st, vecs, idx); break;
        case 1: used = run_h0_vector(st, vecs, idx, base); break;
        case 2: used = run_h3_vector(st, vecs, idx); break;
        case 3: used = run_h4_vector(st, vecs, idx); break;
        case 4: used = run_h6_vector(st, vecs, idx); break;
        case 5: used = run_hc_vector(st, vecs, idx, base); break;
        case 6: used = run_aux_vector(st, vecs, idx); break;
        default: return -1;
        }
        if (used == 0) { return -2; }
        vecs += used;
    }
    return 0;
}

/* =====================================================================  */
/* golden_main：7 个嵌入向量 → run_suite → 串口 PASS/FAIL                  */
/* =====================================================================  */
int golden_main(void)
{
    static const char *NAMES[7] = { "raw", "h0", "h3", "h4", "h6", "hc",
                                    "aux" };
    static const uint8_t *const DATA[7] = {
        golden_raw_bin, golden_h0_bin, golden_h3_bin, golden_h4_bin,
        golden_h6_bin, golden_hc_bin, golden_aux_bin,
    };
    /* _binary_…_end 由 target_add_binary_data 生成（与 _start 配对）     */
    extern const uint8_t _binary_golden_raw_bin_end[];
    extern const uint8_t _binary_golden_h0_bin_end[];
    extern const uint8_t _binary_golden_h3_bin_end[];
    extern const uint8_t _binary_golden_h4_bin_end[];
    extern const uint8_t _binary_golden_h6_bin_end[];
    extern const uint8_t _binary_golden_hc_bin_end[];
    extern const uint8_t _binary_golden_aux_bin_end[];
    static const uint8_t *const END[7] = {
        _binary_golden_raw_bin_end, _binary_golden_h0_bin_end,
        _binary_golden_h3_bin_end, _binary_golden_h4_bin_end,
        _binary_golden_h6_bin_end, _binary_golden_hc_bin_end,
        _binary_golden_aux_bin_end,
    };
    int total_pass = 0, total_fail = 0;
    int i;

    for (i = 0; i < 7; i++) {
        suite_stat_t st;
        const size_t len = (size_t)(END[i] - DATA[i]);
        int rc = run_suite(NAMES[i], DATA[i], len, &st);
        printf("[s2_golden] %-4s pass=%d fail=%d",
               NAMES[i], st.pass, st.fail);
        if (rc != 0 || st.fail) {
            printf("  rc=%d first_fail_idx=%d field=0x%x",
                   rc, st.first_fail_idx, (unsigned)st.u.fail_field);
        }
        printf("\n");
        total_pass += st.pass;
        total_fail += st.fail;
    }
    printf("[s2_golden] TOTAL pass=%d fail=%d %s\n",
           total_pass, total_fail,
           (total_fail == 0) ? "ALL-PASS" : "HAS-FAILURES");
    return (total_fail == 0) ? 0 : 1;
}
