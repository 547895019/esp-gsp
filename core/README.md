# esp-gsp core — prebuilt runtime reconstruction (esp32s31)

> 目标：把 `prebuilt/esp32s31/libesp-gsp.a`（闭源归档，117 CU：114 C + 3 PIE `.S`，
> text 719,542B + rodata 53,993B GCC 15.2 -O2）以 C23 源码逐函数还原到本目录。
> 验收 = 还原 `.a` 链接替换 + esp-emu 对拍（见 BLUEPRINT.md，Phase B2）。

## 当前进度

| CU | 状态 | 还原文件 | nm 锚点 |
|---|---|---|---|
| gsp_build_caps | ✅ 已还原 | `src/config/gsp_build_caps.c` | `T esp_gsp_build_caps`(10B) `r s_caps`(152B) |
| gsp_config_desc | ✅ 已还原 | `src/config/gsp_config_desc.c` | `T esp_gsp_config_desc`(34B) `r s_descriptors`(2660B) `.rodata.str1.4`(2929B) |
| gsp_config | ✅ 已还原 | `src/config/gsp_config.c` | 6 函数 + 3 数据（见下；outer-loop 极性已修正为"不得超基线，违规即 -11"） |
| 其余 111 CU | 待做（61 个拓扑批次） | — | blueprint/batches.json |

### gsp_config 的符号锚点（t-obj nm）

```
T gsp_config_resolve                 0x554 (1364 B)
T gsp_platform_config_acquire        0x142 ( 322 B)
T gsp_platform_config_release        0x64  ( 100 B)
t config_value_dynamic               0x408 (1032 B)
t esp_gsp_config_overrides_valid     0x136 ( 310 B)
t esp_gsp_effective_config_set.part.0.isra.0  0x3fe (1022 B)
b s_platform_config  .bss   344 B
b s_platform_users   .sbss     4 B
d s_platform_lock    .sdata    8 B  初始 = { 0xB33FFFFF, 0 }（SPINLOCK_FREE）
U: esp_gsp_build_caps, esp_gsp_config_desc, esp_gsp_project_config,
   memset, xPortEnterCriticalTimeout, vPortExitCriticalMultiCore
```

注：`esp_gsp_project_config` 不在归档内——它是**消费侧构建期生成**的
（`cmake/esp_gsp_project_config.c.in` + Kconfig），还原库必须声明弱符号或由
消费方链接提供（链接替换阶段用 IDF 的 `gsp_add_bundle`/project config 生成路径）。

## 构建

独立构建（不依赖 IDF 组件系统；Phase B2 链入 IDF 工程时由
`ESP_GSP_BUILD_PREBUILT` 分支替换为源码清单，见上游 `CMakeLists.txt`）：

```sh
cmake -S core -B core/build -DCMAKE_BUILD_TYPE=Release
cmake --build core/build
# 产物 libgsp_recon.a
```

## 验收流程（Phase B2）

1. **逐符号对拍**：`nm blueprint/symbols/*.nm` 是 t-obj 锚点；对还原 `.a`
   的每个成员跑同命令，比对全局 `T` 符号集合与函数尺寸（±2B 容差由 GCC
   版本差 15.2→16.1 说明）。
   - static 的 `.part.0.isra.0` 后缀符号：本还原用头文件 inline 等价实现，
     nm 容差接受（记录在 tolerance 表）。若需逐字节对拍，可改用
     `__attribute__((noinline,noclone))` 复现分区。
2. **链接替换**：hello_world S31 工程把 `libesp-gsp.a` 换成
   `libgsp_recon.a` + stub（尚未还原 CU 的符号），`idf.py build` 过链接。
3. **esp-emu 对拍**：`esp-emu --chip esp32s31 … --cosim-board <board.json>`
   渲染 hello 场景，与 prebuilt 版逐像素对比（part render hex 帧 → PIL）。

## 已知容差（tolerance 政策）

| 项 | 说明 |
|---|---|
| GCC 15.2 → 16.1 | 归档 build-info.json 记录 15.2.0；本机最新交叉 GCC 为 16.1.0。函数级语义对拍 + nm 符号集对拍，接受指令级差异 |
| static `.part.0.isra.0` | GCC 分区/克隆产生的 static 后缀符号以头文件 inline 等价实现，nm 容差 |
| FreeRTOS 临界区 | 用 IDF riscv port 的 `portENTER_CRITICAL`/`portEXIT_CRITICAL`（展开为 `xPortEnterCriticalTimeout/-1` + `vPortExitCriticalMultiCore`），初始 `0xB33FFFFF` = `SPINLOCK_FREE` 已验证 |
| `s_platform_lock` 初始值 | 按归档 .sdata 字节 `{ ffff3fb3, 00000000 }` → 32-bit LE `0xB33FFFFF`（portMUX_INITIALIZER_UNLOCKED），已用 `portMUX_INITIALIZER_UNLOCKED` 替代手写魔数 |
| resolve 1364→1178（-186B） | 归档把两次 236/96B 结构拷贝手写为 `.L371/.L372` 16B 粒度展开循环（GCC 15.2），还原版让 GCC 16.1 发 `bl memcpy`（省 ~100B）；剩余 ~80B 归档 36-case caps 检查为展开比较树，还原版为压缩 jump table（与 `config_value_dynamic`/`set.isra` 的 -564/-550 同类折叠） |
| 入口打包校验形式 | 归档 seqz/or/seqz/or 四指令，还原 addi/sub/or/sub 四指令，位数与语义等价，算术下溢比较形式由版本差异解释 |

## 语义定案（已从反汇编全程走查验证）

- `esp_gsp_config_desc`：边界 `(unsigned)field >= 95 → NULL`；索引 = field*28。
- `esp_gsp_build_caps`：直接返回 `&s_caps`。
- resolve 的错误码：-1 = 入参非法（config/overrides NULL、external 条目
  desc/ov/min/max 校验失败）；-6 = outer 条目 desc 缺失或
  requirement_role == NONE；-11 = caps 上限违例、outer 交叉限制违例，或
  outer 条目自身的"不得提升现值"约束（current < new 且非 lift-from-zero）；
  -15 = project/caps 缺失或 schema/abi/field_count 交叉不符。
- **outer override loop 极性（易错点，从 .L554/.L555/.L560 反汇审定案）**：
  `RAISE && current == 0` 是归档里**唯一**的 outer 写路径（走 .L554，受
  `field < fc` 上限）；FLOOR（任何 current）与 RAISE-nonzero 共用
  .L555 的 `bgeu current,new → skip`，而它的 fall-through 直接落到 -11
  出口——**没有第三条写路径**。即 outer 表只能"施加不得超基线的约束"，
  绝不主动把值从非零基线上抬。
- acquire：users==0 → 快照拷 340B（schema/abi/fc 字 + policy + capacity）；
  users>0 → 对 95 字段中 desc->scope==PLATFORM(2) 的逐项 compare；差异时
  still `users++` 返回 -15 并回填 fail_field/runtime/project 三值。
- release：users--；归零时 `memset(s_platform_config, 0, 340)`。
- `esp_gsp_effective_config_set.isra`（1022B）= 公开头 inline 的
  95-case 写入 switch 去 guard 版（guard 在 resolve 中已保证）。

## Hybrid 库（Phase B2 链接替换形态）

`hybrid/esp32s31/`：

| 文件 | 内容 |
|---|---|
| `libesp-gsp-hybrid.a` | 归档复制后**删除** `gsp_build_caps.c.obj` / `gsp_config_desc.c.obj` / `gsp_config.c.obj`（114 成员） |
| `libgsp_recon.a` | 还原 config 层 4 个 .o（ABI 同步为 `ilp32f` + `rv32imafc`，Tag_RISCV_arch 与归档一致） |

**用法**：IDF 工程的构建把两者的成员**合并为一个链接输入集**（还原 .a 放在
hybrid .a 之前），或者直接 `ar rcs` 合并成单个 `.a` 替换预编译库——链接器
先从还原库解析三对 config 符号（resolve/acquire/release + caps/desc），
其余 111 CU 闭源成员继续工作，未还原符号由闭源成员自给。

**手术脚本**（重现方法）：

```sh
cp prebuilt/esp32s31/libesp-gsp.a core/hybrid/esp32s31/libesp-gsp-hybrid.a
riscv32-esp-elf-ar d core/hybrid/esp32s31/libesp-gsp-hybrid.a \
    gsp_build_caps.c.obj gsp_config_desc.c.obj gsp_config.c.obj
```

**ABI 验证**（必须与归档匹配，2026-12-16 初版疏漏 soft-float 已修正）：

```
归档/还原 flags = 0x3 (RVC, single-float ABI) — -mabi=ilp32f
Tag_RISCV_arch = rv32i2p1_m2p0_a2p1_f2p2_c2p0_zicsr2p0_zifencei2p0_..._zcf1p0
  → -march=rv32imafc_zicsr_zifencei
```

（归档额外携带 `xesploop1p0_xespv2p1` 扩展属性，为 gcc15 工具链私有标记，
gcc16.1 不需要重现，链接以 flags 与公共 ISA 为准。）

**弱符号**：还原库的 `esp_gsp_project_config` 是 weak stub；IDF 工程里
由 `gsp_add_bundle` 生成链路的强定义覆盖它（链接器取强）。

## Phase B2 验收状态（2026-12-16）

✅ **PASS** —— 结果与详细方法见 `results/recon_parity_report.md`：

- hybrid 库（归档删 3 config CU + 还原 4 CU）链入 hello_world S31，
  `idf.py build` 通过，app bin −160B（还原函数净尺寸差，容差内）。
- esp-emu v1.3.0 + CO5300 虚拟屏：prebuilt 基线 vs hybrid 版
  **26/26 帧重建全帧逐字节一致**（两版 E/W 日志一致，UI live 360x360）。
