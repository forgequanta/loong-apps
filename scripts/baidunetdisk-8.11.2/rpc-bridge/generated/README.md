# generated/ — T03 only

本目录只由 T03 的 `tools/gen_api.py` 写入，其他任务只读。

预期产物：

```text
fn_ids.h            名称 -> fn_id / proto_id 常量
callbacks.h         143 个回调 typedef
proxy_exports.c     385 个 browser_engine_* 代理导出
server_dispatch.c   be_dispatch_generated + closure 工厂 + 名称表
```

`build.sh` 会自动编译 `generated/proxy_exports.c` 和
`generated/server_dispatch.c`（也存在 `proxy/export.c`、`server/dispatch.c`
的兼容路径）。生成必须原子写（temp + rename）并加 `flock`，结果可重复
（排序、无时间戳）。

在 T03 生成之前，`./build.sh --check` 和 `--runtime-only` 不依赖本目录。
