# codec 批次1（Phase C）还原验证归档

日期：2026-12-17 · 目标：esp32s31（RV32IMC/ilp32f）· 权威 ref：闭源 `prebuilt/esp32s31` 的 `gsp_codec.c.obj`（此处拷贝为 `prebuilt_gsp_codec.o`）

## 还原产物

`src/codec/gsp_codec.c` + `priv_include/gsp_codec_priv.h`（统一单 TU，24 个 T 符号与 ref 符号集一致）

## 编译命令（复现 mine）

```bash
TOOL=$HOME/.espressif/tools/riscv32-esp-elf/esp-16.1.0_20260609/riscv32-esp-elf/bin
$TOOL/riscv32-esp-elf-gcc -c -O2 -ffunction-sections -fdata-sections -fno-lto \
  -std=gnu2x -mabi=ilp32f -march=rv32imafc_zicsr_zifencei \
  -I. -Ipriv_include src/codec/gsp_codec.c -o gsp_codec_unified.o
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

## 尺寸对照（nm -S，part 折叠）

OK=18 / DIFF=14（全部定性，不再追）：
decode_with_stats -310、scale_software -184、part.0 -58、stats_merge +8、snapshot +6（GCC16 保留
memset 返回值重载）、region_decoder_decode +36、image_cache_decode +40、d2sws +60、extent +10、
workspace_clear -30、prepare -36、reuse +8、reusable_decode -32、reusable_release -4。
均为旧编译器 4 组交错调度 / seqz-or 合并 / memset 省略等形状差，语义等价（差分零行为分歧证实）。

## 本轮修复的 6 处真语义错（均有差分/反汇编证据）

1. `gsp_codec_stats_snapshot`：out==NULL → 返回 src（a0 透传）；src==NULL → 返回 out（非 &lock）；
   成功路径返回 `&s_codec_stats_lock`（`volatile uint64_t`，8B，.sdata）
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
