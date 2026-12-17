# esp-gsp runtime 还原蓝图（esp32s31 prebuilt）

> 生成于 2026-12-16，数据源：`prebuilt/esp32s31/libesp-gsp.a`（sha256 3f44c965…）。
> 全库 stripped 无 DWARF；证据源=nm 符号（静态符号可见）、反汇编、公开头 include/（4990 行）、
> CMakeLists src/ 清单（目录布局）、build-info.json（IDF v6.1 / gcc 15.2.0 / -O2 / fno-lto）。
> 验收基准（用户定案）：**保持 C（C23）→ 链接替换固件 → esp-emu 对拍**。

## 总量

| 项 | 值 |
|---|---|
| 编译单元 | 117（114 .c + 3 PIE .S） |
| 导出+静态符号 | 1732（函数 1722） |
| text | 719,542 B |
| rodata | 53,993 B |
| 循环依赖环 | 3（instance/transform/update；ui 层 15 CU 大环；esp_accel 三 CU 环） |
| 分层还原批次 | 61（topo 分层，环同批） |

## CU 清单（目录 = CMakeLists 原始路径，text 降序）

| CU | 目录 | text | rodata | 被依赖数 |
|---|---|---:|---:|---:|

| gsp_reference | src/renderer/reference | 53,564 | 1,354 | 0 |
| gsp_renderer | src/renderer | 43,966 | 509 | 5 |
| gsp_kernel_rgb565 | src/renderer/kernel_rgb565 | 43,044 | 74 | 6 |
| gsp_kernel_rgb888 | src/renderer/kernel_rgb888 | 25,662 | 84 | 0 |
| gsp_update | src/runtime | 23,786 | 2,146 | 38 |
| gsp_gsb | src/runtime | 22,530 | 5,638 | 4 |
| esp_gsp_input | src/ui | 22,348 | 1,143 | 11 |
| esp_gsp_list | src/ui | 21,806 | 1,367 | 4 |
| gsp_viewport_snap | src/effect | 19,080 | 412 | 3 |
| esp_gsp_timeline | src/ui | 18,150 | 97 | 5 |
| esp_gsp_rig | src/ui | 17,770 | 238 | 3 |
| esp_gsp_canvas | src/ui | 16,444 | 1,963 | 8 |
| esp_gsp_api | src/ui | 15,926 | 150 | 13 |
| gsp_procedural | src/renderer | 14,896 | 546 | 2 |
| esp_gsp_anim | src/ui | 11,832 | 469 | 4 |
| gsp_anim_eaf | src/runtime | 11,764 | 713 | 0 |
| gsp_codec_jpeg | src/codec | 11,372 | 1,332 | 0 |
| gsp_esp_runtime | src/platform/esp_idf | 11,180 | 1,408 | 1 |
| gsp_image_warp | src/renderer | 10,856 | 0 | 0 |
| gfx_eaf_dec | src? | 10,736 | 2,973 | 0 |
| gsp_codec | src? | 10,390 | 301 | 11 |
| esp_gsp_ui | src/ui | 10,162 | 1,576 | 8 |
| esp_gsp_esp_lcd | src/platform/esp_idf | 9,948 | 1,487 | 0 |
| gsp_vector | src/renderer | 8,958 | 24 | 0 |
| esp_gsp_updates | src/ui | 8,720 | 48 | 0 |
| gsp_kernel_argb8888 | src/renderer/kernel_argb8888 | 7,408 | 12 | 3 |
| gsp_instance | src/runtime | 7,248 | 702 | 11 |
| esp_gsp_deployable | src/ui | 6,882 | 323 | 0 |
| gsp_esp_accel_ppa | src/platform/esp_idf/accel | 6,868 | 423 | 1 |
| esp_gsp_assets | src/platform/esp_idf | 6,720 | 398 | 0 |
| gsp_text | src/font | 6,564 | 69 | 5 |
| gsp_codec_png | src/codec | 6,444 | 491 | 0 |
| gsp_app | src/ui | 6,400 | 349 | 6 |
| gsp_input | src/runtime | 6,368 | 865 | 2 |
| gsp_context | src/runtime | 6,268 | 1,105 | 9 |
| gsp_anim | src/runtime | 6,194 | 920 | 5 |
| esp_gsp_dropdown | src/ui | 5,950 | 2 | 4 |
| gsp_font_catalog | src/runtime | 5,720 | 138 | 2 |
| gsp_image_cache | src/runtime | 5,524 | 1,152 | 9 |
| esp_gsp_text | src/ui | 5,522 | 411 | 10 |
| gsp_region_cost | src/present | 5,504 | 0 | 1 |
| gsp_render_effect | src/renderer | 5,286 | 0 | 7 |
| gsp_bidi | src/font | 4,844 | 404 | 0 |
| gsp_page_flow | src/component/driver | 4,844 | 28 | 3 |
| gsp_kernel_rgb565_pie | src/renderer/kernel_rgb565 | 4,544 | 0 | 1 |
| gsp_transform | src/runtime | 4,392 | 0 | 16 |
| gsp_config | src/config | 4,150 | 8 | 2 |
| esp_gsp_freetype | src/ui | 3,958 | 2,177 | 0 |
| gsp_transition | src/effect | 3,876 | 147 | 2 |
| gsp_repeater | src/runtime | 3,818 | 212 | 3 |
| gsp_component | src/component | 3,474 | 0 | 7 |
| gsp_frame_loop | src/present | 3,422 | 174 | 2 |
| gsp_codec_qoi | src/codec | 3,364 | 82 | 3 |
| gsp_swipe_kinetics | src/runtime | 3,330 | 36 | 2 |
| gsp_flip_card | src/renderer | 3,294 | 0 | 1 |
| gsp_accel | src/accel | 3,182 | 2 | 13 |
| gsp_snapshot_motion | src/effect | 2,864 | 0 | 2 |
| esp_gsp_widget | src/ui | 2,860 | 376 | 3 |
| gsp_grb | src/runtime | 2,820 | 1,059 | 3 |
| gsp_image_fit | src/runtime | 2,810 | 0 | 3 |
| gsp_anim_spans | src/runtime | 2,804 | 24 | 0 |
| gsp_kernel_rgb888_pie | src/renderer/kernel_rgb888 | 2,704 | 0 | 1 |
| gsp_gfb | src/runtime | 2,678 | 463 | 4 |
| gsp_asset_file | src/runtime | 2,654 | 136 | 1 |
| gsp_asset_delta | src/runtime | 2,618 | 0 | 2 |
| gsp_freetype | src/runtime | 2,574 | 285 | 2 |
| gsp_esp_lcd_canvas | src/backend/esp_lcd | 2,556 | 20 | 2 |
| gsp_esp_accel_dma2d | src/platform/esp_idf/accel | 2,350 | 307 | 2 |
| gsp_dirty | src/present | 2,318 | 0 | 5 |
| esp_gsp_font_file | src/runtime | 2,250 | 258 | 0 |
| gsp_scroll_phys | src/runtime | 2,240 | 32 | 3 |
| gsp_component_manager | src/component | 2,048 | 0 | 12 |
| gsp_esp_lcd_display | src/backend/esp_lcd | 2,028 | 213 | 1 |
| gsp_drawer | src/component/driver | 1,978 | 28 | 3 |
| gsp_container | src/runtime | 1,928 | 5,189 | 10 |
| gsp_overlay | src/runtime | 1,806 | 118 | 2 |
| gsp_decode_task | src/runtime | 1,780 | 474 | 1 |
| gsp_bundle | src/runtime | 1,766 | 278 | 5 |
| gsp_transition_compose | src/effect | 1,696 | 0 | 3 |
| gsp_scroll_blit_gate | src/present | 1,626 | 0 | 1 |
| esp_gsp_overlay | src/ui | 1,516 | 0 | 6 |
| gsp_codec_rle16_a8 | src/codec | 1,372 | 121 | 1 |
| gsp_procedural_extended | src/renderer | 1,348 | 16 | 1 |
| gsp_pointer | src/runtime | 1,346 | 0 | 2 |
| gsp_codec_rle32 | src/codec | 1,326 | 170 | 1 |
| gsp_viewport_track | src/component | 1,324 | 0 | 3 |
| gsp_gradient_cache | src/renderer | 1,316 | 16 | 0 |
| gsp_anim_deflate | src/runtime | 1,238 | 198 | 0 |
| esp_gsp_chart | src/ui | 1,224 | 0 | 1 |
| gsp_stack_view | src/component/driver | 1,162 | 28 | 3 |
| gsp_procedural_controls | src/renderer | 1,052 | 56 | 0 |
| esp_gsp_diagnostics | src/ui | 1,038 | 0 | 3 |
| gsp_codec_rle16 | src/codec | 986 | 110 | 2 |
| gsp_widget | src/widget | 974 | 66 | 2 |
| gsp_component_route | src/component | 940 | 158 | 1 |
| gsp_runtime_specialization | src/runtime | 920 | 231 | 0 |
| esp_gsp_extension | src/ui | 882 | 0 | 4 |
| gsp_image_memory | src/runtime | 820 | 8 | 5 |
| gsp_transition_present | src/present | 810 | 0 | 1 |
| gsp_present_transaction | src/present | 802 | 0 | 2 |
| gsp_boolean | src/component/driver | 726 | 28 | 3 |
| gsp_multitouch | src/runtime | 690 | 0 | 3 |
| gsp_text_edit | src/runtime | 566 | 0 | 2 |
| gsp_esp_accel | src/platform/esp_idf | 564 | 197 | 3 |
| gsp_value_drag | src/runtime | 474 | 16 | 1 |
| gsp_transition_policy | src/effect | 452 | 0 | 1 |
| gsp_component_compat | src/component | 370 | 32 | 3 |
| gsp_list | src/component/driver | 360 | 28 | 2 |
| gsp_present_compose | src/present | 300 | 0 | 2 |
| gsp_range | src/component/driver | 272 | 28 | 2 |
| gsp_image_layout | src/runtime | 182 | 0 | 3 |
| gsp_kernel_argb8888_pie | src/renderer/kernel_argb8888 | 120 | 0 | 1 |
| gsp_config_desc | src? | 34 | 5,589 | 2 |
| esp_gsp_hooks | src/ui | 12 | 0 | 1 |
| gsp_build_caps | src/config | 10 | 152 | 2 |
| gsp_edge_alpha | src/renderer | 6 | 0 | 0 |
| gsp_render_tables | src/renderer | 0 | 803 | 13 |

## 还原批次（拓扑序，环同批处理）

每批依赖其前批；先数据驱动 CU（config），再 codec（独立算法），runtime 核心，ui 大环与
kernel/renderer 最后。逐批验收门：`nm` 符号集等值 + 函数大小分布对比 + 最终 emu 行为对拍。

- **批01** (31 CU, 60,606B): esp_gsp_hooks gfx_eaf_dec gsp_accel gsp_anim_spans gsp_bidi gsp_build_caps gsp_codec_qoi gsp_codec_rle16 gsp_codec_rle32 gsp_component_compat gsp_config_desc gsp_container gsp_dirty gsp_edge_alpha gsp_esp_lcd_canvas gsp_freetype gsp_image_layout gsp_image_memory gsp_kernel_argb8888_pie gsp_kernel_rgb565_pie gsp_kernel_rgb888_pie gsp_multitouch gsp_pointer gsp_present_transaction gsp_render_effect gsp_render_tables gsp_scroll_phys gsp_swipe_kinetics gsp_text_edit gsp_transition_policy gsp_value_drag
- **批02** (15 CU, 133,560B): gsp_bundle gsp_codec_rle16_a8 gsp_config gsp_gfb gsp_gradient_cache gsp_grb gsp_gsb gsp_image_cache gsp_image_fit gsp_image_warp gsp_kernel_argb8888 gsp_kernel_rgb565 gsp_kernel_rgb888 gsp_present_compose gsp_viewport_track
- **批03** (7 CU, 36,346B): esp_gsp_deployable gsp_codec gsp_decode_task gsp_font_catalog gsp_runtime_specialization gsp_transition_compose gsp_vector
- **批04** (4 CU, 22,720B): esp_gsp_font_file gsp_asset_file gsp_codec_jpeg gsp_codec_png
- **批05** (1 CU, 11,832B): esp_gsp_anim
- **批06** (1 CU, 15,926B): esp_gsp_api
- **批07** (1 CU, 882B): esp_gsp_extension
- **批08** (1 CU, 6,720B): esp_gsp_assets
- **批09** (1 CU, 16,444B): esp_gsp_canvas
- **批10** (1 CU, 1,224B): esp_gsp_chart
- **批11** (1 CU, 1,038B): esp_gsp_diagnostics
- **批12** (1 CU, 5,950B): esp_gsp_dropdown
- **批13** (1 CU, 9,948B): esp_gsp_esp_lcd
- **批14** (1 CU, 3,958B): esp_gsp_freetype
- **批15** (1 CU, 22,348B): esp_gsp_input
- **批16** (1 CU, 21,806B): esp_gsp_list
- **批17** (1 CU, 1,516B): esp_gsp_overlay
- **批18** (1 CU, 17,770B): esp_gsp_rig
- **批19** (1 CU, 5,522B): esp_gsp_text
- **批20** (1 CU, 18,150B): esp_gsp_timeline
- **批21** (1 CU, 10,162B): esp_gsp_ui
- **批22** (1 CU, 8,720B): esp_gsp_updates
- **批23** (1 CU, 2,860B): esp_gsp_widget
- **批24** (1 CU, 6,194B): gsp_anim
- **批25** (2 CU, 3,856B): gsp_anim_deflate gsp_asset_delta
- **批26** (1 CU, 11,764B): gsp_anim_eaf
- **批27** (1 CU, 6,400B): gsp_app
- **批28** (1 CU, 11,180B): gsp_esp_runtime
- **批29** (1 CU, 726B): gsp_boolean
- **批30** (1 CU, 3,474B): gsp_component
- **批31** (1 CU, 2,048B): gsp_component_manager
- **批32** (1 CU, 940B): gsp_component_route
- **批33** (1 CU, 6,268B): gsp_context
- **批34** (1 CU, 1,978B): gsp_drawer
- **批35** (1 CU, 564B): gsp_esp_accel
- **批36** (1 CU, 2,350B): gsp_esp_accel_dma2d
- **批37** (1 CU, 6,868B): gsp_esp_accel_ppa
- **批38** (1 CU, 2,028B): gsp_esp_lcd_display
- **批39** (1 CU, 3,294B): gsp_flip_card
- **批40** (1 CU, 1,348B): gsp_procedural_extended
- **批41** (1 CU, 3,422B): gsp_frame_loop
- **批42** (1 CU, 6,368B): gsp_input
- **批43** (1 CU, 7,248B): gsp_instance
- **批44** (1 CU, 360B): gsp_list
- **批45** (1 CU, 1,806B): gsp_overlay
- **批46** (1 CU, 4,844B): gsp_page_flow
- **批47** (1 CU, 14,896B): gsp_procedural
- **批48** (1 CU, 1,052B): gsp_procedural_controls
- **批49** (1 CU, 272B): gsp_range
- **批50** (1 CU, 53,564B): gsp_reference
- **批51** (1 CU, 5,504B): gsp_region_cost
- **批52** (1 CU, 43,966B): gsp_renderer
- **批53** (1 CU, 2,864B): gsp_snapshot_motion
- **批54** (1 CU, 3,818B): gsp_repeater
- **批55** (1 CU, 1,626B): gsp_scroll_blit_gate
- **批56** (1 CU, 1,162B): gsp_stack_view
- **批57** (1 CU, 6,564B): gsp_text
- **批58** (1 CU, 4,392B): gsp_transform
- **批59** (1 CU, 23,786B): gsp_update
- **批60** (3 CU, 23,930B): gsp_transition gsp_viewport_snap gsp_widget
- **批61** (1 CU, 810B): gsp_transition_present

## 函数级清单

- `blueprint/functions.json` — 每 CU 的函数名/段名/大小（还原验收锚点）
- `blueprint/symbols/*.nm` — 每 CU 完整 nm 输出
- `blueprint/dep_graph.json` — CU→CU 依赖边
- `blueprint/census.tsv/json` — 每 CU 段大小账本
- `blueprint/batches.json` — 拓扑批次

