# RPC 桥接共享接口（T00 冻结）

> 状态：**已冻结**（T00，2026-12-12）。
> 属于 T00 的文件：`common/*.h`、`common/api.json`、`proxy/*.h`、`server/*.h`、
> `build.sh`、`tests/run_all.sh`、`tests/common.sh`、`tests/replay_server.py`、
> `tools/check_spec.py`、`tools/extract_api.*`、本文件、降级模板。
> 其他任务只读。需要改接口时：先找 T00，改完必须提升
> `BE_PROTOCOL_VERSION`、通知所有并行任务、各自重跑 suite。

---

## 1. 目录与文件所有权

| 路径 | Owner | 规则 |
| --- | --- | --- |
| `common/protocol.h`、`common/values.h`、`common/api.json` | T00 | 冻结；只读 |
| `proxy/runtime.h`、`callbacks.h`、`special.h`、`adapters.h` | T00 | 冻结；只读 |
| `server/runtime.h`、`callbacks.h`、`special.h`、`adapters.h` | T00 | 冻结；只读 |
| `proxy/runtime.c`、`rpc_client.c`、`reader.c`、`values.c` | T01 | |
| `server/main.c`、`rpc_server.c`、`library.c`、`values.c` | T02 | |
| `tools/gen_api.py`、`tools/check_symbols.py`、`generated/*` | T03 | 生成器唯一写入者 |
| `proxy/callbacks.c`、`server/callbacks.c`、`server/ffi_closure.c` | T04 | |
| `proxy/spawn.c`、`proxy/lifecycle.c` | T05 | |
| `proxy/adapters.c`、`server/adapters.c` | T06 | FreeStr/数组/void*/inout |
| `native-addons/*`、`tests/unit/native_addons/*` | T07 | 其他人不碰 |
| `groups/g1_auth.c` … `g7_misc.c` | G1…G7 | 每个组一个文件 |
| `tests/unit/<suite>/*` | 对应任务 | suite 名见 2.6.6 |
| `tests/groups/gX/*` | 对应组 | |
| `tests/mock/mock_<taskid>_*.c` | 对应任务 | 文件名带任务号 |
| `tests/cases/<task-id>/*` | 对应任务 | 目录唯一 |
| `tests/cases/T18/*`、`tests/rpc_equivalence/*`、`tools/rpcprobe/*` | T18 | |
| `tests/integration/*`、`e2e/*` | T20/T21 | 需要 GUI 锁 |
| `tests/perf/*` | T23 | |
| `packaging/*` | T22 | |
| `docs/rpc-bridge/notes/<task>.md` | 各任务 | 每任务一个文件 |
| `docs/rpc-bridge/degradations/<task>.md` | 各任务 | 有降级才建 |
| `docs/rpc-bridge/DEGRADATIONS.md` | T24 | 只有 T24 写 |
| `build.sh`、`tests/run_all.sh`、`tests/common.sh`、`tests/replay_server.py` | T00 | 冻结；只读 |
| `build/`、`native-addons/build/` | 各任务自己的子目录 | 已被 `.gitignore` 忽略 |

**禁止所有 subagent 共用默认 `build/`。** 用
`./build.sh --task Txx --out build/Txx`（或 `--group gX --out build/GX`）。

---

## 2. API 表（`common/api.json`）

### 2.1 规模与来源

| 来源 | func | proto |
| --- | ---: | ---: |
| `core/main.js` | 351 | 132 |
| `core/renderer.js` | 351 | 131 |
| `core/pathLoaderProcess.js` | 1（重复定义 3 次，去重） | 0 |
| `video_player/main.js` | 344 | 132 |
| **并集（去重）** | **385** | **143** |

- core 并集 351/132，video-only **+34 函数 / +11 proto**。
- 141 个 proto 被函数引用；2 个只定义未被函数引用：
  `browserEngineBackupDirStateCallback`、`sestonDragCallback`（视频/长尾预留）。
- 基线交叉校验：`scripts/baidunetdisk-8.11.2/rpc-poc/api-spec.jsonl`
  的 351/132 与本表逐条 ABI 一致（`meta.baseline.matched=true`）。

### 2.2 提取方式（可复现）

```bash
# 已解包的 asar 目录
tools/extract_api.sh --core DIR --video DIR

# 从 app 的 resources 目录自动解包
BE_APP_DIR=/path/to/app tools/extract_api.sh --resources "$BE_APP_DIR/resources"

# 只验证已提交的 api.json 能否逐字节重现
tools/extract_api.sh --core DIR --video DIR --check
```

实现方式不是文本 grep，而是 **运行时 mock koffi**：在 Node 里用
`Module._load` 钩子替换 `koffi`，执行真实 bundle，记录
`load().func()/proto()/inout()/pointer()/disposable()`。
`core/renderer.js` 的入口需要完整 DOM/应用，因此只把 webpack 的入口 id
替换为 API 定义模块 id（本次为 `928302`）后再执行；仍是真实模块代码，
不是手写。

`video_player` 无法启动时脚本会**失败并列出已尝试方式和缺口**，不会
用解析文本补齐、更不会手写条目。

### 2.3 schema

```json
{
  "meta": {
    "app": "baidunetdisk", "version": "8.11.2", "electron": "22.3.27",
    "generated_by": "tools/extract_api.js", "schema": 1, "protocol_version": 1,
    "sources": { "<bundle>": {"funcs": N, "protos": N, "mode": "..."} },
    "capture_notes": [...], "notes": [...],
    "reserved_fn_id_mask": "0xF0000000",
    "api_counts": {"funcs": 385, "protos": 143},
    "baseline": {"name": "api-spec.jsonl", "funcs": 351, "protos": 132, "matched": true}
  },
  "protos": [
    {"proto_id": 123, "name": "...", "ret": <value-desc>, "args": [<arg-desc>]}
  ],
  "funcs": [
    {"fn_id": 456, "name": "...", "ret": <value-desc>, "args": [<arg-desc>],
     "inout": [1], "callback_proto": 789, "callbacks": [...],
     "returns_free_str": false}
  ]
}
```

`<value-desc>`（返回）：

| kind | 含义 |
| --- | --- |
| `{"kind":"void"}` | 无返回值 |
| `{"kind":"value","type":"i32|u32|i64|u64|bool|f32|f64|string","raw":"..."}` | 标量/字符串 |
| `{"kind":"inout","type":"string"}` | 回调唯一特例：`browserEnginePlayerBufCallback` |
| `{"kind":"free_str","raw":"FreeStr<string>"}` | 库分配、koffi 负责 free |

`<arg-desc>`（参数）：

| kind | 含义 |
| --- | --- |
| `{"kind":"value","type":...,"raw":...}` | 普通标量/字符串 |
| `{"kind":"inout","type":"i64","raw":"inout(int64*)"}` | 请求带初值，响应回填 |
| `{"kind":"callback","proto":<id>,"proto_name":"..."}` | 回调函数指针 |
| `{"kind":"string_array","count_arg":2}` | `pointer("str")`；`count_arg` 是长度参数下标 |
| `{"kind":"ptr","raw":"void *"}` | `void*`，统一传 0 |

`callback_proto` 仅当函数**恰好一个**回调参数时等于该 proto id，否则
`null`；T03 必须读 `args[]`/`callbacks[]`，不要依赖这个便利字段。

### 2.4 id 规则

- `fn_id = FNV-1a32(name)`；`proto_id = FNV-1a32(name)`。
- 冲突时对 `name + "#2"`、`name + "#3"` … 再哈希（确定性，按 name
  排序后分配）。
- 结果若落在保留段 `0xF0000000..0xFFFFFFFF`，翻转 bit28。
- 生成器/校验器都实现了同一算法；`tools/check_spec.py` 会重算并比对。
- 协议头里 `fn_id` 是 u32；回调 token 是 **u64**，低 32 位放在头
  `fn_id` 字段，完整 u64 在 payload 里（见 §4.4）。

### 2.5 同名不同签名

提取器对每个函数/ proto 做 ABI 归一化比较。**参数类型、数量或返回
ABI 不一致 → 直接失败**，不生成 api.json。

本次唯一发现：
`browser_engine_get_param_by_id` 在 `core/main.js` 声明返回
`FreeStr`，在 `core/pathLoaderProcess.js` 声明返回普通 `string`。
二者 C ABI 完全相同（`char *`），差异只在“谁负责 free”。处理：
**采用 FreeStr**（更安全，避免真实库 malloc 的指针泄漏），并在
`meta.notes` 中显式记录。`check_spec` 把这种差异视为同 ABI，不计冲突。
这是 EOL 决策，不是静默覆盖。

---

## 3. 协议（`common/protocol.h`）

### 3.1 传输

- Unix domain socket，`SOCK_STREAM`，每进程一个 `be-server`。
- 每条消息 = **28 字节固定头** + `payload_len` 字节。短读是常态，必须
  `read_full`/`write_full`。
- 小端。`be_msg_header` 用 `#pragma pack(1)`，`_Static_assert` 大小 28。
- `payload_len <= 16 MiB`（`BE_MAX_MESSAGE`）。超过 → `BE_ERR_MSG_TOO_LARGE`。
- socket 权限 0600；server 用 `SO_PEERCRED` 校验 uid；server 设
  `PR_SET_PDEATHSIG`，客户端 EOF 时退出（T02/T05 实现）。

> 任务书/设计文档写“24 字节头”是算术笔误：4+2+2+4+8+4+4=28。
> 以本头文件为准。

```
offset size field
0      4    magic       0x42454E31 "BEN1"
4      2    version     BE_PROTOCOL_VERSION (=1)
6      2    type        1 REQUEST, 2 RESPONSE, 3 CALLBACK,
                        4 CALLBACK_RESULT, 5 ERROR
8      4    flags       BE_FLAG_*
12     8    request_id  代理分配；RESPONSE 原样返回
20     4    fn_id       函数 id，或回调 token 低 32 位
24     4    payload_len 后续字节数
```

### 3.2 消息 payload

| 消息 | payload |
| --- | --- |
| `REQUEST` | `u32 argc` + `argc` 个 value（按参数顺序；回调参数是 `u64` token；inout 携带初值） |
| `RESPONSE` | `i32 status` + 返回值 value（void 用 `BE_VAL_VOID`）+ 每个 inout 的更新 value（按参数顺序） |
| `CALLBACK` | `u64 token` + `u32 proto_id` + `u32 argc` + `argc` 个 value |
| `CALLBACK_RESULT` | `u64 token` + `i32 status` + 一个结果 value（无结果用 `BE_VAL_VOID`） |
| `ERROR` | `i32 status` + UTF-8 detail（长度由 header 决定，无 NUL） |

### 3.3 flags

| flag | 含义 |
| --- | --- |
| `BE_FLAG_MORE` | 预留分片 |
| `BE_FLAG_NO_REPLY` | fire-and-forget |
| `BE_FLAG_VERSION_MISMATCH` | **仅警告**，不中断 |
| `BE_FLAG_TRACE` | 对端希望带 trace 关联 |
| `BE_FLAG_CALLBACK_RESULT_WANTED` | CALLBACK 需要结果 |
| `BE_FLAG_REPLAY` | fixture/replay server 流量 |

### 3.4 保留 fn_id

`0xF0000000..0xFFFFFFFF` 保留给控制操作；真实 FNV id 永不落入该段。

| id | 名称 | payload |
| --- | --- | --- |
| `0xF0000001` | `BE_FN_ID_HANDSHAKE` | 见 protocol.h 注释；响应含库版本、pid |
| `0xF0000002` | `BE_FN_ID_PING` | 空；响应 `i32 status` |
| `0xF0000003` | `BE_FN_ID_CALLBACK_RELEASE` | `u64 token` |

### 3.5 错误码与版本

- `status` 是 `i32`：0 成功；负数 `BE_ERR_*` 是桥/传输错误；
  **真实库的 uint32 返回码是数据**，放在返回值 value 里原样传输，
  不映射成 status。
- 生成的 proxy stub 在桥不可用时，若函数返回 `uint32`，返回
  `BE_BROWSER_ERROR_*`（`0x42xxxxxx` 段），绝不返回野指针/崩溃。
- 版本语义：
  - magic/type 非法，或 `version > BE_PROTOCOL_VERSION_MAX` →
    `ERROR(BE_ERR_VERSION)` 后关闭；
  - `version != BE_PROTOCOL_VERSION` 但不超过 max → 设置
    `BE_FLAG_VERSION_MISMATCH`，日志警告，**继续服务**；
  - `browser_engine_get_version()` 与 `meta` 记录的期望值不同时同样只
    警告，不崩。
- `core/protocol.h` 的 `be_header_validate()` 只做无 I/O 校验。

---

## 4. 值编码（`common/values.h`）

### 4.1 值类型

```c
BE_VAL_VOID, BE_VAL_I32, BE_VAL_U32, BE_VAL_I64, BE_VAL_U64,
BE_VAL_BOOL, BE_VAL_F32, BE_VAL_F64, BE_VAL_STRING, BE_VAL_BYTES,
BE_VAL_PTR, BE_VAL_STRING_ARRAY, BE_VAL_FREE_STR
```

`be_value` 是 tag + flags + `len/count` + union。短字符串/bytes 用
`ptr+len`，**不假设 NUL 结尾**；`bool` 用 1 字节 0/1；`f32/f64` 是
IEEE-754。

### 4.2 线格式

每个 value 固定 12 字节前缀：

```
u8 kind, u8 flags, u16 reserved(=0), u32 count, u32 len
```

后面按 kind 追加 payload（见 `common/values.h` 顶部注释）。
`string_array`：`count * (u32 len + bytes)`。

### 4.3 inout

- 参数 kind ∈ {`i32`,`u32`,`i64`,`bool`,`f64`} 的指针。
- 请求：写初值；响应：按参数顺序写回更新值。
- `be_value` 用 `BE_VAL_F_INOUT` 标记；`api.json` 的 `inout` 数组是
  参数下标，`check_spec` 会校验其与 args 一致。
- 生成代码负责把解码值写回调用方的 `int32_t*`/`int64_t*`/…。

### 4.4 所有权

| 场景 | 规则 |
| --- | --- |
| 写入 writer | **借用**，不转移所有权 |
| `be_client_call` 解码 | 字符串/数组 malloc，置 `BE_VAL_F_OWNED`；用 `be_value_release()` 释放 |
| `BE_VAL_FREE_STR` 返回 | 代理把 malloc 指针直接交给 koffi FreeStr，之后由客户端 libc `free` |
| 普通 `string` 返回 | 代理用线程局部缓存（`be_adapter_string`），不能 free |
| server 解码 | 用 `be_reader_value_ex(..., arena)`，字符串 NUL 化；请求结束销毁 arena |
| 库返回的 FreeStr | server 先写 bytes 再在 x86 进程 `free()`（`be_server_take_free_str`） |
| 普通 string 返回 | server **不 free** |

### 4.5 `void *`

真实 API 只有 3 处 `void*` 参数，JS 全部传 null。代理一律编码为
`BE_VAL_PTR(NULL)`；server 传 `NULL`。调试开关
`be_adapter_set_allow_void_ptr(1)` 仅用于适配器测试。

---

## 5. 回调 token 生命周期（`proxy/callbacks.h` / `server/callbacks.h`）

1. koffi 把 JS 回调注册成函数指针，生成的 proxy wrapper 调用
   `be_callbacks_register(fn, proto_id, &token)`。
2. 同一 `(fn, proto_id)` 复用 token；token 是 **u64**，非 0。
3. wrapper 把 token 作为 `BE_VAL_U64` 放进 REQUEST。
4. server 用 `be_callbacks_token_to_fn(token, proto_id, &fn)` 创建/复用
   libffi closure（T04/T03），得到真实 C 函数指针。
5. 库从任意线程调用闭包 → 闭包把 C 参数转成 value，调用
   `be_callbacks_send(token, proto_id, args, argc, want_result, &result)`。
6. server 发 CALLBACK。proxy reader thread 调
   `be_callbacks_handle_message()`，按 token 找到原函数指针，调用
   `be_generated_callback_invoke(proto_id, fn, reader, writer, user)`。
7. 只有 `browserEnginePlayerBufCallback` 返回 string：invoker 写结果，
   `handle_message` 返回 `BE_CALLBACK_REPLY`，reader 发
   `CALLBACK_RESULT`；server 的等待方收到后把字符串交给闭包返回。
8. `be_callbacks_unregister(token)` 在 JS 放弃回调/进程退出时调用。
   token 不复用；server 可保留闭包到退出，或用
   `BE_FN_ID_CALLBACK_RELEASE` 释放。

线程策略（T04 必须实测后选择）：
`BE_CB_THREAD_INLINE`（reader 线程直接调 JS）/ `BE_CB_THREAD_MAIN`
（排队到 `be_callbacks_pump_main()`）。
重入策略：`BE_REENTRANCY_ALLOW|ERROR|QUEUE`，默认必须显式设置，不能
靠“碰巧不死锁”。

**头字段只有 u32 fn_id**：CALLBACK 头里的 `fn_id` 放 token 低 32 位，
完整 token 在 payload。不要把 u64 token 塞进头。

---

## 6. 特殊函数注册（`proxy/special.h` / `server/special.h`）

**实现归属**（避免重复符号）：

- proxy 注册表由 **T01** 在 `proxy/runtime.c` 实现；
- server 注册表由 **T02** 在 `server/library.c` 实现；
- T06 和 G1..G7 **只调用** `be_register_special()`，不实现注册表；
- 这样 `--task T01` / `--task T02` 的基线条目就包含注册表，不会链接失败。

- 用构造函数注册，**没有中央可写表**，并行任务不冲突：

```c
static int g2_fetch_file_list(be_value *args, uint32_t argc,
                              be_value *ret, void *user) {
#ifdef BE_PROXY
    /* 代理侧：改写参数 / 直接返回 mock */
#else
    /* server 侧：调用真实库或其它 API */
#endif
    return 0;
}
BE_REGISTER_SPECIAL("browser_engine_fetch_file_list", g2_fetch_file_list);
```

- 同一 `groups/gX_*.c` 同时编进 proxy 和 server，用 `-DBE_PROXY` /
  `-DBE_SERVER` 区分。
- 查找顺序（server）：`be_lib_call` → `be_special_try_call` →
  `be_dispatch_generated` → dlsym 的真实符号。
- 重复注册同一 name 且 handler 不同 → `BE_ERR_DUPLICATE`；完全相同
  视为幂等。
- 返回值：0 成功（ret 已填），负数失败；`be_special_try_call` 返回 1
  表示已处理、0 表示未注册。

---

### 6.1 Wave-1 弱符号（保证独立构建）

Wave 1 的 T01/T02 必须先能单独构建、单独测试，不能因为 T03/T04/T06
还没完成就链接失败。约定：

| 侧 | 弱符号（weak fallback） | 强实现 |
| --- | --- | --- |
| proxy | `be_callbacks_handle_message`、`be_callbacks_mark_reader_thread`、`be_callbacks_on_reader_thread`、`be_callbacks_reentrancy_policy` | T04 |
| proxy | `be_generated_callback_invoke` | T03 |
| proxy | `be_client_lifecycle_ensure`、`be_client_lifecycle_shutdown` | T05 |
| server | `be_dispatch_generated`、`be_generated_fn_name`、`be_generated_proto_name` | T03 |
| server | `be_callbacks_send`、`be_callbacks_token_to_fn`、`be_generated_make_closure` | T04/T03 |

- 弱符号放在 T01 的 `proxy/runtime.c` / T02 的 `server/library.c`（都在
  `--runtime-only` 基线里），返回安全错误码（`BE_ERR_UNKNOWN_FN` /
  `BE_ERR_CALLBACK` / 0），**绝不 abort**。
- 全量构建时强符号覆盖弱符号；`--full` 必须用 `nm` 确认没有被弱符号
  抢占（T20 复核）。
- 特殊注册表不是弱符号：它由 T01/T02 直接实现（见 §6）。

## 7. 生成的代码契约（T03）

T03 必须提供（声明已在冻结头里）：

| 符号 | 位置 | 用途 |
| --- | --- | --- |
| `be_dispatch_generated(fn_id,args,argc,ret)` | `generated/server_dispatch.c` | server 真实调用 |
| `be_generated_fn_name(fn_id)` | 同上 | trace |
| `be_generated_proto_name(proto_id)` | 同上 | trace |
| `be_generated_make_closure(token,proto_id,user,&fn)` | 同上 | libffi closure |
| `be_generated_callback_invoke(proto_id,fn,r,w,user)` | `generated/proxy_exports.c` 或 `generated/callbacks.c` | proxy 回调分发 |
| 385 个 `browser_engine_*` 导出 | `generated/proxy_exports.c` | koffi 绑定 |

- 生成器只读 `common/api.json`；不手改生成文件。
- 原子写（temp + rename）+ `flock`。
- 未实现/未知函数返回 `BE_BROWSER_ERROR_*`（u32 返回）或
  `BE_ERR_UNKNOWN_FN`（其他返回），不能崩。
- proxy 导出符号至少 385；建议同时导出库里的 421 个
  `browser_engine_*` 符号（`check_symbols.py` 负责）。
- `build.sh` 会编译 `generated/proxy_exports.c`、`proxy/export.c`、
  `generated/server_dispatch.c`、`server/dispatch.c`（存在哪个用哪个）。

---

## 8. Trace（T18 消费）

- 由 `BE_TRACE=1` 或 `BE_TRACE_FILE=/path` 开启；默认关闭。
- 输出 **JSONL**，一行一个对象，不换行转义。
- 四层：`proxy-wire`、`proxy-c`、`server-wire`、`server-c`。
- 线层一行：

```json
{"ts_us":1,"layer":"proxy-wire","dir":"tx","msg":"REQUEST",
 "request_id":1,"fn_id":123,"token":0,"payload_len":42,"flags":0}
```

- C 层一行：

```json
{"ts_us":2,"layer":"proxy-c","dir":"tx","request_id":1,"fn_id":123,
 "fn":"browser_engine_x","args":[{"kind":"u32","v":1}],
 "ret":{"kind":"u32","v":0},"status":0}
```

- value 的 JSON 形式：`{"kind":"i32","v":1}`、
  `{"kind":"string","len":3,"v":"abc"}`、
  `{"kind":"bytes","len":N,"sha256":"..."}`（大 buffer 只哈希）、
  `{"kind":"ptr","v":"0x0"}`、`{"kind":"void"}`。
- server-c 额外允许 `"symbol"`、`"lib_status"`。
- 关联键：`request_id` + `fn_id`；回调再加 `token`。
- T18 只读 trace，不改 proxy/server 代码。

---

## 9. 路径发现与环境变量（禁止硬编码安装目录）

| 变量 | 用途 | 优先级 |
| --- | --- | --- |
| `BE_APP_DIR` | 应用根目录 | 最高 |
| `BE_SERVER_PATH` | `be-server` 完整路径 | 最高 |
| `BE_LIB_PATH` | 真实 x86 库完整路径 | 最高 |
| `BE_X86_LIB_DIR` | x86 依赖目录 | 最高 |
| `BE_SOCKET_DIR` | socket 目录 | 最高 |
| `BE_CLIENT_CMDLINE` | 客户端 cmdline（`exe|arg...`） | 最高 |
| `BE_TRACE` / `BE_TRACE_FILE` | trace 开关/文件 | — |

推导顺序：显式 env > `dladdr`/`dirname` > cwd（仅测试）。
socket 必须放在 `XDG_RUNTIME_DIR`/`BE_SOCKET_DIR`，名字含 pid+随机，
长度 < 108；权限 0600。禁止 `/tmp/be-proxy.sock` 之类固定路径。
RPATH 只用 `$ORIGIN`、`$ORIGIN/x86_64`。

---

## 10. 构建与测试

### 10.1 build.sh

```bash
./build.sh --check                         # T00
./build.sh --runtime-only --out build/T01  # T01/T02
./build.sh --codegen-only --out build/T03  # T03
./build.sh --task T04 --out build/T04      # T04/T05/T06
./build.sh --group g1 --out build/G1       # G1..G7
./build.sh --full --out build/integration  # T20/T24
```

- proxy：`zig cc -target loongarch64-linux-gnu -shared -fPIC -DBE_PROXY`
- server：`zig cc -target x86_64-linux-gnu.2.28 -DBE_SERVER -no-pie`，
  **永远动态链接**，RPATH `$ORIGIN`/`$ORIGIN/x86_64`。
- 构建后自动拒绝 static 的 `be-server`。
- `--check` 校验 api.json、每个公共头（两个 target）、无硬编码路径、
  `bash -n`。

> zig 0.17.1 的 `zig cc -fsyntax-only` 有 bug（会 rename 不存在的 .o）。
> `--check` 和 `test_headers.sh` 会探测，失败时退回 `-c -o`（只编译不
> 链接），覆盖同样的声明检查。

### 10.2 tests

```bash
./tests/run_all.sh --suite interface
./tests/run_all.sh --suite proxy_runtime
./tests/run_all.sh --list
# --all 仅 T24：BE_TASK=T24 或 BE_ALLOW_ALL=1
```

- 递归发现 `tests/**/test_*.py|sh`；`--suite NAME` 只跑任意名为 NAME
  的目录下的测试。
- 每个测试有唯一 `BE_TEST_TMP`/`HOME`/`XDG_RUNTIME_DIR`/`BE_TEST_SOCK`
  和超时（默认 120s）。退出码 77 = SKIP。
- `integration`/`e2e`/`perf` 不进入 `--all`；需要显式 `--suite`、
  `DISPLAY`（或 `BE_ALLOW_NO_DISPLAY=1`）和 `flock` GUI 锁。
- 禁止 `pkill -f`/`killall`；只能杀自己 `be_track_pid` 的 PID。
- `tests/replay_server.py` 是按 fn_id 返回 fixture 的假 server，可在
  RESPONSE 前发 CALLBACK，供 T10–T16 离线使用。

---

## 11. Subagent 启动检查

- [ ] 已读任务书和本文件；
- [ ] `export BE_TASK=Txx`；
- [ ] 输出到 `build/Txx`（或 `build/Gx`），不共用 `build/`；
- [ ] 只改自己任务的文件；不改共享头/生成文件/别人的测试；
- [ ] 单测不依赖未完成的任务：用 fake server / mock lib / fixture；
- [ ] 临时目录/socket 唯一，退出清理，无孤儿进程；
- [ ] 运行 `./build.sh --<mode> --out build/<own>` 和
      `./tests/run_all.sh --suite <own>`；
- [ ] 写 `docs/rpc-bridge/notes/<task>.md`（做了什么/命令/结果/降级/人工项）；
- [ ] 有降级 → 复制 `docs/rpc-bridge/degradations/TEMPLATE.md`；
- [ ] 不执行 git 操作（单 worktree 模式由主代理统一提交）。

---

## 12. T00 决策与偏差记录

1. **28 字节头**（不是文档里的 24）。
2. **`browser_engine_get_param_by_id` 的 FreeStr/string 差异**：同 ABI，
   采用 FreeStr，记录在 `api.json.meta.notes`；不视为签名冲突。
3. **renderer 抓取方式**：完整入口需要 DOM/应用，改为 webpack 入口 id
   重写到 API 定义模块 `928302`，仍是运行时 mock koffi，不是文本解析。
4. **`video_player` 抓取**：直接运行成功（344/132），无需 `--video-path`。
5. **zig `-fsyntax-only` 回退**：见 §10.1。
6. **2 个 proto 只定义未被引用**：保留在 143 个里（T17/T18 需要）。
7. **fn_id 冲突后缀**：用 `name#N` 重哈希，保持 u32 数值稳定。
8. **回调 token u64 / 头 fn_id u32**：完整 token 在 payload。
9. **普通 string 返回值**：线程局部缓存，不能 free；FreeStr 必须由
   koffi free。这是 T06 的重点测试项。
10. **`void*` 一律 0**：跨进程不传地址；T06 提供调试开关。
