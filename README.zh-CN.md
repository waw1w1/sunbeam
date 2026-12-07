<div align="center">
  <p><a href="README.md">English</a> · <strong>简体中文</strong></p>
  <img src="sunshine.svg" width="112" alt="Sunbeam 日光图标">
  <h1>Sunbeam</h1>
  <p><strong>把 Windows 电脑上的游戏和桌面串流到手机、平板和电视。</strong></p>
  <p>
    <img src="https://img.shields.io/badge/Windows-x64-0969DA" alt="Windows x64">
    <img src="https://img.shields.io/badge/配套客户端-Moonbeam-ED8911" alt="配套客户端 Moonbeam">
    <a href="LICENSE"><img src="https://img.shields.io/badge/许可证-GPL--3.0--only-F5B625" alt="GPL-3.0-only"></a>
  </p>
  <p>
    <a href="https://github.com/waw1w1/sunbeam/releases"><strong>下载服务端</strong></a> ·
    <a href="https://github.com/waw1w1/moonbeam-android/releases">下载 Moonbeam Android</a> ·
    <a href="#quick-start">快速开始</a> ·
    <a href="https://github.com/waw1w1/sunbeam/issues">反馈问题</a>
  </p>
</div>

Sunbeam 是基于 [Sunshine](https://github.com/SunshineStream/Sunshine) 独立维护的开源串流服务端，运行在 Windows 电脑上。

> **配套客户端要求**
>
> 使用超级屏远程控制、按需视频补包、双端串流诊断和退出后自动静音，需要在手机、平板或 Android TV 上安装 [Moonbeam Android](https://github.com/waw1w1/moonbeam-android)。只使用基础串流功能时，也可以使用原版 Moonlight。

<a id="quick-start"></a>

## 快速开始

1. **在电脑上安装 Sunbeam。** 从[发布页](https://github.com/waw1w1/sunbeam/releases)选择 Windows x64 完整离线安装包（`.exe`）。包含虚拟显示器和 HID 键鼠驱动的版本可一次完成安装，无需单独下载驱动。
2. **设置管理账号。** 在这台电脑上打开 [Sunbeam 管理页面](https://localhost:47990)，首次使用时设置用户名和密码。
3. **在手机上配对。** 首次连接建议让两台设备接入同一局域网。打开 Moonbeam，选择电脑。如果没有自动发现，就手动输入电脑的局域网 IP 地址。
4. **开始串流。** 将 Moonbeam 显示的 PIN 码填入电脑管理页的 PIN 页面。配对成功后，在 Moonbeam 中选择桌面或游戏。

> 已安装旧版的用户可继续使用原有配置和配对信息。为兼容旧版，主程序文件名仍为 `sunshine.exe`，Windows 服务标识仍为 `SunshineService`，服务显示名为 **Sunbeam Service**。

## 特色功能

### 🖥️ 超级屏

超级屏可以为这次串流创建专用虚拟桌面。即使电脑接的是 16∶9 显示器，也能在 4∶3 平板上使用同样为 4∶3 的 Windows 桌面。

- 桌面尺寸可跟随电脑原屏、跟随客户端，或自行设置分辨率和刷新率。
- 独占模式下，实体屏幕会熄灭。断开串流后，Sunbeam 会尝试恢复原来的显示器布局。
- 配对后，在 Moonbeam 的主机菜单中选择 **更多 → 超级屏**。串流中也可以点悬浮球，进入 **画面 → 超级屏** 切换。

桌面分辨率和视频分辨率可以分别设置。串流中调整桌面刷新率后，如需改变视频目标帧率，请重新连接。

### ⌨️ 虚拟 HID 键鼠

在手机或平板上接入键鼠后，Sunbeam 可以通过 Windows 虚拟 HID 设备发送常用按键、鼠标相对移动、鼠标按键及横纵滚轮输入。Unicode 文本、原生触控等操作仍沿用原有输入方式。

### 📶 弱网优化与串流诊断

在管理页的 **配置 → 弱网优化** 中，可以分别控制平滑发包和自动纠错。

| 功能 | 工作方式 |
| --- | --- |
| 平滑发包 | 将视频数据分散发送，减少大画面变化带来的瞬时流量高峰。默认开启。 |
| 自动纠错（FEC） | 根据缺包、补发和客户端反馈调整冗余数据量。默认关闭，开启后忽略手动纠错比例。 |
| 按需补包 | Moonbeam 报告缺失的数据，Sunbeam 在带宽和时间允许时补发。 |
| 带宽管理 | 为视频、纠错和补发分配发送额度，避免补包进一步挤占后续画面的带宽。 |
| 策略热更新 | 串流过程中可以切换恢复策略，无需重启服务。 |

遇到卡顿时，打开管理页的 **故障排除 → Stream diagnostics（串流诊断）**，按时间对照电脑的采集、编码和发送记录，以及手机的收包与画面提交记录。手机报告的丢帧比例和网络丢包率是两个不同的指标。

### 🔇 退出后自动静音

戴耳机远程玩游戏时，可以在 Moonbeam 中选择退出后静音。串流结束后，Sunbeam 会按设置将电脑的默认播放设备静音，避免声音突然从电脑扬声器传出。

### ⚙️ 编码与性能

Windows 版复用采集、编码和诊断资源，精简了安装包中的视频编码组件，并提供更多 NVIDIA NVENC 编码选项。具体可用的编码格式、分辨率和帧率取决于电脑显卡、客户端解码能力及网络条件。

## 客户端兼容性

原版 Moonlight 可以用于基础串流。要使用超级屏控制、按需补包和双端诊断，请搭配支持相应功能的 Moonbeam Android 版本。

| 功能 | 原版 Moonlight | Moonbeam Android |
| --- | :---: | :---: |
| 桌面与游戏串流 | ✅ | ✅ |
| 服务端虚拟 HID 键鼠 | ✅ | ✅ |
| 服务端平滑发包 | ✅ | ✅ |
| 超级屏远程控制 | — | ✅ |
| 按需视频补包 | — | ✅ |
| 双端串流诊断 | — | ✅ |
| 退出后静音控制 | — | ✅ |

表中列出的是本分支支持的功能。旧版安装包可能只包含其中一部分，下载前请查看对应版本的发布说明。

## 项目来源与致谢

感谢 [Sunshine](https://github.com/SunshineStream/Sunshine) 和 [Moonlight](https://moonlight-stream.org/) 的开发者与贡献者。Sunbeam 由本项目独立维护和发布，关于本分支的使用问题，请在 [Sunbeam 问题页](https://github.com/waw1w1/sunbeam/issues)反馈。

| 组件 | 在 Sunbeam 中的用途 |
| --- | --- |
| [Virtual Display Driver 25.7.23](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/tag/25.7.23) | 超级屏使用的 MttVDD 虚拟显示驱动，见[许可声明](cmake/packaging/MttVDD-LICENSE.txt)。 |
| [Nonary/libvirtualgamepad v0.1.0-beta.10](https://github.com/Nonary/libvirtualgamepad/tree/5a3e4d222dd0b87556d4c564eb58b450ab579fb0) | Windows 虚拟 HID 键盘与鼠标的接入库。 |
| [Vibeshine 2.18.9](https://github.com/Nonary/vibeshine/releases/tag/2.18.9) | 提供签名的 VHF 驱动（0.1.0.92）和设备安装工具。 |

libvirtualgamepad 采用 [MIT 许可证](https://github.com/Nonary/libvirtualgamepad/blob/5a3e4d222dd0b87556d4c564eb58b450ab579fb0/LICENSE)。含 VHF 驱动的完整安装包随附 `ThirdParty-VHF.txt`，保留以下版权声明和完整许可文本。

> Copyright (c) 2026 Chase Payne

## 开源许可

Sunbeam 是 Sunshine 的派生项目，遵循上游的 [GNU 通用公共许可证第 3 版（GPL-3.0-only）](LICENSE)，保留上游版权声明及[第三方声明](NOTICE)。各第三方组件和驱动的版权归相应权利人所有，使用和分发时须遵守各自的许可条款。
