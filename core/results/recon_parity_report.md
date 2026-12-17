# esp-gsp core Phase B2 对拍报告（esp32s31, 2026-12-16）

## 结论：PASS

**还原 config 层（gsp_build_caps / gsp_config_desc / gsp_config）替换闭源归档
同层后，esp-emu（真固件链路 + CO5300 虚拟屏）渲染输出与闭源基线 26/26 帧
逐字节一致**（每帧完整 480×480 RGBA 重建后 sha256 相同）。

## 对拍资产

| 项 | prebuilt 基线 | hybrid（还原替换） |
|---|---|---|
| 固件 | `merged-s31.bin` (1,221,536B) | `merged-s31-hybrid.bin` (1,221,376B, −160B) |
| app bin | `gsp_hello_world.bin` 1,156,000B | 1,155,840B (−160B) |
| 抓帧 | frames_base2/ 26 帧 | frames_hybrid/ 26 帧 |
| 首帧 | base_frame000.png | hybrid_frame000.png（视觉一致） |

−160B 差异 = 还原函数尺寸差（resolve −186B 与 acquire/release/overrides_valid
+4/+8/+14 的净和，容差政策内，见 core/README.md tolerance 表）。

## hybrid 库构成

- `prebuilt/esp32s31/libesp-gsp.a` = MRI 合并 118 成员：
  归档删 3 config CU（`gsp_build_caps.c.obj`/`gsp_config_desc.c.obj`/
  `gsp_config.c.obj`）后 114 成员 + 还原 `libgsp_recon.a` 4 成员。
- ABI 对齐：ilp32f + rv32imafc（flags 0x3 与归档一致）。
- `.sdata.s_platform_lock` 初始字节 `ffff3fb3 00000000`（SPINLOCK_FREE）逐位一致。
- 原始闭源归档备份：`libesp-gsp.a.orig-91d14cc3`（md5 91d14cc3…）。

## 运行验证

- `idf.py build`（IDF v6.2-dev @ 08e0d30a74a, S31 preview target）通过。
- esp-emu v1.3.0 60s 仿真：两版启动日志一致
  （`UI live: 1 scene(s), 360x360`、TE schedule 相同、唯一 E 级
  `gpio_isr 已安装`（hw_init 已知无害告警）两版相同）。
- config 层日志无错误（resolve/acquire/release 无 -6/-11/-15 出现）。

## 对拍方法

esp-emu `--control-tcp` 的 `part display render`（hex 行协议）抓 26 帧，
脏区（首帧全帧 480 行 + 后续 240-261 区 22 行）拼回全帧 RGBA 后
逐字节 sha256 对比。

复现：

```sh
esp-emu --chip esp32s31 --firmware <merged.bin> \
  --cosim-board /tmp/emu-test/s31_board.json --timeout 60s \
  --control-tcp 127.0.0.1:<port>
python3 /tmp/emu-test/grab_frames.py <port> <outdir>
python3 <拼帧对比脚本>
