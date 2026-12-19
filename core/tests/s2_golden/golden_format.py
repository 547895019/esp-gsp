#!/usr/bin/env python3
"""golden-vector 向量格式编码（宿主编码 / 设备解码共用约定）。

二进制布局（全部小端）：

  suite file (golden/<name>.bin):
    magic  b"GV02"
    u32    header_len（向量区起点之前的全部字节，含 blob 表）
    u32    n_vectors
    ...    suite 专属 init/元数据（各套件 encoder 自定，设备 runner 按 suite 解码）
    向量区: n_vectors 条 suite 定义编码

每个套件的向量编码以"字段表"形式在对应 extract_<suite> 函数 docstring 定义。
通用摘要 fnv1a32(data, seed=0x811c9dc5) 与设备端 C 实现一致。
"""
