# libbrowserengine RPC PoC

这是 `docs/baidunetdisk-8.11.2-libbrowserengine-rpc-bridge.md` 的配套
最小验证程序，用来证明：

```text
x86_64 Zig/LATX 进程
  └── dlopen <APP_DIR>/libbrowserengine.so
  └── browser_engine_global_init + browser_engine_get_param_by_id

              ▲ Unix domain socket
              │

loong64 代理 .so
  └── 由原生 loong64 Electron 里的 koffi 加载
```

当前只实现两个函数：

- `browser_engine_get_version`
- `browser_engine_get_param_by_id`

完整桥接需要覆盖 `api-spec.jsonl` 中的 351 个函数和 132 个 proto
（这是 `core/main.js` + `core/renderer.js` 的范围）。

**注意**：`video_player/main.js` 另外绑定了 34 个函数和 11 个 proto。
完整应用合计 **385 个函数、143 个 proto**。正式实施时 T00 必须把
三处 koffi 定义合并，不能只拿这份 core-only 表。

这个目录只是研究/PoC，不会被 `repack.sh` 使用。

## 构建

需要 `zig`（实测 0.17.1）：

```bash
./build.sh
```

产物：

```text
build/be-server                  x86_64 ELF，通过 LATX 运行
build/libbrowserengine-proxy.so  loong64 共享库，给 koffi 加载
```

## 运行

```bash
# APP_DIR 是实际安装目录，不要写死在代码里
BE_APP_DIR=/path/to/baidunetdisk python3 test.py
```

预期输出类似：

```text
version: 1.3.7.42
param[0]: out=46 value='/tmp/be-poc-home-xxxx/.config/baidunetdisk'
param[2]: out=25 value='/tmp/be-poc-home-xxxx'
param[14]: out=40 value='/tmp/be-poc-home-xxxx/RemoteDownload'
```

`test.py` 会：

1. 用临时 `HOME` 启动 x86_64 server；
2. 等待 Unix socket 出现；
3. 用 loong64 代理 .so 调用真实库；
4. 清理 server 和 socket。

## 关键点

- server 必须是**动态链接**的 x86_64 ELF。用 Zig 静态链接时，
  `global_init` 会崩溃；`zig cc -target x86_64-linux-gnu.2.28` 默认
  动态链接，符合 LATX 的 glibc 2.28 环境。
- 真实 `libbrowserengine.so` 没有 RPATH，gtkmm 依赖靠主程序的
  `RPATH=$ORIGIN` 找到。server 运行时需要：

  ```bash
  LD_LIBRARY_PATH=$BE_APP_DIR/x86_64:$BE_APP_DIR
  ```

  或给 server 加 `-Wl,-rpath,'$ORIGIN'` 并放到 `<APP_DIR>`。
  `server.c` 默认用 `BE_LIB_PATH` 或相对路径，不写死安装目录。
- Zig 的 `loongarch64-linux-gnu` 目标产出的是新世界 ABI
  （`Flags: 0x43`），可以直接被 Loongnix 25 的原生 Electron 加载。
- PoC 实测 200 次调用约 0.078 秒（约 0.4 ms/次），同步调用开销可以
  接受；真正的文件传输仍发生在 x86 server 内。

## 下一步

1. 从合并后的 `api.json` 生成 385 个代理导出函数。
2. 用 libffi closure（或生成的 trampoline）实现 143 种回调。
3. 把 `global_init` / `set_config` / 回调注册纳入协议。
4. 按进程（main / renderer / video / utility）各启动一个 server，
   保持库的单例状态隔离。
5. 测试文件列表、上传下载、同步、播放器、文件对话框和 X11 窗口操作。
