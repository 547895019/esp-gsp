# codec 批次1（Phase C）还原验证归档

日期：2026-12-17 · 目标：esp32s31（RV32IMC/ilp32f）· 权威 ref：闭源 `prebuilt/esp32s31` 的 `gsp_codec.c.obj`（此处拷贝为 `prebuilt_gsp_codec.o`）

## 还原产物

`src/codec/gsp_codec.c` + `priv_include/gsp_codec_priv.h`（统一单 TU；全局 T 符号集与 U 符号集均与 ref 一致，
local `t` 集仅差编译器生成的 `.part.0` 命名与一个 `scale_row.part.0` 克隆）

## 编译命令（复现 mine）

在 `core/` 下执行。裸编译必须带 `-DGSP_RECON_FREERTOS_SHIM -Isrc/config`（独立 FreeRTOS shim；IDF 构建则
用真实 FreeRTOS 头，锁宏 `portENTER_CRITICAL/portEXIT_CRITICAL` 按核数自动展开）。Unicorn 差分只能跑这个
裸对象——IDF 默认 march 带 `zcb/zcmt/xesploop`，Unicorn 2.1.4 未实现，会在首条指令 `UC_ERR_EXCEPTION`。

```bash
TOOL=$HOME/.espressif/tools/riscv32-esp-elf/esp-16.1.0_20260609/riscv32-esp-elf/bin
$TOOL/riscv32-esp-elf-gcc -c -O2 -ffunction-sections -fdata-sections -fno-lto \
  -std=gnu2x -mabi=ilp32f -march=rv32imafc_zicsr_zifencei -DGSP_RECON_FREERTOS_SHIM \
  -I. -Ipriv_include -Isrc/config src/codec/gsp_codec.c -o gsp_codec_unified.o
```

## 差分验证方法

Unicorn 2.1.4 + pyelftools：加载 `.text.<fn>`，CALL_PLT(type 19) 重定向到 stub（写 `ret` 0x8067），
HI20(26)/LO12_I(27) 重算；relaxed tail pair（`auipc t1,0x0`+`jr t1`）按 delta 重算 imm20/lo12。
ref/mine 双对象同输入执行，比对 A0、stub 调用序列（trace）、内存快照。

## 回归结果（12,213 次差分执行，全部 PASS）

| 套件（harness/） | 用例 | 覆盖 |
|---|---|---|
| aux_harness.py | 197 | 辅助函数 137 差分 + 60 模型验证 |
| raw_harness_unified.py | 2688 | probe/geometry/dispatch RAW 输入 |
| h0_extracted.py | 2048 | codec_image_cache_decode_with_stats |
| h3_extracted.py | 1608 | region probe |
| h4_extracted.py | 4017 | region decoder reuse（rebase 24 次） |
| h6_extracted.py | 1214 | scale（scale_row.part.0 拆分适配） |
| h_cache_extracted.py | 2441 | cache 生命周期 prepare/decode/release/probe/geometry |

## 尺寸对照（nm -S，part 折叠：`X` + `X.part.0` 相加）

对象按最终源码重编后 OK=10 / DIFF=20（共 30，两侧函数集合对齐；全部定性，不再追）：
decode_with_stats -310、scale_software -184、stats_merge -50、prepare -36、reusable_decode -32、
workspace_clear -30、reusable_release -4、patch_view -2、scale_coordinate -2、scale_row -2、image_probe -2、
region_decoder_probe -2；decode_to_surface_with_stats +60、region_decoder_decode +36、image_cache_decode +40、
decode_region_resume +8、image_cache_extent +10、region_decoder_reuse +8、stats_snapshot +6、rebase +2。
均为旧编译器 4 组交错调度 / seqz-or 合并 / memset 省略等形状差，语义等价（差分零行为分歧证实）。

## 本轮修复的 6 处真语义错（均有差分/反汇编证据）

1. `gsp_codec_stats_snapshot`：out==NULL → 返回 src（a0 透传）；src==NULL → 返回 out（非 &lock）；
   成功路径返回 `&s_codec_stats_lock`（`volatile uint64_t`，8B，.sdata）。**单/双核 ref 语义不同**：
   双核（s31/p4/h4）显式返回 &lock；单核（c2/c3/c5/c6）lock 变量被消除、成功路径无返回值物化（a0 未定义）。
   无单一源码可同时复现（`return out` 破坏双核、`return &lock` 使单核多出 lock 符号），取双核形态。
2. `gsp_codec_image_cache_extent`：实为 **4 参** `(unused_a0, img, out, a3)`，jpeg 转发 `(img,out,a3)`，
   无参数交换（首参丢弃）
3. `gsp_codec_animation_patch_view`：len 门限 `<= 3` 拒（ref `bgeu 3,len`）
4. patch_view 回写目标为 **img 字段**（len→img.len、img.meta0=len、img.buf+=4、img._20=L[1] 行距、
   img._24=L[4] plane 偏移、img.codec=0），layout 收栈缓冲，out 仅 NULL 检查
5. patch_view plane flag = `img->fmt == 7`（ref `lbu a0,33(a0)`=fmt，非 codec）
6. lock 对象 4B→8B；vtable `extent` 成员改 4 参（priv_include 同步）

## 复跑

`python3 harness/h_cache_extracted.py` 等，各脚本内对象路径指向本目录 `../prebuilt_gsp_codec.o`
与 `../gsp_codec_unified.o`（如指向 /tmp 需 repoint，见各文件末行）。

## 第六轮：跨芯片回归（2026-12-17，s31/c5/c6 共 21/21 套件 PASS）

| 芯片 | 核数 | ref march / ABI | 对象 | raw | h0 | h3 | h4 | h6 | h_cache | aux |
|---|---|---|---|---|---|---|---|---|---|---|
| esp32s31 | 双核 | rv32imafc + xesploop/xespv2 / ilp32f | 裸 shim（ref arch） | 2688 | 2048 | 1600 | 4017 | 1214 | 对称 | 137（含返回 &lock） |
| esp32c5 | 单核 | rv32imac / **ilp32（soft-float）** | IDF 真实头 | 2688 | 2048 | 1600 | 4017 | 1214 | 对称 | 137 |
| esp32c6 | 单核 | rv32imac / ilp32 | IDF 真实头 | 2688 | 2048 | 1600 | 4017 | 1214 | 对称 | 137 |

- **源码零芯片条件**。U 集与全局 T 集在三个芯片上均与各自 ref 完全一致（三芯片 ref 的全局 T 集也相同）。
  唯一跨芯片 ABI 差异是锁 API 随核数变（双核 `xPortEnterCriticalTimeout(lock,-1)`+`vPortExitCriticalMultiCore(lock)`，
  单核无参 `vPortEnterCritical/vPortExitCritical`），源码写 IDF 锁宏自动展开。
- h4 ref 与 IDF h4 march（`rv32imafcb_zicsr_zifencei_xespdsp`）完全一致；p4/s31 ref **无 zbb**，与 IDF 6.2 默认
  `rv32imafcb` 不同。h4 `gsp_image_probe` 的 `rev8` 折叠、c5/c6 的尺寸差均为编译器 march 差异。
- 单核 aux 对 `stats_snapshot`/`stats_merge` 跳过返回值字段（单核 ref 该值未定义）。
- **static 化必须配 `noinline`**：`checkpoint_clock_rebase` 改 static 后 GCC 16.1 完全内联、符号消失，h4 套件装载失败。
  只比全局 T/U 抓不到，local `t` 集也必须比。

**遗留**：h4/p4 主套件受 Unicorn march 限制未跑（仅 U/T 集核对）；
esp32/esp32s3（Xtensa）未做。c2≡c3、p4≡p4_rev_less_v3≡s31。

## 遗留收口（2026-12-18）

### s31 vs p4 差异定性（原"除 qoi"结论修正）

全量 objdump 逐 CU 对比（1666 CU）：**1631 条指令流逐字节相同**，35 个 CU 有差异
（qoi 族 8 个 + blit/span/blend/accel/ppa/krgb 族 27 个）；无任何一方独有符号，
差异集助记符并集仅多 `nop`（p4）。

- 形态一（压缩分支对齐）：p4 在 `.L` 标签前多填 `0001`（c.nop）2 字节对齐填充 →
  分支目标整体错位 → 上游 B/C 指令 offset 编码连锁变化（如 s31 `04e61b63 bne …5e` ↔
  p4 `04e61d63 bne …62`），函数尺寸 +4~86 字节。qoi 族 8 个 CU 全属此形态。
- 形态二（芯片地址常量折叠）：`fill_span` 的范围判断 s31 `lui 0xd2000` vs
  p4 `lui 0xafef8`——同一句 `(addr < limit)` 的不同立即数（s31 与 p4 的 PSRAM/外设
  地址窗口不同）。b/c 判断逻辑逐指令同构，仅常量与分支编码不同。
- **无指令选择差异、无 Zbb/Zba 使用差异、无符号差异、无语义差异。** 差异根因是
  编译器按芯片 march 的 2/4 字节指令取舍与 chip-specific 常量折叠。还原源码不
  需要 per-chip 条件；Xtensa（esp32/s3）e2e 已由 esp-emu 帧对拍补证
  （见 `codec-batch1/emu-anim/` 与主会话记录：qoi fmt7 alpha 平面修复 + min byte
  diff = 0）。

`legacy 结论 "p4≡p4_rev_less_v3≡s31（除 qoi）"` 以本节为准。
