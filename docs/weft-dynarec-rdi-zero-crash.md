# Weft LA64 dynarec 崩溃问题记录：guest RDI 在间接调用前变成 0

日期：2026-12-20

## 1. 问题概述

使用 Weft（`https://github.com/forgequanta/weft`，基于 box64）以同进程方式运行
`libbrowserengine-x86_64.so`（百度网盘引擎）时：

- `BE_WEFT_DYNAREC=0`（解释执行）可以长期运行（曾验证 90 秒以上无崩溃），
  但**不能据此认为没有问题**：解释执行速度慢很多，可能只是避开了某个时序敏感
  的竞争/异步事件；尚未证明解释路径本身完全正确。
- `BE_WEFT_DYNAREC=1` 时，启动约 12 秒后高概率崩溃（受时序影响会在
  12–18 秒左右出现，少数运行可存活更久）。

崩溃是 guest x86_64 空指针访问，日志典型形式：

```text
[BOX64] weft-engine: guest fatal signal SIGSEGV(11)
  guest_pc=.../libkernel.so + 0xd21270
  addr=0x8
  native_pc=<JIT 地址>
Received signal 11 SEGV_MAPERR 000000000008
```

## 2. 崩溃现场

崩溃 guest 指令位于 `libkernel.so + 0xd21270`：

```asm
d21270: 8b 47 08    mov eax, dword ptr [rdi + 0x8]
d21273: c3          ret
```

JIT 中对应指令为：

```asm
ld.wu $t0, $a0, 8     # a0 = guest RDI，此时为 0
```

GDB 在崩溃点确认：

- `$a0`（guest `RDI`）= `0`
- 触发地址 `badv = 0x8`，与 `[rdi + 8]` 一致
- 调用者 guest 代码在 `libkernel.so + 0xe9cf3d`：

```asm
e9cf1f: mov rbp, [rbx + 0x28]
e9cf23: mov rax, [rbp + 0x50]
e9cf27: mov rdi, [rbp + 0x58]
e9cf2b: lea rsi, [rip + ...]        # "aes-256-cbc"
e9cf32: call qword ptr [rax + 0x40]
e9cf35: mov rax, [rbp + 0x50]
e9cf39: mov rdi, [rbp + 0x58]
e9cf3d: call qword ptr [rax + 0x50]  # 目标为 d21270，崩溃于此
e9cf40: mov [rbp + 0x10], eax
e9cf43: mov rax, [rbp + 0x50]
e9cf47: mov rdi, [rbp + 0x58]
e9cf4b: call qword ptr [rax + 0x58]  # 目标为 d21200
e9cf4e: mov [rbp + 0x14], eax
e9cf51: mov rax, [rbp + 0x50]
e9cf55: mov rdi, [rbp + 0x58]
e9cf59: call qword ptr [rax + 0x60]
...
```

`d21200` 是另一个小 getter：

```asm
d21200: 8b 47 0c    mov eax, dword ptr [rdi + 0xc]
d21203: c3          ret
```

崩溃时：

- guest `RBP` 有效。
- `[rbp + 0x50]` 是非零 vtable 指针。
- `[rbp + 0x58]` 是非零指针（getter 的 `this`）。
- guest 栈上返回地址与 `libkernel.so + 0xe9cf40` 一致，确认当前调用来自
  `e9cf3d`。

## 3. 已确认的 JIT 代码

崩溃调用所在的 caller block 从 guest `libkernel.so + 0xe9ccf0` 开始
（启动时编译的 BigBlock）。在 `e9cf3d` 调用前，JIT 代码正确生成了加载：

```asm
; 例如某次运行中 block 地址为 0x7fff709ae5a0 附近
... 
ld.d $t0, $t1, 80      # t1 = guest RBP (r13)，80 = 0x50：rax = vtable
ld.d $a0, $t1, 88      # 88 = 0x58：rdi = [rbp+0x58]
ld.d $t2, $t0, 80      # call target = [vtable + 0x50]
...
; 建立 callret 返回栈帧、查 jump table，然后：
jirl $ra, $t3, 0       # 跳转目标 block
```

其中 `$t0`/`$t2`/`$t3`/`$t4`/`$t5`/`$s6` 等后续指令均不写 `$a0`（`$r4`）。

GDB 检查还确认：

- 目标 block（guest `d21270`）在崩溃前已编译并完成 jump table 链接。
- 不是经 `la64_next` 首次建块进入：`getDB(base + 0xd21270)` 返回的
  `db->block` 即 jump table 槽位中的值，崩溃 PC 就是该 block 入口。
- 在崩溃现场把 PC 回退到 caller 的 `ld.d $a0, $t1, 88` 重新执行，可以读到
  非零的 `[rbp + 0x58]`；从该加载到 `jirl` 之间单步执行，`$a0` 一直非零。
- 崩溃时刻直接读 guest 内存，`[rbp + 0x58]` 仍然是非零值。
- 在第一次崩溃后对 `[rbp + 0x58]` 设硬件写 watchpoint，未观察到它在后续调用
  之间被修改。
- 手动把第一次崩溃的 `$a0` 改为 `[rbp + 0x58]` 后继续，第一次 getter 能返回，
  但紧接着 `e9cf4b -> d21200` 可能再次以 `RDI=0` 崩溃；如果此时用 GDB 停在
  caller 返回点或单步执行，下一次调用又可能成功——行为明显受时序/停顿影响。

## 4. 已尝试并排除的方向

### 4.1 已添加的 `la64_next.S` 修改

已修改
`https://github.com/forgequanta/weft/third_party/box64/src/dynarec/la64/la64_next.S`：
在 `la64_next` 与 `la64_next_invalid` 调用 C 代码前，把完整 guest GPR
（RAX..R15）、Flags、RIP 写回 `Emu`，目的是避免信号在 `LinkNext` /
`LinkNextInvalid` 期间到达时从 stale `Emu` 重建信号帧。

但该修改**没有消除崩溃**。

单独跟踪验证：

- `la64_next` 进入 C 代码前，stack 中保存的 RDI 与 `emu->regs[7]` 均非零；
- `LinkNext` 返回后恢复出的 RDI 仍非零（针对另一目标函数 `e9fab0` 验证过）。

### 4.2 dynarec 开关测试

以下环境开关均测试过，仍会在该位置附近崩溃（部分开关只是把崩溃时间推迟）：

- `WEFT_DEBUG_CALLRET=0`
- `WEFT_DEBUG_BIGBLOCK=0`
- `WEFT_DEBUG_SAFEFLAGS=2`
- `WEFT_DEBUG_STRONGMEM=1/2/3/4`
- `WEFT_DEBUG_NATIVEFLAGS=0`
- `WEFT_DEBUG_DF=0`

（这些 `WEFT_DEBUG_*` 开关是临时加在
`third_party/box64/libweft/weft_engine.c` 中用于调试的，最终应清理。）

### 4.3 其他

- 独立 `LOCK XADD` / `XADD` 测试在 `dynarec=0` 和 `1` 下都通过。
- strace 下或某些 GDB 停顿场景下崩溃会被延后/规避，说明强时序敏感性。
- 从日志看，崩溃发生在前台刚经历 `browser_engine_fetch_file_list fail`
  并启动一批线程（约 22 个，名称含 `download_service` 等）之后；崩溃线程名
  为 `download_servic`。

## 5. 当前核心矛盾与怀疑点

按代码逻辑出现了似乎不可能的情况：

1. JIT 明确执行了 `ld.d $a0, [rbp + 0x58]`；
2. `[rbp + 0x58]` 在崩溃现场是非零有效指针；
3. 从加载到 `jirl` 之间没有指令写 `$a0`；
4. 目标 block 是直接跳转进入，第一条指令就使用 `$a0`；
5. 但实际 `$a0` 却为 0。

当前主要怀疑：

- **异步信号 / 宿主信号处理路径**：信号恰好在 JIT block 执行到加载与跳转之间
  到达，box64 的 signal handler / `copyUCTXreg2Emu` / `ARCH_HOST_CALL` /
  `la64_next_invalid` / sigreturn 恢复路径把 RDI 恢复成了旧值 0。
- **并发/中断导致的 JIT 寄存器状态丢失**：某个 callret、lazy register spill、
  deferred register 或 signal restore 路径在特定时序下未保存/恢复了 `$a0`。
- guest 侧是否存在真实数据竞争尚未完全排除（但字段在崩溃现场始终非零且未见
  写入，简单“字段被清零”解释暂时不成立）。

## 6. 复现方式（当前调试阶段）

当前 stage 目录：

```text
<loong-apps>/scripts/baidunetdisk-8.11.2/weft-bridge/build/stage/opt/baidunetdisk
```

当前 stage 的 `weft/` 中是未 strip 的最新调试构建（含 `la64_next.S` 修改、
`weft-exec`、`weft_engine_exec_main` 和临时 `WEFT_DEBUG_*` 开关）。

基本启动方式（Xvfb 下）：

```sh
DISPLAY=:80 HOME=/home/<user> \
  BE_WEFT_LOG=1 BE_WEFT_DYNAREC=1 BE_WEFT_EXIT_POLICY=park \
  <stage>/baidunetdisk --no-sandbox --disable-gpu
```

正常 dynarec 运行通常约 12 秒后出现：

```text
guest fatal signal SIGSEGV(11) guest_pc=...libkernel.so+0xd21270 addr=0x8
```

GDB 下可以用：

```gdb
handle SIGSEGV stop print nopass
run
```

在第一次 SIGSEGV 时检查 `$r4`（RDI）、`$r13`（RBP）、
`*(unsigned long*)($r13+0x58)`、`$r29`（guest RIP）以及
`FindDynablockFromNativeAddress` 得到的 caller block 反汇编。

## 7. 最终定位与修复

后续分析 core dump 确认 `[rbp+0x58]` 指向的 8 字节槽位不是被释放的堆对象；
`0x7fff336362c8` 是该槽位邻近对象的 C++ vtable（`Connector_BindInterface_ForwardToCallback`），
不是 tcache key。实际根因是：

1. `libkernel.so+0xe9cf2b` 调用 OpenSSL/加密接口的注册函数
   `e9fa60(P, "aes-256-cbc")`；其内部通过 `d22780 -> d28fb0(4, 0)` 检查初始化。
2. `d28fb0` 依赖多个 `pthread_once` 初始化项，其中 `0x1691174` 对应的回调
   `d29650` 负责调用 AES 初始化并设置完成标志 `0x1691178`。
3. box64 的 `my_pthread_once()` 存在 10ms 超时变通逻辑：等待线程超过 10ms 后
   直接把 once 控制字改为“已完成”。dynarec 下初始化回调耗时/调度抖动超过
   10ms 时，其他线程提前看到“已完成”，但 `0x1691178` 仍为 0，导致 `d28fb0`
   返回失败、`e9fa60` 不写入槽位，最终 `e9faa0` 解引用得到 `RDI=0` 并在
   `d21270` 崩溃。
4. 修复位于 `third_party/box64/src/libtools/threads.c` 和 `threads32.c`：
   使用原子状态和 futex 等待，直到初始化回调真正写入完成标志并唤醒等待者，
   不再超时强制完成。

修复后 `BE_WEFT_DYNAREC=1` 在临时 HOME 45s 和真实自动登录 HOME 65s 均稳定，
原 12–18s 崩溃消失；`WEFT_DEBUG_*`、临时 `[WDBG]`/`[WSIG]` 日志均已清理并
重新构建发布产物。
