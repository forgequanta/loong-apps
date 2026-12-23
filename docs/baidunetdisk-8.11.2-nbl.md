# 百度网盘 8.11.2（loong64）：NBL 同进程方案实现

本文记录用龙芯 NBL 替代 RPC 进程桥的实现。研究过程与 SDK 排障见
`docs/baidunetdisk-8.11.2-nbl-research.md`。

> 当前为**开发验证版**（`+nbl-dev1`）：NBL 0.8.53 是 Loongnix 20 试用 SDK，
> 本地适配脚本会为 Loongnix 25 修改其副本（需修改二进制的开发期使用）。
> 该包**不用于发布**；等 NBL 正式版上线、许可允许后再替换 `nbl/` 中的二进制。

## 1. 实现结构

```text
scripts/baidunetdisk-8.11.2/nbl-bridge/
  build.sh                     编译 libbrowserengine.so + 生成 dev NBL 运行时
  runtime/nbl_runtime.{h,c}    nbl_load / dlopen / dlsym / 回调注册
  tools/gen_shim.py            从 common/api.json 生成 385 个 wrapper
  generated/nbl_shim.c         生成结果（确定性）
  compat/                      dev 兼容 shim 源码
  tools/prepare_dev_sdk.py     本地准备 Loongnix25 可用的 NBL 0.8.53 副本
  packaging/repack-nbl.sh      组装 stage / 本地 dev .deb
  tests/smoke.sh               Xvfb 冒烟验证
```

运行时布局：

```text
<APP_DIR>/
  baidunetdisk                  loong64 Electron 22.3.27
  libbrowserengine.so           NBL shim（385 导出）
  libbrowserengine-x86_64.so    原始闭源引擎
  libresolv.so.2                app 本地 resolver shim（含 GLIBC_2.36）
  libresolv_real.so.2           系统 libresolv 的 SONAME 改名副本
  nbl/
    libnbl.so / libbox64-shared.so / libnbl_compat.so / ld.so.1
    LICENSE / THIRD-PARTY-NOTICES.txt / version
  resources/app.asar            T07 重打包（零 JS 改动）
  resources/core.asar           原样（仅 title patch）
  resources/video_player.asar   原样
```

调用链：

```text
Koffi → libbrowserengine.so 的生成 wrapper
  → nbl->dlsym_with_signature(name, sig) 得到 LoongArch stub
  → 同一进程内 box64 翻译执行 x86 库
```

没有 `be-server`、Unix socket、协议编解码、回调 token/closure、spawn/重连、
`uv_async` 回调泵或 FreeStr 所有权复制表。

## 2. 生成器要点

- 385 函数按 `fn_id` 排序生成，143 个回调 proto 按 `proto_id` 生成签名表。
- NBL 类型映射：`void→v, bool→B, i32→i, u32→I, i64→l, u64→L,
  f32→f, f64→d, string/FreeStr/指针/回调/inout→p`；无参函数参数部分为 `v`。
- 每个函数懒解析一次 `dlsym_with_signature` 并缓存 stub；失败返回安全空值。
- 回调参数非 NULL 时按 proto id 调用 `nbl_rt_register_cb()` →
  `register_hostfunc(ptr, unique_name, callback_sig)`，然后把原指针直接传给
  x86 库；同指针同签名重复调用直接复用。
- `browser_engine_free` 直接转发到 x86 库：Koffi 的
  `disposable("FreeStr", "string", browser_engine_free)` 释放的是同一个 guest
  分配，无需转换指针。

## 3. 构建与测试

```sh
cd scripts/baidunetdisk-8.11.2/nbl-bridge
# 需要官方 NBL 0.8.53 解压目录（默认 /tmp/opencode/nbl/nbl-0.8.53）
./build.sh
bash packaging/repack-nbl.sh --stage build/stage --out build/deb --version +nbl-dev1
bash tests/smoke.sh build/stage/opt/baidunetdisk
```

本次实测结果：

- `build/nbl/libbrowserengine.so`：LoongArch ABI 0x43，导出 385 个
  `browser_engine_*`。
- 直接加载真实引擎：`browser_engine_get_version()` = `1.3.7.42`；
  `get_param_by_id(0)` 返回 `~/.config/baidunetdisk`；
  1000 次 FreeStr/free 无崩溃。
- 打包：`build/deb/baidunetdisk_8.11.2+nbl-dev1_loong64.deb`（约 216 MiB），
  14 项校验全通过，无 `be-server`。
- 包内 stage 在 Xvfb 下运行：
  - 出现 905×547 “百度网盘”窗口；
  - 日志 `browser engine version: 1.3.7.42`；
  - `global_init` 两个回调及后续回调成功注册；
  - 生成 `~/.config/baidunetdisk/AppData/at_trche` 等 DB 副作用；
  - 无 `be-server` 进程、无 Unix socket；
  - 所有 Electron 进程均为 LoongArch，x86 引擎在同一进程地址空间内。

## 4. 开发期权宜说明

1. `prepare_dev_sdk.py` 对本地 SDK 副本做：
   - `.gnu.version_r` 旧版本节点 → `GLIBC_2.36`、`RPATH $ORIGIN`、`ld.so.1`；
   - `libnbl_compat.so` 补 `__xstat64` 等 6 个旧符号；
   - app 本地 `libresolv.so.2` 补 `__dn_expand`/`__res_nquery`（避免 box64
     built-in wrapped libresolv 与模拟 libgio 符号缺口）。
   - **`my_exit/my__exit` park（默认）**：用真实自动登录 HOME 复现确认，库的
     `ExitManager` 线程会在启动后约 13–18 s 调 x86 `exit()`；box64 0.8.53 的
     `my_exit` 清理与其它翻译线程竞争导致 SIGSEGV（core 栈：`my_exit` +
     `la64_next`）。park 该线程可保持应用稳定；`--no-park-exit` 可复现崩溃。
   - **默认 `BOX64_DYNAREC=0`（解释器）**：在 park 基础上，box64 0.8.53 的
     dynarec 仍会在真实登录态下约 14–18 s 崩在生成的 JIT 代码里（SIGSEGV，
     `la64_next` 调用 JIT 块）。注意 `BOX64_NODYNAREC` 是地址范围选项而不是全局
     开关；`BOX64_DYNAREC=0` 连续 3 次真实 HOME 自动登录 35 s 测试均稳定。该设置由
     shim 在 `nbl_load` 前默认设置，可用 `BOX64_DYNAREC=1` 覆盖做实验。
   - 上述版本/符号/翻译器兼容修改仅用于开发验证；正式发布必须换成官方正式版/
     许可允许的 SDK，或由龙芯修复相应问题。

2. 仍需在正式版后回归验证：
   - 登录后云功能/上传下载/播放器/托盘（需真实账号，与前版一致未人工验收）；
   - 信号处理集成（当前默认 `host_dispatch_signal=false`，可用
     `BE_NBL_HOST_SIGNAL=1` 实验）；
   - 性能/长时间 soak、crashpad、子进程 `netdisk_service` 行为。

## 5. 回滚

```sh
sudo apt install ./baidunetdisk_8.11.2+rpc1_loong64.deb   # 或 baidunetdisk=8.11.2+rpc1
# 或旧版 LATX：baidunetdisk=8.11.2+latx1
```
