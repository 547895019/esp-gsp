/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 */
#pragma once

/*
 * s2_golden — harness replica（unicorn 差分 harness 的设备端等价物）。
 *
 * 复刻 codec-batch1 harness 对被测对象的执行环境：
 *   - stub 符号（harness 用 Unicorn hook 在调用点拦截；设备端按 -D 重命名 +
 *     sed 补丁，只作用于被测编译单元）；
 *   - VM 内存布局（1:1 平移到真实 RAM；指针归一化摘要见 extract_vectors.py）；
 *   - hook 包裹的内部调用位点（GSP_RECON_GOLDEN_HOOKS 门控，gsp_hook_target.c）。
 *
 * 向量格式的唯一权威：core/tests/s2_golden/tools/extract_vectors.py
 * （本头文件的常量与 runner.c 的解码器都从它逐字段推；本版已按
 *   2026-12-18 对全部 7 个 .bin 的 stride 穿走验证定稿）。
 */

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- VM 逻辑地址（向量里编码的绝对值，VM_PTR 平移到 g_vm_buf） ---- */
#define VM_B        0x10000  /* 代码区基址（runner 的 NORM_BASE；非数据实体） */
#define VM_E        0x18000  /* 退出哨兵（unicorn 用；设备端无意义）          */

/* raw 专用                                                        */
#define VM_RAW_I    0x20000  /* raw img                                       */
#define VM_RAW_D    0x20100  /* raw dsti                                      */
#define VM_RAW_S    0x20200  /* raw stats(144B)（与 h4 R 同址，分套件使用）   */
#define VM_RAW_X    0x22000  /* raw 图案源                                    */
#define VM_RAW_Y    0x23000  /* raw 图案 dst                                  */
/* h0 专用（IMG/D 与 raw 同址不冲突——分套件）                     */
#define VM_H0_IMG   0x20000
#define VM_H0_DST   0x21000
#define VM_H0_AUX   0x22000
#define VM_H0_SRC   0x24000
#define VM_H0_OUT   0x26000
#define VM_H0_STATS 0x23000  /* 注意：h0 stats=0x23000（与 raw Y 同址）       */
/* h3/h4 专用（C/I/R/O 共用；h4 额外 T）                           */
#define VM_H34_C    0x20000
#define VM_H34_I    0x20100
#define VM_H34_R    0x20200
#define VM_H34_O    0x20300
#define VM_H4_T     0x21000
#define VM_ALLOCP   0x25000  /* malloc/realloc 桩固定返回                     */
/* hc 专用（h_cache VM 布局 J/N/I/T/O/B/W/H 0x21000..0x30500）      */
#define VM_HC_J     0x21000  /* hc jpeg 表（10 槽 ×4B）                       */
#define VM_HC_N     0x22000  /* hc png 表（3 槽 ×4B）                         */
#define VM_HC_I     0x30000  /* hc I（0x700B 头 + 数据；B 同起始——先 B 后 I）*/
#define VM_HC_B     0x30300  /* hc data blob（I 头写完覆盖 B 前 52B? 不——B 先
                              * 写、I 头 pack('<7IHH6B',B,…) 前 24B 覆盖 B 的
                              * 前 24B——B 前 24B 是 image() 常量头，I 头 buf
                              * 字段指向 B 时仍读 B 的偏移 24+——与 harness
                              * 字节序一致，摘要自然一致）                    */
#define VM_HC_T     0x30100  /* hc workspace T                                */
#define VM_HC_O     0x30200  /* hc out                                        */
#define VM_HC_W     0x30400  /* hc borrow W                                   */
#define VM_HC_H     0x30500  /* hc malloc 桩返回（H）                         */
#define VM_HC_ST    0x31000  /* hc stats（stats!=0 时用）                     */
#define VM_HC_COP   0x34000  /* gsp_image_buffer_alloc 桩返回基址             */
#define VM_HC_SP0   0x35000  /* j7 里 surface.buf 桩返回                      */
#define VM_HC_P1    0x36000  /* p1 *arg2 桩返回                               */
/* h6 专用                                                         */
#define VM_H6_S     0x20000
#define VM_H6_D     0x24000  /* h6 dst（段比较从 D-8=0x23FF8 起 1040B）       */
#define VM_H6_P     0x3F000  /* fmt 落栈的 SP                                 */
/* aux 专用                                                        */
#define VM_AUX_LOCK 0x30000  /* 8B（VM 实平移；runner 每向量清零）            */
#define VM_AUX_ST   0x30100  /* aux STATS（136B）                             */
#define VM_AUX_BLOB 0x30200  /* aux blob（128B）                              */
#define VM_AUX_OUT  0x30300  /* aux out（256B）                               */
#define VM_AUX_IMG  0x30400  /* aux img（60B）                                */
#define VM_AUX_A2   0x30500  /* aux A2V（8B）                                 */
#define VM_AUX_A3   0x30600  /* aux A3V（8B / 64B patch）                     */
#define VM_AUX_MAGIC 0x30700 /* aux MAGIC（16B）                              */

/* --- 全局"每条向量"模式寄存器（stubs 与 runner 共享）------------------- */
typedef struct {
    int  q;            /* h0 rc / h3 h4 hc 的 q / aux layout_rc           */
    int  rc;           /* raw dispatch jpeg 桩返回值（rc 参数）           */
    int  mask;         /* raw provider mask（1=jpeg 2=png 3=both）        */
    int  resume_mode;  /* 0=h3（桩不写 ckpt）/ 1=h4（桩写 ckpt）         */
    int  bpp_mode;     /* 0=raw/h0 真表 {0,1,2,3,7} / 1=hc 真表 {0,1,2,7}
                        * （hc 无 3:4）/ 2=h3 h4 桩 (fmt==99?0:2)        */
    int  timer_mode;   /* 1=h0（10×trace 长度）；2=hc（0xfffffff7+7×n）；
                        * else 底 42（不会被调到）                       */
    int  layout_mode;  /* 3=h3；4=h4；6=hc；7=aux                         */
    int  malloc_mode;  /* 0=0x25000；1=hc(H=0x30500)                      */
    int  acc;          /* gsp_accel_try_scale 桩返回（h0 acc 参数）       */
    unsigned timer_n;  /* hc：esp_timer 调用计数（h_cache self.time）     */
    unsigned alloc_cnt;  /* hc gsp_image_buffer_alloc 计数                 */
    unsigned dsws_calls; /* hc dsws_standalone 调用计数                    */
    unsigned trace_len;/* h0：本向量已进入桩的调用总数（10×该值 = timer） */
    int  part0_noop;   /* 1=hc（merge_part_0 桥 no-op）/ 0=aux 真实现    */
} g_stub_mode_t;

extern g_stub_mode_t g_sm;
extern int           g_hook_provider_mask;

extern uint8_t *g_vm_buf;
extern size_t   g_vm_size;

/* VM 平移：把 VM 逻辑地址换算为 shadow 缓冲内的真实指针。
 * shadow = g_vm_buf（runner 分配的 0x40000B 连续区，VM_B..VM_B+SPAN 全覆盖）。 */
#define VM_PTR(v)    ((void *)(uintptr_t)((g_vm_buf) + ((v) - VM_B)))
/* 摘要窗口（与抽取器 NORM_BASE/NORM_SPAN 一致）                        */
#define NORM_BASE    0x10000
#define NORM_SPAN    0x40000

/* --- stub 桩实现（hooks_golden.c） ----------------------------------- */
void    *g_malloc(size_t n);
void    *g_realloc(void *p, size_t n);
void     g_free(void *p);
int64_t  g_esp_timer_get_time(void);
uint32_t g_esp_log_timestamp(void);
void     g_esp_log(uint8_t level, const char *tag, const char *format, ...);
long     g_layout_compute(long fmt, long w, long h, long flag, long plane,
                          void *out);
int      g_buffer_alloc(long type, long bytes);
void     g_buffer_free(void *ptr);
void    *g_heap_caps_calloc(size_t n, size_t size, uint32_t caps);
size_t   g_heap_caps_get_total_size(uint32_t caps);
long     g_accel_try_scale(uint8_t *dst, long dw, long dh, const uint8_t *src,
                           long sw, long sh, long format);

/* memset/memcpy 的 hook 桥（实现在 harness_replica.c；被测 TU 经 -D 把
 * memset/memcpy 重定向到此——注意 -D 宏重定向作用于词法层，定义点与本头
 * 文件的宏名一致即可，不是 #define 展开）。                             */
void GSP_HOOK_memset(void *d, int c, size_t n);
void GSP_HOOK_memcpy(void *d, const void *s, size_t n);

/* provider 表定义在 hooks_golden.c（非 const 强符号，重写槽数组内容）；
 * 被测 TU 的 weak extern 声明在 core/priv_include/gsp_codec_priv.h——
 * 两个视图（const/非 const）分属不同 TU，不在本头文件重复声明。        */
void          hooks_providers_set_raw(int mask);   /* raw 每向量重建      */
void          hooks_providers_set_h0(void);       /* h0 固定布线          */
void          hooks_providers_set_hc(int mask);   /* hc 每向量（mask）    */
void          hooks_providers_set_aux(void);      /* aux 固定布线         */

/* --- hook 桥（harness_replica.c）：内部调用点分流 --------------------- */
int   GSP_HOOK_decoded_pixel_bytes(int fmt);
int   GSP_HOOK_d2sws(const void *img, void *dst, void *stats);
int   GSP_HOOK_gsp_codec_scale_software(void *dstbuf, long dw, long dh,
                                        long dstride, const void *srcbuf,
                                        long sw, long sh, long srclen,
                                        uint8_t fmt);
int   GSP_HOOK_gsp_codec_decode_region_resume(const void *img,
                                              const void *rect,
                                              void *dst, void *ckpt);
void  GSP_HOOK_gsp_codec_stats_merge_part_0(void *dst, const void *blob);
int   GSP_HOOK_dsws_standalone(const void *raw, void *img, void *dst);
void  GSP_HOOK_port_enter_noop(void *mux);         /* target TU 定义       */
void  GSP_HOOK_port_exit_noop(void *mux);          /* target TU 定义       */

/* EOF 导出（gsp_hook_target.c 尾部追加的桥接函数）                       */
int   gsp_golden_raw_dsws(const void *img, void *dst, void *stats);
const void *golden_stats_lock_addr(void);
void  gsp_golden_merge_part_0(void *dst, const void *blob);
long  gsp_golden_scale_software_true(void *dstbuf, long dw, long dh,
                                     long dstride, const uint8_t *srcbuf,
                                     long sw, long sh, long srclen, uint8_t fmt);
int   gsp_golden_cicdws(uint32_t *stats, void *img, void *dst);
int   GSP_HOOK_dsws_standalone_true(const void *img, void *dst, void *stats);
int   GSP_HOOK_cicdws_d2sws(const void *img, void *dst, void *stats);
long  GSP_HOOK_cicdws_scale_soft(void *dstbuf, long dw, long dh, long dstride,
                                 const void *srcbuf, long sw, long sh,
                                 long srclen, uint8_t fmt);
int   GSP_HOOK_flavor_rc(uintptr_t which, const void *img, void *dst);
#define GSP_HOOK_CIC_RAW  0
#define GSP_HOOK_CIC_H0   1
#define GSP_HOOK_CIC_HC   2
extern int g_sm_cic_mode;

/* --- 设备端向量解码与执行（runner.c） --------------------------------- */
typedef struct {
    int   pass, fail;
    int   first_fail_idx;
    union {
        int   fail_field;   /* 位图：bit0=a0 / bit8..15=第 k 段摘要失配    */
        uint32_t pad;
    } u;
} suite_stat_t;

/* 跑一个套件的向量流（data 起 header_len 之后的向量区）。
 * blobs 表（h0/hc 共享 blob）从 base 指向的 header 区按 (u32 len,bytes) 表
 * 自行遍历——runner 直接拿整个基址即可。                                */
int run_suite(const char *name, const uint8_t *base, size_t size,
              suite_stat_t *st);

int golden_main(void);   /* runner 入口：跑 7 套件并打印 PASS/FAIL       */

#ifdef __cplusplus
}
#endif
