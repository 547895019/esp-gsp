# s2_golden — ESP-GSP codec golden-vector 实板验证（esp32s2）

> 目的：把 Unicorn 差分 harness 的（输入 → ref 期望）抽成 golden 向量，嵌入
> flash，在 **真 ESP32-S2 硅片** 上用真编译的真函数逐条执行并比对，补齐
> 跨芯片验证矩阵的最后一个象限（xtensa 单核；s31 双核 riscv / c5 c6 单核
> riscv / s3 双核 xtensa 已覆盖）。等价链：ref ≡ mine（12,213 差分全 PASS）
> ∧ mine ≡ device（本工程）⇒ device ≡ ref。

## 组成

| 文件 | 角色 |
|---|---|
| `golden/*.bin` | 7 套件嵌入向量（raw 2688 / h0 2048 / h3 1600 / h4 4017 / h6 1214 / hc 2441 / aux 197 = 12,013 条；宿主 `tools/extract_vectors.py` 产出，ref↔mine 摘要自校验通过） |
| `tools/extract_vectors.py` | 向量抽取器（宿主，Unicorn + pyelftools；每向量 A0 + trace + 段摘要 FNV-1a32） |
| `tools/make_hook_target.py` | 被测 TU 生成器：`core/src/codec/gsp_codec.c` + 唯一锚点 sed 补丁 → `main/gsp_hook_target.c`（hook 桥 = Unicorn hook 的 C 等价物） |
| `main/gsp_hook_target.c` | 被测 TU（AUTO-GENERATED，勿手改；重生成：`python3 tools/make_hook_target.py`） |
| `main/hooks_golden.c` | 外部桩 + provider 表（mask 感知布线） |
| `main/harness_replica.c/.h` | 内部调用点桥实现（resume/part_0/dsws/flavor/cicdws/memcpy 族，按 `g_sm` 模式分流） |
| `main/runner.c` | 向量解释器：init 重建 → 执行 → A0 + 逐段摘要比对 |
| `main/golden_main_entry.c` | app 入口（256KB shadow 缓冲 heap_caps_malloc） |
| `partitions.csv` | factory 1.5MB + golden data 1.2MB（向量走 .rodata 嵌入，golden 分区备用） |

## 构建

```bash
source projects/esp-idf/export.sh
cd core/tests/s2_golden
idf.py set-target esp32s2     # 产物 sdkconfig 全新建
idf.py build                  # ~612KB app，4MB flash factory 分区 61% 用量
```

## 验证标准

app 启动即在主任务跑 `golden_main()`：7 套件逐向量执行，每向量三重比对
（返回值 a0 + 期望段内存摘要 + trace 计数进 h0 timer 语义）。串口输出逐套件
`pass=/fail=` 计数与 `TOTAL pass=N fail=0 ALL-PASS`；任何失配打印向量索引与
首分歧字段码。

## 已知偏差白名单（与宿主差分同源，非遗漏）

- aux `stats_merge` a0 = ref part_0 尾部 `mv a0,s2` 残留 → `aux_merge_expected_a0()` 桥（runner 侧模型化）。
- aux LOCK 段恒全零（harness 锁桩不写内存）→ 4 处 `portENTER/EXIT_CRITICAL` 调用点改 `GSP_HOOK_port_{enter,exit}_noop` 桥。
- h0 timer = 10×trace_len（整 trace 计数，非 timer 自身计数）→ 6 个桩入口 bump。
- h4 rebase 透传（hook 只改 RA/PC 跳真实现）——同 TU 内直接调用，语义等价。
- provider 表指针 mask 缺席 = NULL → `GSP_HOOK_jpeg_ptr/png_ptr` 过桥。
- hc merge_part_0 no-op（hook 仅 log）→ 桥按 `g_sm.part0_noop` 分流，aux 域走真实现别名 `gsp_golden_merge_part_0`。
- 每向量 fresh-VM：`vm_fresh()` memset 全 VM 逻辑空间（0x40000B shadow）。

## 构建机制备忘（本会话实证）

- `esp-idf-configdep: Permission denied` 均为 shell PATH 丢失（`export.sh` 需重新 source），不是 launcher 本身问题。
- `target_add_binary_data(..., RENAME_TO "golden_<n>_bin")` 生成的符号是 `_binary_golden_<n>_bin_start/_end`——默认名是**文件 basename**（`raw.bin` → `raw_bin`），路径派生不可用。
- resume 桥接**不得用 `-D`**（整 TU 宏会连定义与全部内部调用点一起改名；真函数的内部 dispatch 也会被误路由到桩）——生成器 sed 改写 h3/h4 域 3 处调用点，raw 域与定义名保持原样。
- IDF `-Wall -Werror` 下新增可见性需显式原型（banner 原型块 + portMUX 原型在 FreeRTOS include 后补丁）。
- `--gc-sections` 会静默裁掉未被套件入口引用的 public 函数（`gsp_codec_decode_region` 链）——预期行为，套件入口（`gsp_golden_*`/`region_decoder_*`/stats 族/extent/patch_view）全部存活已验证。
