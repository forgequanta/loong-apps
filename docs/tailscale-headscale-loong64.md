# Loongnix 25 移植 Tailscale 并接入 headscale

本文记录在 **Loongnix GNU/Linux 25（loong64）** 上安装 Tailscale，并使用自建 headscale 作为控制服务器的完整过程。

安装采用与 Clash Verge 相同的非侵入式方式：程序放在 `/opt/tailscale`，不注册进 dpkg/apt，只建立必要符号链接和 systemd 单元。

---

## 1. 结论

当前系统**可以安装并正常使用 Tailscale**，但需要注意：

1. **Tailscale 官方没有 loong64 构建。**
   - 官方 stable 列表包含 `amd64`、`arm64`、`riscv64` 等，不包含 `loong64`。
   - 官方 `install.sh` 不能直接使用。

2. **AOSC 提供 loongarch64 构建。**
   - 实测版本：`tailscale 1.102.5-0`。
   - 二进制是 LoongArch lp64d，实际只用到 `GLIBC_2.36`，本机 glibc `2.41` 满足。

3. **不要直接 `dpkg -i`。**
   - AOSC 控制文件写 `Depends: glibc (>= 1:2.42-6)`，本机是 `2.41-13.lnd.1`。
   - 二进制实际不需要 2.42，但强装会留下不一致的 dpkg 状态。
   - 推荐解包到 `/opt`，像 Clash Verge 那样管理。

4. **AOSC 包没有 GUI。**
   - 只有 CLI `tailscale` 和守护进程 `tailscaled`。
   - 登录通过命令行完成，节点管理通过 headscale 管理端完成。

---

## 2. 环境信息

实测环境：

| 项目 | 值 |
| --- | --- |
| 系统 | Loongnix GNU/Linux 25 |
| 架构 | `loongarch64` / dpkg `loong64` |
| 内核 | `6.6.52-loong64` |
| glibc | `2.41-13.lnd.1` |
| 网络管理 | NetworkManager active |
| 防火墙工具 | `iptables`、`ip6tables` 已存在 |
| TUN | `/dev/net/tun` 存在，`tun.ko` 可用 |
| DNS | `systemd-resolved` 未安装 |

检查命令：

```bash
uname -m
dpkg --print-architecture
ldd --version | head -1
uname -r
command -v iptables
command -v ip6tables
ls -l /dev/net/tun
modinfo tun | head -1
systemctl is-enabled NetworkManager
systemctl is-active NetworkManager
```

---

## 3. 获取 AOSC 包

AOSC 包页面：

```text
https://packages.aosc.io/packages/tailscale
```

实测下载版本：

```text
tailscale 1.102.5-0 loongarch64
```

下载地址：

```text
https://repo.aosc.io/debs/pool/stable/main/t/tailscale_1.102.5-0_loongarch64.deb
```

检查包信息：

```bash
dpkg-deb -I tailscale_1.102.5-0_loongarch64.deb | sed -n '1,40p'
```

控制文件中会出现：

```text
Package: tailscale
Version: 1.102.5
Architecture: loongarch64
Depends: glibc (>= 1:2.42-6)
```

这是 AOSC 体系的版本约束，不代表二进制实际符号门槛。

---

## 4. 兼容性检查

解包到临时目录：

```bash
STAGE=/tmp/tailscale-stage
mkdir -p "$STAGE"
dpkg-deb -x tailscale_1.102.5-0_loongarch64.deb "$STAGE"
```

检查二进制：

```bash
for b in tailscale tailscaled; do
  echo "=== $b ==="
  file "$STAGE/usr/bin/$b"
  readelf -Ws "$STAGE/usr/bin/$b" 2>/dev/null \
    | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sort -Vu | tail -5
  ldd "$STAGE/usr/bin/$b" 2>&1 | grep -i 'not found' || echo 'libs ok'
done
```

实测结果：

- ELF：`ELF 64-bit LSB executable, LoongArch`
- 解释器：`/lib64/ld-linux-loongarch-lp64d.so.1`
- 最高 GLIBC 符号：`GLIBC_2.36`
- `ldd` 只解析到 `libc.so.6` 和动态加载器，无缺失库

试运行：

```bash
"$STAGE/usr/bin/tailscale" version
"$STAGE/usr/bin/tailscaled" --version
```

预期输出：

```text
1.102.5
  tailscale commit: 5fb2a81b065b0a0bbbfc67ab20a0d9c6a1108115-dirty
  long version: 1.102.5-1-t5fb2a81b0
  go version: go1.27.1
```

---

## 5. 安装到 `/opt/tailscale`

### 5.1 复制文件

```bash
install -d -m 0755 /opt/tailscale
cp -a "$STAGE/usr" /opt/tailscale/
cp -a "$STAGE/etc" /opt/tailscale/
```

主要文件：

| 路径 | 说明 |
| --- | --- |
| `/opt/tailscale/usr/bin/tailscale` | CLI 客户端 |
| `/opt/tailscale/usr/bin/tailscaled` | 节点守护进程 |
| `/opt/tailscale/etc/default/tailscaled` | 守护进程参数模板 |
| `/opt/tailscale/usr/lib/systemd/system/tailscaled.service` | AOSC 原始单元文件 |

### 5.2 创建命令链接

```bash
ln -sfn /opt/tailscale/usr/bin/tailscale  /usr/bin/tailscale
ln -sfn /opt/tailscale/usr/bin/tailscaled /usr/bin/tailscaled
ln -sfn /opt/tailscale/usr/bin/tailscaled /usr/sbin/tailscaled
```

`/usr/sbin/tailscaled` 是为了兼容 AOSC 原始 systemd 单元里的路径写法。

### 5.3 创建默认配置

```bash
install -m 0644 /opt/tailscale/etc/default/tailscaled /etc/default/tailscaled
```

内容：

```text
PORT="41641"
FLAGS=""
```

### 5.4 创建 shell 补全链接

```bash
install -d -m 0755 /usr/share/bash-completion/completions \
                  /usr/share/fish/vendor_completions.d \
                  /usr/share/zsh/site-functions

ln -sfn /opt/tailscale/usr/share/bash-completion/completions/tailscale.bash \
        /usr/share/bash-completion/completions/tailscale
ln -sfn /opt/tailscale/usr/share/fish/vendor_completions.d/tailscale.fish \
        /usr/share/fish/vendor_completions.d/tailscale.fish
ln -sfn /opt/tailscale/usr/share/zsh/site-functions/_tailscale \
        /usr/share/zsh/site-functions/_tailscale
```

---

## 6. systemd 单元

AOSC 原始单元有两个问题：

1. `ExecStart` 和 `ExecStopPost` 写的是 `/usr/sbin/tailscaled`，但包里只有 `/usr/bin/tailscaled`。
2. `After=` 包含本机未安装的 `systemd-resolved.service`。

因此安装时使用修正后的单元 `/etc/systemd/system/tailscaled.service`：

```ini
[Unit]
Description=Tailscale node agent
Documentation=https://tailscale.com/docs/
Wants=network-pre.target
After=network-pre.target NetworkManager.service

[Service]
EnvironmentFile=/etc/default/tailscaled
ExecStart=/opt/tailscale/usr/bin/tailscaled --state=/var/lib/tailscale/tailscaled.state --socket=/run/tailscale/tailscaled.sock --port=${PORT} $FLAGS
ExecStopPost=/opt/tailscale/usr/bin/tailscaled --cleanup
Restart=on-failure
RuntimeDirectory=tailscale
RuntimeDirectoryMode=0755
StateDirectory=tailscale
StateDirectoryMode=0700
CacheDirectory=tailscale
CacheDirectoryMode=0750
Type=notify

[Install]
WantedBy=multi-user.target
```

启用服务：

```bash
systemctl daemon-reload
systemctl enable --now tailscaled
```

此时服务状态会是 `Needs login`，属于正常现象。

---

## 7. 使用 headscale 登录

### 7.1 准备认证 key

不要把 key 直接写进命令行，否则会留在 shell 历史和进程参数里。使用 `file:` 前缀：

```bash
sudo tee /root/.headscale-authkey >/dev/null
# 粘贴 headscale pre-auth key，然后按 Ctrl+D
sudo chmod 600 /root/.headscale-authkey
```

### 7.2 执行登录

替换成你的 headscale 地址：

```bash
sudo tailscale up \
  --login-server=https://headscale.example.com \
  --auth-key=file:/root/.headscale-authkey \
  --hostname=node-a \
  --accept-dns=false
```

参数说明：

| 参数 | 作用 |
| --- | --- |
| `--login-server` | 指定 headscale 控制服务器 |
| `--auth-key file:...` | 从文件读取 pre-auth key |
| `--hostname` | 设置节点名 |
| `--accept-dns=false` | 不接管 DNS；本机没有 `systemd-resolved` |
| `--accept-routes` | 可选，接受其他节点宣告的子网路由 |
| `--advertise-routes` | 可选，把本机网段宣告给其他节点 |
| `--advertise-tags` | 可选，申请预授权 tag |

> 注意：`tailscale up` 带参数时，这些参数表示一组完整的期望设置。以后修改其中一项，最好重新带上完整参数，或使用 `--reset`。

登录成功后删除 key 文件：

```bash
sudo rm -f /root/.headscale-authkey
```

### 7.3 自签名证书

如果 headscale 使用自签名 HTTPS 证书，需要把 CA 加入系统信任：

```bash
sudo cp headscale-ca.crt /usr/local/share/ca-certificates/headscale.crt
sudo update-ca-certificates
```

然后再使用 `https://...` 登录。内网测试也可以使用 `http://...`，但不建议生产环境这么做。

### 7.4 重新认证

如果节点被 headscale 删除或 key 失效，可以重新认证：

```bash
sudo tailscale up \
  --login-server=https://headscale.example.com \
  --auth-key=file:/root/.headscale-authkey \
  --force-reauth
```

`--force-reauth` 可能短暂断开连接；远程 SSH 场景下慎用。

---

## 8. 验证

### 8.1 服务状态

```bash
systemctl status tailscaled --no-pager
tailscale status
tailscale ip -4
tailscale ip -6
```

实测：

```text
Status: Connected; <user>; <tailnet-ip-a> <tailnet-ipv6>

<tailnet-ip-a>  node-a  <user>  linux
<tailnet-ip-b>  node-mac       <user>  macOS
```

### 8.2 控制服务器

```bash
tailscale debug prefs | grep -iE 'ControlURL|WantRunning|Hostname'
```

预期类似：

```text
"ControlURL": "https://headscale.example.com",
"WantRunning": true,
"Hostname": "node-a",
```

### 8.3 节点连通性

Tailscale 层 ping：

```bash
tailscale ping <tailnet-ip-b>
```

实测：

```text
pong from node-mac (<tailnet-ip-b>) via <peer-lan-ip>:41641 in 8ms
```

系统层 ping：

```bash
ping -c 3 <tailnet-ip-b>
```

实测：

```text
3 packets transmitted, 3 received, 0% packet loss
```

两层都通，说明 Tailscale 加密通道和本机 TUN/防火墙路径都正常。

### 8.4 headscale 侧确认

在 headscale 服务器上：

```bash
headscale nodes list
```

应能看到 `node-a` 节点。

### 8.5 firewalld 放行（远程访问本机端口）

如果 `tailscale ping` 通，但从其他设备访问本机端口（例如 `http://<tailnet-ip-a>:4096/`）一直超时或报 `ERR_ADDRESS_UNREACHABLE`，通常是 firewalld 没有放行 `tailscale0`。

原因：`tailscale0` 未绑定任何区域时，会落到默认区域 `public`，而 `public` 默认只放行 `ssh` 和 `dhcpv6-client`。

确认当前区域：

```bash
firewall-cmd --get-active-zones
```

问题状态类似：

```text
public (default)
  interfaces: wlp2s0
```

修复：把 `tailscale0` 放进 `trusted` 区域，并持久化。

```bash
sudo firewall-cmd --permanent --zone=trusted --add-interface=tailscale0
sudo firewall-cmd --reload
```

确认：

```bash
firewall-cmd --get-active-zones
```

预期：

```text
public (default)
  interfaces: wlp2s0
trusted
  interfaces: tailscale0
```

这样只对 Tailscale 内网放行，局域网 `wlp2s0` 仍保持 `public` 的严格规则。

如果只想临时验证某个端口，用运行时规则即可，重启或 reload 后失效：

```bash
sudo firewall-cmd --add-port=4096/tcp
sudo firewall-cmd --remove-port=4096/tcp
```

注意：

- `tailscale ping` 成功只证明 tailscaled 之间的 disco 探测可达，**不经过 TUN 网卡**，不能说明业务端口可用。
- 端口不通时先确认本机服务监听在 `0.0.0.0`，而不是 `127.0.0.1`。
- 修改 firewalld 后不需要重启 tailscaled。

---

## 9. 开机自动连接

已验证以下持久化状态：

```text
systemctl is-enabled tailscaled → enabled
/var/lib/tailscale/tailscaled.state 存在
WantRunning: true
ControlURL 已保存
```

因此普通重启后会自动：

1. 启动 `tailscaled.service`
2. 读取 `/var/lib/tailscale/tailscaled.state`
3. 连接回 headscale
4. 恢复原来的 tailnet IP

需要重新登录的例外情况：

- headscale 删除了该节点
- 节点 key 过期或被撤销
- 手动执行过 `tailscale down`
- headscale 长时间不可达且状态被重置

---

## 10. 常用命令

```bash
tailscale status          # 查看节点状态
tailscale ip              # 查看本机 tailnet IP
tailscale up              # 上线；无参数表示只恢复连接
tailscale down            # 下线；会持久化 WantRunning=false
tailscale ping <peer>     # Tailscale 层连通性检查
tailscale netcheck        # 网络环境检查
tailscale set --accept-routes
```

查看完整参数：

```bash
tailscale up --help
```

---

## 11. 故障排查

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `Needs login` | 还未认证 | 执行 `tailscale up --login-server=... --auth-key=file:...` |
| `Logged out` | 状态文件或登录失效 | 重新执行带 key 的 `tailscale up` |
| 控制服务器连接失败 | headscale 地址错误或不可达 | 检查 `--login-server` |
| HTTPS 证书错误 | 自签名 CA 未被信任 | 导入 CA 后执行 `update-ca-certificates` |
| `tailscale ping` 通但普通 `ping` 不通 | 本机防火墙/系统网络栈问题 | 检查 iptables/nftables |
| 普通 ping 通但业务端口不通 | 本机 firewalld 未放行 `tailscale0`、headscale ACL 或服务未监听 | 按 8.5 把 `tailscale0` 加入 `trusted`；再检查 ACL 和监听地址 |
| DNS 解析异常 | 未启用 `systemd-resolved` | 保持 `--accept-dns=false` 或单独配置 DNS |
| 重启后未连接 | `WantRunning=false` 或节点被撤销 | 重新 `tailscale up` |
| 桌面代理已开启但 Tailscale 不通 | 桌面代理不影响 CLI 网络 | 检查 headscale 地址本身可达性 |

---

## 12. 升级

AOSC 发布新版后：

1. 下载新版 `.deb`
2. 解包到新的临时目录
3. 用新内容覆盖 `/opt/tailscale/usr`
4. 保留以下文件，不要覆盖：
   - `/etc/default/tailscaled`
   - `/etc/systemd/system/tailscaled.service`
   - `/opt/tailscale/uninstall.sh`
   - `/opt/tailscale/README.txt`
5. 重启服务：

```bash
systemctl restart tailscaled
tailscale status
```

---

## 13. 卸载

```bash
/opt/tailscale/uninstall.sh
```

它会删除：

- `/opt/tailscale`
- `/usr/bin/tailscale`
- `/usr/bin/tailscaled`
- `/usr/sbin/tailscaled`
- `/etc/default/tailscaled`
- `/etc/systemd/system/tailscaled.service`
- 三个 shell 补全链接

并停止和禁用服务。

它**不会删除**：

```text
/var/lib/tailscale
/var/cache/tailscale
```

如需彻底清理：

```bash
sudo rm -rf /var/lib/tailscale /var/cache/tailscale
```

---

## 14. 安全说明

- headscale pre-auth key 是敏感凭据，优先用 `--auth-key file:...`，不要直接写在命令行。
- 登录成功后删除 key 文件。
- pre-auth key 是否可重复使用取决于 headscale 侧配置；一次性 key 只能注册一台设备。
- 不要用 root 长期运行交互式工具；但 `tailscaled` 作为 systemd 服务以 root 运行是正常的。
- 加入 tailnet 后，headscale 管理员可以看到该节点；如不再使用，请在 headscale 侧移除节点。
- 本方案不注册 dpkg，apt 不会自动升级 Tailscale；升级要手动按第 12 节操作。

---

## 附：本次实际验证记录（2026-11-28）

- AOSC 包：`tailscale_1.102.5-0_loongarch64.deb`
- 实际 ELF 符号：最高 `GLIBC_2.36`
- CLI/守护进程版本输出：`1.102.5`，Go `1.27.1`
- 控制服务器：`https://headscale.example.com`
- 本机节点：`node-a`，`<tailnet-ip-a>`，`<tailnet-ipv6>`
- 对端节点：`node-mac`，`<tailnet-ip-b>`
- Tailscale 层：直连 `<peer-lan-ip>:41641`，8ms
- 系统层 ping：3/3 成功，0% 丢包
- `WantRunning: true`，服务 enabled
- 未注册 dpkg，Git 工作区无改动
