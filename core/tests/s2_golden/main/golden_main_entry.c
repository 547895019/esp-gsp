/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 */
/*
 * s2_golden main — app 入口：初始化 shadow 缓冲后直接在主任务跑 golden_main。
 * 纯 CPU/内存测试，不依赖板级外设；printf 走 CDC/UART 默认 Console。
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include "harness_replica.h"

/* shadow 缓冲 = 0x40000B（NORM_SPAN，VM 逻辑空间全覆盖）。
 * S2 内部 RAM 不足，放 DRAM 大块会挤压堆 —— 该测试在主任务上下文一次性
 * 跑完，不需要并发；用 BSS 静态区（链接脚本 .bss 落内部 RAM）仍放不下
 * 256KB → 放 PSRAM 不可用（S2 有 PSRAM 但本项目 sdkconfig 未开）→ 用
 * heap_caps 大块（默认 internal+8bit 兜底 external）。若分配失败直接 abort。 */
#include "esp_heap_caps.h"

#define GOLDEN_SHADOW_CAP 0x40000u

extern int golden_main(void);

/* hooks_golden.c 的全局：g_vm_buf/g_vm_size/g_sm（头文件已声明）          */
uint8_t *golden_shadow_alloc(void);

void app_main(void)
{
    g_vm_size = GOLDEN_SHADOW_CAP;
    g_vm_buf = heap_caps_malloc(g_vm_size, MALLOC_CAP_8BIT |
                                           MALLOC_CAP_INTERNAL |
                                           MALLOC_CAP_DEFAULT);
    if (g_vm_buf == NULL) {
        /* 内部放不下 → 允许 external（S2 PSRAM 若启用会命中）*/
        g_vm_buf = heap_caps_malloc(g_vm_size, MALLOC_CAP_8BIT |
                                               MALLOC_CAP_SPIRAM |
                                               MALLOC_CAP_DEFAULT);
    }
    if (g_vm_buf == NULL) {
        printf("[s2_golden] FATAL: shadow alloc (%u B) failed\n",
               (unsigned)g_vm_size);
        abort();
    }
    printf("[s2_golden] shadow=%p size=%u\n", (void *)g_vm_buf,
           (unsigned)g_vm_size);

    (void)golden_main();
    printf("[s2_golden] done\n");
}
