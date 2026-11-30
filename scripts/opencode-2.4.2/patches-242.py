#!/usr/bin/env python3
"""把 opencode 2.4.2 源码 + 已安装的 @opentui/core 0.9.9 打上 loong64 移植补丁。

在 work/ 目录下执行。可重复运行（幂等）。
"""
import pathlib, re, sys

root = pathlib.Path(__file__).resolve().parent / "work"
if not root.is_dir():
    sys.exit("work/ 不存在")

def sub(path, old, new, count=1):
    p = root / path
    s = p.read_text()
    if new in s and old not in s:
        print(f"skip (already patched): {path}")
        return
    if old not in s:
        sys.exit(f"pattern not found in {path}:\n{old[:200]}")
    s = s.replace(old, new, count)
    p.write_text(s)
    print(f"patched: {path}")

# 1) 放宽 bun 版本检查（loongarchlinux 只有 bun 1.4.3，仓库 pin 1.4.4）
sub("packages/script/src/index.ts",
    "const expectedBunVersionRange = `^${expectedBunVersion}`",
    "// loong64: loongarchlinux ships bun 1.4.3 while the repo pins 1.4.4\n"
    "const expectedBunVersionRange = `>=1.4.3`")

# 2) 让 Bun 的编译产物校验认识 loong64（ELF e_machine = 258）
sub("script/native-arch.ts",
    'const ELF_MACHINES: Record<number, string> = { 62: "x64", 183: "arm64", 3: "x86", 40: "arm" }',
    'const ELF_MACHINES: Record<number, string> = { 62: "x64", 183: "arm64", 3: "x86", 40: "arm", 258: "loong64" }')
sub("script/native-arch.ts",
    'export async function verify(file: string, arch: "x64" | "arm64") {',
    'export async function verify(file: string, arch: "x64" | "arm64" | "loong64") {')

# 3) 构建目标加入 linux-loong64
sub("packages/cli/script/build.ts",
    '  arch: "arm64" | "x64"\n',
    '  arch: "arm64" | "x64" | "loong64"\n')
sub("packages/cli/script/build.ts",
    "}[] = [\n  { os: \"linux\", arch: \"arm64\" },",
    "}[] = [\n  { os: \"linux\", arch: \"loong64\" },\n  { os: \"linux\", arch: \"arm64\" },")

# 3b) parcel watcher 没有 loong64 预编译包，指向本地 node-gyp 编译产物
sub("packages/cli/script/build.ts",
    '  const parcelWatcherPackage = `@parcel/watcher-${item.os}-${item.arch}${item.os === "linux" ? `-${item.abi ?? "glibc"}` : ""}`\n',
    '  const parcelWatcherPackage =\n'
    '    item.arch === "loong64"\n'
    '      ? "@parcel/watcher/build/Release/watcher.node"\n'
    '      : `@parcel/watcher-${item.os}-${item.arch}${item.os === "linux" ? `-${item.abi ?? "glibc"}` : ""}`\n')

# 3c) iroh 没有 loong64 原生包，降级为 undefined
sub("packages/cli/script/build.ts",
    '  const irohPackage =\n    item.os === "darwin" && item.arch === "x64"\n',
    '  const irohPackage =\n    (item.os === "darwin" && item.arch === "x64") || item.arch === "loong64"\n')

# 4) OpenTUI 0.9.9：允许 linux/loong64 目标（有了它才能走 OPENTUI_LIB_PATH）
ot = root / "packages/cli/node_modules/@opentui/core"
old_guard = '(target.arch !== "arm64" && target.arch !== "x64")'
new_guard = '(target.arch !== "arm64" && target.arch !== "x64" && !(target.platform === "linux" && target.arch === "loong64"))'
count = 0
for f in list(ot.glob("chunk-bun-*.js")) + list(ot.glob("chunk-node-*.js")) + [ot / "node-assets.js"]:
    if not f.exists():
        continue
    s = f.read_text()
    if old_guard in s:
        f.write_text(s.replace(old_guard, new_guard))
        print(f"patched opentui: {f.relative_to(root)}")
        count += 1
if count == 0:
    print("WARN: opentui loong64 guard not patched (already done or layout changed)")


# ---------------------------------------------------------------------------
# 以下为 2.4.2 新增的移植点（2026-11-28 实测通过）
# ---------------------------------------------------------------------------

# 5) #fff / #pty 没有 loong64 原生实现，改走 wasm / 本地 stub
import json
core_pkg = root / "packages/core/package.json"
if core_pkg.is_file():
    d = json.loads(core_pkg.read_text())
    fff = d["imports"]["#fff"]
    fff["bun"] = "./src/filesystem/fff.workerd.ts"
    fff["default"] = "./src/filesystem/fff.workerd.ts"
    # PTY: 恢复 bun-pty。librust_pty.so 需先用 rust-pty 源码自建 loong64 版，
    # 并替换 bun-pty 包里 rust-pty/target/release/{librust_pty,librust_pty_musl}.so
    # （见 移植笔记 4.6；若暂时不建，可改回 ./src/pty/pty.loong64.ts 用 stub）
    pty = d["imports"]["#pty"]
    pty["bun"] = "./src/pty/pty.bun.ts"
    pty["default"] = "./src/pty/pty.bun.ts"
    core_pkg.write_text(json.dumps(d, indent=2, ensure_ascii=False) + "\n")
    (root / "packages/core/src/pty/pty.loong64.ts").write_text(
        'import type { Proc } from "./pty.js"\n\n'
        'export type { Disp, Exit, Opts, Proc } from "./pty.js"\n\n'
        "// loong64 没有 librust_pty 构建，bun-pty 会把 x64 的 .so 打进产物。\n"
        "export function spawn(): Proc {\n"
        '  throw new Error("PTY spawning is unsupported on loong64: no librust_pty shared library.")\n'
        "}\n")
    print("patched: packages/core package.json + pty.loong64.ts")

# 6) ws 8.21 没有 subprotocol 的 CJS 命名导出，升级到 8.22 并改成属性式 re-export
for rel in ("packages/cli/package.json", "packages/simulation/package.json"):
    f = root / rel
    if f.is_file():
        s = f.read_text()
        if '"ws": "8.21.0"' in s:
            f.write_text(s.replace('"ws": "8.21.0"', '"ws": "8.22.0"'))
            print(f"patched: {rel} ws -> 8.22.0")

build_ts = root / "packages/cli/script/build.ts"
s = build_ts.read_text()
old_ws = """        'export { createWebSocketStream, extension, Receiver, Sender, subprotocol, WebSocket, WebSocketServer } from "ws"',"""
new_ws = """        // loong64/local port: Bun 无法静态识别 ws 的 CJS 命名导出
        // （subprotocol 挂在 WebSocket 类上），改用默认导出的属性再导出。
        'import ws from "ws"\\n' +
          'export const createWebSocketStream = ws.createWebSocketStream\\n' +
          'export const extension = ws.extension\\n' +
          'export const Receiver = ws.Receiver\\n' +
          'export const Sender = ws.Sender\\n' +
          'export const subprotocol = ws.subprotocol\\n' +
          'export const WebSocket = ws.WebSocket ?? ws\\n' +
          'export const WebSocketServer = ws.WebSocketServer ?? ws.Server\\n',"""
if old_ws in s and new_ws not in s:
    build_ts.write_text(s.replace(old_ws, new_ws))
    print("patched: ws named reexports")

# 8) 持久 PTY（TUI 终端面板）：允许 loong64 目标
#    还需要用 rustc>=1.90 + zig 0.16 + ghostty 源码构建 packages/process-daemon，
#    并修掉 Zig loongarch64 "按值传结构体" 的 ABI 问题（详见 移植笔记 4.7）。
pty_ts = root / "packages/cli/script/opencode-pty.ts"
s = pty_ts.read_text()
old_arch = '  if (target.arch !== "arm64" && target.arch !== "x64") return undefined'
new_arch = '  if (target.arch !== "arm64" && target.arch !== "x64" && target.arch !== "loong64") return undefined'
if old_arch in s:
    pty_ts.write_text(s.replace(old_arch, new_arch))
    print("patched: opencode-pty.ts arch guard")

# 9) process-daemon（opencode-pty daemon）：降低 rust-version，并修 ghostty FFI 的 ABI
#    （Zig loongarch64 后端"按值传结构体"与 C ABI 不一致，必须改成指针）
pd = root / "packages/process-daemon"
cargo_toml = pd / "Cargo.toml"
if cargo_toml.is_file():
    s = cargo_toml.read_text()
    if 'rust-version = "1.90"' in s:
        cargo_toml.write_text(s.replace('rust-version = "1.90"', 'rust-version = "1.85"'))
        print("patched: process-daemon Cargo.toml rust-version -> 1.85")

ffi = pd / "src/ghostty/ffi.rs"
if ffi.is_file():
    s = ffi.read_text()
    a = """        terminal: *mut GhosttyTerminal,
        options: GhosttyTerminalOptions,"""
    b = """        terminal: *mut GhosttyTerminal,
        options: *const GhosttyTerminalOptions,"""
    c = """        terminal: GhosttyTerminal,
        options: GhosttyFormatterTerminalOptions,"""
    d = """        terminal: GhosttyTerminal,
        options: *const GhosttyFormatterTerminalOptions,"""
    changed = False
    if a in s:
        s = s.replace(a, b); changed = True
    if c in s:
        s = s.replace(c, d); changed = True
    if changed:
        ffi.write_text(s)
        print("patched: process-daemon ffi.rs (by-value -> pointer)")

mod = pd / "src/ghostty/mod.rs"
if mod.is_file():
    s = mod.read_text()
    old_t = """        check(unsafe {
            ffi::ghostty_terminal_new(
                ptr::null(),
                &mut raw,
                ffi::GhosttyTerminalOptions {
                    cols: options.cols,
                    rows: options.rows,
                    max_scrollback: options.max_scrollback,
                },
            )
        })?;"""
    new_t = """        let raw_options = ffi::GhosttyTerminalOptions {
            cols: options.cols,
            rows: options.rows,
            max_scrollback: options.max_scrollback,
        };
        check(unsafe { ffi::ghostty_terminal_new(ptr::null(), &mut raw, &raw_options) })?;"""
    old_f = """            ffi::ghostty_formatter_terminal_new(
                ptr::null(),
                &mut raw,
                terminal.raw.as_ptr(),
                options,
            )"""
    new_f = """            ffi::ghostty_formatter_terminal_new(
                ptr::null(),
                &mut raw,
                terminal.raw.as_ptr(),
                &options,
            )"""
    changed = False
    if old_t in s:
        s = s.replace(old_t, new_t); changed = True
    if old_f in s:
        s = s.replace(old_f, new_f); changed = True
    if changed:
        mod.write_text(s)
        print("patched: process-daemon mod.rs (pass options by reference)")

# 10) 内嵌 Web UI：loong64 上 vite 依赖 wasm SIMD / 原生 rolldown（不可用），
#     改为用 OPENCODE_APP_ARCHIVE_FILE 注入官方 release 的平台无关 app 归档。
build_ts = root / "packages/cli/script/build.ts"
s = build_ts.read_text()
old_archive = 'await Bun.write(appArchive, await buildAppArchive(Script.channel, Script.version, { skipBuild: skipWebUi }))'
new_archive = """// loong64/local port: the web UI build needs wasm SIMD / native rolldown, neither is
// available on loong64. Reuse the official release's platform-independent app archive.
const externalAppArchive = process.env.OPENCODE_APP_ARCHIVE_FILE
if (externalAppArchive) {
  await Bun.write(appArchive, Buffer.from(await Bun.file(externalAppArchive).arrayBuffer()))
} else {
  await Bun.write(appArchive, await buildAppArchive(Script.channel, Script.version, { skipBuild: skipWebUi }))
}"""
if old_archive in s and "OPENCODE_APP_ARCHIVE_FILE" not in s:
    build_ts.write_text(s.replace(old_archive, new_archive))
    print("patched: embedded web UI archive injection")

print("done")
