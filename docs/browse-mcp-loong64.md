# Loongnix 25 构建并配置 browse MCP（loong64）

本文记录在 Loongnix 25（loong64）上为 OpenCode 搭建 **browse**：一个让 agent 通过 Chrome 扩展控制真实浏览器的 MCP 服务。

官方安装脚本不支持 loong64，因此这里的做法是**从源码编译 Rust 二进制**，再手动完成 MCP 配置和扩展配对。

---

## 1. 结论与环境

实测环境：

```text
系统        Loongnix GNU/Linux 25
架构        loongarch64（dpkg: loong64）
Rust        rustup 1.100.1（用户目录）
browse      0.1.5
浏览器      LBrowser 3.4.2577.3（Chromium 内核）
扩展        OpenCode Browse 0.1.5
```

最终结构：

```text
二进制      ~/.local/bin/browse
MCP 配置    ~/.config/opencode/opencode.json
中继        http://127.0.0.1:19988
扩展 ID     mfnicocicmmlkpjnaffgihfjhdgjkdjg
```

---

## 2. 为什么官方安装脚本不行

官方安装方式：

```bash
curl -fsSL https://opencode.ai/browse/install | bash
```

在当前机器上直接失败：

```text
Unsupported OS/Arch: linux/loongarch64
```

脚本只支持这些组合：

```text
linux-x64      linux-arm64
darwin-x64     darwin-arm64
windows-x64    windows-arm64
```

发布出来的 npm 平台包也只有上面几种，没有 `linux-loong64`。

好消息是 browse 的服务端是 MIT 开源的 Rust 项目：

```text
https://github.com/anomalyco/browse
```

所以可以本地编译。浏览器扩展本身与架构无关，仍然可以正常安装。

---

## 3. 从源码编译

### 3.1 依赖

需要可用的 Rust 工具链（Rust 2024 edition，建议 1.85 以上）和 `git`、`tar`、`curl`。

本机使用 `<user>` 用户下 rustup 安装的稳定版：

```bash
rustc -V
cargo -V
```

预期：

```text
rustc 1.100.1
cargo 1.100.1
```

### 3.2 拉取源码

```bash
git clone --depth 1 https://github.com/anomalyco/browse /tmp/browse-src
```

### 3.3 编译

```bash
cd /tmp/browse-src/rust

cargo build --release -p browse \
  --config 'profile.release.lto=false' \
  --config 'profile.release.codegen-units=16'
```

说明：

- 上游 release profile 开了 `lto = true` 和 `codegen-units = 1`，在 loong64 上编译很慢
- 这里临时关掉 LTO、放宽 codegen-units，只为加快本机构建
- 实测约 2 分钟完成
- 产物：`/tmp/browse-src/rust/target/release/browse`

### 3.4 验证二进制

```bash
file /tmp/browse-src/rust/target/release/browse
/tmp/browse-src/rust/target/release/browse --version
```

预期：

```text
ELF 64-bit LSB pie executable, LoongArch, ...
0.1.5
```

---

## 4. 安装到用户目录

browse 按用户安装，每个账号各自一份，不要共用。

```bash
install -D -m755 \
  /tmp/browse-src/rust/target/release/browse \
  ~/.local/bin/browse
```

确认 `~/.local/bin` 在 `PATH` 里。Loongnix 默认的 `~/.profile` 通常已经包含：

```bash
grep -n 'local/bin' ~/.profile
```

如果 `~/.profile` 里已有下面这段，就不需要改动：

```sh
if [ -d "$HOME/.local/bin" ] ; then
    PATH="$HOME/.local/bin:$PATH"
fi
```

验证：

```bash
bash -lc 'command -v browse; browse --version'
```

---

## 5. 配置 OpenCode MCP

用 browse 自带的安装命令写入 MCP 配置：

```bash
browse install -a opencode --no-open --no-wait --no-modify-path
```

参数含义：

| 参数 | 作用 |
| --- | --- |
| `-a opencode` | 只配置 OpenCode，不询问其他 agent |
| `--no-open` | 不尝试打开浏览器 |
| `--no-wait` | 不等待扩展连接，只写配置 |
| `--no-modify-path` | 不改 shell 启动文件 |

生成的 `~/.config/opencode/opencode.json`：

```json
{
  "mcp": {
    "servers": {
      "browse": {
        "type": "local",
        "command": [
          "/home/<用户名>/.local/bin/browse",
          "mcp"
        ],
        "cwd": "/home/<用户名>",
        "pool": true,
        "environment": {
          "OPENCODE_BROWSER_RUNTIME": "auto-update"
        }
      }
    }
  }
}
```

如果该文件已存在，browse 会合并 `mcp.servers.browse`，不会覆盖其他配置。仍建议先备份：

```bash
cp ~/.config/opencode/opencode.json ~/.config/opencode/opencode.json.bak
```

### 关于写死的 `cwd`

`"cwd"` 是绝对家目录，这是上游有意为之：

- `"pool": true` 只有在 `cwd` 固定时，OpenCode 才会跨目录复用同一个 browse MCP 进程
- `cwd` 为空会静默关闭 pooling，每个项目目录都会单独拉起一个进程
- 不能写成 `~`，旧版 OpenCode 不展开 `~`，Windows 上会直接失败；browse 安装时会把旧的 `~` 修复成绝对路径
- browse 本身不依赖工作目录：截图等输出使用绝对临时路径，文件访问由 `OPENCODE_BROWSER_FILE_ROOTS` 控制

所以这段配置**不可跨用户、跨机器复制**。换用户或换机器后，重新执行一次 `browse install`，或手工把 `cwd` 和 `command` 里的家目录改成本机的绝对路径。

MCP 配置在 OpenCode 启动时加载；修改后需要重启 OpenCode 才会出现 browse 工具。

---

## 6. 安装扩展并配对

### 6.1 安装扩展

在 Chromium 系浏览器中安装：

```text
https://chromewebstore.google.com/detail/mfnicocicmmlkpjnaffgihfjhdgjkdjg
```

本机使用 LBrowser（龙芯浏览器，Chromium 内核），扩展已安装，配置目录：

```text
~/.config/lbrowser/Default/Extensions/mfnicocicmmlkpjnaffgihfjhdgjkdjg
```

如果浏览器访问不了应用商店，可以用仓库里的扩展源码（`src/`，vite 构建），再通过“加载已解压的扩展程序”安装。

### 6.2 生成配对码

```bash
browse pair --wait-seconds 600
```

输出类似：

```text
Pairing code: XXXX-XXXX
Open the Extensions menu → browse → Options, expand advanced
(or click Pair with a code), enter XXXX-XXXX as the pairing code, then click Connect.
```

配对码一次性使用，10 分钟内有效。

### 6.3 在浏览器里输入

1. 打开浏览器的扩展菜单
2. 找到 **OpenCode Browse** → **Options**
3. 展开 advanced，或点 **Pair with a code**
4. 输入配对码，点 **Connect**

### 6.4 确认

```bash
browse status
browse pair --list
```

预期能看到已连接的浏览器，例如：

```text
chromium-<hostname>  Chromium on <hostname>
```

---

## 7. 功能验证

列出标签页：

```bash
browse tabs
```

打开一个页面：

```bash
browse navigate https://example.com
```

预期返回：

```json
{
  "url": "https://example.com/",
  "navigated": true,
  "title": "Example Domain",
  "status": 200,
  "tab": 1234567890
}
```

关闭自己打开的标签页：

```bash
browse tabs close --tab 1234567890
```

---

## 8. 多账号共存

browse 按用户隔离，但扩展固定连接 `127.0.0.1:19988`，所以同一时间只能有一个账号的**中继**占用该端口。

实测现象：

| 场景 | 结果 |
| --- | --- |
| <user> 中继运行，<user> 使用 | 正常 |
| <user> 中继运行，root 的 MCP 连接 | `401: Missing or invalid browse relay token` |
| 两个账号各自 `browse serve` | 第二个会退到备用端口，扩展无法直接配对上 |

原因：

- 每个安装有独立的中继 token
- 扩展默认只连 19988
- 配对码只能用于 19988，不能指定扫描到的备用端口

因此：

- 日常以 `<user>` 为主，root 只保留二进制和 MCP 配置即可
- 需要在 root 下实测时，先停掉 <user> 的中继，再由 root 启动并重新配对
- 切换账号后需要重新配对一次

停止中继（按进程名，避免误杀其他进程）：

```bash
pkill -x browse
```

---

## 9. 自动更新注意事项

`browse install` 会把安装方式识别为 binary，并启用自动更新：

```json
"OPENCODE_BROWSER_RUNTIME": "auto-update"
```

但官方更新只提供 x64 / arm64 平台包，loong64 不在支持列表里。新版本发布后自动更新可能失败，甚至替换成不可用的二进制。

建议关闭自动更新：

```bash
browse update --mode off
```

升级时手动执行：

```bash
git -C /tmp/browse-src pull --ff-only
cd /tmp/browse-src/rust
cargo build --release -p browse \
  --config 'profile.release.lto=false' \
  --config 'profile.release.codegen-units=16'
install -D -m755 /tmp/browse-src/rust/target/release/browse ~/.local/bin/browse
browse restart
```

---

## 10. 常见问题

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `Unsupported OS/Arch: linux/loongarch64` | 官方脚本没有 loong64 包 | 按本文源码编译 |
| `401: Missing or invalid browse relay token` | MCP 连到了别的账号的中继 | 让当前账号自己启动中继并配对 |
| 扩展提示已发现中继但未配对 | 中继在跑，浏览器没配对 | `browse pair` 生成新码再输入 |
| `browse: 未找到命令` | `~/.local/bin` 不在 PATH | 在 `.profile` 或 `.bashrc` 补充 PATH |
| OpenCode 里没有 browse 工具 | MCP 配置在启动时加载 | 重启 OpenCode |
| 配对码过期 | 超过 10 分钟 | 重新生成 |
| 中继占用 19988 | 其他账号或进程在用 | `pkill -x browse` 后重新配对 |

查看日志：

```bash
ls ~/.local/state/browse/logs
```

---

## 11. 卸载

```bash
browse uninstall
rm -f ~/.local/bin/browse
```

`browse uninstall` 会移除 agent 配置、停止中继并删除数据目录。浏览器扩展需要在扩展管理页手动移除。

---

## 12. 不要做的事

- 不要使用官方 `curl ... | bash` 安装脚本，它在 loong64 上直接退出。
- 不要把 browse 放到 `/usr/local/bin` 供多账号共用，会导致 token 混用和更新权限问题。
- 不要在两个账号同时启动中继并期望都能配对。
- 不要保留自动更新去覆盖手工编译的二进制。
- 不要在配对码过期后继续输入，重新生成即可。
