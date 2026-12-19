# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
#
# SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
#
# s2_golden — golden-vector 实板验证固件（esp32s2）
#
# 向量（golden/*.bin，共 ~0.42MB）以 EMBED_FILES 进入 .rodata；
# 5 个 codec CU + harness_replica + runner 在 main/ 组件里直接编译
#（见 main/CMakeLists.txt —— 被测 TU 用 tests/s2_golden/tools/
#  make_hook_target.py 生成，生成头见该脚本 docstring）。
# golden 分区 ~1MB（partitions.csv），本工程不读分区（rodata 足够），
# 分区表仅作为向量载体的备选路径保留。
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(s2_golden)
