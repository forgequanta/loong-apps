# Loongnix 25 上 LG100 HDMI 有画面但无声音的修复

本文记录一种在 **Loongnix GNU/Linux 25（loongarch64）** 上，使用 HDMI 直连显示器时“画面正常、没有声音”的修复方法。该方法针对龙芯 LG100 / LS7A2000 显卡 + `loonggpu 1.0.2` DKMS 驱动，已在本机验证有效。

## 1. 适用范围与现象

适用环境（实测）：

| 项目 | 值 |
|---|---|
| 系统 | Loongnix GNU/Linux 25（ID=Loongnix，VERSION_ID=25） |
| 内核 | `6.6.52-loong64` |
| 显卡 | Loongson LG100 GPU / LS7A2000 显示控制器（PCI `00:06.0` / `00:06.1`） |
| HDMI 音频 | PCI `00:06.2`，`snd_hda_intel`，HDA Loongson |
| 驱动包 | `loonggpu-kernel-dkms 1.0.2-lnd25.1`、`loonggpu-driver 1.0.2-lnd25.1` |
| 音频服务 | PipeWire 1.4.2（`pipewire-pulse`） |

典型现象：

- HDMI 线直连显示器，1920x1080 画面正常；
- 系统里能看到 HDMI 声卡和 `hdmi-stereo` 输出设备；
- 播放任何声音都没有声音；
- 同一套硬件在 Arch Linux 上图像和声音都正常。

## 2. 根因

本机的 `loonggpu` 驱动把活动输出识别成了 `VGA-1`，`HDMI-1` 被报成 `disconnected`。而驱动的 `check_hdmi_audio()` 只把 `HDMIA / eDP / Composite` 当作可出声的连接器，因此不会为这个活动链路调用 `dc_interface_audio_init()`，HDMI 控制寄存器里的**音频使能位**一直是关的。

调试过程中曾临时把 `VGA` 加入驱动的可出声列表：那时音频初始化确实跑过（NCFG/CTS 等寄存器被写入），但随后 `dc_interface_noaudio_init()` 又把音频使能位清回去了。因此最终采用“不修改内核驱动、只补写寄存器”的方式。

结果就是：

- ALSA / PipeWire 这边一切正常，HDMI PCM 设备处于 `RUNNING`；
- 但显卡 HDMI 控制器没有真正开启音频包发送，所以显示器收不到声音。

这不是静音、默认设备选错，也不是线缆问题。该显示器 EDID 里也没有声明音频描述块（SAD），但实测在开启 HDMI 音频位后仍然可以正常出声。

## 3. 先确认是不是同一个问题

除 3.3 外，以下命令用 `root` 执行。

### 3.1 看系统与硬件

```bash
cat /etc/os-release
uname -r
lspci | grep -iE 'VGA|Display|Audio|Multimedia'
```

应看到类似：

```text
00:06.1 VGA compatible controller: Loongson Technology LLC Display Controller
00:06.2 Audio device: Loongson Technology LLC Device 7a37
00:07.0 Audio device: Loongson Technology LLC HDA (High Definition Audio) Controller
```

### 3.2 看显示连接器

```bash
xrandr --query | grep -E ' connected| disconnected'
```

本机输出是：

```text
VGA-1 connected primary 1920x1080+0+0 ...
HDMI-1 disconnected ...
```

如果你的线缆确实是 HDMI 直连，但驱动把活动口报成 `VGA-1`，就符合本文场景。

### 3.3 看音频服务（用桌面用户执行）

```bash
pactl list sinks short
pactl list sinks | grep -E 'Name:|Mute:|Volume:'
```

应能看到：

```text
alsa_output.pci-0000_00_06.2.hdmi-stereo
```

且 `Mute: no`。这说明软件输出设备没有问题。

> 注意：直接在 root 终端执行 `pactl` 可能报 `Connection refused`，这是用户会话环境变量没带过来，不代表音频服务坏了。请在桌面用户的终端里跑，或用：
>
> ```bash
> UID_W=$(id -u <user>)   # 换成你的用户名
> su - <user> -c "XDG_RUNTIME_DIR=/run/user/$UID_W DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$UID_W/bus pactl list sinks short"
> ```

### 3.4 看 HDMI 音频使能位（最关键）

```bash
python3 - <<'PY'
import mmap, struct
p = '/sys/bus/pci/devices/0000:00:06.1/resource0'
with open(p, 'rb', 0) as f:
    mm = mmap.mmap(f.fileno(), 0x10000, access=mmap.ACCESS_READ)
    ctrl = struct.unpack_from('<I', mm, 0x1720)[0]
    print('HDMI0_CTRL = 0x%08x, audio bit(0x4)=%s' % (ctrl, bool(ctrl & 0x4)))
    mm.close()
PY
```

未修复时通常是：

```text
HDMI0_CTRL = 0x00000283, audio bit(0x4)=False
```

`0x283` 表示视频部分已使能，但 HDMI 音频位没打开。

如果 `0x1720` 的 bit 0（`EN`）为 0，说明可能用的是 interface 1，请按第 8 节注意事项 2 中的偏移表检查 `0x1730` 并相应修改脚本。

## 4. 修复步骤

以下操作全部需要 `root`。

### 4.1 安装修复脚本

仓库里已经放了一份：`scripts/loonggpu-hdmi-audio-fix`。把它复制到系统目录：

```bash
install -m 0755 /path/to/loong-apps/scripts/loonggpu-hdmi-audio-fix \
  /usr/local/bin/loonggpu-hdmi-audio-fix
```

如果你没有仓库副本，也可以直接创建文件：

```bash
cat > /usr/local/bin/loonggpu-hdmi-audio-fix <<'SCRIPT_EOF'
#!/bin/bash
# Loongnix 25 / loonggpu 1.0.2 workaround:
# the driver does not enable HDMI audio on the active LS7A2000 link
# (the active port is reported as VGA-1), so re-apply the audio registers.
set -euo pipefail

RES="/sys/bus/pci/devices/0000:00:06.1/resource0"
[ -e "$RES" ] || exit 0

exec python3 - "$RES" <<'PY'
import mmap
import struct
import sys

path = sys.argv[1]
with open(path, "r+b", buffering=0) as f:
    mm = mmap.mmap(f.fileno(), 0x10000, access=mmap.ACCESS_WRITE)
    try:
        ctrl_off = 0x1720  # DI_HDMI_CTRL_REG, interface 0
        ctrl = struct.unpack_from("<I", mm, ctrl_off)[0]
        struct.pack_into("<I", mm, ctrl_off, ctrl | 0x4)  # HDMI_CTRL_AUDIO_ENABLE
        struct.pack_into("<I", mm, 0x1760, 6272)          # Audio N, 44.1kHz * 4
        struct.pack_into("<I", mm, 0x1780, 0x80000000)    # Send CTS
        struct.pack_into("<I", mm, 0x17C0, 0x15)          # Audio infoframe
        struct.pack_into("<I", mm, 0x17E0, 0x1)           # Audio sample packet
    finally:
        mm.close()
PY
SCRIPT_EOF

chmod 0755 /usr/local/bin/loonggpu-hdmi-audio-fix
```

脚本做的事情很有限：只写 LG100 HDMI 控制器的 5 个音频相关寄存器，不改 EDID、不改 PipeWire 配置、不改内核驱动。

### 4.2 创建开机服务

```bash
cat > /etc/systemd/system/loonggpu-hdmi-audio-fix.service <<'SERVICE_EOF'
[Unit]
Description=Enable LG100 HDMI audio on Loongnix 25 (loonggpu workaround)
After=display-manager.service

[Service]
Type=oneshot
ExecStartPre=/bin/sleep 3
ExecStart=/usr/local/bin/loonggpu-hdmi-audio-fix
RemainAfterExit=yes

[Install]
WantedBy=graphical.target
SERVICE_EOF
```

### 4.3 立即生效并设为开机启动

```bash
systemctl daemon-reload
systemctl enable --now loonggpu-hdmi-audio-fix.service
```

确认服务状态：

```bash
systemctl status loonggpu-hdmi-audio-fix.service
```

应显示 `active (exited)` 和 `enabled`。如果服务失败，用下面命令看原因：

```bash
journalctl -u loonggpu-hdmi-audio-fix.service -b --no-pager
```

再检查寄存器：

```bash
python3 - <<'PY'
import mmap, struct
p = '/sys/bus/pci/devices/0000:00:06.1/resource0'
with open(p, 'rb', 0) as f:
    mm = mmap.mmap(f.fileno(), 0x10000, access=mmap.ACCESS_READ)
    ctrl = struct.unpack_from('<I', mm, 0x1720)[0]
    print('HDMI0_CTRL = 0x%08x, audio bit(0x4)=%s' % (ctrl, bool(ctrl & 0x4)))
    mm.close()
PY
```

修复后应为：

```text
HDMI0_CTRL = 0x00000287, audio bit(0x4)=True
```

## 5. 测试声音

用桌面用户执行。建议用 `paplay`；`speaker-test` 的默认 ALSA 设备或 `pulse` 插件在部分系统上可能打不开。

生成 3 秒 440Hz 测试音：

```bash
python3 - <<'PY'
import wave, math, struct
p = '/tmp/hdmi-test.wav'
with wave.open(p, 'wb') as w:
    w.setnchannels(2)
    w.setsampwidth(2)
    w.setframerate(48000)
    frames = bytearray()
    for i in range(48000 * 3):
        v = int(12000 * math.sin(2 * math.pi * 440 * i / 48000))
        frames += struct.pack('<hh', v, v)
    w.writeframes(frames)
print(p)
PY
```

播放：

```bash
paplay /tmp/hdmi-test.wav
```

同时可以用 root 看 ALSA 流是否真的在跑：

```bash
cat /proc/asound/card0/pcm3p/sub0/status
```

应看到 `state: RUNNING`。

## 6. 重启后验证

请在方便时重启一次，然后执行：

```bash
systemctl is-active loonggpu-hdmi-audio-fix.service
systemctl is-enabled loonggpu-hdmi-audio-fix.service
```

再播放一次 `/tmp/hdmi-test.wav`，确认声音仍然正常。

## 7. 回退

如果不需要这个 workaround：

```bash
systemctl disable --now loonggpu-hdmi-audio-fix.service
rm -f /etc/systemd/system/loonggpu-hdmi-audio-fix.service
rm -f /usr/local/bin/loonggpu-hdmi-audio-fix
systemctl daemon-reload
```

回退后再次重启，HDMI 音频位会回到未开启状态。

## 8. 注意事项

1. **不要在图形会话中卸载显卡模块**：

   ```bash
   rmmod loonggpu
   modprobe loonggpu
   systemctl stop sddm
   ```

   这些操作会杀掉当前桌面会话，甚至导致死机。需要重载驱动时，请从 TTY 或恢复模式操作。

2. 本方案依赖固定的 PCI 地址和寄存器偏移：

   - PCI BAR：`/sys/bus/pci/devices/0000:00:06.1/resource0`
   - HDMI0（interface 0）控制寄存器偏移：`0x1720`

   本案例中活动的是 interface 0（`HDMI0_CTRL` 有 `EN` 位）。如果你的机器活动的是 interface 1，脚本里的偏移要改成：

   | 寄存器 | interface 0 | interface 1 |
   |---|---:|---:|
   | `DI_HDMI_CTRL_REG` | `0x1720` | `0x1730` |
   | `DI_HDMI_AUDIO_NCFG_REG` | `0x1760` | `0x1770` |
   | `DI_HDMI_AUDIO_CTSCFG_REG` | `0x1780` | `0x1790` |
   | `DI_HDMI_AUDIO_INFOFRAME_REG` | `0x17C0` | `0x17D0` |
   | `DI_HDMI_AUDIO_SAMPLE_REG` | `0x17E0` | `0x17F0` |

   判断方法：分别读 `0x1720` 和 `0x1730`，哪个 control 值的 bit 0（`EN`）为 1，就是当前活动的 interface。

   如果换成其他机器 / 其他显卡 / 新版本 `loonggpu` 驱动，需要用 `lspci` 和驱动源码里的 `loonggpu_dc_drv.c` 重新确认地址。

3. 本方案不修改 EDID，也不改系统音频路由。它只补上驱动漏掉的 HDMI 音频使能动作。

4. 如果显示器本身没有扬声器，或者需要在显示器 OSD 里选择 HDMI 音频源，请先确认显示器端设置；本方案解决的是“系统侧没开 HDMI 音频”的问题。

5. 如果只需要临时用声音，也可以改用主机 3.5mm 模拟口（SN6140）：

   ```bash
   pactl set-card-profile alsa_card.pci-0000_00_07.0 output:analog-stereo+input:analog-stereo
   pactl set-default-sink alsa_output.pci-0000_00_07.0.analog-stereo
   ```

   前提是耳机/音箱已插入 3.5mm 接口。

6. 服务只在开机时执行一次。如果休眠唤醒后发现声音消失，手动执行一次即可恢复：

   ```bash
   /usr/local/bin/loonggpu-hdmi-audio-fix
   ```

## 9. 附录：寄存器说明

数据源：`loonggpu-kernel-dkms 1.0.2` 源码，通常位于 `/usr/src/loonggpu-1.0.2/`，主要涉及：

- `loonggpu/loonggpu_dc_drv.c`：寄存器偏移表
- `loonggpu/loonggpu_dc_hdmi.c`：`ls7a2000_hdmi_audio_init()` / `ls7a2000_hdmi_noaudio_init()`

| 寄存器 | 偏移（interface 0） | 写入值 | 含义 |
|---|---:|---:|---|
| `DI_HDMI_CTRL_REG` | `0x1720` | 原值 `| 0x4` | `HDMI_CTRL_AUDIO_ENABLE`，打开 HDMI 音频 |
| `DI_HDMI_AUDIO_NCFG_REG` | `0x1760` | `6272` | Audio N，44.1kHz × 4 |
| `DI_HDMI_AUDIO_CTSCFG_REG` | `0x1780` | `0x80000000` | Enable Send CTS |
| `DI_HDMI_AUDIO_INFOFRAME_REG` | `0x17C0` | `0x15` | 开启 Audio InfoFrame（读回可能被硬件掩码成 `0x11`，属正常） |
| `DI_HDMI_AUDIO_SAMPLE_REG` | `0x17E0` | `0x1` | 开启 Audio Sample Packet |

驱动中相关代码位置：

- `loonggpu-bridge/bridge_phy.c`：`check_hdmi_audio()`
- `loonggpu/loonggpu_dc_interface.c`：`dc_interface_audio_init()` / `dc_interface_noaudio_init()`
- `loonggpu/loonggpu_dc_hdmi.c`：`ls7a2000_hdmi_audio_init()` / `ls7a2000_hdmi_noaudio_init()`
