#!/usr/bin/env python3
"""从 opencode 官方 release 二进制里提取内嵌的 Web UI 归档。

Web UI（AppArchive）是平台无关的：`u32le 索引长度 + JSON 索引 + brotli 资源体`。
官方二进制把它原样嵌在可执行文件里，所以可以直接挖出来给 loong64 构建复用。

用法：
    python3 extract-app-archive.py <opencode 二进制> <输出.bin>

例：
    python3 extract-app-archive.py opencode ./app-archive-2.4.2.bin
"""
import json
import re
import struct
import sys

MAGIC = re.compile(rb'\{"[^"\\]{1,160}":\[\d+,\d+\]')


def carve(data: bytes):
    best = None
    for m in MAGIC.finditer(data):
        p = m.start()
        if p < 4:
            continue
        idx_len = struct.unpack_from("<I", data, p - 4)[0]
        if idx_len < 1000 or idx_len > 4_000_000 or p + idx_len > len(data):
            continue
        try:
            index = json.loads(data[p : p + idx_len].decode())
        except Exception:
            continue
        if not isinstance(index, dict) or len(index) < 50:
            continue
        if "index.html" not in index:
            continue
        ok = all(
            isinstance(v, list)
            and len(v) == 2
            and all(isinstance(x, int) for x in v)
            for v in index.values()
        )
        if not ok:
            continue
        body = max(off + size for off, size in index.values())
        if 4 + idx_len + body > len(data) - p:
            continue
        if best is None or len(index) > best[3]:
            best = (p, idx_len, body, len(index))
    return best


def main() -> None:
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, dst = sys.argv[1], sys.argv[2]
    data = open(src, "rb").read()
    found = carve(data)
    if not found:
        sys.exit("没有在二进制里找到 app 归档（可能构建时 --skip-web-ui）")
    p, idx_len, body, entries = found
    start = p - 4
    total = 4 + idx_len + body
    archive = data[start : start + total]
    open(dst, "wb").write(archive)
    print(f"offset={start} entries={entries} size={total/1e6:.2f}MB -> {dst}")


if __name__ == "__main__":
    main()
