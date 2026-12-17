# codec 批次1 esp-emu 端到端对拍报告（esp32s31，2026-12-17）

## 结论：PASS（行为等价）

还原 gsp_codec.c（单 TU，24 T 符号）替换闭源归档同层后，esp-emu（真 ROM/bootloader +
CO5300 QSPI 480×480 虚拟屏 + CST9220 触摸）渲染输出与闭源基线**掩码 26/26 帧逐字节一致**。

## 对拍资产

| 项 | prebuilt 基线 | codec hybrid |
|---|---|---|---|
| 固件 | /tmp/s31_hello/build/merged-s31.bin（config 层对拍用基线，未替换 codec） | hello_world/build/merged-s31.bin |
| sha256 | 2fb51462…1370ea | 8423867d…e9e115 |
| 抓帧 | frames_base_ctrl/ 26 帧、frames_base_ctrl2/（自比对照） | frames_codec/ 26 帧 |
| 首帧 | frame_000：全帧 480 行 | 同 |

帧格式：`part display render` hex 行协议 → 4×u16（first_row,row_count,w,h）+ RGBA 行。
首帧全帧 480 行，后续帧脏区 rows[240..261] 22 行（进度条带）。

## 对拍结果

| 比对 | 结果 |
|---|---|
| hybrid vs 基线（逐字节） | 21/26 |
| 基线 vs 基线（对照，同固件跑两次） | 21/26，**同 5 帧（14/15/16/17/23）、同字节量、同 rows[240..261]** |
| 掩码进度条带（rows 240–261）后 hybrid vs 基线 | **26/26** |

**更强判据（帧集合包含）**：hybrid 的 26 帧中 25 帧能在基线两次运行共 52 帧里找到逐字节相同的
对应帧；**1 帧（index 22）在基线池中无逐字节相同帧**——与其最近基线帧差 254 字节，
位于 rows 240–261 / cols 176–185（10 列宽窄条），像素为进度条滑块边缘的亚像素抗锯齿渐变
（`be84ff63…` vs `ba84ff5a…`）。定性：两次基线运行（52 帧）未采到该精确相位；差异位置、
宽度、形态与基线自比的窄条差异（帧 14/16/17，~1.1K 字节 / 21 列）同类。

## 定性（含判据强度说明）

- 所有差异 100% 落在 rows 240–261（进度条 y 带），**图像区（codec 负责区域）零差异**。
- 5 帧逐字节差异 + 1 帧集合外差异均为进度条相位抖动（250ms 步进 vs 500ms 抓帧混叠）。
- **判据强度**：掩码 26/26 证明的是"进度条带之外完全一致"；帧集合包含判据下 25/26 可严格
  证明为抖动，剩余 1 帧依赖形态定性（位置/宽度/抗锯齿形态与已证抖动帧同类），非严格证明。
  hello_world 仅含一张静态场景图 + 进度条，codec 路径在 emu 层只覆盖静态图解码一次；
  codec 全函数集的行为等价由 Unicorn 差分（12,213 次）承担，emu 对拍为端到端兜底。

## 第二轮：CMake 正式接入路径（2026-12-17，CONFIG_ESP_GSP_RECON_CORE）

还原源码改为由 `esp-gsp/CMakeLists.txt` 在组件内编译（`CONFIG_ESP_GSP_RECON_CORE=y`，不再经
/tmp hybrid 链接行）；固件 `merged-s31-reconcore.bin`（IDF 默认 -Og，sha 51603ac3…）。

| 判据 | 结果 |
|---|---|
| 对基线逐字节 | **24/26**（帧 24/25 差异，均 rows[240..261] 进度条带） |
| 掩码进度条带 | **26/26** |
| 帧集合包含（每帧在基线两次运行 52 帧中有逐字节相同帧） | **26/26，零 odd 帧** |
| 对上一轮 hybrid 链接版 | 掩码 26/26（两条接入路径图像区一致） |

本轮严格判据全部通过，不再依赖形态定性。同时验证 esp32c3（单核）构建链接通过——锁 API 改为
IDF `portENTER_CRITICAL/portEXIT_CRITICAL` 后按核数自动展开（s31→Timeout/MultiCore，
c3→无参 vPortEnterCritical），与 ref 两种归档形态一致。

顺带修复还原真错：`gsp_codec_decode_region_resume` default 分支原用 `printf`（ref 对象无此
U 符号），实际为 `esp_log(2, tag, "W (%lu) %s: No region decoder for codec: codec=%u
resource_id=%u\n", ts, tag, codec, img->id)`。
