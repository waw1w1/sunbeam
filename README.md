<div align="center">
  <p><strong>English</strong> · <a href="README.zh-CN.md">简体中文</a></p>
  <img src="sunshine.svg" width="112" alt="Sunbeam logo">
  <h1>Sunbeam</h1>
  <p><strong>Stream games and your Windows desktop to your phone, tablet, or TV.</strong></p>
  <p>
    <img src="https://img.shields.io/badge/Windows-x64-0969DA" alt="Windows x64">
    <img src="https://img.shields.io/badge/Client-Moonbeam-ED8911" alt="Client Moonbeam">
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0--only-F5B625" alt="GPL-3.0-only"></a>
  </p>
  <p>
    <a href="https://github.com/waw1w1/sunbeam/releases"><strong>Download Sunbeam</strong></a> ·
    <a href="https://github.com/waw1w1/moonbeam-android/releases">Download Moonbeam Android</a> ·
    <a href="#quick-start">Quick start</a> ·
    <a href="https://github.com/waw1w1/sunbeam/issues">Report an issue</a>
  </p>
</div>

Sunbeam is an independently maintained fork of [Sunshine](https://github.com/SunshineStream/Sunshine), an open-source game streaming host for Windows.

> **Client requirement:** Install [Moonbeam Android](https://github.com/waw1w1/moonbeam-android) on your phone, tablet, or Android TV to control Super Screen, request video retransmissions, view diagnostics from both devices, and mute the PC on disconnect. Standard Moonlight clients support basic streaming.

## Quick start

1. **Install Sunbeam on your PC.** Choose the full Windows x64 installer (`.exe`) on the [releases page](https://github.com/waw1w1/sunbeam/releases). Look for a release that bundles both the virtual display and HID drivers to install them in one step, even offline.
2. **Set up your account.** Open the [Sunbeam web interface](https://localhost:47990) on the host PC and create a username and password.
3. **Find your PC in Moonbeam.** For the first connection, put both devices on the same local network. Select your PC in Moonbeam or enter its local IP address if it doesn’t appear automatically.
4. **Pair and stream.** Enter the PIN shown in Moonbeam on the **PIN** page in Sunbeam. Once paired, select your desktop or a game in Moonbeam.

> Upgrading an existing installation? You can keep your settings and paired devices. For compatibility, the executable is still named `sunshine.exe` and the Windows service ID is still `SunshineService`. Windows displays the service as **Sunbeam Service**.

## Features

### 🖥️ Super Screen

Super Screen creates a virtual desktop for your streaming session. For example, you can use a 4:3 desktop on a 4:3 tablet even when your PC is connected to a 16:9 monitor.

- Match the host display or the client screen, or choose a custom resolution and refresh rate.
- In exclusive mode, the physical displays go dark. When you disconnect, Sunbeam tries to restore the original display layout.
- After pairing, open **More → Super Screen** in Moonbeam’s host menu. During a stream, tap the floating button and choose **Display → Super Screen** to switch modes.

You can set the desktop resolution and video resolution independently. If you change the desktop refresh rate during a session, reconnect to negotiate a new target video frame rate.

### ⌨️ Virtual HID keyboard and mouse

Connect a keyboard and mouse to your phone or tablet. Sunbeam can send standard keystrokes, relative mouse movement, button clicks, and horizontal and vertical scrolling through virtual HID devices on Windows. Unicode text and native touch input continue to use their existing input paths.

### 📶 Streaming on unreliable networks

Open **Configuration → Weak Network Optimization** in the web interface to control packet pacing and automatic error correction independently.

| Feature | How it works |
| --- | --- |
| Packet Pacing | Spreads video packets over time to reduce traffic spikes during large scene changes. Enabled by default. |
| Automatic FEC | Adjusts forward error correction based on missing packets, retransmissions, and client feedback. Disabled by default. When enabled, it overrides the manual FEC percentage. |
| On-demand retransmission | Moonbeam reports missing packets. Sunbeam resends them when bandwidth and timing allow. |
| Bandwidth management | Shares the available bandwidth between video, error correction, and retransmissions to leave room for upcoming frames. |
| Live updates | Switch recovery strategies during a stream without restarting Sunbeam. |

If the picture freezes, open **Troubleshooting → Stream diagnostics**. Compare capture, encoding, and transmission on the PC with packet arrivals and frame submissions on the client over the same time window. The client’s frame loss percentage and the network’s packet loss rate measure different things.

### 🔇 Mute the PC on disconnect

If you play remotely with headphones, enable mute on disconnect in Moonbeam. When the stream ends, Sunbeam mutes the PC’s default playback device so audio won’t suddenly play through its speakers.

### ⚙️ Encoding and performance

The Windows build reuses capture, encoding, and diagnostic resources, bundles a smaller set of video encoding components, and offers additional NVIDIA NVENC controls. Available codecs, resolutions, and frame rates depend on the host GPU, the client decoder, and network conditions.

## Client compatibility

Standard Moonlight clients support basic streaming. For remote Super Screen controls, on-demand retransmission, and diagnostics from both devices, use a compatible version of Moonbeam Android.

| Feature | Moonlight | Moonbeam Android |
| --- | :---: | :---: |
| Desktop and game streaming | ✅ | ✅ |
| Host-side virtual HID keyboard and mouse | ✅ | ✅ |
| Host-side packet pacing | ✅ | ✅ |
| Remote Super Screen controls | — | ✅ |
| On-demand video retransmission | — | ✅ |
| Host and client diagnostics | — | ✅ |
| Mute on disconnect | — | ✅ |

This table describes the features supported by this fork. Older builds may include only some of them. Check the release notes before downloading.

## Credits

Thanks to the developers and contributors of [Sunshine](https://github.com/SunshineStream/Sunshine) and [Moonlight](https://moonlight-stream.org/). Sunbeam is maintained and released independently. Please report issues with this fork on the [Sunbeam issue tracker](https://github.com/waw1w1/sunbeam/issues).

| Component | Role in Sunbeam |
| --- | --- |
| [Virtual Display Driver 25.7.23](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/tag/25.7.23) | Provides the MttVDD virtual display driver for Super Screen. See the [license](cmake/packaging/MttVDD-LICENSE.txt). |
| [Nonary/libvirtualgamepad v0.1.0-beta.10](https://github.com/Nonary/libvirtualgamepad/tree/5a3e4d222dd0b87556d4c564eb58b450ab579fb0) | Connects Sunbeam to virtual HID keyboards and mice on Windows. |
| [Vibeshine 2.18.9](https://github.com/Nonary/vibeshine/releases/tag/2.18.9) | Supplies the signed VHF driver (0.1.0.92) and device setup utility. |

libvirtualgamepad is distributed under the [MIT License](https://github.com/Nonary/libvirtualgamepad/blob/5a3e4d222dd0b87556d4c564eb58b450ab579fb0/LICENSE). Installers that bundle the VHF driver include the full license text and the following copyright notice in `ThirdParty-VHF.txt`.

> Copyright (c) 2026 Chase Payne

## License

As a derivative of Sunshine, Sunbeam follows the upstream [GNU General Public License version 3 only (GPL-3.0-only)](LICENSE) and retains the upstream copyright notices and [third-party notices](NOTICE). Third-party components and drivers remain the property of their respective copyright holders and are subject to their own license terms.
