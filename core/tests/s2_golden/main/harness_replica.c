/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 */
/*
 * s2_golden hook 桥 — 内部函数调用点的分流实现。
 *
 * 被测 TU（gsp_hook_target.c = gsp_codec.c 源文件 + 生成器 sed 补丁 +
 * GSP_RECON_GOLDEN_HOOKS 门控）把内部符号改写为 GSP_HOOK_<name>() 调用；
 * 桥实现按 g_sm 模式分流。桩语义逐行对照 harness hook 注释（引用见各桩）：
 *
 *   GSP_HOOK_decoded_pixel_bytes        raw/h0/hc 真表三型 + h3/h4 always-2
 *   GSP_HOOK_d2sws                      h0 桩（rc）
 *   GSP_HOOK_gsp_codec_scale_software   h0 桩（返回值被丢弃 → 0）
 *   GSP_HOOK_gsp_codec_decode_region_resume  h3 桩（不写 ckpt）/ h4 桩（写 ckpt）
 *   GSP_HOOK_gsp_codec_stats_merge_part_0    hc no-op / aux 真实现（走导出别名）
 *   GSP_HOOK_dsws_standalone            hc 独立桩（calls 计数型）
 *
 * 真实现模式只有 aux 的 merge_part_0——它通过 gsp_golden_merge_part_0()
 * （gsp_hook_target.c 导出的真函数别名）调用，本 TU 不重复实现。
 */
#include "harness_replica.h"
#include <string.h>
#include <stdlib.h>

/* 被测 TU 的 memset/memcpy 调用点：直接映射 libc（harness 桩就是真 memcpy） */
void GSP_HOOK_memset(void *d, int c, size_t n)   { memset(d, c, n); }
void GSP_HOOK_memcpy(void *d, const void *s, size_t n) { memcpy(d, s, n); }

/* decoded_pixel_bytes（gsp_codec.c 真函数体 = recon 版）：
 *   raw hook 表 {0:2,1:3,2:4,3:4,7:2}
 *   h0  hook 表同 raw
 *   hc  hook 表 {0:2,1:3,2:4,7:2}（无 3→4）
 *   h3/h4 hook: v=0 if fmt==99 else 2
 * 真表实现照原始函数体（gsp_codec.c decoded_pixel_bytes）——与 raw/h0/hc 的
 * 表在它们覆盖的 fmt 域上一致。                                            */
int gsp_gd_bpp_true(int fmt)
{
    unsigned u = (unsigned)fmt;
    if (u > 3u) { return (fmt == 7) ? 2 : 0; }
    if (u > 1u) { return 4; }
    return (fmt != 0) ? 3 : 2;
}

int GSP_HOOK_decoded_pixel_bytes(int fmt)
{
    switch (g_sm.bpp_mode) {
    case 1: {                                     /* hc 表（无 3:4）         */
        int r;
        if (fmt == 3) {
            /* hc 表里 fmt==3 不在表 → .get(fmt,0) = 0 */
            r = 0;
        } else if (fmt == 99) {
            r = 0;                                /* hc 表没有 99：get→0     */
        } else {
            r = gsp_gd_bpp_true(fmt);
        }
        return r;                                 /* hc 摘要不比对 trace     */
    }
    case 2:
        return (fmt == 99) ? 0 : 2;               /* h3/h4 桩（不进 trace）  */
    case 0:
    default:
        /* raw/h0（真表含 3:4）——h0 的 dp 桩进 trace（raw 不比对）       */
        g_sm.trace_len++;
        return gsp_gd_bpp_true(fmt);
    }
}

/* decode_to_surface_with_stats：h0 桩（返回 rc——h0 hook 的
 * 'decode_to_surface_with_stats' 分支 r=rc）。raw 不经此桥（raw 的套件入口
 * gsp_golden_raw_dsws 直接跑真函数——harness raw 的 VM 加载的就是该真函数全
 * 部机器码，无 hook），h3/h4/hc 不调 d2sws。                              */
int GSP_HOOK_d2sws(const void *img, void *dst, void *stats)
{
    (void)img; (void)dst; (void)stats;
    return g_sm.q;                     /* h0 rc ∈ {0,-6}（g_sm.q 复用）     */
}

/* gsp_codec_scale_software：h0 桩（hook 只 log，返回值被丢弃 → 0）        */
int GSP_HOOK_gsp_codec_scale_software(void *dstbuf, long dw, long dh,
                                      long dstride, const void *srcbuf,
                                      long sw, long sh, long srclen,
                                      uint8_t fmt)
{
    (void)dstbuf; (void)dw; (void)dh; (void)dstride;
    (void)srcbuf; (void)sw; (void)sh; (void)srclen; (void)fmt;
    return 0;
}

/* gsp_codec_decode_region_resume：
 *   h3 hook（h3_extracted.py）: v = -6 if q==4 else 0；**不写 ckpt**（ckpt
 *     恒 NULL——region_decoder_decode 的调用点 (…, &tmp, NULL)）。
 *   h4 hook（h4_extracted.py）: 先 w(d, pack('<H', y+h) + bytes([y%256+1])×
 *     (270 if r(a+32,1)==0x05 else 34))，然后 v = -6 if q==4 else 0。
 *     d=ckpt 传参（h4 内 reusable decode 的 to->state / NULL）。
 *   （harness 两套件的桩语义只在"写不写 ckpt"上不同；设备端用 resume_mode
 *     区分。h4 hook 里 a=img、b=rect、c=&tmp、d=ckpt——对齐 4 参签名。）     */
int GSP_HOOK_gsp_codec_decode_region_resume(const void *img,
                                            const void *rect,
                                            void *dst, void *ckpt)
{
    (void)dst;
    (void)img;
    if (g_sm.resume_mode == 1 && ckpt != NULL) {
        /* h4 桩行为（h4_extracted.py VM.hook 的 resume 分支）
         *    _,y,_,h = unpack('<4H', r(b,8))   —— b=rect 指针
         *    w(d, pack('<H', y+h) + bytes([y%256+1]) * (270 if r(a+32,1)==0x05
         *                                          else 34))
         *  —— a=img 指针；img+32 是 codec 字段                            */
        const uint8_t *b = (const uint8_t *)rect;
        uint32_t y = (uint32_t)b[2] | ((uint32_t)b[3] << 8);
        uint32_t h = (uint32_t)b[6] | ((uint32_t)b[7] << 8);
        uint16_t yh = (uint16_t)(y + h);
        uint8_t *d = (uint8_t *)ckpt;
        int n270 = (((const uint8_t *)img)[32] == 0x05);
        size_t fill = n270 ? 270 : 34;
        uint8_t v = (uint8_t)((y % 256) + 1);
        d[0] = (uint8_t)(yh & 0xff);
        d[1] = (uint8_t)(yh >> 8);
        memset(d + 2, v, fill - 2);
    }
    return (g_sm.q == 4) ? -6 : 0;
}

/* gsp_codec_stats_merge_part_0：
 *   - hc（prepare/decode 调用点）：hook 仅 log → no-op（内存不动、返回值 void）。
 *   - aux：stats_merge 调用点在 target TU 内直接调 part_0（真实现），不经本桥
 *     ——sed 补丁只改 hc 域的两个调用点（gsp_codec_image_cache_prepare 内
 *     stats ? merge : … 行与 gsp_codec_image_cache_decode 尾部）。
 *     ——但 aux 的 stats_merge 入口同样 static 调 part_0；runner 的 aux 需要
 *     "真实现"。真实现即被测 TU 内的真 part_0 → 经 gsp_golden_merge_part_0
 *     （target TU 导出别名）调用。此桥对 aux 域不生效（aux 域的 stats_merge
 *     调用点未被改写）。因此本函数仅在 hc 域被调用 = no-op。                */
void GSP_HOOK_gsp_codec_stats_merge_part_0(void *dst, const void *blob)
{
    (void)dst; (void)blob;
}

/* codec_image_cache_decode_with_stats——hc 的独立桩（h_cache hook 的
 * 'codec_image_cache_decode_with_stats' 分支）：
 *   calls+=1; v=-11 if calls==1 and q in (9,10) else -6 if q==11 else 0
 *   if a: w(a, word(calls))   —— a=首参=img 指针（写 img 的前 4B = buf 槽！）
 * harness 两侧（ref/mine）同型 hook 逻辑所以两侧一致——设备端必须一字不差。
 * raw/h0 域不经过此桥（raw 入口=dsws 本体、h0 入口=cICDws）。             */
int GSP_HOOK_dsws_standalone(const void *raw, void *img, void *dst)
{
    (void)raw; (void)dst;
    unsigned c = ++g_sm.dsws_calls;
    if (img != NULL) { *(uint32_t *)img = c; }   /* 写 img 前 4B（buf 槽）  */
    if (c == 1 && (g_sm.q == 9 || g_sm.q == 10)) { return -11; }
    if (g_sm.q == 11) { return -6; }
    return 0;
}

/* ---- cICDws（codec_image_cache_decode_with_stats）内调用点桥 -----------
 * h0 域：入口 = cICDws 本体（harness 加载该节并 hook 其内部 CALL_PLT）。
 *   'decode_to_surface_with_stats' 分支：log((f,a 60B,b 36B))；v=rc。
 *   'gsp_codec_scale_software' 分支：log；r=0（hook 头 r=0 且不改 v）。
 *   'gsp_accel_try_scale' 分支：log; r=acc（-D 桩承接）。
 * hc 域：cICDws 本体被 D 的桩替代 → 这些桥不可达（若可达=真实现 fallback，
 *   与 harness 不同会在摘要暴露——落 report 观察点）。
 * raw/h3/h4/aux 域：不加载 cICDws。                                        */

int g_sm_cic_mode;   /* GSP_HOOK_CIC_RAW/H0/HC（runner 每套件设定）        */

int GSP_HOOK_cicdws_d2sws(const void *img, void *dst, void *stats)
{
    if (g_sm_cic_mode == GSP_HOOK_CIC_H0) {
        g_sm.trace_len++;               /* h0：d2sws 槽桩也进 trace        */
        return g_sm.rc;                 /* h0 hook 桩（v=self.rc）         */
    }
    /* 非 h0 域：真实现（hc 域理论不可达；防御性转发，行为差异将暴露在摘要）*/
    return GSP_HOOK_dsws_standalone_true(img, dst, stats);
}

long GSP_HOOK_cicdws_scale_soft(void *dstbuf, long dw, long dh, long dstride,
                                const void *srcbuf, long sw, long sh,
                                long srclen, uint8_t fmt)
{
    if (g_sm_cic_mode == GSP_HOOK_CIC_H0) {
        g_sm.trace_len++;               /* h0：scale 桩也进 trace          */
        return 0;                       /* h0 hook 桩（hook 里 r=0）       */
    }
    return gsp_golden_scale_software_true(dstbuf, dw, dh, dstride,
                                          (const uint8_t *)srcbuf, sw, sh,
                                          srclen, fmt);
}

/* flavor 桥（raw VM.hook else 分支：桩 v=self.rc、无内存写。raw harness 布线
 * 的 jpeg/png 表桩已覆盖 provider 表路径；flavor 的真解码不被调度。        */
int GSP_HOOK_flavor_rc(uintptr_t which, const void *img, void *dst)
{
    (void)which; (void)img; (void)dst;
    return g_sm.rc;
}

/* 真实现转发（target TU EOF 导出）——非 h0 域的 cICDws 调用点 fallback     */
int GSP_HOOK_dsws_standalone_true(const void *img, void *dst, void *stats)
{
    return gsp_golden_raw_dsws(img, dst, stats);
}
