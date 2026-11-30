#!/usr/bin/env python3
"""修 Ghostty（固定 revision）在 loongarch64 上的 ABI 问题。

背景：Zig 0.16 的 loongarch64 后端对"按值传递结构体"的 ABI 与 C 不一致，
导致导出函数读到错误字段并返回 GHOSTTY_INVALID_VALUE。把两个入口改成指针传参。

用法：
    python3 patches-ghostty.py <ghostty 源码目录>

幂等：重复执行不会重复修改。
"""
import pathlib
import sys


def patch(path: pathlib.Path, old: str, new: str, label: str) -> bool:
    s = path.read_text()
    if new in s:
        print(f"skip (already patched): {label}")
        return False
    if old not in s:
        sys.exit(f"pattern not found in {path}:\n{old[:200]}")
    path.write_text(s.replace(old, new, 1))
    print(f"patched: {label}")
    return True


def main() -> None:
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    root = pathlib.Path(sys.argv[1]).resolve()
    if not (root / "src/terminal/c/terminal.zig").is_file():
        sys.exit(f"不像 ghostty 源码目录：{root}")

    # 1) ghostty_terminal_new：options 按值 -> 指针
    patch(
        root / "src/terminal/c/terminal.zig",
        """pub fn new(
    alloc_: ?*const CAllocator,
    result: *Terminal,
    opts: Options,
) callconv(lib.calling_conv) Result {
    result.* = new_(alloc_, opts) catch |err| {""",
        """pub fn new(
    alloc_: ?*const CAllocator,
    result: *Terminal,
    opts: *const Options,
) callconv(lib.calling_conv) Result {
    result.* = new_(alloc_, opts.*) catch |err| {""",
        "terminal.zig: ghostty_terminal_new(opts: *const Options)",
    )

    # 2) ghostty_formatter_terminal_new：opts 按值 -> 指针
    patch(
        root / "src/terminal/c/formatter.zig",
        """pub fn terminal_new(
    alloc_: ?*const CAllocator,
    result: *Formatter,
    terminal_: terminal_c.Terminal,
    opts: TerminalOptions,
) callconv(lib.calling_conv) Result {
    result.* = terminal_new_(
        alloc_,
        terminal_,
        opts,
    ) catch |err| {""",
        """pub fn terminal_new(
    alloc_: ?*const CAllocator,
    result: *Formatter,
    terminal_: terminal_c.Terminal,
    opts: *const TerminalOptions,
) callconv(lib.calling_conv) Result {
    result.* = terminal_new_(
        alloc_,
        terminal_,
        opts.*,
    ) catch |err| {""",
        "formatter.zig: ghostty_formatter_terminal_new(opts: *const TerminalOptions)",
    )

    print("done")


if __name__ == "__main__":
    main()
