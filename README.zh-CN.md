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
    <a href="#ddns">动态域名解析</a> ·
    <a href="https://github.com/waw1w1/sunbeam/issues">反馈问题</a>
  </p>
</div>

Sunbeam 是基于 [Sunshine](https://github.com/SunshineStream/Sunshine) 独立维护的开源串流服务端，运行在 Windows 电脑上。

**内置 [ddns-go](#ddns)**，无需单独安装。家里的公网 IP 变了，Sunbeam 可以自动更新域名解析。下次在外面串流，仍然用同一个域名连接。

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

超级屏需要安装 MttVDD 虚拟显示驱动。启用后，Sunbeam 会为串流创建虚拟显示器。例如，即使电脑接的是 16∶9 显示器，也可以在 4∶3 平板上使用 4∶3 的 Windows 桌面。

- 桌面尺寸可跟随电脑原屏、跟随客户端，或自行设置分辨率和刷新率。
- 超级屏跟随 Moonbeam 的 HDR 设置。开启后，支持的设备可通过 AV1 或 HEVC 串流 HDR10。不支持时自动回退 SDR。只切换专用虚拟屏的 HDR，改设置后请重连。
- 切换成功后，Windows 只向虚拟显示器输出画面，实体显示器不再显示桌面。断开串流后，Sunbeam 会尝试恢复原来的显示器布局。
- 配对后，在 Moonbeam 的主机菜单中选择 **更多 → 超级屏**。串流中也可以点悬浮球，进入 **画面 → 超级屏** 切换。

桌面分辨率和视频分辨率可以分别设置。串流中调整桌面刷新率后，如需改变视频目标帧率，请重新连接。

### ⌨️ 虚拟 HID 键鼠

安装 VHF 驱动并启用键鼠输入后，Sunbeam 会尝试通过虚拟 HID 设备发送常用键盘按键、鼠标相对移动、鼠标点击和横纵滚轮输入。驱动不可用时会回退到原有输入方式。Unicode 文本和原生触控仍走原有通道。

### 📶 弱网优化与串流诊断

在管理页的 **配置 → 弱网优化** 中，可以分别控制平滑发包和自动纠错。

| 功能 | 工作方式 |
| --- | --- |
| 平滑发包 | 将视频包分批发出，帮助减小画面剧烈变化时的瞬时流量高峰。默认开启。 |
| 自动纠错（FEC） | 根据缺包、补发请求和发送负载调整冗余量。默认关闭，开启后不使用手动纠错比例。配合支持新版反馈的 Moonbeam Android，持续恢复失败时会临时降低原生 NVENC 编码码率，给纠错腾出带宽。其他编码器保留原有码率。 |
| 按需补包 | Moonbeam 报告缺失的数据，Sunbeam 在带宽和时间允许时补发。 |
| 带宽管理 | 开启自动纠错后，Sunbeam 按视频目标码率分配视频、纠错和补发的发送额度，尽量减少补包对后续画面的影响。 |
| 策略热更新 | 高级用户可在串流期间替换 `config/stream.live`。通过校验的策略可在后续视频帧生效，详见[策略更新说明](docs/live_stream_modules.md)。 |

Windows 原生 NVENC 可在 **配置 → NVIDIA NVENC 编码器** 开启 **Save bandwidth on static screens**（静止画面省流），保持最低帧率目标为 0。静止后先保留细节优化帧，再跳过重复画面。收到 Moonbeam 的解码提交确认后，完全静止时可暂停发送视频。音频和控制数据照常传输。

开启 **Send desktop changes losslessly**（局部无损更新）后，原尺寸、无旋转的桌面可单独发送变化区域。SDR 支持 Moonbeam Android 12.2.31 起的客户端，10 位 SDR 视频也能使用。HDR10 局部更新从 Sunbeam 0.0.21 和 Moonbeam Android 12.2.46 开始支持，设备还要能显示独立的 HDR 图层。条件不满足时，仍能正常看 HDR 视频和使用静止省流。

在主机日志中看 `Moonbeam local updates`。`patches` 表示选中了多少次局部更新，`applied` 表示收到多少次绘制确认。静止省流日志中的 `local` 只表示视频帧的变化范围小。手机端可在 **串流控制岛 → 状态** 钉选实时流量。12.2.32 起，普通视频帧率与局部更新频率分开统计，静止时读数可降至 0。

配合 12.2.33 起的客户端，主机会检查每次画面变化，按传输成本、网络预算和手机绘制速度选择更新方式。大块同色区域可合并发送，移动图案能复用手机已确认的内容。复杂运动、细化底图或丢包恢复仍可用原设置编码视频。匹配的 4:2:0 桌面可只对变化区域转换颜色，继续沿用同一条视频流。AV1 还能省去尾包的空白填充。旧版客户端保留单包更新。详见[局部更新协议](docs/configuration.md#nvenc_local_updates)。

遇到卡顿时，可在 **故障排除 → Stream diagnostics（串流诊断）** 查看电脑的采集、编码和发送耗时。使用支持诊断回传的 Moonbeam Android 时，还能对照同一时间段的收包和画面提交情况。客户端丢帧率和网络丢包率是两个不同的指标。

<a id="ddns"></a>

### 🌐 动态域名解析

在 **配置 → DDNS Go** 中选择 DNS 服务商，填写访问密钥和域名。公网 IP 变化后，Sunbeam 会自动更新解析，之后仍可在 Moonbeam 中用同一个域名连接。

- 所有地址都从本机网卡获取时，可开启 **IP 变化时更新**。Sunbeam 启动时检查一次，之后每次收到地址变化通知，等 **1 秒**没有新通知再检查。更新程序完成检查后自动退出。
- 关闭此开关或使用公网 IP 查询服务时，按设定的间隔检查。

DDNS 不会开放端口或穿透运营商 NAT。通过 IPv6 串流时，请在 **配置 → 网络** 中启用双栈，并确保客户端网络支持 IPv6。

### 手机麦克风与自动键盘

这两项功能需要支持它们的 Moonbeam Android 和加密控制通道，可单独使用。

- **手机麦克风**。Windows x64 完整安装包内含标准版 VB-CABLE，检测到已注册的驱动会跳过安装。第一次安装驱动后重启电脑。在 QQ、微信等应用中把麦克风选为**系统默认**，扬声器或耳机保持原设置。串流连接后，Sunbeam 会把 Windows 默认录音和通信设备临时切到 **CABLE Output**。在 Moonbeam 开麦并允许录音后，声音才会通过 **CABLE Input** 送入电脑。关麦不会切回电脑麦克风。最后一个串流断开时恢复原设置，保留你中途手动切换的设备。启用外部托管音频或虚拟线任一端不可用时不自动切换。
- **自动键盘**。保持主机键盘输入开启，在手机上打开自动键盘。点按可编辑输入框时，手机会弹出键盘，必要时向上移动画面。主机只回传光标或输入框底部的相对高度，不读取文字。部分游戏和自绘控件无法识别，可手动打开键盘。
- **实体键盘**。Moonbeam Android 在手机或平板的实体键盘可用时暂停自动弹键盘和抬升。12.2.44 针对部分 OPPO 平板的磁吸键盘套，允许手指直接点输入框时由输入法判断是否显示。折起后仍不弹时，在 **串流控制岛 → 操控** 查看「上次点击」，或打开「优先软键盘」。该选项只在本次串流生效，使用实体键盘打字后自动关闭。

> [VB-CABLE](https://www.vb-cable.com/) 是 VB-Audio 提供的捐赠软件，欢迎[捐赠支持](https://vb-audio.com/Cable/)。企业等专业环境请先查看[授权条款](https://vb-audio.com/Services/licensing.htm)。卸载 Sunbeam 会保留共享驱动，如需移除，可从 Windows“已安装的应用”中单独卸载并重启。原始安装包和许可说明保存在安装目录的 `drivers/VB-CABLE`。

### 🔇 退出后自动静音

在 Moonbeam 中打开 **串流结束后将电脑静音**。最后一个音频采集会话结束时，Sunbeam 会按该会话的设置，在恢复音频输出后尝试将 Windows 默认播放设备静音。启用 **外部托管音频** 时，Sunbeam 不会执行这一步。

## 客户端兼容性

原版 Moonlight 可以用于基础串流。要使用超级屏控制、按需补包和双端诊断，请搭配支持相应功能的 Moonbeam Android 版本。

| 功能 | 原版 Moonlight | Moonbeam Android |
| --- | :---: | :---: |
| 桌面与游戏串流 | ✅ | ✅ |
| 服务端虚拟 HID 键鼠（需安装驱动） | ✅ | ✅ |
| 服务端平滑发包 | ✅ | ✅ |
| 局部无损更新（需兼容设备） | — | ✅ |
| 超级屏远程控制 | — | ✅ |
| 按需视频补包 | — | ✅ |
| 双端串流诊断 | — | ✅ |
| 退出后静音控制 | — | ✅ |
| 手机麦克风（VB-CABLE）与自动键盘 | — | ✅ |

表中列出的是本分支支持的功能。旧版安装包可能只包含其中一部分，下载前请查看对应版本的发布说明。

自行构建 Windows x64 完整离线包请看[打包说明](docs/windows_super_screen.md#build-the-offline-installer)。发布时请提供外层 EXE，单独的 MSI 不会安装全部驱动。

## 项目来源与致谢

感谢 [Sunshine](https://github.com/SunshineStream/Sunshine) 和 [Moonlight](https://moonlight-stream.org/) 的开发者与贡献者。Sunbeam 由本项目独立维护和发布，关于本分支的使用问题，请在 [Sunbeam 问题页](https://github.com/waw1w1/sunbeam/issues)反馈。

| 组件 | 在 Sunbeam 中的用途 |
| --- | --- |
| [ddns-go](https://github.com/jeessy2/ddns-go) | 感谢 jeessy 和项目贡献者提供动态域名解析功能。定时检查使用官方程序，按 IP 变化更新时由 Sunbeam 的 [ddns-once](tools/ddns-once) 调用未经修改的上游 Go 模块。 |
| [Virtual Display Driver 25.7.23](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/tag/25.7.23) | 超级屏使用的 MttVDD 虚拟显示驱动，见[许可声明](cmake/packaging/MttVDD-LICENSE.txt)。 |
| [Nonary/libvirtualgamepad v0.1.0-beta.10](https://github.com/Nonary/libvirtualgamepad/tree/5a3e4d222dd0b87556d4c564eb58b450ab579fb0) | Windows 虚拟 HID 键盘与鼠标的接入库。 |
| [Vibeshine 2.18.9](https://github.com/Nonary/vibeshine/releases/tag/2.18.9) | 提供签名的 VHF 驱动（0.1.0.92）和设备安装工具。 |

libvirtualgamepad 采用 [MIT 许可证](https://github.com/Nonary/libvirtualgamepad/blob/5a3e4d222dd0b87556d4c564eb58b450ab579fb0/LICENSE)。含 VHF 驱动的完整安装包随附 `ThirdParty-VHF.txt`，保留以下版权声明和完整许可文本。

> Copyright (c) 2026 Chase Payne

ddns-go 采用 [MIT 许可证](NOTICE)。Windows 安装包在 `tools/ddns-go-LICENSE.txt` 中保留完整许可和版权声明，管理首页的「关于 Sunbeam」也可离线查看。

> Copyright (c) 2020 jeessy

## 开源许可

Sunbeam 是 Sunshine 的派生项目，遵循上游的 [GNU 通用公共许可证第 3 版（GPL-3.0-only）](LICENSE)，保留上游版权声明及[第三方声明](NOTICE)。各第三方组件和驱动的版权归相应权利人所有，使用和分发时须遵守各自的许可条款。
