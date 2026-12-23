# RTL8852BE（rtw89）偶发断连排查记录

## 结论

**不是 Linus 最近修的那个 bug。** 两者硬件/驱动完全不同；但本机 `rtw89` 驱动里确实有一个
2026 年 11 月底刚合并、症状高度吻合的修复，已回移并准备好升级。

| | Linus 的修复 | 本机 |
|---|---|---|
| 硬件 | Qualcomm Atheros QCA6174/QCA988x（ath10k） | Realtek RTL8852BE `[10ec:b852]` |
| 驱动 | `ath10k` | `rtw89_8852be` / `rtw89_8852b` / `rtw89_pci` / `rtw89_core` |
| 提交 | `13781efe819f` "ath10: set 'hw_restart_disconnect' for qca6174 hw3.2" | `97eee380fd73` "wifi: rtw89: leave PS mode before switching chanctx" |
| 问题 | ath10k 固件重启后 MAC 序列号回退，AP 丢弃流量，看起来已连接但没网 | 切换 chanctx/带宽时固件处于 PS 模式，备份/恢复硬件寄存器产生竞争，出现 `read/write rf busy swsi`，导致卡死/断连 |

Linus 的补丁只影响 ath10k，对 rtw89 无效，不要应用到本机。

## 本机证据

- 内核 `6.6.52-loong64`（Loongnix 6.6.52-1.13-lnd.16），`rtw89` 驱动来自 Linux 6.6.52。
- 网卡：`02:00.0 Network controller: Realtek RTL8852BE PCIe 802.11ax Wireless Network Controller [10ec:b852]`
- 固件：`rtw8852b_fw-1.bin` 版本 `0.29.29.8`（2025-04-25 的 firmware-realtek 20250410-2）。
- `dmesg` 里有大量：

  ```
  rtw89_8852be 0000:02:00.0: write rf busy swsi
  ```

  出现时间点正是重新认证/关联（切信道/chanctx）前后，与上游修复 97eee380fd73 的提交说明
  完全对应：

  > When the racing happens, the following logs likely show up.
  > `... read/write rf busy swsi ...`

  该修复合并于 2026-11-30，未进入 6.6.y 稳定分支（Linux 7.4/7.5 才带）。

- 另外 1595s 有一次明确的 AP 带宽/caps 变更导致 mac80211 主动断开：
  `AP ... changed caps/bw in a way we can't support (0x64/0x8004) - disconnect`；
  这是 AP 行为 + mac80211 的保守处理，不是 ath10k bug。
- `iw` 未安装；用 `nmcli`/`dmesg` 诊断。

## 准备升级的内容

1. **驱动**：基于 `linux-6.6.y` **v6.6.166** 的 `rtw89`（包含 6.6.52 之后回移到 6.6.y 的修复），
   再打上 `97eee380fd73` 的 6.6 兼容回移：
   `drivers/net/wireless/realtek/rtw89/mac80211.c` 的 `rtw89_ops_change_chanctx()` 中，
   调用 `rtw89_chanctx_ops_change()` 前先 `rtw89_leave_ps_mode(rtwdev)`。
   （6.6 的 rtw89 没有 `switch_vif_chanctx` 回调，因此只取该提交的第一个 hunk。）
2. **固件**：`rtw8852b_fw-1.bin` 从 `0.29.29.8` 更新到 linux-firmware 当前的 `0.29.29.15`。
3. 模块只重新编译 `rtw89_core/rtw89_pci/rtw89_8852b/rtw89_8852be` 四个，vermagic 与运行内核一致；
   安装到 `/lib/modules/6.6.52-loong64/updates/rtw89/`，不改内核自带模块文件，便于回滚。

## 脚本

- `scripts/rtw89-driver-upgrade/build.sh`：无需 root，拉取 linux-6.6.y 的 rtw89、打补丁、编译并下载固件，
  产物在 `/tmp/opencode/rtw89-upgrade/artifacts/`。
- `scripts/rtw89-driver-upgrade/install.sh`：需要 root，**会先关闭 WiFi、卸载旧模块、安装新模块/固件、
  重载驱动并等待重新连接**；若 120s 内网络未恢复，自动从 `/var/backups/rtw89-upgrade/<时间>/`
  恢复原固件和模块并重新连接。日志 `/tmp/opencode/rtw89-upgrade/install.log`，
  状态 `/tmp/opencode/rtw89-upgrade/status`。
- `scripts/rtw89-driver-upgrade/rollback.sh <备份目录>`：手动回滚。

因为升级过程必然短暂断网、本 agent 也会掉线，`install.sh` 应以 `systemd-run` 脱离当前会话启动：

```bash
pkexec systemd-run --unit=rtw89-upgrade --collect \
  /home/wgq/workspace/loong-apps/scripts/rtw89-driver-upgrade/install.sh
```

然后等网络恢复，查看：

```bash
cat /tmp/opencode/rtw89-upgrade/status
tail -n 100 /tmp/opencode/rtw89-upgrade/install.log
dmesg | grep -E 'rtw89|wlp2s0' | tail -n 60
```

## 本次执行结果（2026-12-23 23:16）

- 通过 `pkexec systemd-run` 以独立 systemd 服务运行 `install.sh`，WiFi 于 23:16:21 主动断开重载，
  23:16:32 自动恢复连接，日志显示 `success`，未触发回滚。
- 已确认运行中的是 `updates/rtw89` 模块：`/sys/module/rtw89_core/srcversion` 与
  `/lib/modules/6.6.52-loong64/updates/rtw89/rtw89_core.ko` 的 `srcversion`
  一致（`1807610030996E76F94D5CD`，原内核模块为 `33D95FF349FB3E94255F3B2`）。
- 新固件已加载：`Firmware version 0.29.29.15 (6fb3ec41)`（原为 `0.29.29.8`）。
- 原固件备份：`/var/backups/rtw89-upgrade/20261223-231621/`。
- 手动回滚命令：

  ```bash
  sudo /home/wgq/workspace/loong-apps/scripts/rtw89-driver-upgrade/rollback.sh \
    /var/backups/rtw89-upgrade/20261223-231621
  ```

## 备注

- Linux 6.6 稳定驱动的特性表里没有 8852B 的 `BEACON_FILTER` / `BEACON_LOSS_COUNT_V1` 支持，
  所以本次固件 0.29.29.15 的“beacon loss 容忍 6 秒”不会通过该 feature flag 激活；
  但新固件自身的修复仍在。若仍偶发，下一步可评估从 rtw-next 回移 beacon tracking/6 秒阈值，
  或评估 2026-12-05 邮件列表里尚未合并的 8852B TXEN 保存/恢复竞争补丁（2.4G 带宽切换 +
  蓝牙共存时 TX 停住、保持关联但无流量）。
- 如果出现蓝牙音频 + 2.4G AP 频繁 20/40MHz 切换时无流量，可用临时参数缓解：
  `rtw89_core.disable_ps_mode=y`（需要改 `/etc/modprobe.d/` 并重载）。
