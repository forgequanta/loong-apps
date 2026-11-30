# Loongnix 25 配置 Debian 官方源（loong64）

本文记录在 **Loongnix GNU/Linux 25（loongarch64 / dpkg 架构 `loong64`）** 上添加 Debian 官方 APT 源、并安全验证其可用性的方法。

## 结论先说

- Debian 13 `trixie` 官方主仓 **不包含 `loong64`**；不要添加 `trixie` 源。
- `debian-ports unstable` 的 `Architectures` 里也 **没有 `loong64`**；不要添加 ports 源。
- 当前可用的 Debian 官方源是：

  ```text
  deb https://deb.debian.org/debian unstable main
  ```

  它的 `Architectures` 明确包含 `loong64`。

- `unstable (sid)` 是滚动开发版，**必须设为低优先级**，只作为补充源；不要让它参与常规升级。
- 系统自带的 `debian-archive-keyring` 是 2019 版，无法验证当前 sid；需要单独导入 Debian 12/13 的 archive key。

## 1. 前置检查

```bash
cat /etc/os-release
uname -m
dpkg --print-architecture
id
```

预期：

- `VERSION_ID="25"`
- `uname -m` 为 `loongarch64`
- `dpkg --print-architecture` 为 `loong64`
- 当前用户为 `root`（或用 `sudo`）

## 2. 导入 Debian 官方签名密钥

从 Debian 官方密钥服务器下载 bookworm(12) 与 trixie(13) 的 archive signing key：

```bash
curl -fsSLo /tmp/archive-key-12.asc https://ftp-master.debian.org/keys/archive-key-12.asc
curl -fsSLo /tmp/archive-key-13.asc https://ftp-master.debian.org/keys/archive-key-13.asc
```

核对指纹（输出应与下面一致）：

```bash
gpg --show-keys --with-fingerprint /tmp/archive-key-12.asc /tmp/archive-key-13.asc
```

```text
B8B8 0B5B 623E AB6A D877  5C45 B7C5 D7D6 3509 47F8  Debian Archive Automatic Signing Key (12/bookworm)
04B5 4C3C DCA7 9751 B16B  C6B5 2256 29DF 75B1 88BD  Debian Archive Automatic Signing Key (13/trixie)
```

安装为受控 keyring：

```bash
install -d -m 0755 /etc/apt/keyrings
cat /tmp/archive-key-12.asc /tmp/archive-key-13.asc \
  | gpg --dearmor -o /etc/apt/keyrings/debian-archive-keyring.gpg
chmod 0644 /etc/apt/keyrings/debian-archive-keyring.gpg
```

## 3. 添加 Debian sid 源

新建 `/etc/apt/sources.list.d/debian-unstable.list`：

```bash
cat > /etc/apt/sources.list.d/debian-unstable.list <<'EOF'
deb [signed-by=/etc/apt/keyrings/debian-archive-keyring.gpg] https://deb.debian.org/debian unstable main
EOF
```

> 不修改系统原有的 `/etc/apt/sources.list`，便于回退。

## 4. 设置低优先级，防止升级系统

新建 `/etc/apt/preferences.d/debian-unstable`：

```bash
cat > /etc/apt/preferences.d/debian-unstable <<'EOF'
# Keep Debian sid as a low-priority supplement only.
# Existing Loongnix packages remain preferred; no automatic upgrades from sid.
Package: *
Pin: release a=unstable
Pin-Priority: 50
EOF
```

效果：

- loongnix 源优先级为 `500`，仍是被优先选择的默认源。
- Debian sid 优先级为 `50`，`apt-cache policy` 的默认候选仍是 loongnix 版本。
- 只有**显式指定版本**才会从 Debian sid 安装包。

**不要**使用 `apt-get install -t unstable ...`：`-t` 会把 sid 临时提到 990，可能触发 libc 等核心包升级。

## 5. 更新索引

完整更新：

```bash
apt-get update
```

实测完整更新约 34 MB 索引，签名验证通过。

若想跳过翻译、DEP-11 图标等非必要索引以加速：

```bash
apt-get update \
  -o Acquire::Languages=none \
  -o Acquire::IndexTargets::deb::DEP-11::DefaultEnabled=false \
  -o Acquire::IndexTargets::deb::DEP-11-icons-small::DefaultEnabled=false \
  -o Acquire::IndexTargets::deb::DEP-11-icons::DefaultEnabled=false \
  -o Acquire::IndexTargets::deb::DEP-11-icons-hidpi::DefaultEnabled=false \
  -o Acquire::IndexTargets::deb::DEP-11-icons-large::DefaultEnabled=false \
  -o Acquire::IndexTargets::deb::DEP-11-icons-large-hidpi::DefaultEnabled=false
```

检查 Debian 源已被正确识别：

```bash
apt-cache policy | grep -A3 deb.debian.org
```

应看到：

```text
50 https://deb.debian.org/debian unstable/main loong64 Packages
     release o=Debian,a=unstable,n=sid,l=Debian,c=main,b=loong64
     origin deb.debian.org
```

## 6. 验证安装（示例：`sd`）

由于 sid 会滚动，包名和版本会变化；先查看可用版本：

```bash
apt-cache policy sd
```

示例输出（2026-11-28）：

```text
sd:
  已安装：(无)
  候选： 1.0.0-3
  版本列表：
     1.0.0-5 50
         50 https://deb.debian.org/debian unstable/main loong64 Packages
     1.0.0-3 500
        500 https://pkg.loongnix.cn/loongnix/25 loongnix-stable/main loong64 Packages
```

先模拟安装，确认不会升级系统包：

```bash
apt-get -s install sd=1.0.0-5
```

预期只有 `Inst sd ... Debian:unstable`，且显示 `升级了 0 个软件包`。

再实际安装：

```bash
apt-get install -y sd=1.0.0-5
```

验证来源与运行：

```bash
apt-cache policy sd
sd --version
printf 'foo bar\n' | sd foo qux
```

安装后 `apt-cache policy sd` 会显示已安装版本来自 `/var/lib/dpkg/status`，其余 Debian sid 版本条目前有 `50` 标记，说明来源正确。

## 7. 注意事项

1. **不要直接 `apt-get upgrade` / `apt full-upgrade` 来追 sid 版本。** sid 的很多包要求更新的 glibc；例如 `hello 2.12.3-1` 要求 `libc6 >= 2.42`，而 Loongnix 25 是 `2.41-13.lnd.1`，模拟安装会被 apt 正确拦下。
2. 安装时 always 用精确版本：`<包名>=<版本>`，并先看 `apt-get -s install ...` 的输出。
3. **`non-free-firemware` 警告：系统源自带的拼写错误（已修正）**

   现象：`apt-get update` 会刷出多条 W，每个索引目标一条：

   ```text
   W: 鉴于仓库 'https://pkg.loongnix.cn/loongnix/25 loongnix-thirdparty InRelease'
      不含有 'non-free-firemware' 组件，跳过配置文件 ...
   ```

   原因：系统自带的 `/etc/apt/sources.list` 第三行把组件名拼错了，少了一个 `n`：

   ```text
   deb https://pkg.loongnix.cn/loongnix/25/ loongnix-thirdparty main contrib non-free non-free-firemware
                                                                                          ^^^^^^^^^^^^^^^^^
   仓库实际组件：main contrib non-free non-free-firmware
   ```

   补充说明：

   - 只有 `loongnix-thirdparty` 这一行写错，`loongnix-stable` 和 `loongnix-security` 两行都是正确的 `non-free-firmware`。
   - 与本文件添加的 Debian 源无关：Debian 源写在独立的 `sources.list.d/debian-unstable.list` 中，从未修改过 `sources.list`。
   - `/etc/apt/sources.list` 不属于任何 dpkg 包，是安装镜像/安装器生成的，无法用包校验值比对。
   - 该文件的修改时间早于本次添加 Debian 源的操作，可以排除是添加 sid 源时改坏的。

   影响：apt 只是找不到这个组件，跳过它的索引文件，所以每个索引报一条 W；其他组件、包列表和系统升级都不受影响，属于噪音而非故障。

   修复（2026-11-29 已在本机执行）：

   ```bash
   cp -a /etc/apt/sources.list /etc/apt/sources.list.bak-$(date +%Y%m%d-%H%M%S)
   sed -i 's/non-free-firemware/non-free-firmware/g' /etc/apt/sources.list
   apt-get update
   ```

   验证：

   ```bash
   apt-get update 2>&1 | grep -c '^W:'
   ```

   结果为 `0` 即说明警告消失。

   如果不希望启用这个组件，也可以直接从 `loongnix-thirdparty` 行删掉 `non-free-firmware`，同样不会再报警。
4. 签名密钥来自 Debian 官方 HTTPS 站点，导入前核对指纹，不要使用第三方来源的 keyring。
5. Rust 环境不需要为此改动：Loongnix 源已提供 `rustc/cargo 1.85` 和 `rustup`。

## 8. 回退

移除本次新增的配置：

```bash
rm -f /etc/apt/sources.list.d/debian-unstable.list \
      /etc/apt/preferences.d/debian-unstable \
      /etc/apt/keyrings/debian-archive-keyring.gpg
apt-get update
```

如需卸载测试包：

```bash
apt-get remove --purge -y sd
```

原有 `/etc/apt/sources.list` 与 `sources.list.d/loongapps.list` 未被修改，无需恢复。

## 附：本次实际验证记录（2026-11-28）

- 系统：`Loongnix GNU/Linux 25`，内核 `6.6.52-loong64`，glibc `2.41-13.lnd.1`
- 完整 `apt-get update`：34.3 MB / 8 秒，签名验证通过
- 测试包：`sd 1.0.0-5`，来自 `Debian:unstable`
  - 0 升级、0 卸载
  - `sd --version` → `sd 1.0.0`
  - 文本替换功能正常
- 2026-11-29：修正 `/etc/apt/sources.list` 中 `non-free-firemware` → `non-free-firmware`，`apt-get update` 的 W 警告数降为 `0`
