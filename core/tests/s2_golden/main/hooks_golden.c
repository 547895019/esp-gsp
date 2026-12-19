/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 */
/*
 * s2_golden hooks — 外部桩与 provider 表定义。
 *
 * 被测 TU（gsp_hook_target.c）经 CMake -D 宏重命名的 harness 期望符号
 * （malloc/realloc/free/esp_timer_get_time/esp_log/esp_log_timestamp/
 * heap_caps_calloc 等桩（layout_compute、buffer_alloc 与 free 同理）在此以
 * g_* 独立名实现；gsp_codec_jpeg_provider / gsp_codec_png_provider 以
 * 非 const 强符号定义（被测 TU 的 weak extern 自动解析到本定义，runner
 * 每向量按 mask 模型改写槽数组内容）。
 *
 * 语义来源（逐行对照 2026-12-18 全文复读）：
 *   raw  harness hook（raw_harness_unified.py VM.hook + run 的 provider 布线）
 *   h0   hook（h0_extracted.py setup.hook：jpeg/dsws 槽 rc；dp 真表；
 *         timer = 10×len(trace)——整 trace 计数，不是 timer 自己的计数）
 *   h3   hook（h3_extracted.py Test.hook）
 *   h4   hook（h4_extracted.py VM.hook）
 *   h6   ——（no hooks；scale 直接跑被测函数）
 *   hc   hook（h_cache_extracted.py VM.hook 的 j0..j9/p0..p2/memset/
 *             decoded_pixel_bytes/esp_timer/stats_merge/alloc/malloc 分支）
 *   aux  hook（aux_harness.py hook：memset/layout/jpeg9/critical pair no-op）
 *
 * 不 include gsp_codec_priv.h —— 该头把 provider 表声明为
 * "void *const ... weak"，本 TU 的定义必须是非 const 强符号。
 */
#include "harness_replica.h"
#include <string.h>

g_stub_mode_t g_sm;
uint8_t      *g_vm_buf;
size_t        g_vm_size;

int g_hook_provider_mask;   /* 定义处（harness_replica.h extern；replica.c 无定义） */

/* ---- libc 桩 ---------------------------------------------------------- */
/* raw/h0/h6 不调 malloc；h3/h4: v = 0 if q==3 else 0x25000；
 * hc: v = 0 if q==3 else H(0x30500)（h_cache_extracted.py VM.hook malloc 分支）*/
void *g_malloc(size_t n)
{
    (void)n;
    if (g_sm.malloc_mode == 1) {
        return (g_sm.q == 3) ? NULL : VM_PTR(VM_HC_H);
    }
    return (g_sm.q == 3) ? NULL : VM_PTR(VM_ALLOCP);
}

void *g_realloc(void *p, size_t n)
{
    (void)p; (void)n;
    return (g_sm.q == 3) ? NULL : VM_PTR(VM_ALLOCP);
}

/* h3/h4 free: hook 仅 log（不触碰内存）                                  */
void g_free(void *p) { (void)p; }

/* ---- esp_timer_get_time ---------------------------------------------- */
/* h0（timer_mode 1）：r = 10 * len(trace)。trace 在 h0 里是所有进入桩的调用
 *   （jpeg/dsws、dp、time 本身、accel、scale——memcpy 不进 trace），即设备端
 *   等价物 = 本向量内所有"桩调用点"的累计计数。设备端把这个计数放在
 *   g_sm.trace_len，由每个桩入口 bump 一次，再由 runner 在每向量开头清零。
 *   顺序语义：hook 先 r=10*len(trace) 再 trace.append('time')——等价于
 *   "time 桩自身的第 k 次调用返回 10*(k-1+前序桩数)"。设备端在 time 桩里
 *   先 10*(trace_len+1)-10 即 10*trace_len 再 ++——与 hook 顺序一致。      */
/* hc（timer_mode 2）：self.time 起点 0xfffffff7 后每次 +7 并写 hi 到 a1。  */
int64_t g_esp_timer_get_time(void)
{
    if (g_sm.timer_mode == 1) {
        unsigned v = 10u * g_sm.trace_len;
        g_sm.trace_len++;                      /* 'time' 本身也进 trace   */
        return (int64_t)(int32_t)v;
    }
    if (g_sm.timer_mode == 2) {
        unsigned v = 0xfffffff7u + 7u * (++g_sm.timer_n);
        return (int64_t)(int32_t)v;
    }
    return (int64_t)(int32_t)42;   /* 未配置套件的兜底（不会被调用到）     */
}

/* ---- esp_log / esp_log_timestamp（raw 桩：v=42 / v=0）----------------- */
uint32_t g_esp_log_timestamp(void) { return 42u; }

void g_esp_log(uint8_t level, const char *tag, const char *format, ...)
{
    (void)level; (void)tag; (void)format;
}

/* ---- gsp_image_layout_compute 桩（h3/h4/hc/aux 四形态） --------------- */
/* h3 : f[0..5] = 0,14,0,7,42,63                ; v={1:-13,2:-6}[q] else 0
 * h4 : f[0..5] = 0,w*2,0,w,w*h*2,w*h*3         ; v={1:-13,2:-6}[q] else 0
 * hc : f[0..5] = 0,w*4,0,w,w*h*4,w*h*5         ; v=-13 if q==6 else 0
 * aux: f[0..5] = 0x111,0x222,0x333,0x444,0x555,(w*h*3)&0xFFFFFFFF ; v=rc */
long g_layout_compute(long fmt, long w, long h, long flag, long plane,
                      void *out)
{
    (void)fmt; (void)flag; (void)plane;
    uint32_t *f = (uint32_t *)out;
    switch (g_sm.layout_mode) {
    case 3:
        f[0]=0u; f[1]=14u; f[2]=0u; f[3]=7u; f[4]=42u; f[5]=63u;
        return (g_sm.q == 1) ? -13 : (g_sm.q == 2 ? -6 : 0);
    case 4:
        f[0]=0u; f[1]=(uint32_t)(w*2); f[2]=0u; f[3]=(uint32_t)w;
        f[4]=(uint32_t)(w*h*2); f[5]=(uint32_t)(w*h*3);
        return (g_sm.q == 1) ? -13 : (g_sm.q == 2 ? -6 : 0);
    case 6:
        f[0]=0u; f[1]=(uint32_t)(w*4); f[2]=0u; f[3]=(uint32_t)w;
        f[4]=(uint32_t)(w*h*4); f[5]=(uint32_t)(w*h*5);
        return (g_sm.q == 6) ? -13 : 0;
    case 7:
        f[0]=0x111u; f[1]=0x222u; f[2]=0x333u; f[3]=0x444u; f[4]=0x555u;
        f[5]=(uint32_t)((unsigned)(w*h*3) & 0xFFFFFFFFu);
        return g_sm.q;                     /* aux 的 layout_rc */
    default:
        return 0;
    }
}

/* ---- gsp_image_buffer_alloc/free（hc 桩） ------------------------------ */
/* hc: alloc_cnt+=1 → v = 0 if q==2 or (q==1 and alloc==1) else
 *     0x34000+256*alloc（h_cache_extracted.py VM.hook 'gsp_image_buffer_alloc'）*/
int g_buffer_alloc(long type, long bytes)
{
    (void)type; (void)bytes;
    unsigned c = ++g_sm.alloc_cnt;
    if (g_sm.q == 2 || (g_sm.q == 1 && c == 1)) { return 0; }
    return (int)(0x34000u + 256u * c);
}

void g_buffer_free(void *ptr) { (void)ptr; }

/* ---- heap_caps 桩（h4） ------------------------------------------------ */
size_t g_heap_caps_get_total_size(uint32_t caps)
{
    (void)caps;
    return (g_sm.q == 5) ? 0 : 8192;
}

/* h4 harness：v=0 if q==6 else T(0x21000)——h4 的 slots 数组 = T 段 2400B。
 * 注意 T 与 hc 的 T 同值（0x21000）但两套件不并发；calloc 桩固定 VM_H4_T。 */
void *g_heap_caps_calloc(size_t n, size_t size, uint32_t caps)
{
    (void)n; (void)size; (void)caps;
    return (g_sm.q == 6) ? NULL : VM_PTR(VM_H4_T);
}

/* ---- gsp_accel_try_scale（h0 桩；返回值在 codec_image_cache_decode_with_stats
 *      被消费——harness 桩 r=acc） --------------------------------------- */
long g_accel_try_scale(uint8_t *dst, long dw, long dh, const uint8_t *src,
                       long sw, long sh, long format)
{
    (void)dst; (void)dw; (void)dh; (void)src; (void)sw; (void)sh; (void)format;
    g_sm.trace_len++;                    /* h0：accel 桩也进 trace          */
    return (long)g_sm.acc;
}

/* ==================================================================     */
/* jpeg / png 桩族（raw & hc）                                            */
/*                                                                        */
/* raw hook（raw_harness_unified.py VM.hook）：                           */
/*   v=self.rc 先行；memcpy 分支写内存（真拷贝，限 512）并 v=a（目的址）；*/
/*   decoded_pixel_bytes 分支真表；esp_log Timestamp 42；jpeg* 族 v=rc；   */
/*   else 分支（png 桩族）不改 v 而只 log → png 族也恒 rc。               */
/*   槽位布线（VM.run）：png 表 0x15000+4*I；jpeg 表 0x14000+4*(i-1)。    */
/* h0 hook：jpeg 分支 v=rc（含 'decode_to_surface_with_stats' 槽 0）；    */
/*   'gsp_codec_scale_software' 分支 r=0（只 log）；'gsp_accel_try_scale' */
/*   r=acc；dp 真表；timer=10*len(trace)。                                */
/* hc hook（mask&1 布到 J 表 0x25000+4*i 桩段）：                          */
/*   j2/j5: v=0（v=0 头设定）——j2 分支无独立 v 赋值；                     */
/*   j3 : v=q∉{4,5,7}；w(f,pack('<H',c if q==8 else a));
 *         w(g,pack('<H',d if q==8 else b))                                */
/*   j4 : v = 0 if (q==9 and c==0) else 128                                */
/*   j6 : log-only；j8 : log-only → 返回 0                                 */
/*   j7 : v={4:-13,5:-6}[q] else 0；w(b, word(0x35000) if v==0 else 0)     */
/*   p1 : w(c, word(0x36000))；v=-6 if q==5 else 0                         */
/*   p2 / j8 / free 族：log-only（v=0）                                    */
/*   槽 8 在 hc workspace_clear 被解引用 → 必须 non-NULL。                 */
/* ==================================================================     */

/* raw/h0 共用桩：槽返回 rc —— h0 桩（jpeg 族）本身也进 trace（h0 hook 的
 * jpeg 分支 trace.append((f,…)) 在 timer 计数里占位），在桩入口 bump 一次。
 * raw 域的桩 trace 独立（raw 摘要不比对 trace），多 bump 无副作用。        */
static int   hooks_jpeg_rc3(const void *a, const void *b, void *c)
{ (void)a;(void)b;(void)c; g_sm.trace_len++; return g_sm.rc; }
static int   hooks_jpeg_rc2(const void *a, void *b)
{ (void)a;(void)b; g_sm.trace_len++; return g_sm.rc; }
static void  hooks_rel_scratch(void) { }
static void  hooks_rel_surface(void *s) { (void)s; }
static void  hooks_rel_png(void *p) { (void)p; }

/* hc 桩族 —— 参数按被测 TU 调用点签名收。 */
static int   hooks_j2(const void *a, const void *b, void *c)
{ (void)a;(void)b;(void)c; return 0; }              /* j2/j5 同型 rc=0     */
static int   hooks_j3(const void *a, const void *b, void *c, void *d,
                      void *e, void *f, void *g)
{
    (void)a; (void)b; (void)e;
    int v = (g_sm.q != 4 && g_sm.q != 5 && g_sm.q != 7) ? 1 : 0;
    /* harness: w(f,pack('<H',c if q==8 else a)); w(g,pack('<H',d if q==8 else b))
     * c/d 在调用点是 u16 扩位传参（sw/sh），q!=8 时回写原值本身。          */
    *(uint16_t *)f = (uint16_t)((g_sm.q == 8) ? (uintptr_t)c : (uintptr_t)a);
    *(uint16_t *)g = (uint16_t)((g_sm.q == 8) ? (uintptr_t)d : (uintptr_t)b);
    return v;
}
static int   hooks_j4(const void *a, const void *b, const void *c)
{
    (void)a; (void)b;
    return (g_sm.q == 9 && c == NULL) ? 0 : 128;
}
static void  hooks_j6(void) { }
static void  hooks_j8(void *a) { (void)a; }
static int   hooks_j7(const void *a, void *b)
{
    (void)a;
    int v;
    if (g_sm.q == 4)      { v = -13; }
    else if (g_sm.q == 5) { v = -6;  }
    else                  { v = 0;   }
    *(void **)b = (v == 0) ? VM_PTR(VM_HC_SP0) : NULL;
    return v;
}
static int   hooks_p1(const void *a, const void *b, void *c)
{
    (void)a; (void)b;
    *(void **)c = VM_PTR(VM_HC_P1);
    return (g_sm.q == 5) ? -6 : 0;
}
static void  hooks_p2(void *a) { (void)a; }
static void  hooks_noarg(void) { }

/* aux：jpeg[9] 桩（0x26000+36 → 0x19100 stub，返回 0x77）                 */
static int   hooks_jpeg9(const void *a, void *b, void *c)
{ (void)a;(void)b;(void)c; return 0x77; }

/* ---- provider 表（非 const 强定义；runner 每向量按模型重建） ---------- */
/*
 * raw（VM.run 布线）：mask&1 → jpeg 表布成 hook 槽（jpeg1..9 全部 rc 桩）；
 *                     mask&2 → png 表 0/1/2 = rc 桩 / rc 桩 / rel 桩。
 *                     mask 位缺席 → 表指针重定位 0 → 调用点短路。
 * h0（mask 恒 3）：jpeg 槽 0/1/2/5 = rc 桩（dispatch 只碰这三个 + 槽 0 的
 *   dsws 槽位）；槽 6/8 = rel 桩。
 * hc：mask&1 → J 表 j1..j9（j0 槽 = cICDws 桩段——D 的调用点由 sed 改写为
 *     GSP_HOOK_dsws_standalone，桩表槽 0 布置为存在即可）；mask&2 → N 表。
 * aux：仅 jpeg[9] = 0x77 桩。
 */
void *gsp_codec_jpeg_provider[10];
void *gsp_codec_png_provider[3];

void hooks_providers_apply_raw(int mask)
{
    void **j = gsp_codec_jpeg_provider, **p = gsp_codec_png_provider;
    int k;
    for (k = 0; k < 10; k++) { j[k] = NULL; }
    for (k = 0; k < 3; k++)  { p[k] = NULL; }
    if (mask & 1) {
        for (k = 1; k <= 9; k++) { j[k] = (void *)hooks_jpeg_rc3; }
        j[1] = (void *)hooks_jpeg_rc2;      /* 槽 1 也是 rc 桩 */
        j[2] = (void *)hooks_jpeg_rc2;
        j[5] = (void *)hooks_jpeg_rc3;
    }
    if (mask & 2) {
        p[0] = (void *)hooks_jpeg_rc3;      /* png 桩 v=rc（VM.hook else 分支） */
        p[1] = (void *)hooks_jpeg_rc2;      /* png 槽1 = rc 桩                  */
        p[2] = (void *)hooks_rel_png;
    }
}

void hooks_providers_apply_h0(void)
{
    void **j = gsp_codec_jpeg_provider, **p = gsp_codec_png_provider;
    int k;
    for (k = 0; k < 10; k++) { j[k] = NULL; }
    for (k = 0; k < 3; k++)  { p[k] = NULL; }
    /* h0 hook: jpeg 分支 v=rc；'decode_to_surface_with_stats' 槽 0 同 rc   */
    j[0] = (void *)hooks_jpeg_rc3;
    j[1] = (void *)hooks_jpeg_rc3;
    j[2] = (void *)hooks_jpeg_rc3;
    j[5] = (void *)hooks_jpeg_rc3;
    j[6] = (void *)hooks_rel_scratch;
    j[8] = (void *)hooks_rel_surface;
}

void hooks_providers_apply_hc(int mask)
{
    void **j = gsp_codec_jpeg_provider, **p = gsp_codec_png_provider;
    int k;
    for (k = 0; k < 10; k++) { j[k] = NULL; }
    for (k = 0; k < 3; k++)  { p[k] = NULL; }
    if (mask & 1) {
        /* 槽 0 = 'codec_image_cache_decode_with_stats' 桩段：D 的调用点已被
         * sed 改写为 GSP_HOOK_dsws_standalone → 表槽 0 不会被调用；布局占位
         * 保持索引连续（j0..j9 = 0x25000+4*j 布线段的设备端对齐）。        */
        j[0] = (void *)hooks_noarg;
        j[1] = (void *)hooks_j2;
        j[2] = (void *)hooks_j2;
        j[3] = (void *)hooks_j3;
        j[4] = (void *)hooks_j4;
        j[5] = (void *)hooks_j2;
        j[6] = (void *)hooks_j6;
        j[7] = (void *)hooks_j7;
        j[8] = (void *)hooks_j8;
        j[9] = (void *)hooks_noarg;         /* j9 log-only（不触发）        */
    }
    if (mask & 2) {
        p[0] = (void *)hooks_jpeg_rc2;      /* p0 桩（v=0）                  */
        p[1] = (void *)hooks_p1;
        p[2] = (void *)hooks_p2;
    }
}

void hooks_providers_apply_aux(void)
{
    void **j = gsp_codec_jpeg_provider, **p = gsp_codec_png_provider;
    int k;
    for (k = 0; k < 10; k++) { j[k] = NULL; }
    for (k = 0; k < 3; k++)  { p[k] = NULL; }
    j[9] = (void *)hooks_jpeg9;
}

/* ---- runner 每向量调用的统一布线（g_hook_provider_mask 同步） --------- */
void hooks_providers_set_raw(int mask)
{
    g_hook_provider_mask = mask;
    hooks_providers_apply_raw(mask);
}

void hooks_providers_set_h0(void)
{
    g_hook_provider_mask = 3;
    hooks_providers_apply_h0();
}

void hooks_providers_set_hc(int mask)
{
    g_hook_provider_mask = mask;
    hooks_providers_apply_hc(mask);
}

void hooks_providers_set_aux(void)
{
    /* aux：jpeg 表仅槽 9 有桥（jpeg9）；mask 恒 1                        */
    g_hook_provider_mask = 1;
    hooks_providers_apply_aux();
}
