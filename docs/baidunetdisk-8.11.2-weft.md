# 百度网盘 8.11.2（loong64）：Weft 同进程引擎实现

本文记录用 Weft（`https://github.com/forgequanta/weft`，基于 MIT box64 的嵌入式
x86_64 运行时）替换 RPC 桥与 NBL 后的百度网盘实现。旧的 NBL bridge / PoC
代码已删除。Weft 源码带有少量本地补丁：guest x86 helper 的 `weft-exec`
启动支持、信号进入 `LinkNext` 前的完整寄存器保存，以及 `pthread_once`
等待逻辑修复（不再在 10ms 后提前标记完成）。

## 1. 实现结构

```text
scripts/baidunetdisk-8.11.2/weft-bridge/
  build.sh                      构建 libbrowserengine.so + 复制并 strip Weft .so
  runtime/weft_runtime.{h,c}    weft_load / weft_dlopen / weft_dlsym_with_signature
  tools/gen_shim.py             从 rpc-bridge/common/api.json 生成 385 wrappers
  generated/weft_shim.c         确定性生成结果（385 导出 / 143 callback protos）
  packaging/repack-weft.sh      组装 app stage / .deb（+weft1）并校验
  tests/smoke.sh                Xvfb 启动 + 版本/窗口/10s 存活/无 crash 检查
```

包内布局：

```text
<APP_DIR>/
  baidunetdisk                  loong64 Electron 22.3.27
  libbrowserengine.so           Weft shim（385 导出，RPATH=$ORIGIN/weft）
  libbrowserengine-x86_64.so    原始 x86_64 闭源引擎
  weft/
    libweft.so                  stripped，约 260 KiB
    libweft-engine.so           stripped，约 30 MiB
    weft-exec                   stripped，约 66 KiB（guest x86 helper 启动器）
    LICENSE.box64.txt / THIRD-PARTY-NOTICES.txt
  resources/...                 T07 重打包 app.asar / core.asar / video_player.asar
```

包内不再包含 `nbl/`、`libnbl.so`、`libbox64-shared.so`、`libnbl_compat.so`、
app-local `libresolv*.so.2` 或 `be-server`。

调用链：

```text
Koffi → libbrowserengine.so 生成 wrapper
  → libweft.so（DT_NEEDED，由 $ORIGIN/weft 定位）
  → libweft-engine.so（weft_load 从 libweft.so 同目录 $ORIGIN 加载）
  → weft_dlsym_with_signature(name, sig) 得到 LoongArch stub
  → 同一进程内 x86 引擎执行
```

回调通过 `weft_register_hostfunc` 按入口地址 + 签名注册；`browser_engine_free`
直接转发到 guest allocator，无需主机拷贝。

## 2. 构建、打包与校验

```sh
cd scripts/baidunetdisk-8.11.2/weft-bridge
./build.sh

bash packaging/repack-weft.sh \
  --stage build/stage --out build/deb --version +weft1
bash tests/smoke.sh build/stage/opt/baidunetdisk
```

- `build.sh` 默认从同级 Weft 仓库（`https://github.com/forgequanta/weft`）的
  `build/` 取 `libweft.so`、`libweft-engine.so` 和 `weft-exec`（可用 `WEFT_DIR` /
  `WEFT_BUILD_DIR` 覆盖），复制到 `build/weft/weft/` 后执行 strip。
- 结果：`baidunetdisk_8.11.2+weft1_loong64.deb`（约 218 MiB），
  sha256 见 `build/deb/*.sha256`。
- 打包 16 项校验通过：385 导出、shim NEEDED libweft + RUNPATH `$ORIGIN/weft`、
  Weft .so/launcher 已 strip、无 NBL/be-server/libresolv 覆盖、md5sums、
  desktop、apt 模拟安装。

## 3. 验证结果

### 3.1 Xvfb smoke（临时 HOME）

```sh
bash tests/smoke.sh build/stage/opt/baidunetdisk
# [PASS] window 百度网盘, browser engine version 1.3.7.42,
#        libweft-engine.so mapped in-process, alive 10s, no crash,
#        no be-server/socket, at_trche side effect present
```

### 3.2 真实自动登录 HOME

- 临时 HOME 默认配置运行 45s：稳定，窗口正常，`at_trche` 生成。
- 真实 `$HOME`（保留自动登录配置）在 `BE_WEFT_DYNAREC=1` +
  `BE_WEFT_EXIT_POLICY=park` 下连续运行 65s：无 guest fatal signal/SIGSEGV，
  不再在原先约 12–18s 的 `libkernel.so+0xd21270` 处崩溃。
- bridge 默认值已恢复为 `cfg.dynarec = 1`、`cfg.exit_policy =
  WEFT_EXIT_PARK`；可用 `BE_WEFT_DYNAREC=0` 切回解释器调试，或用
  `BE_WEFT_EXIT_POLICY=linux` 覆盖退出策略。

## 4. 已修复问题与 Weft 补丁

1. **LoongArch dynarec 真实负载崩溃（已修复）**
   - 表面现象是 `libkernel.so+0xd21270` 对 `RDI=0` 取 `[rdi+8]`；根因不是
     寄存器丢失或对象释放，而是 OpenSSL `aes-256-cbc` 初始化期间多线程并发
     调用 `pthread_once`。
   - box64 的 `my_pthread_once()` 用“等待超过 10ms 就强制把 once 控制字标记为
     完成”的变通逻辑；dynarec 下慢速初始化回调尚未写入完成标志时，其他线程
     误认为初始化完成并观察到未初始化状态，导致密码查询返回空指针。
   - 修复：`third_party/box64/src/libtools/threads.c`（及 32 位对应实现）改用
     原子状态 + futex 等待，直到回调真正完成并释放写入后唤醒，不再超时强制完成。

2. **guest `execve` 执行 x86 helper（`netdisk_service`）（已修复）**
   - 嵌入模式新增 `weft_engine_exec_main()` 与 `weft-exec` 启动器，并把
     `my_context->box64path` 指向同目录 `weft-exec`；`wrappedlibc.c` 的
     `execve/posix_spawn` 等路径改为转发到该 launcher，并传递 Weft 库路径/
     dynarec 配置。
   - 包内 `weft/weft-exec` 与 `libweft-engine.so`、`libweft.so` 一起部署；
     guest x86 helper 不再错误地重新 exec Electron 宿主。

3. **其他运行时修补**
   - `la64_next.S` 在进入 C 代码前保存完整 guest GPR/Flags/RIP 到 `Emu`，避免
     信号在块链接路径到达时使用过期寄存器状态构造信号帧。
   - 初始化的 `WEFT_DEBUG_*` 调试开关和日志已移除，发布构建只保留上述功能修复。

## 5. 安装

```sh
sudo apt install ./baidunetdisk_8.11.2+weft1_loong64.deb
```

升级安装会从 `/opt/baidunetdisk` 移除旧 `nbl/` 等 NBL 文件。
