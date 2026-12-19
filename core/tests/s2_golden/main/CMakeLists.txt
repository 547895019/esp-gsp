# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
#
# SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
#
# s2_golden main 组件 —— 被测 TU（make_hook_target.py 生成） + 4 个解码器 CU
# + harness_replica（harness 桩复刻） + runner（向量解释器）。
#
# 被测 TU 的 -D 重定向清单（与 tools/make_hook_target.py docstring 一致，
# 只作用于 gsp_hook_target.c —— hook 桥接把 Unicorn hook 换成 C 函数调用）：
#   malloc/realloc/free/esp_log/esp_log_timestamp/esp_timer_get_time
#   heap_caps_calloc/heap_caps_get_total_size
#   gsp_image_layout_compute/gsp_image_buffer_alloc/gsp_image_buffer_free
#   gsp_accel_try_scale
#   memcpy/memset（harness 的 memcpy 桩是真拷贝 → GSP_HOOK_memcpy==memcpy）
#
# resume 调用点不放 -D（整 TU 宏会连定义和全部内部调用点一起改名）：hook
# 拦截只发生在 h3/h4 域的三个内部调用点 —— 生成器 sed 补丁改写它们为
# GSP_HOOK_gsp_codec_decode_region_resume（harness 的桩语义按 g_sm.resume_mode
# 分流：h3 不写 ckpt / h4 写）；真函数 gsp_codec_decode_region_resume 定义
# 保持原名（runner/harness_replica 的外部可见性与 ref 对象 T 符号一致）。
set(GOLDEN_HDR ../../..)   # core/（被测 CU 同源：tests/s2_golden/main 的上三级）

set(HOOKSRCS gsp_hook_target.c)

set(GOLDEN_BINS
    "${CMAKE_CURRENT_LIST_DIR}/../golden/raw.bin"
    "${CMAKE_CURRENT_LIST_DIR}/../golden/h0.bin"
    "${CMAKE_CURRENT_LIST_DIR}/../golden/h3.bin"
    "${CMAKE_CURRENT_LIST_DIR}/../golden/h4.bin"
    "${CMAKE_CURRENT_LIST_DIR}/../golden/h6.bin"
    "${CMAKE_CURRENT_LIST_DIR}/../golden/hc.bin"
    "${CMAKE_CURRENT_LIST_DIR}/../golden/aux.bin")

idf_component_register(
    SRCS "${HOOKSRCS}"
         "${GOLDEN_HDR}/src/codec/gsp_codec_qoi.c"
         "${GOLDEN_HDR}/src/codec/gsp_codec_rle16.c"
         "${GOLDEN_HDR}/src/codec/gsp_codec_rle16_a8.c"
         "${GOLDEN_HDR}/src/codec/gsp_codec_rle32.c"
         harness_replica.c
         hooks_golden.c
         runner.c
         golden_main_entry.c
    INCLUDE_DIRS "." "${GOLDEN_HDR}/priv_include"
    PRIV_REQUIRES soc esp_common
)

# 以下仅对真实构建生效（IDF 会以 script 模式二次 include 本文件做依赖扫描，
# set_source_files_properties / target_* 在该模式下不可用）。
if(NOT __COMPONENT_CONFIG)
set_source_files_properties(${HOOKSRCS} PROPERTIES COMPILE_OPTIONS
    "-Dmalloc=g_malloc;-Drealloc=g_realloc;-Dfree=g_free;\
-Desp_log=g_esp_log;-Desp_log_timestamp=g_esp_log_timestamp;\
-Desp_timer_get_time=g_esp_timer_get_time;\
-Dheap_caps_calloc=g_heap_caps_calloc;\
-Dheap_caps_get_total_size=g_heap_caps_get_total_size;\
-Dgsp_image_layout_compute=g_layout_compute;\
-Dgsp_image_buffer_alloc=g_buffer_alloc;\
-Dgsp_image_buffer_free=g_buffer_free;\
-Dgsp_accel_try_scale=g_accel_try_scale;\
-Dmemcpy=GSP_HOOK_memcpy;-Dmemset=GSP_HOOK_memset;\
-std=gnu17;-fno-strict-aliasing")
set_source_files_properties("${GOLDEN_HDR}/src/codec/gsp_codec_rle32.c"
    PROPERTIES COMPILE_OPTIONS "-fno-strict-aliasing")
set_source_files_properties(harness_replica.c hooks_golden.c runner.c
                            golden_main_entry.c
    PROPERTIES COMPILE_OPTIONS "-std=gnu17")

# 嵌入向量（_binary_<name>_start/_end 符号；runner 的 golden_*_bin 宏映射）。
# RENAME_TO 显式给定变量名 —— 默认取文件名（golden/raw.bin → raw_bin），
# 会生成 _binary_raw_bin_start 与 runner 期望的 _binary_golden_raw_bin_start
# 不一致；RENAME_TO=golden_raw 等补齐这个差。
set(GOLDEN_BASENAMES raw h0 h3 h4 h6 hc aux)
foreach(base ${GOLDEN_BASENAMES})
    target_add_binary_data(${COMPONENT_LIB}
        "${CMAKE_CURRENT_LIST_DIR}/../golden/${base}.bin" BINARY
        RENAME_TO "golden_${base}_bin")
endforeach()
endif()
